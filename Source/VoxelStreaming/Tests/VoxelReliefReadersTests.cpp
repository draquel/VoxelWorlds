// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Math/RandomStream.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "UObject/StrongObjectPtr.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "VoxelChunkManager.h"
#include "VoxelEditManager.h"
#include "VoxelBlockSurface.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWaterLevels.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelCPUNoiseGenerator.h"
#include "IVoxelWorldMode.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelConditioningLine.h"
#include "VoxelTreeTypes.h"
#include "VoxelTreeInjector.h"
#include "VoxelTreeQuery.h"
#include "VoxelFarField.h"
#include "VoxelFarFieldTestRig.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelBiomeBlendDither.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelGenerationShared.ush"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The chunk manager's readers of the generated ground on a world with the 3D relief (the terrain variety plan, T2b):
// GetGeneratedSurfacePoint answers with the relief's top (GetGeneratedReliefTop, FVoxelSurfaceQuery::GetReliefTop with
// the conditioning and the water the manager gathers for the column), GetGeneratedHeightPoint with the height, and
// IsUnderGeneratedGround with the voxel generation makes at a point. The relief world of these tests: the small plane of
// FTestChunkWorld (chunks of 32 voxels of 50 uu) with a sea at -3000 under its land and the relief at amplitude 300,
// wavelength 1000, 2 octaves, bias 0, the region mask off, the slope weight off, no suppression under the sea and a
// water margin of 800 (Streaming.Relief3D.ReaderWaterNearLake's world).
//
// - Streaming.Relief3D.Readers.OffIsFree: on a plane and a block world with no relief and on a planet naming the relief's
//   asset (a planet has no relief), GetGeneratedSurfacePoint is GetGeneratedHeightPoint bit for bit at 1,000
//   positions each, HasGeneratedRelief is false and GetGeneratedReliefTop is the height with amplitude 0. On the relief
//   world with voxel.Relief.ReadersOnHeight at 1 the same holds (restored on every exit path); at 0 the relief is read. A
//   block world naming the relief's asset reads it (D435): HasGeneratedRelief is true and the surface leaves the height.
// - Streaming.Relief3D.Readers.TopThroughManager: on the relief world with a lake, at 1,000 columns,
//   GetGeneratedSurfacePoint's Z is GetGeneratedReliefTop's, which is FVoxelSurfaceQuery::GetReliefTop with the water the
//   manager gathers for the column (GatherWaterLevelsForChunkReader of the point) bit for bit; its height is
//   GetGeneratedHeightPoint's; at least 100 columns have their top off the height. The world holds no conditioning.
// - Streaming.Relief3D.Readers.TopNearLake: a lake 300 uu past a chunk's +X face; at the columns of a strip 1,000 uu
//   outside the shore to 250 uu inside it, the manager's top against the topmost crossing of the generated chunks there:
//   within one voxel on all. Control: GetReliefTop with a water gather over the point grown by two voxels alone (no
//   margin) disagrees with the manager's top beside the lake.
// - Streaming.Relief3D.Readers.UnderGround: at 4,096 voxel sample positions through a chunk-sized box around the relief
//   world's ground, IsUnderGeneratedGround is "the generated chunk's voxel is solid" on every one; a point in a hollow
//   under the height (false) and a point in a knoll over the height (true) are named. On a block world, at 512 block
//   centres, it is the solidity of the block holding the point.
// - Streaming.Relief3D.Readers.TopAtZoneEdge: the relief world with the slope weight on (floor 0.5), a flatten zone and a
//   conditioning line added through the manager (their outer edges half a voxel off the grid); on strips from inside each
//   one's core to 6 voxels past its outer edge, the manager's top against the topmost crossing of the chunks generated
//   from the manager's requests: within one voxel on all, columns with amplitude 0 and over 0 both present; at
//   amplitude 0 the top is the height point bit for bit and its normal is the same with voxel.Relief.ReadersOnHeight at
//   0 and at 1 (within 1e-4). Control: the top with the
//   conditioning gathered at the column alone (a zone or a line whose bounds miss it left out) moves the normal past
//   1e-4 on each strip.
// - Streaming.Relief3D.Readers.DescentGround: the ground the descent prefetch stops over (GetDescentPrefetchGround) on the
//   relief world is the generated height plus the relief's reach above (never under the relief's top, at 500 columns); on a
//   world with no relief it is the height as before.
// - Streaming.Relief3D.Readers.LayerGenerated: on the relief world with a lake, at 500 columns, QuerySurfacePoint(Generated)
//   is at GetGeneratedReliefTop's Z with its normal (within 1e-6) and a slope of acos(Normal.Z) (within 0.01 degrees) and
//   QuerySurfacePoint(Natural) at the height (GetGeneratedHeightPoint's Z within 0.01); on the slope-weighted world with a
//   flatten zone, along a strip from the zone's core to 6 voxels past its outer edge (the columns whose neighbours lie in
//   the zone's falloff but whose own bounds miss it), QuerySurfacePoint(Generated) is GetGeneratedReliefTop's on every
//   column; with voxel.Relief.ReadersOnHeight at 1 it is at the height (restored on every exit path); on a world with no
//   relief the Generated and Natural samples are the same.
// - Streaming.Relief3D.Readers.TreesAndRelief: of every world mode (plane, island, planet) and meshing mode, each with the
//   relief's asset and voxel trees configured, the plane and the island of blocks have both HasVoxelTrees and a world mode
//   with the relief, and no other does. On the streamed relief world of blocks with a lake, every standing tree
//   (FindVoxelTreesNear) is rooted at FVoxelSurfaceQuery::GetReliefBlockTop's top with the water a chunk's reader gathers,
//   with ground under its base, and FindVoxelTreeAt at its trunk gives the same root; some stand where the lake's margin
//   moves the root by a layer or more. voxel.World.Trees.Census on that world counts every standing tree on ground, and
//   writes nothing for a world without voxel trees.
// - Generation.Trees.Relief.QueryAgrees: on the relief world of blocks with a sea, for every trunk voxel in 3 x 3 chunk
//   columns injected as the chunk manager does it, FVoxelTreeQuery::FindAt's root is the injector's.
// - Streaming.Relief3D.Readers.SurfaceOrSea: on the relief world with its sea at the median of the height over a 8,000 uu
//   square (the settings of the world above, no suppression under the sea), found by search over the columns of a 50 uu
//   grid: the columns the relief carved under the sea's level where the height is over it answer GetSurfaceOrSeaLevel with
//   the level and bOutSea true; the columns it raised over the level where the height is under it answer with the top and
//   bOutSea false; the test names the sea's level and the two counts and fails if either kind is not found. Control: with
//   voxel.Relief.ReadersOnHeight at 1 (restored on every exit path) a carved column answers with the height and no sea.
// - Streaming.Relief3D.Readers.PadIsHeight: on the slope-weighted relief world with a flatten zone (core 500, falloff 325)
//   added through the manager, at least 200 columns inside the zone's core have GetGeneratedSurfacePoint equal to
//   GetGeneratedHeightPoint bit for bit (the relief's amplitude is 0 on a pad, so the entrance shaft's surface height,
//   UDungeonEntranceStitcher::DetectSurfaceHeight, and the spawn's, FVCTerrainQueryHelper::FindSpawnablePosition, end where
//   they did); columns 1,500 uu out, past the falloff, include some with the top off the height (the relief is live).
// - Streaming.Relief3D.Readers.UnderGroundAtZone: on the relief world, a column found by search whose relief top is over
//   the height by more than two voxels, with the point halfway between them under the ground; once a zone of strength 0
//   (a POI with no pad: core 300, falloff 325) is added through the manager on the column, that point is not under the
//   ground (IsUnderGeneratedGround gathers the zone and the relief's keep is 0 there) and the height is unchanged; a
//   column 1,500 uu away answers the same at 17 points through its height with and without the zone.
// The readers on a block world with the relief (the plan's T7a, D435): the block relief world is the relief world above as
// blocks, over an origin off the grid's natural zero, with the default biomes, a lake and a pad (a flatten zone) in it.
// - Streaming.Relief3D.Readers.BlockTop: on the 2,048 columns of two chunk columns, GetGeneratedSurfacePoint, the Z of
//   GetGeneratedReliefTop and QuerySurfacePoint(Generated) are the top face of the highest solid voxel of the generated
//   chunks, bit for bit, at two points of each block, which answer alike in everything (the height, the amplitude, the
//   normal, the slope, the material and the biome too); the normal is up; on the pad and in the lake the top is
//   GetGeneratedHeightPoint's; the material is the generated top block's, or on a few columns the layer over it; the
//   natural rung stays off the relief; the descent prefetch's ground is never under the top.
// - Streaming.Relief3D.Readers.BlockUnderGround: at each of those columns IsUnderGeneratedGround is true half a voxel
//   under the top and false half a voxel over it.
// - Streaming.Relief3D.Readers.BlockEditMerged: a streamed block world of 16-voxel chunks whose relief moves the ground by
//   more than a chunk's height: on every loaded column whose top lies in a loaded chunk QueryEditMergedSurfacePoint finds
//   the made top, columns lowered and columns raised by more than a chunk among them; after a dig of the top block of a
//   lowered column whose next block is solid it answers one block lower, as the generated rung does not.
// - Streaming.Relief3D.Readers.BlockNavStep is beside the navigation grid it reads (VoxelNavigationCubicTests.cpp).
// - Streaming.Relief3D.Readers.BlockSwitch: with voxel.Relief.ReadersOnHeight at 1 the block relief world's readers are
//   the height's block top at 1,000 positions (the top of a block world with no relief, bit for bit).
// OffIsFree also checks the height form's normal: central differences of the generated heights one voxel either way on a
// smooth plane, up on a block world, the local up on a planet (within 1e-4).
//
// The far field's terrain patches where the relief is strong (D224 (a): FVoxelFarFieldSurface::SampleTerrainAltitude and
// SampleTerrainMaterialMix, which FVoxelFarField::BuildPatch reads). Their world: a plane of 32 voxels of 50 uu, heights
// +-800 (seed 9001), a sea at -3000 under the land, the default biomes, the relief at amplitude 300, wavelength 1000, 2
// octaves, the region mask off and the slope weight off unless a test says otherwise, a water margin of 800; patches at
// the edge level (one chunk across, a vertex every 2 voxels) and two and four levels coarser, about four sites.
// - Streaming.Relief3D.FarField.Height: with a bias of 0.5 and of -0.5 and a pull of 1.5 (the slope weight on, floor 0.5)
//   every surface vertex of the patches lies at the relief's mean surface, the field's zero with the noise at 0: the
//   generated height plus the column's amplitude (FVoxelSurfaceQuery::GetReliefColumnAmplitude) times the bias, divided by
//   the pull for a positive bias, less the sink (within the patches' float tolerance), with columns of amplitude over 0
//   present and the bias term past the tolerance; with the default bias of 0 every surface vertex is the height's, bit for
//   bit.
// - Streaming.Relief3D.FarField.RockWhereStrong: on the world above (every column at the full amplitude) each vertex's
//   amplitude is GetReliefColumnAmplitude's, and its mix is the height's mix with the rock (the default biomes' material
//   generation writes at VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS under the surface there, worked out here from the biome
//   snapshot as the CPU generator picks it) in second place at FarFieldRockShare (set to 0.5 here and in LakeAndPad; the
//   default is 0, D224) where the height's mix has one material,
//   and by the rule (the rock replaces the second only when its share is the larger) where it has two; a built patch
//   carries the rock as a quad's second material. On a world with the region mask on (wavelength 6,000) and the slope
//   weight on (floor 0.5): at a column of amplitude 0 the mix is the height's bit for bit, and between 0 and the full
//   amplitude the rock's weight is FarFieldRockShare x Amplitude / the relief's Amplitude.
// - Streaming.Relief3D.FarField.BlockTop (D435): the same world as blocks, over an origin off the grid's zero. A patch
//   whose vertices lie at most a quarter of the wavelength apart (100 and 200 uu here, the edge level and one coarser;
//   a quarter is 250) has every surface vertex on the made top of its column (FVoxelSurfaceQuery::GetReliefBlockTop), one
//   whose vertices lie farther apart (400 and 1,600) on the height's block top (SampleAltitude), each less the sink, with
//   vertices present where the two differ; where a patch meets one of the other kind its skirt reaches the other's
//   surface: at least the largest gap at its edges' vertices between the made top and the height's block top; and it
//   reaches the made tops sampled 2^SkirtLevels times finer along its edges, which the build bounds and does not walk. With a bias
//   of 0.5 a coarse patch's vertices stand on the block top of the mean surface, and with a rock share of 0.5 both
//   kinds carry the rock where the amplitude is over 0. With voxel.Relief.ReadersOnHeight at 1 every patch is that of the
//   block world with no relief, bit for bit, whatever the bias and the share.
// - Streaming.Relief3D.FarField.BlockHides (D435): a steep relief of blocks. An edge patch waits for the chunk of the made
//   top of every voxel column under it, the ones between its vertices too, and for no chunk the voxel window never loads.
// - Streaming.Relief3D.FarField.OneDecision (D435): the altitude's read gives the column's height on every path (blocks and
//   smooth, with and without the relief and the rock share, either answer of the switch, a fine and a coarse spacing).
// - Streaming.Relief3D.FarField.BlockInvalidate (D435): on a block world with the relief a changed region (a lake, a pad)
//   rebuilds every built patch within the relief's water margin (800) of it, on one without only the patches it meets.
// - Streaming.Relief3D.FarField.OffIsFree: on a plane with no relief, a block world with no relief and a planet with the
//   relief's asset named the far field reads no relief: the terrain samples are SampleAltitude's and SampleMaterialMix's bit for
//   bit at the test patches' vertices (200 directions on the planet) and a built patch computed no column amplitude
//   (FVoxelFarFieldPatchMesh::ReliefColumnSamples 0). On the relief world with FarFieldRockShare 0 and Bias 0, the patches
//   are bit for bit those of the same world with no relief asset (every array and figure a patch holds but its build
//   time), with no column amplitude computed; control: with the share at 0.5 the same patches compute amplitudes and differ.
// - Streaming.Relief3D.FarField.LakeAndPad: on the relief world with a bias of -0.5 (every column at the full amplitude),
//   an edge patch built with a pad (a flatten zone) and a lake above the sea inside it, as its own conditioning and water:
//   every surface vertex stands at the mean surface of the amplitude GetReliefColumnAmplitude gives with that conditioning
//   and water (the pad's core at 0, the columns within the lake's water margin lowered; at least one of each), and every
//   vertex with no water over it carries the material weight the rule gives from that amplitude.
// - Streaming.Relief3D.FarField.Gathers: a far field over the relief world (share 0.5) selecting about a viewer gathers
//   each patch's water over its footprint grown by the relief's water margin (800) and its conditioning over its
//   footprint grown by the lines' least half width and a voxel; with the share and the bias at 0, over the footprint and
//   the least half width alone, as before.
// - Streaming.Relief3D.FarField.Timing: the patch build's cost with the relief's far-field rock share at 0 and at 0.5 on a
//   world with the relief at its settings' defaults (amplitude 1,800, the region mask on, the slope weight on with its
//   floor at 0.5: the default relief world's relief) on a plane of 32 voxels of 100 uu, heights +-2,000 and a sea at -200,
//   the default biomes: 16 patches a run (four levels from the edge level up, four sites), one untimed run each way, then
//   ten runs each way interleaved (0, 0.5, 0, 0.5, ...), each run's mean FVoxelFarFieldPatchMesh::BuildMs a patch logged as
//   "[FarFieldPatchTiming] share=<s> run=<n> ms_per_patch=<ms> relief_columns=<n>", the medians as "[FarFieldPatchTiming]
//   median share=<s> ms_per_patch=<ms>" and "[FarFieldPatchTiming] ratio=<0.5's median / 0's>". Only the columns are
//   asserted (none computed at 0, some at 0.5): the times are logged, not judged.
// ---------------------------------------------------------------------------

namespace VoxelReliefReadersTest
{
	/** The development switch the readers ask through HasGeneratedRelief */
	const TCHAR* const ReadersOnHeightCVar = TEXT("voxel.Relief.ReadersOnHeight");

	/** The lake's gap from the chunk's +X face, its width and the relief's water margin */
	constexpr double LakeGap = 300.0;
	constexpr double LakeWidth = 300.0;
	constexpr float Margin = 800.0f;

	/**
	 * A terrain shape asset with the relief on: amplitude 300, wavelength 1000, 2 octaves, bias 0, no mask; the slope weight
	 * off, or with bSlopeWeight on with its floor at 0.5 (the default's) and its default start and full slopes
	 */
	UVoxelTerrainShapeConfiguration* MakeReliefAsset(UVoxelWorldConfiguration& Config, bool bSlopeWeight = false)
	{
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(&Config);
		FVoxelRelief3DSettings& S = Asset->Settings.Relief3D;
		S.bEnabled = true;
		S.Amplitude = 300.0f;
		S.Wavelength = 1000.0f;
		S.Octaves = 2;
		S.Bias = 0.0f;
		S.bRegionMask = false;
		S.bSlopeWeight = bSlopeWeight;
		S.MinSlopeWeight = bSlopeWeight ? 0.5f : 0.25f;
		S.bSuppressUnderSea = false;
		S.WaterMargin = Margin;
		return Asset;
	}

	/** The relief world: the small plane with a sea far under its land and the relief (MakeReliefAsset) */
	void ConfigureReliefPlane(VoxelTesting::FTestChunkWorld& W, bool bSlopeWeight = false)
	{
		W.ConfigureSmallPlane();
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = -3000.0f;
		W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config, bSlopeWeight);
	}

	/** The relief world as blocks, over an origin off the voxel grid's natural zero, as the demo's is */
	void ConfigureBlockReliefPlane(VoxelTesting::FTestChunkWorld& W)
	{
		ConfigureReliefPlane(W);
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.Config->WorldOrigin = FVector(1234.5, -543.25, 37.5);
	}

	/** Voxel trees of one template planted on any slope, four a chunk */
	void ConfigureTrees(UVoxelWorldConfiguration& Config)
	{
		FVoxelTreeTemplate Oak;
		Oak.TemplateID = 0;
		Oak.TrunkHeight = 6;
		Oak.CanopyRadius = 2;
		Oak.MaxSlopeDegrees = 90.0f;
		Config.TreeTemplates = { Oak };
		Config.TreeDensity = 4.0f;
		Config.TreeMode = EVoxelTreeMode::VoxelData;
	}

	/** A chunk's world box */
	FBox ChunkBox(const UVoxelWorldConfiguration& Config, const FIntVector& Coord)
	{
		const double Size = Config.GetChunkWorldSize();
		const FVector Min = Config.WorldOrigin + FVector(Coord) * Size;
		return FBox(Min, Min + FVector(Size));
	}

	/** A lake LakeGap past a box's +X face, LakeWidth wide and the box's length in Y, 100 over the height at its centre */
	void AddLake(UVoxelChunkManager& Manager, const FBox& Box)
	{
		const double Cell = 100.0;
		const FIntPoint Cells(FMath::RoundToInt32(LakeWidth / Cell), FMath::RoundToInt32((Box.Max.Y - Box.Min.Y) / Cell));
		const FVector Centre(Box.Max.X + LakeGap + 0.5 * LakeWidth, 0.5 * (Box.Min.Y + Box.Max.Y), 0.0);
		const double Level = Manager.GetGeneratedHeightPoint(Centre).Z + 100.0;
		const TSharedRef<const FVoxelWaterLake> Lake = FVoxelWaterLake::Make(FVector2D(Box.Max.X + LakeGap, Box.Min.Y), Cell, Cells,
			TBitArray<>(true, Cells.X * Cells.Y));
		Manager.AddWaterBody(FVoxelWaterBody::MakeLake(31, Level, Lake, Manager.GetWaterLevels().GetFrame(), 400.0));
	}

	/** The chunk layer holding a world Z */
	int32 LayerOf(const UVoxelWorldConfiguration& Config, double Z)
	{
		return FMath::FloorToInt32((Z - Config.WorldOrigin.Z) / Config.GetChunkWorldSize());
	}

	/** Chunks generated on the CPU from the manager's own requests, read by a voxel's index on the world's grid */
	struct FGeneratedVoxels
	{
		int32 N = 0;
		float VoxelSize = 0.0f;
		TMap<FIntVector, TArray<FVoxelData>> Chunks;
		TMap<FIntVector, FVector> ChunkOrigins;

		/**
		 * Generates the chunks.
		 * @param Manager The manager whose requests are used
		 * @param Coords The chunks
		 * @return Whether every chunk generated
		 */
		bool Generate(UVoxelChunkManager& Manager, const TArray<FIntVector>& Coords)
		{
			FVoxelCPUNoiseGenerator Generator;
			Generator.Initialize();
			bool bGenerated = true;
			for (const FIntVector& Coord : Coords)
			{
				FVoxelNoiseGenerationRequest Request;
				Manager.GetGenerationRequestForChunk(Coord, Request);
				N = Request.ChunkSize;
				VoxelSize = Request.VoxelSize;
				TArray<FVoxelData> Voxels;
				bGenerated &= Generator.GenerateChunkCPU(Request, Voxels) && Voxels.Num() == N * N * N;
				ChunkOrigins.Add(Coord, Request.GetChunkWorldPosition());
				Chunks.Add(Coord, MoveTemp(Voxels));
			}
			Generator.Shutdown();
			return bGenerated;
		}

		/** @return The chunk holding a grid voxel and the voxel's index in it */
		FIntVector ChunkOf(const FIntVector& Voxel, FIntVector& OutLocal) const
		{
			const FIntVector Chunk(FMath::FloorToInt32(static_cast<float>(Voxel.X) / N), FMath::FloorToInt32(static_cast<float>(Voxel.Y) / N),
				FMath::FloorToInt32(static_cast<float>(Voxel.Z) / N));
			OutLocal = Voxel - Chunk * N;
			return Chunk;
		}

		/** @return A grid voxel, or null when its chunk was not generated */
		const FVoxelData* Find(const FIntVector& Voxel) const
		{
			FIntVector Local;
			const TArray<FVoxelData>* Voxels = Chunks.Find(ChunkOf(Voxel, Local));
			return Voxels && Voxels->Num() == N * N * N ? &(*Voxels)[Local.X + Local.Y * N + Local.Z * N * N] : nullptr;
		}

		/** @return A grid voxel's sample position, as its chunk forms it (the chunk's origin plus the index times the voxel size) */
		FVector PositionOf(const FIntVector& Voxel) const
		{
			FIntVector Local;
			const FVector* Origin = ChunkOrigins.Find(ChunkOf(Voxel, Local));
			return Origin ? *Origin + FVector(Local) * VoxelSize : FVector::ZeroVector;
		}
	};

	/** What OffIsFree counts on one world */
	struct FOffCounts
	{
		int32 Positions = 0;
		int32 SurfaceNotHeight = 0;
		int32 TopNotHeight = 0;
		/** The worst component of the top's normal off the height's normal */
		float WorstNormal = 0.0f;
	};

	/** The kinds of world OffIsFree reads, for the height's normal each has */
	enum class EOffWorld : uint8 { Smooth, Blocks, Planet };

	/**
	 * Compares the readers at 1,000 positions: the surface with the height, bit for bit, and the top's height form (Z and
	 * Height the height point's Z, amplitude 0, the height's normal: central differences of the generated heights one
	 * voxel either way on a smooth heightmap world, up on a block world, the local up on a planet).
	 */
	FOffCounts CompareOff(UVoxelChunkManager& Manager, EOffWorld Kind, int32 Seed)
	{
		FOffCounts Out;
		FRandomStream Rng(Seed);
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const double Step = Config.VoxelSize;
		auto HeightAt = [&Manager](double X, double Y) { return static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(X, Y, 0.0)).Z); };
		for (int32 Index = 0; Index < 1000; ++Index)
		{
			const FVector P = Kind == EOffWorld::Planet
				? Config.WorldOrigin + Rng.GetUnitVector() * (Config.WorldRadius + Rng.FRandRange(-500.0f, 500.0f))
				: FVector(Rng.FRandRange(-5000.0f, 5000.0f), Rng.FRandRange(-5000.0f, 5000.0f), Rng.FRandRange(-1000.0f, 1000.0f));
			const FVector Surface = Manager.GetGeneratedSurfacePoint(P);
			const FVector Height = Manager.GetGeneratedHeightPoint(P);
			++Out.Positions;
			Out.SurfaceNotHeight += Surface == Height ? 0 : 1;

			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(P.X, P.Y);
			const FVector HeightPoint = Manager.GetGeneratedHeightPoint(FVector(P.X, P.Y, 0.0));
			const float HeightZ = static_cast<float>(HeightPoint.Z);
			Out.TopNotHeight += (Top.Z == HeightZ && Top.Height == HeightZ && Top.Amplitude == 0.0f) ? 0 : 1;
			FVector3f Expected = FVector3f::UpVector;
			if (Kind == EOffWorld::Smooth)
			{
				const float DHDX = (HeightAt(P.X + Step, P.Y) - HeightAt(P.X - Step, P.Y)) / static_cast<float>(2.0 * Step);
				const float DHDY = (HeightAt(P.X, P.Y + Step) - HeightAt(P.X, P.Y - Step)) / static_cast<float>(2.0 * Step);
				Expected = FVector3f(-DHDX, -DHDY, 1.0f).GetSafeNormal();
			}
			else if (Kind == EOffWorld::Planet)
			{
				Expected = FVector3f(Manager.GetUpVectorAt(HeightPoint));
			}
			Out.WorstNormal = FMath::Max(Out.WorstNormal, (Top.Normal - Expected).GetAbsMax());
		}
		return Out;
	}

	/** Reports and asserts one OffIsFree case */
	void CheckOff(FAutomationTestBase& Test, const TCHAR* Case, const UVoxelChunkManager& Manager, const FOffCounts& C)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: %d positions; the surface not the height at %d; the top not the height's form at %d; worst normal component off the height's %g"),
			Case, C.Positions, C.SurfaceNotHeight, C.TopNotHeight, C.WorstNormal));
		Test.TestTrue(FString::Printf(TEXT("%s: the top's normal is the height's within 1e-4 (worst %g)"), Case, C.WorstNormal), C.WorstNormal <= 1e-4f);
		Test.TestFalse(FString::Printf(TEXT("%s: the generated rung does not read the relief"), Case), Manager.HasGeneratedRelief());
		Test.TestEqual(FString::Printf(TEXT("%s: 1,000 positions"), Case), C.Positions, 1000);
		Test.TestEqual(FString::Printf(TEXT("%s: GetGeneratedSurfacePoint is GetGeneratedHeightPoint, bit for bit"), Case), C.SurfaceNotHeight, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: GetGeneratedReliefTop is the height with amplitude 0"), Case), C.TopNotHeight, 0);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersOffIsFreeTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.OffIsFree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersOffIsFreeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// ---- A plane with no relief
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOffPlane"));
		W.ConfigureSmallPlane();
		W.StartManager();
		CheckOff(*this, TEXT("plane, no relief"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Smooth, 101));
		W.Stop();
	}
	// ---- A block world with no relief: as before
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOffBlocks"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.StartManager();
		TestTrue(TEXT("block world: a block surface"), W.Manager->IsBlockSurface());
		CheckOff(*this, TEXT("block world, no relief"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Blocks, 202));
		W.Stop();
	}
	// ---- A block world naming the relief's asset: it generates the relief, and its readers read it (D435)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOnBlocks"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config);
		W.StartManager();
		VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
		TestTrue(TEXT("block world with the relief: a block surface"), W.Manager->IsBlockSurface());
		TestTrue(TEXT("block world with the relief: the generated rung reads the relief"), W.Manager->HasGeneratedRelief());
		const FOffCounts C = CompareOff(*W.Manager, EOffWorld::Blocks, 202);
		AddInfo(FString::Printf(TEXT("block world with the relief: %d positions, the surface not the height at %d"), C.Positions, C.SurfaceNotHeight));
		TestTrue(FString::Printf(TEXT("block world with the relief: the surface leaves the height (%d)"), C.SurfaceNotHeight), C.SurfaceNotHeight >= 100);
		W.Stop();
	}
	// ---- A planet naming the relief's asset (a planet has no relief)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOffPlanet"));
		W.ConfigureSmallPlanet();
		W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config);
		W.StartManager();
		CheckOff(*this, TEXT("planet"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Planet, 303));
		W.Stop();
	}
	// ---- The relief world: read at 0, the height at 1 (the scoped value is restored on every exit path)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOnHeight"));
		ConfigureReliefPlane(W);
		W.StartManager();
		if (!TestNotNull(TEXT("the switch exists"), IConsoleManager::Get().FindConsoleVariable(ReadersOnHeightCVar)))
		{
			return false;
		}
		{
			VoxelTesting::FScopedCVar Off(ReadersOnHeightCVar, 0);
			TestTrue(TEXT("relief world, the switch at 0: the generated rung reads the relief"), W.Manager->HasGeneratedRelief());
		}
		{
			VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
			CheckOff(*this, TEXT("relief world, the switch at 1"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Smooth, 404));
		}
		W.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTopThroughManagerTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TopThroughManager",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTopThroughManagerTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersTopWorld"));
	ConfigureReliefPlane(W);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	if (!TestNotNull(TEXT("the world mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr))
	{
		return false;
	}
	TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief());
	AddLake(Manager, ChunkBox(*W.Config, FIntVector(0, 0, 0)));
	const float VoxelSize = W.Config->VoxelSize;

	FRandomStream Rng(505);
	int32 Columns = 0, SurfaceNotTop = 0, TopNotDirect = 0, HeightNotHeightPoint = 0, OffHeight = 0, Live = 0, BesideLake = 0;
	for (int32 Index = 0; Index < 1000; ++Index)
	{
		const double X = Rng.FRandRange(-2000.0f, 4000.0f);
		const double Y = Rng.FRandRange(-2000.0f, 4000.0f);
		const FVector Surface = Manager.GetGeneratedSurfacePoint(FVector(X, Y, 123.0));
		const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
		const FVector P(X, Y, 0.0);
		const FVoxelWaterLevels Water = Manager.GatherWaterLevelsForChunkReader(FBox(P, P));
		const FVoxelReliefTop Direct = FVoxelSurfaceQuery::GetReliefTop(*Mode, X, Y, VoxelSize, W.Config->GetNoiseParams(), nullptr, Water,
			W.Config->WorldOrigin.Z);
		++Columns;
		SurfaceNotTop += (Surface.X == X && Surface.Y == Y && Surface.Z == static_cast<double>(Top.Z)) ? 0 : 1;
		TopNotDirect += (Top.Z == Direct.Z && Top.Height == Direct.Height && Top.Amplitude == Direct.Amplitude && Top.Normal == Direct.Normal) ? 0 : 1;
		HeightNotHeightPoint += Top.Height == static_cast<float>(Manager.GetGeneratedHeightPoint(P).Z) ? 0 : 1;
		OffHeight += Top.Z != Top.Height ? 1 : 0;
		Live += Top.Amplitude > 0.0f ? 1 : 0;
		BesideLake += Water.GetBodies().Num() > 0 ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d columns (%d with the lake in their water, %d with the relief); the surface not the top %d; the top not GetReliefTop's %d; the height not GetGeneratedHeightPoint's %d; the top off the height %d"),
		Columns, BesideLake, Live, SurfaceNotTop, TopNotDirect, HeightNotHeightPoint, OffHeight));
	TestEqual(TEXT("GetGeneratedSurfacePoint is (X, Y, the top's Z)"), SurfaceNotTop, 0);
	TestEqual(TEXT("GetGeneratedReliefTop is FVoxelSurfaceQuery::GetReliefTop with the manager's water, bit for bit"), TopNotDirect, 0);
	TestEqual(TEXT("the top's height is GetGeneratedHeightPoint's"), HeightNotHeightPoint, 0);
	TestTrue(FString::Printf(TEXT("at least 100 columns have their top off the height (%d)"), OffHeight), OffHeight >= 100);
	TestTrue(FString::Printf(TEXT("some columns gather the lake (%d)"), BesideLake), BesideLake > 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTopNearLakeTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TopNearLake",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTopNearLakeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersNearLakeWorld"));
	ConfigureReliefPlane(W);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	const FVoxelRelief3DParams* Relief = Mode ? Mode->GetRelief3D() : nullptr;
	if (!TestNotNull(TEXT("the world mode has the relief"), Relief))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const double ChunkWorldSize = W.Config->GetChunkWorldSize();
	const int32 N = W.Config->ChunkSize;

	// The lake past the +X face of chunk (0, 0) at the layer the ground crosses there (Streaming.Relief3D.ReaderWaterNearLake's)
	const double FaceHeight = Manager.GetGeneratedHeightPoint(FVector(ChunkWorldSize, 0.5 * ChunkWorldSize, 0.0)).Z;
	const FBox LakeChunk = ChunkBox(*W.Config, FIntVector(0, 0, LayerOf(*W.Config, FaceHeight)));
	AddLake(Manager, LakeChunk);
	const double Shore = LakeChunk.Max.X + LakeGap;

	// The strip's columns: on the voxel grid from 1,000 uu outside the shore to 250 uu inside it, every other voxel row in Y
	const int32 FirstX = FMath::FloorToInt32((Shore - 1000.0 - W.Config->WorldOrigin.X) / V);
	const int32 LastX = FMath::FloorToInt32((Shore + 250.0 - W.Config->WorldOrigin.X) / V);
	TArray<FIntPoint> Strip;
	for (int32 GY = 1; GY < N; GY += 2)
	{
		for (int32 GX = FirstX; GX <= LastX; ++GX)
		{
			Strip.Add(FIntPoint(GX, GY));
		}
	}
	// The chunks the strip's columns cross, through every layer the relief reaches
	double Low = TNumericLimits<double>::Max();
	double High = TNumericLimits<double>::Lowest();
	for (const FIntPoint& Column : Strip)
	{
		const double H = Manager.GetGeneratedHeightPoint(W.Config->WorldOrigin + FVector(Column.X * V, Column.Y * V, 0.0)).Z;
		Low = FMath::Min(Low, H);
		High = FMath::Max(High, H);
	}
	const int32 MinLayer = LayerOf(*W.Config, Low - Relief->ReachBelow() - 2.0 * V);
	const int32 MaxLayer = LayerOf(*W.Config, High + Relief->ReachAbove() + 2.0 * V);
	TArray<FIntVector> Coords;
	for (int32 CX = FMath::FloorToInt32(static_cast<float>(FirstX) / N); CX <= FMath::FloorToInt32(static_cast<float>(LastX) / N); ++CX)
	{
		for (int32 CZ = MinLayer; CZ <= MaxLayer; ++CZ)
		{
			Coords.Add(FIntVector(CX, 0, CZ));
		}
	}
	FGeneratedVoxels Generated;
	if (!TestTrue(TEXT("the chunks generate"), Generated.Generate(Manager, Coords)))
	{
		return false;
	}

	int32 Columns = 0, NoCrossing = 0, WithinOne = 0, Inside = 0, Lowered = 0, NarrowDiffers = 0;
	float Worst = 0.0f, NarrowWorst = 0.0f;
	FString WorstWhere;
	const int32 Layers = (MaxLayer - MinLayer + 1) * N;
	for (const FIntPoint& Column : Strip)
	{
		TArray<FVoxelData> Voxels;
		Voxels.SetNumUninitialized(Layers);
		for (int32 Z = 0; Z < Layers; ++Z)
		{
			const FVoxelData* Voxel = Generated.Find(FIntVector(Column.X, Column.Y, MinLayer * N + Z));
			Voxels[Z] = Voxel ? *Voxel : FVoxelData();
		}
		const FVector Base = Generated.PositionOf(FIntVector(Column.X, Column.Y, MinLayer * N));
		float ChunkTop = 0.0f;
		uint8 Material = 0, Biome = 0;
		++Columns;
		if (!FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Voxels, static_cast<float>(Base.Z), V, ChunkTop, Material, Biome))
		{
			++NoCrossing;
			continue;
		}
		const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(Base.X, Base.Y);
		const float Difference = FMath::Abs(Top.Z - ChunkTop);
		WithinOne += Difference <= V ? 1 : 0;
		Inside += Base.X >= Shore ? 1 : 0;
		Lowered += Top.Amplitude < Relief->Amplitude - 1.0f ? 1 : 0;
		if (Difference > Worst)
		{
			Worst = Difference;
			WorstWhere = FString::Printf(TEXT("(%.1f, %.1f): chunk %.2f, top %.2f, height %.2f, amplitude %.1f"), Base.X, Base.Y, ChunkTop, Top.Z, Top.Height, Top.Amplitude);
		}
		// Control: the water gathered over the point grown by two voxels alone, without the relief's margin
		const FVector P(Base.X, Base.Y, 0.0);
		const FVoxelWaterLevels Narrow = Manager.GatherWaterLevels(FBox(P, P).ExpandBy(2.0 * V), EVoxelConditioningGather::Complete);
		const FVoxelReliefTop NarrowTop = FVoxelSurfaceQuery::GetReliefTop(*Mode, Base.X, Base.Y, V, W.Config->GetNoiseParams(), nullptr, Narrow,
			W.Config->WorldOrigin.Z);
		NarrowDiffers += FMath::Abs(NarrowTop.Z - Top.Z) > 1.0f ? 1 : 0;
		NarrowWorst = FMath::Max(NarrowWorst, FMath::Abs(NarrowTop.Z - ChunkTop));
	}
	AddInfo(FString::Printf(TEXT("shore at X %.0f; layers %d..%d; %d columns (%d in the lake, %d with a lowered amplitude), no crossing %d; within one voxel %d; worst %.2f uu at %s"),
		Shore, MinLayer, MaxLayer, Columns, Inside, Lowered, NoCrossing, WithinOne, Worst, *WorstWhere));
	AddInfo(FString::Printf(TEXT("control (no water margin): the top differs from the manager's on %d columns, worst %.2f uu from the chunk"), NarrowDiffers, NarrowWorst));
	TestTrue(FString::Printf(TEXT("at least 300 columns (%d)"), Columns), Columns >= 300);
	TestTrue(FString::Printf(TEXT("columns in the lake (%d)"), Inside), Inside > 0);
	TestTrue(FString::Printf(TEXT("at least 64 columns with a lowered amplitude (%d)"), Lowered), Lowered >= 64);
	TestEqual(TEXT("every column has a crossing in the chunks"), NoCrossing, 0);
	TestEqual(TEXT("the manager's top is within one voxel of the chunks' topmost crossing on every column"), WithinOne, Columns);
	TestTrue(FString::Printf(TEXT("control: without the margin the top differs beside the lake (%d columns)"), NarrowDiffers), NarrowDiffers > 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersUnderGroundTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.UnderGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersUnderGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// ---- The relief world: a chunk-sized box (32 voxels each way) of chunk (0, 0)'s columns, 16 voxels under the height at
	// its centre to 16 over it, every other voxel: 16 x 16 x 16 sample positions
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersUnderGroundWorld"));
		ConfigureReliefPlane(W);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const float V = W.Config->VoxelSize;
		const int32 N = W.Config->ChunkSize;
		const double CentreHeight = Manager.GetGeneratedHeightPoint(W.Config->WorldOrigin + FVector(0.5 * N * V, 0.5 * N * V, 0.0)).Z;
		const int32 BaseK = FMath::FloorToInt32((CentreHeight - W.Config->WorldOrigin.Z) / V) - N / 2;
		TArray<FIntVector> Coords;
		for (int32 CZ = FMath::FloorToInt32(static_cast<float>(BaseK) / N); CZ <= FMath::FloorToInt32(static_cast<float>(BaseK + N - 1) / N); ++CZ)
		{
			Coords.Add(FIntVector(0, 0, CZ));
		}
		FGeneratedVoxels Generated;
		if (!TestTrue(TEXT("relief: the chunks generate"), Generated.Generate(Manager, Coords)))
		{
			return false;
		}
		int32 Points = 0, Agree = 0, Solid = 0;
		bool bHollow = false, bKnoll = false;
		FString HollowWhere, KnollWhere, FirstDisagreement;
		for (int32 K = 0; K < N; K += 2)
		{
			for (int32 J = 0; J < N; J += 2)
			{
				for (int32 I = 0; I < N; I += 2)
				{
					const FIntVector Voxel(I, J, BaseK + K);
					const FVoxelData* Chunk = Generated.Find(Voxel);
					if (!Chunk)
					{
						continue;
					}
					const FVector P = Generated.PositionOf(Voxel);
					const bool bUnder = Manager.IsUnderGeneratedGround(P);
					++Points;
					Solid += Chunk->IsSolid() ? 1 : 0;
					if (bUnder == Chunk->IsSolid())
					{
						++Agree;
					}
					else if (FirstDisagreement.IsEmpty())
					{
						FirstDisagreement = FString::Printf(TEXT("(%.1f, %.1f, %.1f): the reader %d, the chunk's density %d"), P.X, P.Y, P.Z, bUnder ? 1 : 0, Chunk->Density);
					}
					const double Height = Manager.GetGeneratedHeightPoint(P).Z;
					if (!bHollow && P.Z < Height - V && !bUnder && !Chunk->IsSolid())
					{
						bHollow = true;
						HollowWhere = FString::Printf(TEXT("(%.1f, %.1f, %.1f), %.1f uu under the height"), P.X, P.Y, P.Z, Height - P.Z);
					}
					if (!bKnoll && P.Z > Height + V && bUnder && Chunk->IsSolid())
					{
						bKnoll = true;
						KnollWhere = FString::Printf(TEXT("(%.1f, %.1f, %.1f), %.1f uu over the height"), P.X, P.Y, P.Z, P.Z - Height);
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("relief: voxel layers %d..%d; %d points (%d solid), the reader agrees on %d; a hollow under the height at %s; a knoll over the height at %s; first disagreement %s"),
			BaseK, BaseK + N - 1, Points, Solid, Agree, *HollowWhere, *KnollWhere, FirstDisagreement.IsEmpty() ? TEXT("none") : *FirstDisagreement));
		TestEqual(TEXT("relief: 4,096 points"), Points, 4096);
		TestTrue(TEXT("relief: both solid and air among them"), Solid > 0 && Solid < Points);
		TestEqual(TEXT("relief: IsUnderGeneratedGround is the generated voxel's solidity on every point"), Agree, Points);
		TestTrue(TEXT("relief: a point in a hollow under the height is not under the ground"), bHollow);
		TestTrue(TEXT("relief: a point in a knoll over the height is under the ground"), bKnoll);
		W.Stop();
	}

	// ---- A block world: a point anywhere in a block reads the block's voxel (its lower corner on the grid)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersUnderGroundBlocks"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const float V = W.Config->VoxelSize;
		const int32 N = W.Config->ChunkSize;
		const double CentreHeight = Manager.GetGeneratedHeightPoint(W.Config->WorldOrigin + FVector(0.5 * N * V, 0.5 * N * V, 0.0)).Z;
		const int32 BaseK = FMath::FloorToInt32((CentreHeight - W.Config->WorldOrigin.Z) / V) - N / 2;
		TArray<FIntVector> Coords;
		for (int32 CZ = FMath::FloorToInt32(static_cast<float>(BaseK) / N); CZ <= FMath::FloorToInt32(static_cast<float>(BaseK + N - 1) / N); ++CZ)
		{
			Coords.Add(FIntVector(0, 0, CZ));
		}
		FGeneratedVoxels Generated;
		if (!TestTrue(TEXT("blocks: the chunks generate"), Generated.Generate(Manager, Coords)))
		{
			return false;
		}
		int32 Points = 0, Agree = 0, Solid = 0;
		for (int32 K = 0; K < N; K += 4)
		{
			for (int32 J = 0; J < N; J += 4)
			{
				for (int32 I = 0; I < N; I += 4)
				{
					const FIntVector Voxel(I, J, BaseK + K);
					const FVoxelData* Chunk = Generated.Find(Voxel);
					if (!Chunk)
					{
						continue;
					}
					// Inside the block, off its corner: 0.5, 0.25 and 0.75 of a voxel along X, Y and Z
					const FVector P = Generated.PositionOf(Voxel) + FVector(0.5 * V, 0.25 * V, 0.75 * V);
					++Points;
					Solid += Chunk->IsSolid() ? 1 : 0;
					Agree += Manager.IsUnderGeneratedGround(P) == Chunk->IsSolid() ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("blocks: %d points (%d solid), the reader agrees on %d"), Points, Solid, Agree));
		TestEqual(TEXT("blocks: 512 points"), Points, 512);
		TestTrue(TEXT("blocks: both solid and air among them"), Solid > 0 && Solid < Points);
		TestEqual(TEXT("blocks: IsUnderGeneratedGround is the solidity of the block holding the point"), Agree, Points);
		W.Stop();
	}
	return true;
}

namespace VoxelReliefReadersTest
{
	/** What TopAtZoneEdge counts over one strip */
	struct FEdgeCounts
	{
		int32 Columns = 0;
		int32 NoCrossing = 0;
		int32 WithinOne = 0;
		int32 Zero = 0;
		int32 Live = 0;
		/** Columns of amplitude 0 whose top is not the height point bit for bit */
		int32 ZeroNotHeight = 0;
		float Worst = 0.0f;
		FString WorstWhere;
		/** The worst normal component between the switch at 0 and at 1, at amplitude 0 */
		float WorstNormal = 0.0f;
		/** The control (the conditioning at the column alone): columns whose top differs from the manager's, the worst */
		int32 PointDiffers = 0;
		float PointWorstFromTop = 0.0f;
		float PointWorstFromChunk = 0.0f;
		float PointWorstNormal = 0.0f;
	};

	/**
	 * Compares the manager's top on a strip of grid columns with the chunks the manager's requests generate, with
	 * voxel.Relief.ReadersOnHeight at 0 (at 1 for the height form's normal at amplitude 0).
	 * @param Manager The manager
	 * @param Strip The columns, as grid indices in X and Y
	 * @param PointConditioning The conditioning at a column alone, for the control
	 * @return The counts; Columns 0 when the chunks did not generate
	 */
	FEdgeCounts CompareStrip(UVoxelChunkManager& Manager, const TArray<FIntPoint>& Strip,
		TFunctionRef<FVoxelConditioning(double X, double Y)> PointConditioning)
	{
		FEdgeCounts Out;
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const IVoxelWorldMode& Mode = *Manager.GetWorldMode();
		const FVoxelRelief3DParams& Relief = *Mode.GetRelief3D();
		const float V = Config.VoxelSize;
		const int32 N = Config.ChunkSize;
		double Low = TNumericLimits<double>::Max();
		double High = TNumericLimits<double>::Lowest();
		TSet<FIntPoint> ChunkColumns;
		for (const FIntPoint& Column : Strip)
		{
			const double H = Manager.GetGeneratedHeightPoint(Config.WorldOrigin + FVector(Column.X * V, Column.Y * V, 0.0)).Z;
			Low = FMath::Min(Low, H);
			High = FMath::Max(High, H);
			ChunkColumns.Add(FIntPoint(FMath::FloorToInt32(static_cast<float>(Column.X) / N), FMath::FloorToInt32(static_cast<float>(Column.Y) / N)));
		}
		const int32 MinLayer = LayerOf(Config, Low - Relief.ReachBelow() - 2.0 * V);
		const int32 MaxLayer = LayerOf(Config, High + Relief.ReachAbove() + 2.0 * V);
		TArray<FIntVector> Coords;
		for (const FIntPoint& C : ChunkColumns)
		{
			for (int32 CZ = MinLayer; CZ <= MaxLayer; ++CZ)
			{
				Coords.Add(FIntVector(C.X, C.Y, CZ));
			}
		}
		FGeneratedVoxels Generated;
		if (!Generated.Generate(Manager, Coords))
		{
			return Out;
		}
		const int32 Layers = (MaxLayer - MinLayer + 1) * N;
		VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
		for (const FIntPoint& Column : Strip)
		{
			TArray<FVoxelData> Voxels;
			Voxels.SetNumUninitialized(Layers);
			for (int32 Z = 0; Z < Layers; ++Z)
			{
				const FVoxelData* Voxel = Generated.Find(FIntVector(Column.X, Column.Y, MinLayer * N + Z));
				Voxels[Z] = Voxel ? *Voxel : FVoxelData();
			}
			const FVector Base = Generated.PositionOf(FIntVector(Column.X, Column.Y, MinLayer * N));
			float ChunkTop = 0.0f;
			uint8 Material = 0, Biome = 0;
			++Out.Columns;
			if (!FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Voxels, static_cast<float>(Base.Z), V, ChunkTop, Material, Biome))
			{
				++Out.NoCrossing;
				continue;
			}
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(Base.X, Base.Y);
			const float Difference = FMath::Abs(Top.Z - ChunkTop);
			Out.WithinOne += Difference <= V ? 1 : 0;
			if (Difference > Out.Worst)
			{
				Out.Worst = Difference;
				Out.WorstWhere = FString::Printf(TEXT("(%.1f, %.1f): chunk %.2f, top %.2f, height %.2f, amplitude %.1f"), Base.X, Base.Y, ChunkTop, Top.Z, Top.Height, Top.Amplitude);
			}
			if (Top.Amplitude == 0.0f)
			{
				++Out.Zero;
				const float HeightZ = static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(Base.X, Base.Y, 0.0)).Z);
				Out.ZeroNotHeight += (Top.Z == HeightZ && Top.Height == HeightZ) ? 0 : 1;
				// The height's normal, whichever branch answers
				VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
				const FVoxelReliefTop HeightForm = Manager.GetGeneratedReliefTop(Base.X, Base.Y);
				Out.WorstNormal = FMath::Max(Out.WorstNormal, (HeightForm.Normal - Top.Normal).GetAbsMax());
			}
			else
			{
				++Out.Live;
			}
			// Control: the conditioning at the column alone
			const FVector P(Base.X, Base.Y, 0.0);
			const FVoxelConditioning Point = PointConditioning(Base.X, Base.Y);
			const FVoxelReliefTop PointTop = FVoxelSurfaceQuery::GetReliefTop(Mode, Base.X, Base.Y, V, Config.GetNoiseParams(),
				Point.IsEmpty() ? nullptr : &Point, Manager.GatherWaterLevelsForChunkReader(FBox(P, P)), Config.WorldOrigin.Z);
			Out.PointDiffers += PointTop.Z != Top.Z ? 1 : 0;
			Out.PointWorstFromTop = FMath::Max(Out.PointWorstFromTop, FMath::Abs(PointTop.Z - Top.Z));
			Out.PointWorstFromChunk = FMath::Max(Out.PointWorstFromChunk, FMath::Abs(PointTop.Z - ChunkTop));
			Out.PointWorstNormal = FMath::Max(Out.PointWorstNormal, (PointTop.Normal - Top.Normal).GetAbsMax());
		}
		return Out;
	}

	/** Reports and asserts one strip of TopAtZoneEdge */
	void CheckStrip(FAutomationTestBase& Test, const TCHAR* Case, const FEdgeCounts& C)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: %d columns (%d at amplitude 0, %d over 0), no crossing %d; within one voxel %d; worst %.2f uu at %s; at amplitude 0 not the height %d, the normal's worst component between the switch at 0 and 1 %g"),
			Case, C.Columns, C.Zero, C.Live, C.NoCrossing, C.WithinOne, C.Worst, *C.WorstWhere, C.ZeroNotHeight, C.WorstNormal));
		Test.AddInfo(FString::Printf(TEXT("%s: control (the conditioning at the column alone): the top differs on %d columns, worst %g uu from the manager's top, %g uu from the chunk; normal worst component %g"),
			Case, C.PointDiffers, C.PointWorstFromTop, C.PointWorstFromChunk, C.PointWorstNormal));
		Test.TestTrue(FString::Printf(TEXT("%s: the chunks generate and the strip has columns (%d)"), Case, C.Columns), C.Columns >= 100);
		Test.TestEqual(FString::Printf(TEXT("%s: every column has a crossing in the chunks"), Case), C.NoCrossing, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: the manager's top is within one voxel of the chunks' topmost crossing on every column"), Case), C.WithinOne, C.Columns);
		Test.TestTrue(FString::Printf(TEXT("%s: columns at amplitude 0 (%d) and over 0 (%d)"), Case, C.Zero, C.Live), C.Zero > 0 && C.Live > 0);
		Test.TestEqual(FString::Printf(TEXT("%s: at amplitude 0 the top is the height point, bit for bit"), Case), C.ZeroNotHeight, 0);
		Test.TestTrue(FString::Printf(TEXT("%s: at amplitude 0 the normal is the height's with the switch at 0 and 1 (worst %g)"), Case, C.WorstNormal), C.WorstNormal <= 1e-4f);
		// The control: a gather at the column alone leaves out a source that shapes a neighbour column, and the normal shows it
		Test.TestTrue(FString::Printf(TEXT("%s: control: the conditioning at the column alone moves the normal (worst %g)"), Case, C.PointWorstNormal), C.PointWorstNormal > 1e-4f);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTopAtZoneEdgeTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TopAtZoneEdge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTopAtZoneEdgeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersZoneEdgeWorld"));
	ConfigureReliefPlane(W, /*bSlopeWeight=*/true);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	if (!TestNotNull(TEXT("the world mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr)
		|| !TestTrue(TEXT("the relief's slope weight is on"), Mode->GetRelief3D()->bSlopeWeight))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const FVector& Origin = W.Config->WorldOrigin;

	// A flatten zone at (800, 800): core 300, falloff 325 (outer edge 625, half a voxel off the grid, so a grid column
	// just outside the zone's bounds has a neighbour column inside its falloff), 120 over the height at its centre
	const FVector2D ZoneCentre(800.0, 800.0);
	const FVoxelConditioningZone Zone(ZoneCentre, 300.0f, 325.0f,
		static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(ZoneCentre.X, ZoneCentre.Y, 0.0)).Z) + 120.0f, 1.0f);
	// A straight line along Y at X -1500: half width 150, falloff 325 (outer edge 475 from its axis, off the grid as the
	// zone's), 100 over the height there
	const double LineX = -1500.0;
	FVoxelConditioningLineParams Params;
	Params.FalloffWidth = 325.0f;
	Params.Id = 41;
	const float LineTarget = static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(LineX, 0.0, 0.0)).Z) + 100.0f;
	for (int32 Index = -15; Index <= 15; ++Index)
	{
		Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(LineX, Index * 100.0, 0.0), LineTarget, 150.0f));
	}
	const FVoxelConditioningLineRef Line = FVoxelConditioningLine::Make(Params);
	Manager.AddConditioningZone(Zone);
	Manager.AddConditioningLine(Line);

	// The conditioning a gather at the column alone takes: each source whose bounds hold the column
	auto PointConditioning = [&Zone, &Line](double X, double Y)
	{
		FVoxelConditioning Out;
		const FBox2D Point(FVector2D(X, Y), FVector2D(X, Y));
		if (Zone.GetBounds2D().Intersect(Point))
		{
			Out.Zones.Add(Zone);
		}
		if (Line->GetBounds2D().Intersect(Point))
		{
			Out.Lines.Add(Line);
		}
		return Out;
	};

	// The zone's strip: from its centre out to 6 voxels past its outer edge along +X, over 9 rows 200 either side of it
	TArray<FIntPoint> ZoneStrip;
	for (int32 GY = FMath::RoundToInt32((ZoneCentre.Y - 200.0 - Origin.Y) / V); GY <= FMath::RoundToInt32((ZoneCentre.Y + 200.0 - Origin.Y) / V); ++GY)
	{
		for (int32 GX = FMath::RoundToInt32((ZoneCentre.X - Origin.X) / V); GX <= FMath::RoundToInt32((ZoneCentre.X + 625.0 + 6.0 * V - Origin.X) / V); ++GX)
		{
			ZoneStrip.Add(FIntPoint(GX, GY));
		}
	}
	// The line's strip: from its axis out to 6 voxels past its outer edge along +X, over 9 rows across Y 0
	TArray<FIntPoint> LineStrip;
	for (int32 GY = FMath::RoundToInt32((-200.0 - Origin.Y) / V); GY <= FMath::RoundToInt32((200.0 - Origin.Y) / V); ++GY)
	{
		for (int32 GX = FMath::RoundToInt32((LineX - Origin.X) / V); GX <= FMath::RoundToInt32((LineX + 475.0 + 6.0 * V - Origin.X) / V); ++GX)
		{
			LineStrip.Add(FIntPoint(GX, GY));
		}
	}

	CheckStrip(*this, TEXT("zone"), CompareStrip(Manager, ZoneStrip, PointConditioning));
	CheckStrip(*this, TEXT("line"), CompareStrip(Manager, LineStrip, PointConditioning));
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersDescentGroundTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.DescentGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersDescentGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// The descent prefetch's ground is the generated height plus the relief's reach above (D233, 1), the water over it
	// where that lies higher, on a relief world; on a world with no relief the old answer (the height, or the water).
	auto Expected = [](const UVoxelChunkManager& Manager, const FVector& Camera, double Raise)
	{
		double Ground = Manager.GetGeneratedHeightPoint(FVector(Camera.X, Camera.Y, 0.0)).Z + Raise;
		FVoxelWaterSample Water;
		if (Manager.SampleWater(Camera, Water))
		{
			Ground = FMath::Max(Ground, static_cast<double>(Water.SurfaceLevel));
		}
		return Ground;
	};

	// ---- The relief world: the height raised by the reach above, never under the relief's top
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersDescentRelief"));
		ConfigureReliefPlane(W);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const IVoxelWorldMode* Mode = Manager.GetWorldMode();
		if (!TestNotNull(TEXT("the world mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr))
		{
			return false;
		}
		float ReachBelow = 0.0f, ReachAbove = 0.0f;
		Mode->GetReliefReach(ReachBelow, ReachAbove);
		TestTrue(TEXT("the reach above is over 0"), ReachAbove > 0.0f);
		FRandomStream Rng(606);
		int32 NotHeightPlusReach = 0, UnderTop = 0, TopOverHeight = 0;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			const double X = Rng.FRandRange(-4000.0f, 4000.0f);
			const double Y = Rng.FRandRange(-4000.0f, 4000.0f);
			const FVector Camera(X, Y, 5000.0);
			const double Ground = Manager.GetDescentPrefetchGround(FVector::UpVector, Camera);
			NotHeightPlusReach += Ground == Expected(Manager, Camera, ReachAbove) ? 0 : 1;
			UnderTop += Ground >= Manager.GetGeneratedReliefTop(X, Y).Z ? 0 : 1;
			TopOverHeight += Manager.GetGeneratedReliefTop(X, Y).Z > Manager.GetGeneratedHeightPoint(FVector(X, Y, 0.0)).Z ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("relief world, 500 columns: reach above %g; ground not the height plus the reach %d; ground under the relief's top %d; columns with the top over the height %d"),
			ReachAbove, NotHeightPlusReach, UnderTop, TopOverHeight));
		TestEqual(TEXT("the ground is the height plus the reach above"), NotHeightPlusReach, 0);
		TestEqual(TEXT("the ground is never under the relief's top"), UnderTop, 0);
		TestTrue(TEXT("some columns have the top over the height"), TopOverHeight > 0);
		W.Stop();
	}
	// ---- A world with no relief: the old value, the height
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersDescentPlain"));
		W.ConfigureSmallPlane();
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		FRandomStream Rng(707);
		int32 NotOld = 0;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			const FVector Camera(Rng.FRandRange(-4000.0f, 4000.0f), Rng.FRandRange(-4000.0f, 4000.0f), 5000.0);
			NotOld += Manager.GetDescentPrefetchGround(FVector::UpVector, Camera) == Expected(Manager, Camera, 0.0) ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("plain world, 500 columns: ground not the old value %d"), NotOld));
		TestEqual(TEXT("with no relief the ground is the height as before"), NotOld, 0);
		W.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersLayerGeneratedTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.LayerGenerated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersLayerGeneratedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// Whether a Generated sample is the top's: its position's Z, its normal and its slope
	auto SampleIsTop = [](const FVoxelSurfaceSample& Sample, const FVoxelReliefTop& Top)
	{
		const float ExpectedSlope = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Top.Normal.Z, -1.0f, 1.0f)));
		return Sample.Position.Z == static_cast<double>(Top.Z)
			&& (FVector3f(Sample.Normal) - Top.Normal).GetAbsMax() <= 1e-6f
			&& FMath::Abs(Sample.SlopeDegrees - ExpectedSlope) <= 0.01f;
	};

	// ---- The relief world with a lake: the Generated layer is the top, the Natural layer the height
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersLayerWorld"));
		ConfigureReliefPlane(W);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
		{
			return false;
		}
		AddLake(Manager, ChunkBox(*W.Config, FIntVector(0, 0, 0)));
		FRandomStream Rng(808);
		int32 Columns = 0, NotTop = 0, NaturalNotHeight = 0, OffHeight = 0, HeightWhenSwitched = 0;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			// Columns a float holds: SampleSurface takes its X and Y as floats, as every column of a chunk's grid is
			const double X = Rng.FRandRange(-2000.0f, 4000.0f);
			const double Y = Rng.FRandRange(-2000.0f, 4000.0f);
			const FVector At(static_cast<float>(X), static_cast<float>(Y), 123.0);
			FVoxelSurfaceSample Generated, Natural;
			TestTrue(TEXT("QuerySurfacePoint(Generated) answers"), Manager.QuerySurfacePoint(At, EVoxelSurfaceLayer::Generated, Generated));
			TestTrue(TEXT("QuerySurfacePoint(Natural) answers"), Manager.QuerySurfacePoint(At, EVoxelSurfaceLayer::Natural, Natural));
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(At.X, At.Y);
			++Columns;
			NotTop += SampleIsTop(Generated, Top) ? 0 : 1;
			NaturalNotHeight += FMath::Abs(Natural.Position.Z - Manager.GetGeneratedHeightPoint(At).Z) <= 0.01 ? 0 : 1;
			OffHeight += FMath::Abs(Generated.Position.Z - Natural.Position.Z) > 1.0 ? 1 : 0;
			{
				VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
				FVoxelSurfaceSample Switched;
				Manager.QuerySurfacePoint(At, EVoxelSurfaceLayer::Generated, Switched);
				HeightWhenSwitched += FMath::Abs(Switched.Position.Z - Natural.Position.Z) <= 0.01 ? 0 : 1;
			}
		}
		AddInfo(FString::Printf(TEXT("relief world with a lake, %d columns: the Generated sample not the top %d; the Natural sample not the height %d; the Generated sample off the Natural one %d; with the switch at 1 not at the height %d"),
			Columns, NotTop, NaturalNotHeight, OffHeight, HeightWhenSwitched));
		TestEqual(TEXT("QuerySurfacePoint(Generated) is the relief's top"), NotTop, 0);
		TestEqual(TEXT("QuerySurfacePoint(Natural) is the height"), NaturalNotHeight, 0);
		TestTrue(FString::Printf(TEXT("the top lies off the height on some columns (%d)"), OffHeight), OffHeight >= 100);
		TestEqual(TEXT("with voxel.Relief.ReadersOnHeight at 1 QuerySurfacePoint(Generated) is at the height"), HeightWhenSwitched, 0);
		W.Stop();
	}

	// ---- The slope-weighted relief world with a flatten zone: the conditioning one voxel either way of the column
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersLayerZoneWorld"));
		ConfigureReliefPlane(W, /*bSlopeWeight=*/true);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const float V = W.Config->VoxelSize;
		const FVector& Origin = W.Config->WorldOrigin;
		// The zone of TopAtZoneEdge: core 300, falloff 325 (its outer edge half a voxel off the grid)
		const FVector2D ZoneCentre(800.0, 800.0);
		Manager.AddConditioningZone(FVoxelConditioningZone(ZoneCentre, 300.0f, 325.0f,
			static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(ZoneCentre.X, ZoneCentre.Y, 0.0)).Z) + 120.0f, 1.0f));
		int32 Columns = 0, NotTop = 0, Live = 0, Dead = 0;
		for (int32 GY = FMath::RoundToInt32((ZoneCentre.Y - 200.0 - Origin.Y) / V); GY <= FMath::RoundToInt32((ZoneCentre.Y + 200.0 - Origin.Y) / V); ++GY)
		{
			for (int32 GX = FMath::RoundToInt32((ZoneCentre.X - Origin.X) / V); GX <= FMath::RoundToInt32((ZoneCentre.X + 625.0 + 6.0 * V - Origin.X) / V); ++GX)
			{
				const double X = Origin.X + GX * V;
				const double Y = Origin.Y + GY * V;
				FVoxelSurfaceSample Generated;
				Manager.QuerySurfacePoint(FVector(X, Y, 0.0), EVoxelSurfaceLayer::Generated, Generated);
				const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
				++Columns;
				NotTop += SampleIsTop(Generated, Top) ? 0 : 1;
				Live += Top.Amplitude > 0.0f ? 1 : 0;
				Dead += Top.Amplitude <= 0.0f ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("zone strip, %d columns (%d with the relief, %d without): the Generated sample not the top %d"), Columns, Live, Dead, NotTop));
		TestTrue(TEXT("the strip has columns with and without the relief"), Live > 0 && Dead > 0);
		TestEqual(TEXT("QuerySurfacePoint(Generated) is the relief's top along the zone's edge"), NotTop, 0);
		W.Stop();
	}

	// ---- A world with no relief: the layers agree
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersLayerPlain"));
		W.ConfigureSmallPlane();
		W.StartManager();
		FRandomStream Rng(909);
		int32 Differs = 0;
		for (int32 Index = 0; Index < 200; ++Index)
		{
			const FVector At(Rng.FRandRange(-2000.0f, 4000.0f), Rng.FRandRange(-2000.0f, 4000.0f), 123.0);
			FVoxelSurfaceSample Generated, Natural;
			W.Manager->QuerySurfacePoint(At, EVoxelSurfaceLayer::Generated, Generated);
			W.Manager->QuerySurfacePoint(At, EVoxelSurfaceLayer::Natural, Natural);
			Differs += (Generated.Position == Natural.Position && Generated.Normal == Natural.Normal && Generated.MaterialID == Natural.MaterialID) ? 0 : 1;
		}
		TestEqual(TEXT("with no relief the Generated and Natural samples are the same"), Differs, 0);
		W.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTreesAndReliefTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TreesAndRelief",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTreesAndReliefTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// Which worlds have which: every world mode and meshing mode, each with the relief's asset and voxel trees configured
	int32 WithBoth = 0;
	for (const EWorldMode Mode : { EWorldMode::InfinitePlane, EWorldMode::IslandBowl, EWorldMode::SphericalPlanet })
	{
		for (const EMeshingMode Meshing : { EMeshingMode::Cubic, EMeshingMode::MarchingCubes, EMeshingMode::DualContouring })
		{
			const FString Case = FString::Printf(TEXT("world mode %d, meshing mode %d"), static_cast<int32>(Mode), static_cast<int32>(Meshing));
			VoxelTesting::FTestChunkWorld W;
			W.Create(*FString::Printf(TEXT("VoxelReliefTrees_%d_%d"), static_cast<int32>(Mode), static_cast<int32>(Meshing)));
			if (Mode == EWorldMode::SphericalPlanet)
			{
				W.ConfigureSmallPlanet();
			}
			else
			{
				W.ConfigureSmallPlane();
			}
			if (Mode == EWorldMode::IslandBowl)
			{
				W.Config->WorldMode = EWorldMode::IslandBowl;
				W.Config->IslandRadius = 20000.0f;
				W.Config->IslandFalloffWidth = 5000.0f;
				W.Config->IslandEdgeHeight = -1200.0f;
				W.Config->IslandSeabedDepth = 1500.0f;
				W.Config->IslandSeabedSlopeWidth = 4000.0f;
				W.Config->IslandFarOceanDistance = 200000.0f;
			}
			W.Config->MeshingMode = Meshing;
			W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config);
			ConfigureTrees(*W.Config);
			W.StartManager();
			const bool bBlocks = Meshing == EMeshingMode::Cubic && Mode != EWorldMode::SphericalPlanet;
			const bool bRelief = W.Manager->GetWorldMode() && W.Manager->GetWorldMode()->GetRelief3D() != nullptr;
			TestEqual(FString::Printf(TEXT("%s: voxel trees on a block world alone"), *Case), W.Manager->HasVoxelTrees(), bBlocks);
			TestEqual(FString::Printf(TEXT("%s: the relief on a heightmap world"), *Case), bRelief, Mode != EWorldMode::SphericalPlanet);
			WithBoth += W.Manager->HasVoxelTrees() && bRelief ? 1 : 0;
			W.Stop();
		}
	}
	TestEqual(TEXT("the plane and the island of blocks have both"), WithBoth, 2);

	// The streamed block world with both, a sea under its land and a lake: the standing trees against the made top
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefTreesStreamed"));
	ConfigureReliefPlane(W);
	W.Config->MeshingMode = EMeshingMode::Cubic;
	ConfigureTrees(*W.Config);
	W.StartManager();
	const UVoxelWorldConfiguration& Config = *W.Config;
	AddLake(*W.Manager, ChunkBox(Config, FIntVector::ZeroValue));
	W.SetViewer(W.ViewerOverGround(800.0, 800.0, 300.0f));
	if (!TestTrue(TEXT("the world settles"), W.Settle()))
	{
		return false;
	}
	TArray<FVoxelTreeInstance> Trees;
	W.Manager->FindVoxelTreesNear(FVector(800.0, 800.0, 0.0), 2400.0f, Trees);
	const double V = Config.VoxelSize;
	int32 OffTheTop = 0, AirUnder = 0, OtherRoot = 0, OffTheHeight = 0, NearTheLake = 0, LakeMoves = 0;
	for (const FVoxelTreeInstance& Tree : Trees)
	{
		const FVector Centre = W.Manager->GlobalVoxelToWorldCentre(Tree.BaseVoxel);
		const auto LayerOfTop = [&](const FVoxelWaterLevels& Water, FVoxelReliefTop& Top)
		{
			Top = FVoxelSurfaceQuery::GetReliefBlockTop(*W.Manager->GetWorldMode(), Centre.X, Centre.Y, Config.VoxelSize, Config.GetNoiseParams(), nullptr, Water,
				Config.WorldOrigin.X, Config.WorldOrigin.Y, Config.WorldOrigin.Z);
			return FMath::RoundToInt32((Top.Z - Config.WorldOrigin.Z) / V) - 1;
		};
		FVoxelReliefTop Top, TopNoLake;
		OffTheTop += LayerOfTop(W.Manager->GatherWaterLevelsForChunkReader(FBox(Centre, Centre)), Top) != Tree.BaseVoxel.Z ? 1 : 0;
		const bool bLakeMoves = LayerOfTop(W.Manager->GetWaterLevels(), TopNoLake) != Tree.BaseVoxel.Z;
		NearTheLake += Top.Amplitude < TopNoLake.Amplitude ? 1 : 0;
		LakeMoves += bLakeMoves ? 1 : 0;
		OffTheHeight += FMath::RoundToInt32((W.Manager->GetGeneratedHeightPoint(Centre).Z - Config.WorldOrigin.Z) / V) - 1 != Tree.BaseVoxel.Z ? 1 : 0;
		AirUnder += W.Manager->GetVoxelAt(Centre - FVector(0.0, 0.0, V)).IsSolid() ? 0 : 1;
		FVoxelTreeInstance Found;
		OtherRoot += W.Manager->FindVoxelTreeAt(Centre + FVector(0.0, 0.0, V), Found) && Found.BaseVoxel == Tree.BaseVoxel ? 0 : 1;
	}
	AddInfo(FString::Printf(TEXT("%d standing trees: %d not at the made top, %d with air under the base, %d found with another root; %d off the height's block top; %d where the lake lowers the relief (%d of them on another layer for it)"),
		Trees.Num(), OffTheTop, AirUnder, OtherRoot, OffTheHeight, NearTheLake, LakeMoves));
	TestTrue(TEXT("not vacuous: at least 10 standing trees, 5 off the height's block top, 1 the lake moves"), Trees.Num() >= 10 && OffTheHeight >= 5 && LakeMoves >= 1);
	TestEqual(TEXT("every standing tree is rooted at GetReliefBlockTop's top"), OffTheTop, 0);
	TestEqual(TEXT("every standing tree has ground under its base"), AirUnder, 0);
	TestEqual(TEXT("the tree query at the trunk gives the same root"), OtherRoot, 0);

	// The trees generation plants, wherever their base's chunk is loaded: the trunk is there
	int32 Planted = 0, Loaded = 0, NotStanding = 0;
	for (int32 CY = -1; CY <= 1; ++CY)
	{
		for (int32 CX = -1; CX <= 1; ++CX)
		{
			TArray<FVoxelTreeInstance> InColumn;
			TestEqual(TEXT("four positions drawn a chunk"), W.Manager->ComputePlantedVoxelTrees(FIntPoint(CX, CY), InColumn), 4);
			for (const FVoxelTreeInstance& Tree : InColumn)
			{
				++Planted;
				const FVector Base = W.Manager->GlobalVoxelToWorldCentre(Tree.BaseVoxel);
				if (W.Manager->IsChunkLoaded(W.Manager->WorldToChunkCoord(Base)))
				{
					++Loaded;
					NotStanding += W.Manager->GetVoxelAt(Base).MaterialID == Config.TreeTemplates[Tree.TemplateIndex].TrunkMaterialID ? 0 : 1;
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d trees planted in 3 x 3 chunk columns, %d in loaded chunks, %d of those without their trunk"), Planted, Loaded, NotStanding));
	TestTrue(TEXT("not vacuous: planted trees in loaded chunks"), Loaded >= 10);
	TestEqual(TEXT("every tree planted in a loaded chunk has its trunk there"), NotStanding, 0);

	// The census command on the same world: every standing tree on ground, and its file
	const FString CensusPath = FPaths::ProjectSavedDir() / TEXT("Trees") / FString::Printf(TEXT("%s_automation.json"), *Config.GetName());
	GEngine->Exec(W.World, TEXT("voxel.World.Trees.Census 800 800 2400 automation"));
	FString Json;
	TSharedPtr<FJsonObject> Census;
	if (TestTrue(TEXT("the census writes its file"), FFileHelper::LoadFileToString(Json, *CensusPath))
		&& TestTrue(TEXT("the census' file is JSON"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Census) && Census.IsValid()))
	{
		const auto Number = [&Census](const TCHAR* Field) { return FMath::RoundToInt32(Census->GetNumberField(Field)); };
		AddInfo(FString::Printf(TEXT("census: drawn %d, refused %d, generated %d, not standing %d, standing %d, on ground %d, gap %d, sunk %d"), Number(TEXT("positions_drawn")),
			Number(TEXT("positions_refused")), Number(TEXT("generated")), Number(TEXT("not_standing")), Number(TEXT("standing")), Number(TEXT("on_ground")), Number(TEXT("gap")),
			Number(TEXT("sunk"))));
		TestTrue(TEXT("the census counts every tree the query gives, and more in the square's corners"), Number(TEXT("standing")) >= Trees.Num());
		TestEqual(TEXT("the census: every standing tree on ground"), Number(TEXT("on_ground")), Number(TEXT("standing")));
		TestEqual(TEXT("the census: the positions are the refused, the standing and the rest"), Number(TEXT("positions_drawn")),
			Number(TEXT("positions_refused")) + Number(TEXT("standing")) + Number(TEXT("not_standing")));
	}
	IFileManager::Get().Delete(*CensusPath);
	W.Config->TreeMode = EVoxelTreeMode::HISM;
	GEngine->Exec(W.World, TEXT("voxel.World.Trees.Census 800 800 2400 automation"));
	TestFalse(TEXT("the census refuses a world without voxel trees"), FPaths::FileExists(CensusPath));
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTreesQueryAgreesTest,
	"VoxelWorlds.Generation.Trees.Relief.QueryAgrees",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTreesQueryAgreesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefTreesQuery"));
	ConfigureReliefPlane(W);
	W.Config->MeshingMode = EMeshingMode::Cubic;
	W.Config->WaterLevel = -100.0f;
	ConfigureTrees(*W.Config);
	W.StartManager();
	const UVoxelWorldConfiguration& Config = *W.Config;
	const IVoxelWorldMode& Mode = *W.Manager->GetWorldMode();
	const FVoxelWaterLevels Water = W.Manager->GetWaterLevels();

	// The chunks about the origin, injected as the chunk manager does it
	TArray<FIntVector> Coords;
	for (int32 Z = -2; Z <= 1; ++Z)
	{
		for (int32 Y = -1; Y <= 1; ++Y)
		{
			for (int32 X = -1; X <= 1; ++X)
			{
				Coords.Add(FIntVector(X, Y, Z));
			}
		}
	}
	FGeneratedVoxels Generated;
	if (!TestTrue(TEXT("the chunks generate"), Generated.Generate(*W.Manager, Coords)))
	{
		return false;
	}
	for (TPair<FIntVector, TArray<FVoxelData>>& Chunk : Generated.Chunks)
	{
		FVoxelTreeInjector::InjectTrees(Chunk.Key, Config.ChunkSize, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed, Config.TreeTemplates, Config.GetNoiseParams(), Mode,
			Config.TreeDensity, Config.BiomeConfiguration, true, Config.WaterLevel, Chunk.Value, nullptr, &Water);
	}
	const auto Read = [&](const FVector& At)
	{
		const FVector Voxel = (At - Config.WorldOrigin) / Config.VoxelSize;
		const FVoxelData* Found = Generated.Find(FIntVector(FMath::FloorToInt32(Voxel.X), FMath::FloorToInt32(Voxel.Y), FMath::FloorToInt32(Voxel.Z)));
		return Found ? *Found : FVoxelData::Air();
	};

	int32 Trees = 0, OffTheHeight = 0, TrunkVoxels = 0, OtherRoot = 0;
	for (int32 CY = -1; CY <= 1; ++CY)
	{
		for (int32 CX = -1; CX <= 1; ++CX)
		{
			TArray<FIntVector> Positions;
			TArray<int32> Templates;
			TArray<uint32> Seeds;
			FVoxelTreeInjector::ComputeTreePositionsForChunk(FIntVector(CX, CY, 0), Config.ChunkSize, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed, Config.GetNoiseParams(), Mode,
				Config.TreeDensity, Config.TreeTemplates, Config.BiomeConfiguration, true, Config.WaterLevel, Positions, Templates, Seeds, nullptr, &Water);
			for (int32 Index = 0; Index < Positions.Num(); ++Index)
			{
				++Trees;
				const FVector Base = FVoxelTreeQuery::GlobalVoxelToWorldCentre(&Config, Positions[Index]);
				OffTheHeight += FMath::Abs(W.Manager->GetGeneratedHeightPoint(Base).Z - (Base.Z + 0.5 * Config.VoxelSize)) > 0.5 * Config.VoxelSize ? 1 : 0;
				TArray<FVoxelTreeVoxel> Voxels;
				FVoxelTreeInjector::CollectTreeVoxels(Positions[Index], Config.TreeTemplates[Templates[Index]], Seeds[Index], Voxels);
				for (const FVoxelTreeVoxel& Voxel : Voxels)
				{
					const FVector At = FVoxelTreeQuery::GlobalVoxelToWorldCentre(&Config, Voxel.GlobalVoxel);
					if (!Voxel.bTrunk || Read(At).MaterialID != Voxel.MaterialID)
					{
						continue; // a leaf, or a trunk block another tree's leaves replaced
					}
					++TrunkVoxels;
					FVoxelTreeInstance Found;
					OtherRoot += FVoxelTreeQuery::FindAt(Config, Mode, Water, At, Read, Found) && Found.BaseVoxel == Positions[Index] ? 0 : 1;
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d trees (%d off the height's block top), %d trunk voxels asked, %d answered with another root"), Trees, OffTheHeight, TrunkVoxels, OtherRoot));
	TestTrue(TEXT("not vacuous: at least 15 trees, 8 off the height's block top, and 5 trunk voxels a tree"), Trees >= 15 && OffTheHeight >= 8 && TrunkVoxels >= 5 * Trees);
	TestEqual(TEXT("the query's root for every trunk voxel is the injector's"), OtherRoot, 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersSurfaceOrSeaTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.SurfaceOrSea",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersSurfaceOrSeaTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	constexpr double Reach = 4000.0;
	constexpr double Step = 50.0;
	const int32 Count = FMath::RoundToInt32(2.0 * Reach / Step) + 1;

	// A probe world on the fixture's far sea gives the heights; the test world's sea sits at their median, where the relief
	// (amplitude 300, no suppression under the sea) both carves land under the level and raises sea floor over it.
	float Level = 0.0f;
	{
		VoxelTesting::FTestChunkWorld Probe;
		Probe.Create(TEXT("VoxelReliefReadersSeaProbe"));
		ConfigureReliefPlane(Probe);
		Probe.StartManager();
		TArray<float> Heights;
		for (int32 J = 0; J < Count; ++J)
		{
			for (int32 I = 0; I < Count; ++I)
			{
				Heights.Add(static_cast<float>(Probe.Manager->GetGeneratedHeightPoint(FVector(-Reach + I * Step, -Reach + J * Step, 0.0)).Z));
			}
		}
		Heights.Sort();
		Level = Heights[Heights.Num() / 2];
		Probe.Stop();
	}

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersSeaWorld"));
	ConfigureReliefPlane(W);
	W.Config->WaterLevel = Level;
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
	{
		return false;
	}
	const double SeaLevel = Manager.GetWaterLevels().GetSea().PlaneZ;

	int32 Carved = 0, CarvedWrong = 0, Raised = 0, RaisedWrong = 0, CarvedHeightRung = 0;
	FString FirstCarved, FirstRaised, FirstWrong;
	TArray<FVector3d> CarvedColumns; // X, Y and the height of each carved column, for the control below
	for (int32 J = 0; J < Count; ++J)
	{
		for (int32 I = 0; I < Count; ++I)
		{
			const double X = -Reach + I * Step;
			const double Y = -Reach + J * Step;
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
			const bool bCarved = static_cast<double>(Top.Height) > SeaLevel && static_cast<double>(Top.Z) < SeaLevel;
			const bool bRaised = static_cast<double>(Top.Height) < SeaLevel && static_cast<double>(Top.Z) > SeaLevel;
			if (!bCarved && !bRaised)
			{
				continue;
			}
			bool bSea = false;
			const double Answer = Manager.GetSurfaceOrSeaLevel(FVector(X, Y, 777.0), bSea);
			if (bCarved)
			{
				++Carved;
				const bool bRight = bSea && Answer == SeaLevel;
				CarvedWrong += bRight ? 0 : 1;
				if (FirstCarved.IsEmpty())
				{
					FirstCarved = FString::Printf(TEXT("(%.0f, %.0f): height %.1f over the level, top %.1f under it"), X, Y, Top.Height, Top.Z);
				}
				if (!bRight && FirstWrong.IsEmpty())
				{
					FirstWrong = FString::Printf(TEXT("carved (%.0f, %.0f): sea %d, level %.2f (the sea's %.2f)"), X, Y, bSea ? 1 : 0, Answer, SeaLevel);
				}
				CarvedColumns.Add(FVector3d(X, Y, static_cast<double>(Top.Height)));
			}
			else
			{
				++Raised;
				const bool bRight = !bSea && Answer == static_cast<double>(Top.Z);
				RaisedWrong += bRight ? 0 : 1;
				if (FirstRaised.IsEmpty())
				{
					FirstRaised = FString::Printf(TEXT("(%.0f, %.0f): height %.1f under the level, top %.1f over it"), X, Y, Top.Height, Top.Z);
				}
				if (!bRight && FirstWrong.IsEmpty())
				{
					FirstWrong = FString::Printf(TEXT("raised (%.0f, %.0f): sea %d, level %.2f (the top %.2f)"), X, Y, bSea ? 1 : 0, Answer, static_cast<double>(Top.Z));
				}
			}
		}
	}
	{
		// The control: the readers on the height see land over the level at every carved column
		VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
		for (const FVector3d& Column : CarvedColumns)
		{
			bool bHeightSea = true;
			const double HeightAnswer = Manager.GetSurfaceOrSeaLevel(FVector(Column.X, Column.Y, 777.0), bHeightSea);
			CarvedHeightRung += (!bHeightSea && HeightAnswer == Column.Z) ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("the sea at %.2f; relief amplitude 300, wavelength 1000, 2 octaves, no suppression under the sea; %d x %d columns of %.0f uu from %.0f: %d carved under the level (first %s), %d raised over it (first %s); wrong %d and %d; at the height %d of %d carved"),
		SeaLevel, Count, Count, Step, -Reach, Carved, *FirstCarved, Raised, *FirstRaised, CarvedWrong, RaisedWrong, CarvedHeightRung, Carved));
	if (!FirstWrong.IsEmpty())
	{
		AddError(FString::Printf(TEXT("first wrong answer: %s"), *FirstWrong));
	}
	if (!TestTrue(TEXT("found columns the relief carved under the sea's level"), Carved > 0)
		| !TestTrue(TEXT("found columns the relief raised over the sea's level"), Raised > 0))
	{
		return false;
	}
	TestEqual(TEXT("a carved column answers with the sea's level and bOutSea"), CarvedWrong, 0);
	TestEqual(TEXT("a raised column answers with the top and no sea"), RaisedWrong, 0);
	TestEqual(TEXT("control: at the height rung a carved column answers with the height and no sea"), CarvedHeightRung, Carved);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersPadIsHeightTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.PadIsHeight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersPadIsHeightTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersPadWorld"));
	ConfigureReliefPlane(W, /*bSlopeWeight=*/true);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const FVector& Origin = W.Config->WorldOrigin;

	// A pad's zone: core 500, falloff 325, 120 over the height at its centre
	const FVector2D Centre(800.0, 800.0);
	constexpr float Core = 500.0f;
	Manager.AddConditioningZone(FVoxelConditioningZone(Centre, Core, 325.0f,
		static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(Centre.X, Centre.Y, 0.0)).Z) + 120.0f, 1.0f));

	int32 Inside = 0, NotHeight = 0, AmplitudeOverZero = 0;
	FString First;
	const int32 Span = FMath::CeilToInt32(Core / V);
	for (int32 DY = -Span; DY <= Span; ++DY)
	{
		for (int32 DX = -Span; DX <= Span; ++DX)
		{
			const double X = Origin.X + FMath::RoundToInt32((Centre.X - Origin.X) / V) * V + DX * V;
			const double Y = Origin.Y + FMath::RoundToInt32((Centre.Y - Origin.Y) / V) * V + DY * V;
			if (FVector2D::Distance(FVector2D(X, Y), Centre) > Core - V)
			{
				continue;
			}
			const FVector P(X, Y, 321.0);
			const FVector Surface = Manager.GetGeneratedSurfacePoint(P);
			const FVector Height = Manager.GetGeneratedHeightPoint(P);
			++Inside;
			AmplitudeOverZero += Manager.GetGeneratedReliefTop(X, Y).Amplitude > 0.0f ? 1 : 0;
			if (Surface != Height)
			{
				++NotHeight;
				if (First.IsEmpty())
				{
					First = FString::Printf(TEXT("(%.0f, %.0f): surface Z %.17g, height Z %.17g"), X, Y, Surface.Z, Height.Z);
				}
			}
		}
	}

	// The relief is live past the pad: columns 1,500 uu out (past the falloff) with the top off the height
	int32 Outside = 0, OutsideOffHeight = 0;
	for (int32 Index = 0; Index < 400; ++Index)
	{
		const double Angle = Index * 0.7;
		const double X = Centre.X + 1500.0 * FMath::Cos(Angle) + (Index % 7) * V;
		const double Y = Centre.Y + 1500.0 * FMath::Sin(Angle) + (Index % 5) * V;
		++Outside;
		OutsideOffHeight += Manager.GetGeneratedSurfacePoint(FVector(X, Y, 0.0)) != Manager.GetGeneratedHeightPoint(FVector(X, Y, 0.0)) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("pad: flatten zone at (%.0f, %.0f), core %.0f, falloff 325; %d columns inside the core, surface not the height at %d, relief amplitude over 0 at %d; %d columns 1,500 uu out, %d of them off the height"),
		Centre.X, Centre.Y, Core, Inside, NotHeight, AmplitudeOverZero, Outside, OutsideOffHeight));
	TestTrue(FString::Printf(TEXT("at least 200 columns inside the pad's core (%d)"), Inside), Inside >= 200);
	TestEqual(TEXT("the relief's amplitude is 0 inside the pad's core"), AmplitudeOverZero, 0);
	TestEqual(FString::Printf(TEXT("GetGeneratedSurfacePoint is GetGeneratedHeightPoint bit for bit inside the pad (first: %s)"), *First), NotHeight, 0);
	TestTrue(FString::Printf(TEXT("control: the relief is live past the pad (%d columns off the height)"), OutsideOffHeight), OutsideOffHeight > 20);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersUnderGroundAtZoneTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.UnderGroundAtZone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersUnderGroundAtZoneTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersUnderGroundAtZoneWorld"));
	ConfigureReliefPlane(W);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const FVector& Origin = W.Config->WorldOrigin;

	// A grid column whose relief top stands over the height by more than two voxels and whose point halfway between the
	// two is in the generated ground, found by search over the columns of a 100 uu grid, the world holding no conditioning
	FVector Inside = FVector::ZeroVector;
	bool bFound = false;
	for (int32 J = -20; J <= 20 && !bFound; ++J)
	{
		for (int32 I = -20; I <= 20 && !bFound; ++I)
		{
			const double X = Origin.X + I * 2.0 * V;
			const double Y = Origin.Y + J * 2.0 * V;
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
			const FVector Half(X, Y, 0.5 * (static_cast<double>(Top.Height) + Top.Z));
			if (Top.Z > Top.Height + 2.0f * V && Manager.IsUnderGeneratedGround(Half))
			{
				Inside = Half;
				bFound = true;
			}
		}
	}
	if (!TestTrue(TEXT("found a column with its top over the height by more than two voxels and ground halfway"), bFound))
	{
		return false;
	}
	// A column well outside the zone (1,500 uu away, past its core of 300 and falloff of 325): points from 8 voxels under
	// its height to 8 over it, every voxel
	const FVector2D Far(Inside.X + 1500.0, Inside.Y);
	const double FarHeight = Manager.GetGeneratedHeightPoint(FVector(Far.X, Far.Y, 0.0)).Z;
	TArray<FVector> FarPoints;
	TArray<bool> FarBefore;
	for (int32 K = -8; K <= 8; ++K)
	{
		FarPoints.Add(FVector(Far.X, Far.Y, FarHeight + K * V));
		FarBefore.Add(Manager.IsUnderGeneratedGround(FarPoints.Last()));
	}
	const double HeightBefore = Manager.GetGeneratedHeightPoint(Inside).Z;

	// A POI's zone with no pad (strength 0: the height unchanged, the relief's keep 0 over its footprint) on the column
	Manager.AddConditioningZone(FVoxelConditioningZone(FVector2D(Inside.X, Inside.Y), 300.0f, 325.0f, 0.0f, 0.0f));
	const bool bUnderWithZone = Manager.IsUnderGeneratedGround(Inside);
	const double HeightWithZone = Manager.GetGeneratedHeightPoint(Inside).Z;
	int32 FarSame = 0, FarSolid = 0;
	for (int32 Index = 0; Index < FarPoints.Num(); ++Index)
	{
		const bool bAfter = Manager.IsUnderGeneratedGround(FarPoints[Index]);
		FarSame += bAfter == FarBefore[Index] ? 1 : 0;
		FarSolid += bAfter ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("the column at (%.0f, %.0f): the point halfway at Z %.1f (the height %.1f, with the zone %.1f); under the ground with the zone %d; the far column at (%.0f, %.0f): %d of %d points the same (%d under the ground)"),
		Inside.X, Inside.Y, Inside.Z, HeightBefore, HeightWithZone, bUnderWithZone ? 1 : 0, Far.X, Far.Y, FarSame, FarPoints.Num(), FarSolid));
	TestEqual(TEXT("the zone of strength 0 leaves the height as it was"), HeightWithZone, HeightBefore);
	TestFalse(TEXT("the point halfway between the height and the relief's top is not under the ground once the zone covers the column"), bUnderWithZone);
	TestEqual(TEXT("a column well outside the zone answers the same with and without it"), FarSame, FarPoints.Num());
	TestTrue(TEXT("the far column's points hold both ground and air"), FarSolid > 0 && FarSolid < FarPoints.Num());
	W.Stop();
	return true;
}

namespace VoxelReliefReadersTest
{
	/** A block column of the block relief world and its made top, as the generated chunks have it */
	struct FBlockColumn
	{
		/** The column's lower corner */
		double CornerX = 0.0;
		double CornerY = 0.0;
		/** The top face of its highest solid voxel */
		float Top = 0.0f;
		/** That voxel's material */
		uint8 MaterialID = 0;
	};

	/**
	 * The block relief world with its pad and its lake, and the columns of chunk columns (0, 0) and (1, 0) with their tops
	 * read from the chunks generated by the manager's own requests.
	 * @param Test The test (reports what fails)
	 * @param W The world, created here
	 * @param Biomes The biomes the world takes (the caller keeps them alive), or null
	 * @param OutColumns Receives the columns
	 * @return Whether the chunks generated and every column has a top
	 */
	bool MakeBlockReliefWorld(FAutomationTestBase& Test, VoxelTesting::FTestChunkWorld& W, UVoxelBiomeConfiguration* Biomes, TArray<FBlockColumn>& OutColumns)
	{
		W.Create(TEXT("VoxelReliefReadersBlocks"));
		ConfigureBlockReliefPlane(W);
		W.Config->bEnableBiomes = Biomes != nullptr;
		W.Config->BiomeConfiguration = Biomes;
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const UVoxelWorldConfiguration& Config = *W.Config;
		const FVector& Origin = Config.WorldOrigin;
		const double V = Config.VoxelSize;
		const int32 N = Config.ChunkSize;
		const FVector2D Pad(Origin.X + 600.0, Origin.Y + 800.0);
		Manager.AddConditioningZone(FVoxelConditioningZone(Pad, 300.0f, 325.0f,
			static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(Pad.X, Pad.Y, 0.0)).Z) + 120.0f, 1.0f));
		AddLake(Manager, ChunkBox(Config, FIntVector::ZeroValue));

		const IVoxelWorldMode* Mode = Manager.GetWorldMode();
		if (!Test.TestNotNull(TEXT("the block world's mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr))
		{
			return false;
		}
		double Low = TNumericLimits<double>::Max();
		double High = TNumericLimits<double>::Lowest();
		for (int32 J = 0; J < N; ++J)
		{
			for (int32 I = 0; I < 2 * N; ++I)
			{
				const double Height = Manager.GetGeneratedHeightPoint(Origin + FVector((I + 0.5) * V, (J + 0.5) * V, 0.0)).Z;
				Low = FMath::Min(Low, Height);
				High = FMath::Max(High, Height);
			}
		}
		const int32 MinLayer = LayerOf(Config, Low - Mode->GetRelief3D()->ReachBelow() - 2.0 * V);
		const int32 MaxLayer = LayerOf(Config, High + Mode->GetRelief3D()->ReachAbove() + 2.0 * V);
		TArray<FIntVector> Coords;
		for (int32 CZ = MinLayer; CZ <= MaxLayer; ++CZ)
		{
			Coords.Add(FIntVector(0, 0, CZ));
			Coords.Add(FIntVector(1, 0, CZ));
		}
		FGeneratedVoxels Generated;
		if (!Test.TestTrue(TEXT("the chunks generate"), Generated.Generate(Manager, Coords)))
		{
			return false;
		}
		int32 NoTop = 0;
		for (int32 J = 0; J < N; ++J)
		{
			for (int32 I = 0; I < 2 * N; ++I)
			{
				int32 K = (MaxLayer + 1) * N - 1;
				while (K >= MinLayer * N && !Generated.Find(FIntVector(I, J, K))->IsSolid())
				{
					--K;
				}
				if (K < MinLayer * N)
				{
					++NoTop;
					continue;
				}
				FBlockColumn& Column = OutColumns.AddDefaulted_GetRef();
				Column.CornerX = Origin.X + I * V;
				Column.CornerY = Origin.Y + J * V;
				Column.Top = static_cast<float>(Origin.Z + (K + 1.0) * V);
				Column.MaterialID = Generated.Find(FIntVector(I, J, K))->MaterialID;
			}
		}
		Test.TestEqual(TEXT("every column of the generated chunks has a top"), NoTop, 0);
		return NoTop == 0;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersBlockTopTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.BlockTop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersBlockTopTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;
	const TStrongObjectPtr<UVoxelBiomeConfiguration> Biomes(NewObject<UVoxelBiomeConfiguration>());
	Biomes->InitializeDefaults();
	VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
	VoxelTesting::FTestChunkWorld W;
	TArray<FBlockColumn> Columns;
	if (!MakeBlockReliefWorld(*this, W, Biomes.Get(), Columns))
	{
		return false;
	}
	UVoxelChunkManager& Manager = *W.Manager;
	const double V = W.Config->VoxelSize;
	TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief());

	int32 SurfaceNotTop = 0, ReliefTopNotTop = 0, SampleNotTop = 0, NotUp = 0, NotAlike = 0, DeadNotHeight = 0, NaturalOnRelief = 0, PrefetchUnder = 0;
	int32 Live = 0, Dead = 0, OffHeight = 0, MaterialDiffers = 0, MaterialNotUnder = 0;
	double Worst = 0.0;
	for (const FBlockColumn& Column : Columns)
	{
		// Two points of one block, neither its corner nor its centre
		const FVector Points[2] = { FVector(Column.CornerX + 0.1 * V, Column.CornerY + 0.2 * V, 123.0),
			FVector(Column.CornerX + 0.9 * V, Column.CornerY + 0.7 * V, -456.0) };
		FVoxelReliefTop Tops[2];
		FVoxelSurfaceSample Samples[2];
		for (int32 Index = 0; Index < 2; ++Index)
		{
			const FVector& P = Points[Index];
			const FVector Surface = Manager.GetGeneratedSurfacePoint(P);
			SurfaceNotTop += Surface == FVector(P.X, P.Y, Column.Top) ? 0 : 1;
			Worst = FMath::Max(Worst, FMath::Abs(Surface.Z - Column.Top));
			Tops[Index] = Manager.GetGeneratedReliefTop(P.X, P.Y);
			ReliefTopNotTop += Tops[Index].Z == Column.Top ? 0 : 1;
			FVoxelSurfaceSample& Sample = Samples[Index];
			TestTrue(TEXT("QuerySurfacePoint(Generated) answers"), Manager.QuerySurfacePoint(P, EVoxelSurfaceLayer::Generated, Sample));
			SampleNotTop += Sample.Position == FVector(P.X, P.Y, Column.Top) && Sample.Altitude == Manager.GetAltitudeAt(Sample.Position) ? 0 : 1;
			NotUp += Tops[Index].Normal == FVector3f::UpVector && Sample.Normal == FVector::UpVector
				&& Sample.Up == FVector::UpVector && Sample.SlopeDegrees == 0.0f ? 0 : 1;
			PrefetchUnder += Manager.GetDescentPrefetchGround(FVector::UpVector, P) >= Column.Top ? 0 : 1;
		}
		NotAlike += Tops[0].Z == Tops[1].Z && Tops[0].Height == Tops[1].Height && Tops[0].Amplitude == Tops[1].Amplitude
			&& Samples[0].MaterialID == Samples[1].MaterialID && Samples[0].BiomeID == Samples[1].BiomeID ? 0 : 1;
		if (Samples[0].MaterialID != Column.MaterialID)
		{
			// The sample reads the surface's own layer (depth 0), as every surface sample. The relief's field can grow by more
			// than a voxel across the top block, whose voxel then has the layer under it
			++MaterialDiffers;
			const FVector Voxel(Column.CornerX, Column.CornerY, Column.Top - V);
			FVoxelWaterSample Over;
			const bool bWater = Manager.SampleWater(Voxel, Over);
			uint8 Under = 0, BiomeID = 0;
			FVoxelSurfaceQuery::QuerySurfaceConditions(static_cast<float>(Voxel.X), static_cast<float>(Voxel.Y), static_cast<float>(Voxel.Z),
				W.Config->VoxelSize, FVoxelBiomeSnapshot::FromConfig(Biomes.Get()), W.Config->GetNoiseParams().Seed,
				bWater, static_cast<float>(Over.SurfaceLevel), Under, BiomeID, nullptr, 1.5f);
			MaterialNotUnder += Under == Column.MaterialID ? 0 : 1;
		}

		const float HeightTop = static_cast<float>(Manager.GetGeneratedHeightPoint(Points[0]).Z);
		OffHeight += HeightTop != Column.Top ? 1 : 0;
		Live += Tops[0].Amplitude > 0.0f ? 1 : 0;
		if (Tops[0].Amplitude == 0.0f)
		{
			++Dead;
			DeadNotHeight += HeightTop == Column.Top ? 0 : 1;
		}
		// The natural rung: the world mode's height at the point itself, whatever the relief made
		FVoxelSurfaceSample Natural;
		Manager.QuerySurfacePoint(Points[0], EVoxelSurfaceLayer::Natural, Natural);
		NaturalOnRelief += FMath::Abs(Natural.Position.Z - Manager.GetSurfacePointAt(Points[0]).Position.Z) <= 0.01 ? 0 : 1;
	}
	AddInfo(FString::Printf(TEXT("%d columns, %d with the relief, %d without (the pad, the lake), %d with the top off the height's block top; not the generated top: GetGeneratedSurfacePoint %d of %d (worst %.1f uu), GetGeneratedReliefTop %d, QuerySurfacePoint %d; not up %d; the block's two points not alike %d; without the relief not the height's block top %d; the natural rung off the height %d; the prefetch's ground under the top %d; the sample's material not the generated block's %d (%d of them not the layer under it)"),
		Columns.Num(), Live, Dead, OffHeight, SurfaceNotTop, 2 * Columns.Num(), Worst, ReliefTopNotTop, SampleNotTop, NotUp, NotAlike, DeadNotHeight, NaturalOnRelief, PrefetchUnder, MaterialDiffers, MaterialNotUnder));
	TestTrue(TEXT("not vacuous: at least 1,000 columns, 500 off the height's block top, 100 with the relief kept off"),
		Columns.Num() >= 1000 && OffHeight >= 500 && Dead >= 100);
	TestEqual(TEXT("GetGeneratedSurfacePoint is the top face of the highest solid generated voxel"), SurfaceNotTop, 0);
	TestEqual(TEXT("GetGeneratedReliefTop is that top face"), ReliefTopNotTop, 0);
	TestEqual(TEXT("QuerySurfacePoint(Generated) is that top face"), SampleNotTop, 0);
	TestEqual(TEXT("a block's top is level"), NotUp, 0);
	TestEqual(TEXT("two points of one block answer alike"), NotAlike, 0);
	TestEqual(TEXT("where the relief is kept off the top is the height's block top"), DeadNotHeight, 0);
	TestTrue(TEXT("the material is the generated top block's on 19 columns of 20"), MaterialDiffers * 20 <= Columns.Num());
	TestEqual(TEXT("elsewhere the block has the layer under the surface's"), MaterialNotUnder, 0);
	TestEqual(TEXT("the natural rung stays on the height"), NaturalOnRelief, 0);
	TestEqual(TEXT("the descent prefetch's ground is never under the top"), PrefetchUnder, 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersBlockUnderGroundTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.BlockUnderGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersBlockUnderGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;
	VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
	VoxelTesting::FTestChunkWorld W;
	TArray<FBlockColumn> Columns;
	if (!MakeBlockReliefWorld(*this, W, nullptr, Columns))
	{
		return false;
	}
	const double V = W.Config->VoxelSize;
	int32 AirUnder = 0, GroundOver = 0;
	for (const FBlockColumn& Column : Columns)
	{
		const FVector Top(Column.CornerX + 0.3 * V, Column.CornerY + 0.8 * V, Column.Top);
		AirUnder += W.Manager->IsUnderGeneratedGround(Top - FVector(0.0, 0.0, 0.5 * V)) ? 0 : 1;
		GroundOver += W.Manager->IsUnderGeneratedGround(Top + FVector(0.0, 0.0, 0.5 * V)) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d columns: half a voxel under the top not ground %d, half a voxel over it ground %d"), Columns.Num(), AirUnder, GroundOver));
	TestTrue(TEXT("at least 1,000 columns"), Columns.Num() >= 1000);
	TestEqual(TEXT("half a voxel under the top is under the ground"), AirUnder, 0);
	TestEqual(TEXT("half a voxel over the top is not"), GroundOver, 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersBlockEditMergedTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.BlockEditMerged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersBlockEditMergedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;
	VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersBlockEdits"));
	ConfigureBlockReliefPlane(W);
	W.Renderer.bKeepMeshes = false;
	W.Config->ChunkSize = 16;
	W.Config->TreeMode = EVoxelTreeMode::HISM; // no voxel trees: a trunk over the made top is ground to the edit-merged query
	W.Config->TerrainShapeConfiguration->Settings.Relief3D.Amplitude = 2000.0f;
	W.Config->TerrainShapeConfiguration->Settings.Relief3D.Wavelength = 3000.0f;
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const FVector& Origin = W.Config->WorldOrigin;
	const double V = W.Config->VoxelSize;
	const double ChunkHeight = W.Config->GetChunkWorldSize();
	W.SetViewer(FVector(Origin.X, Origin.Y, Manager.GetGeneratedHeightPoint(Origin).Z));
	if (!TestTrue(TEXT("the world settles"), W.Settle()))
	{
		return false;
	}

	// The made top from the generator's own walk, not from the readers under test
	const auto MadeTop = [&](const FVector& P)
	{
		return FVoxelSurfaceQuery::GetReliefBlockTop(*Manager.GetWorldMode(), P.X, P.Y, W.Config->VoxelSize, W.Config->GetNoiseParams(), nullptr,
			Manager.GatherWaterLevelsForChunkReader(FBox(P, P)), Origin.X, Origin.Y, Origin.Z).Z;
	};
	// Whether every chunk from the layer over the window down to the top's is loaded: an unloaded one reads as air
	const auto Loaded = [&](const FVector& P, double FromZ, double ToZ)
	{
		for (double Z = ToZ - 0.5 * V; Z < FromZ + ChunkHeight; Z += ChunkHeight)
		{
			if (!Manager.HasChunkVoxelData(Manager.WorldToChunkCoord(FVector(P.X, P.Y, Z))))
			{
				return false;
			}
		}
		return true;
	};
	int32 Asked = 0, NotFound = 0, NotTop = 0, Lowered = 0, Raised = 0;
	bool bDug = false;
	for (int32 J = -48; J < 48; J += 2)
	{
		for (int32 I = -48; I < 48; I += 2)
		{
			const FVector P = Origin + FVector((I + 0.4) * V, (J + 0.6) * V, 0.0);
			const double Height = Manager.GetGeneratedHeightPoint(P).Z;
			const double Top = MadeTop(P);
			if (!Loaded(P, FMath::Max(Height, Top), FMath::Min(Height, Top)))
			{
				continue;
			}
			++Asked;
			const bool bLowered = Top < Height - ChunkHeight - 2.0 * V;
			Lowered += bLowered ? 1 : 0;
			Raised += Top > Height + ChunkHeight + 2.0 * V ? 1 : 0;
			FVoxelSurfaceSample Hit;
			if (!Manager.QueryEditMergedSurfacePoint(P, Hit))
			{
				++NotFound;
				continue;
			}
			NotTop += Hit.Position.Z == Top ? 0 : 1;
			// A dig of one block at the first lowered column with ground under its top block
			const FVector TopBlock(P.X, P.Y, Top - 0.5 * V);
			if (bLowered && !bDug && Manager.GetVoxelAt(TopBlock - FVector(0.0, 0.0, V)).IsSolid())
			{
				bDug = true;
				TestTrue(TEXT("the dig applies"), Manager.GetEditManager()->ApplyEdit(TopBlock, FVoxelData::Air(), EEditMode::Set));
				TestTrue(TEXT("dug: found"), Manager.QueryEditMergedSurfacePoint(P, Hit));
				AddInfo(FString::Printf(TEXT("dug at (%.0f, %.0f): the height %.1f, the made top %.1f, after the dig %.1f"), P.X, P.Y, Height, Top, Hit.Position.Z));
				TestEqual(TEXT("dug: one block lower"), Hit.Position.Z, Top - V);
				TestEqual(TEXT("dug: the generated rung as before"), Manager.GetGeneratedSurfacePoint(P).Z, Top);
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d loaded columns (%d lowered and %d raised by more than a chunk's height): not found %d, not the made top %d"), Asked, Lowered, Raised, NotFound, NotTop));
	TestTrue(TEXT("not vacuous: at least 200 loaded columns, 10 lowered and 10 raised by more than a chunk's height"), Asked >= 200 && Lowered >= 10 && Raised >= 10);
	TestEqual(TEXT("the edit-merged query finds the ground on every loaded column"), NotFound, 0);
	TestEqual(TEXT("it is the made top"), NotTop, 0);
	TestTrue(TEXT("a lowered column was dug"), bDug);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersBlockSwitchTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.BlockSwitch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersBlockSwitchTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;
	// The block relief world and the same world with no relief
	VoxelTesting::FTestChunkWorld W, Plain;
	W.Create(TEXT("VoxelReliefReadersBlockSwitch"));
	ConfigureBlockReliefPlane(W);
	W.StartManager();
	Plain.Create(TEXT("VoxelReliefReadersBlockSwitchPlain"));
	ConfigureBlockReliefPlane(Plain);
	Plain.Config->TerrainShapeConfiguration = nullptr;
	Plain.StartManager();
	{
		VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
		TestTrue(TEXT("the switch at 0: the generated rung reads the relief"), W.Manager->HasGeneratedRelief());
	}
	VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
	CheckOff(*this, TEXT("block relief world, the switch at 1"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Blocks, 505));
	FRandomStream Rng(606);
	int32 NotPlain = 0, SampleNotPlain = 0;
	for (int32 Index = 0; Index < 1000; ++Index)
	{
		// A position a float holds: SampleSurface takes its X and Y as floats
		const FVector P(static_cast<float>(Rng.FRandRange(-5000.0f, 5000.0f)), static_cast<float>(Rng.FRandRange(-5000.0f, 5000.0f)), 0.0);
		const FVector Expected = Plain.Manager->GetGeneratedSurfacePoint(P);
		NotPlain += W.Manager->GetGeneratedSurfacePoint(P) == Expected ? 0 : 1;
		FVoxelSurfaceSample Sample, PlainSample;
		W.Manager->QuerySurfacePoint(P, EVoxelSurfaceLayer::Generated, Sample);
		Plain.Manager->QuerySurfacePoint(P, EVoxelSurfaceLayer::Generated, PlainSample);
		SampleNotPlain += Sample.Position == Expected && PlainSample.Position == Expected && Sample.Normal == PlainSample.Normal ? 0 : 1;
	}
	TestEqual(TEXT("the surface is that of the world with no relief, bit for bit"), NotPlain, 0);
	TestEqual(TEXT("QuerySurfacePoint(Generated) is that of the world with no relief"), SampleNotPlain, 0);
	W.Stop();
	Plain.Stop();
	return true;
}

namespace VoxelReliefFarFieldTest
{
	using VoxelFarFieldTestRig::FRig;

	/** The far field's view distances (the rig's; no view is selected here) */
	constexpr double ViewDistance = 12000.0;
	constexpr double UnloadDistance = 14400.0;

	/** The default biomes (rooted; the caller removes them from the root) */
	UVoxelBiomeConfiguration* MakeBiomes()
	{
		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>();
		Biomes->AddToRoot();
		Biomes->InitializeDefaults();
		return Biomes;
	}

	/**
	 * The far field's plane: 32 voxels of 50 uu, heights +-800 (seed 9001), a sea at -3000 under the land, the biomes given.
	 * With Edit set, a terrain shape asset with the relief on at amplitude 300, wavelength 1000, 2 octaves, bias 0, the
	 * region mask and the slope weight off, a water margin of 800, then Edit's changes. Rooted (the rig releases it).
	 */
	UVoxelWorldConfiguration* MakePlaneConfig(UVoxelBiomeConfiguration* Biomes, TFunction<void(FVoxelRelief3DSettings&)> Edit,
		EMeshingMode Meshing = EMeshingMode::DualContouring)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = Meshing;
		Config->bUseGreedyMeshing = Meshing == EMeshingMode::Cubic;
		Config->WorldOrigin = FVector::ZeroVector;
		Config->ChunkSize = 32;
		Config->VoxelSize = 50.0f;
		Config->ViewDistance = 3000.0f;
		Config->HeightScale = 800.0f;
		Config->BaseHeight = 0.0f;
		Config->bEnableBiomes = Biomes != nullptr;
		Config->BiomeConfiguration = Biomes;
		Config->bEnableWaterLevel = true;
		Config->WaterLevel = -3000.0f;
		Config->NoiseParams.Seed = 9001;
		Config->NoiseParams.Frequency = 0.0004f;
		Config->NoiseParams.Octaves = 3;
		if (Edit)
		{
			UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(Config);
			FVoxelRelief3DSettings& S = Asset->Settings.Relief3D;
			S.bEnabled = true;
			S.Amplitude = 300.0f;
			S.Wavelength = 1000.0f;
			S.Octaves = 2;
			S.Bias = 0.0f;
			S.bRegionMask = false;
			S.bSlopeWeight = false;
			S.MinSlopeWeight = 0.5f;
			S.bSuppressUnderSea = false;
			S.WaterMargin = 800.0f;
			Edit(S);
			Config->TerrainShapeConfiguration = Asset;
		}
		return Config;
	}

	/** The chunk manager's far-field settings for a heightmap configuration (UVoxelChunkManager::RebuildFarField's form). */
	FVoxelFarFieldSettings MakeSettings(const UVoxelWorldConfiguration& Config, const IVoxelWorldMode& Mode)
	{
		FVoxelFarFieldSettings Settings;
		Settings.bHeightmap = true;
		Settings.GridOrigin = Config.WorldOrigin;
		Settings.ChunkWorldSize = Config.GetChunkWorldSize();
		Settings.VoxelSize = Config.VoxelSize;
		Settings.PatchQuads = 16;
		Settings.Sink = Config.VoxelSize;
		Settings.SeaMargin = 2.0 * Config.VoxelSize;
		Settings.RootChunks = 64;
		Settings.FarDistance = 150000.0;
		Settings.Bounds = Mode.GetWorldBounds();
		Settings.MinAltitude = Settings.Bounds.MinZ;
		Settings.MaxAltitude = Settings.Bounds.MaxZ;
		Settings.bSea = true;
		Settings.SeaZ = Config.WaterLevel;
		Settings.EdgeLevel = FVoxelFarFieldSettings::ComputeHeightmapEdgeLevel(Settings.RootChunks);
		Settings.ZoneGatherMax = 64.0 * Settings.ChunkWorldSize + 1.0;
		return Settings;
	}

	/** A rig (synchronous builds) over a heightmap configuration with MakeSettings */
	TUniquePtr<FRig> MakeRig(UVoxelWorldConfiguration* Config)
	{
		return MakeUnique<FRig>(Config,
			[](const UVoxelWorldConfiguration& InConfig, const IVoxelWorldMode& InMode, const FVoxelFarFieldSurface&) { return MakeSettings(InConfig, InMode); },
			ViewDistance, UnloadDistance);
	}

	/** The heightmap patch at a level holding an XY */
	FVoxelFarFieldPatchKey KeyAt(const FVoxelFarFieldSettings& Settings, int32 Level, const FVector2D& XY)
	{
		const double Cell = Settings.GetRootTileSize() / static_cast<double>(1ll << Level);
		return FVoxelFarFieldPatchKey(FVoxelFarFieldPatchKey::HeightmapFace, Level,
			FMath::FloorToInt32((XY.X - Settings.GridOrigin.X) / Cell), FMath::FloorToInt32((XY.Y - Settings.GridOrigin.Y) / Cell));
	}

	/** The patches the tests build: at the edge level and two and four levels coarser, about four sites */
	TArray<FVoxelFarFieldPatchKey> TestKeys(const FVoxelFarFieldSettings& Settings)
	{
		const FVector2D Sites[] = { FVector2D(1234.0, -2345.0), FVector2D(-21000.0, 17000.0), FVector2D(48000.0, 9000.0), FVector2D(-9000.0, -61000.0) };
		TArray<FVoxelFarFieldPatchKey> Keys;
		for (const FVector2D& Site : Sites)
		{
			for (const int32 Level : { Settings.EdgeLevel, Settings.EdgeLevel - 2, Settings.EdgeLevel - 4 })
			{
				Keys.Add(KeyAt(Settings, Level, Site));
			}
		}
		return Keys;
	}

	/** A surface vertex's grid indices on its patch (its XY rounded to the nearest grid point) */
	FIntPoint GridOf(const FVoxelFarFieldSettings& Settings, const FVoxelFarFieldPatchKey& Key, const FVector& World)
	{
		const FBox2D Box = Key.GetBox2D(Settings.GridOrigin, Settings.GetRootTileSize());
		const double Size = Box.GetSize().X;
		const int32 Q = Settings.PatchQuads;
		return FIntPoint(FMath::Clamp(FMath::RoundToInt32((World.X - Box.Min.X) / Size * Q), 0, Q),
			FMath::Clamp(FMath::RoundToInt32((World.Y - Box.Min.Y) / Size * Q), 0, Q));
	}

	/** The float tolerance of a patch's vertex positions (offsets of the patch's size; VoxelHeightmapFarFieldTests' CheckPatch) */
	double PatchTolerance(const FVoxelFarFieldSettings& Settings, const FVoxelFarFieldPatchKey& Key)
	{
		return 8.0 * FMath::Pow(2.0, -24.0) * Key.GetBox2D(Settings.GridOrigin, Settings.GetRootTileSize()).GetSize().X + 0.05;
	}

	/**
	 * The material generation writes on the relief's underside at a column (the CPU generator's biome path at the material
	 * depth VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS, the column's blend dithered at the surface voxel, the height rules at
	 * the surface's Z), from the biome snapshot; no water over the column (the test worlds' sea lies under their land).
	 */
	uint8 UndersideMaterial(const FVoxelFarFieldSurface& Surface, double X, double Y, float Height)
	{
		const FVoxelBiomeSnapshot& Biomes = Surface.Biomes;
		float Temperature = 0.0f, Moisture = 0.0f, Continentalness = 0.0f, Erosion = 0.0f;
		FVoxelSurfaceQuery::SampleHeightmapClimate(static_cast<float>(X), static_cast<float>(Y), Height, Surface.WorldSeed, Biomes,
			Temperature, Moisture, Continentalness, &Erosion);
		const FBiomeBlend Blend = Biomes.GetBiomeBlend(Temperature, Moisture, Continentalness, Erosion);
		const FVoxelBlendDitherKey Dither(FVoxelBiomeBlendDither::KeyAt(FVector(static_cast<float>(X), static_cast<float>(Y), Height), Surface.VoxelSize),
			Surface.WorldSeed);
		const uint8 Material = Biomes.GetBlendedMaterial(Blend, VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS, Dither);
		return Biomes.ApplyHeightMaterialRules(Material, Height, VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS);
	}

	/** @return Whether two mixes are equal in all of FVoxelSurfaceMaterialMix */
	bool SameMix(const FVoxelSurfaceMaterialMix& A, const FVoxelSurfaceMaterialMix& B)
	{
		return A.Materials[0] == B.Materials[0] && A.Materials[1] == B.Materials[1] && A.BiomeID == B.BiomeID
			&& FMemory::Memcmp(&A.Weight, &B.Weight, sizeof(float)) == 0;
	}

	/** @return Whether two arrays hold the same bytes */
	template<typename T>
	bool SameBytes(const TArray<T>& A, const TArray<T>& B)
	{
		return A.Num() == B.Num() && (A.Num() == 0 || FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(T)) == 0);
	}

	/** @return Whether two sections hold the same bytes in every array */
	bool SameSection(const FVoxelFarFieldSection& A, const FVoxelFarFieldSection& B)
	{
		return SameBytes(A.Positions, B.Positions) && SameBytes(A.Normals, B.Normals) && SameBytes(A.Tangents, B.Tangents)
			&& SameBytes(A.UV0, B.UV0) && SameBytes(A.UV1, B.UV1) && SameBytes(A.Colors, B.Colors) && SameBytes(A.Triangles, B.Triangles);
	}

	/**
	 * Every array and figure a built patch holds but its build time, bit for bit.
	 * @param A One patch
	 * @param B The other
	 * @param OutWhat The first thing that differs
	 * @return Whether they are the same
	 */
	bool SamePatch(const FVoxelFarFieldPatchMesh& A, const FVoxelFarFieldPatchMesh& B, FString& OutWhat)
	{
		auto SameDouble = [](double X, double Y) { return FMemory::Memcmp(&X, &Y, sizeof(double)) == 0; };
		auto SameFloat = [](float X, float Y) { return FMemory::Memcmp(&X, &Y, sizeof(float)) == 0; };
		struct FCheck
		{
			const TCHAR* Name;
			bool bSame;
		};
		const FCheck Checks[] = {
			{ TEXT("key"), A.Key == B.Key },
			{ TEXT("origin"), SameBytes(TArray<FVector>({ A.Origin }), TArray<FVector>({ B.Origin })) },
			{ TEXT("terrain"), SameSection(A.Terrain, B.Terrain) },
			{ TEXT("sea"), SameSection(A.Sea, B.Sea) },
			{ TEXT("surface vertices"), A.TerrainSurfaceVertices == B.TerrainSurfaceVertices },
			{ TEXT("error"), SameDouble(A.Error, B.Error) },
			{ TEXT("sea sag"), SameDouble(A.SeaSag, B.SeaSag) },
			{ TEXT("skirt depth"), SameDouble(A.SkirtDepth, B.SkirtDepth) },
			{ TEXT("altitudes"), SameFloat(A.MinAltitude, B.MinAltitude) && SameFloat(A.MaxAltitude, B.MaxAltitude) },
			{ TEXT("sea and land"), A.bHasSea == B.bHasSea && A.bHasLand == B.bHasLand },
			{ TEXT("bounds"), A.BoundsCenter == B.BoundsCenter && SameDouble(A.BoundsRadius, B.BoundsRadius) },
			{ TEXT("surface chunks"), A.SurfaceChunks == B.SurfaceChunks },
			{ TEXT("zones and lines"), A.ZoneCount == B.ZoneCount && A.LineCount == B.LineCount },
			{ TEXT("relief columns"), A.ReliefColumnSamples == B.ReliefColumnSamples },
		};
		for (const FCheck& Check : Checks)
		{
			if (!Check.bSame)
			{
				OutWhat = Check.Name;
				return false;
			}
		}
		return true;
	}

	/** What MakeLakeAndPad lays in a patch */
	struct FLakeAndPad
	{
		/** The pad, and the line when asked for */
		FVoxelConditioning Conditioning;
		/** The sea and the lake */
		FVoxelWaterLevels Water;
		/** The pad's centre and its core's radius */
		FVector2D PadCentre = FVector2D::ZeroVector;
		float PadCore = 0.0f;
		/** The lake's footprint */
		FBox2D LakeBox = FBox2D(ForceInit);
	};

	/**
	 * A pad (a flatten zone: core 0.15 of the patch's width, falloff 0.1, 40 over the height at its centre) at 0.3 of a
	 * patch, and a lake above the sea (cells of 50, 100 over the height at its middle, 400 deep) from 0.7 to 0.95 of it,
	 * as the patch's own conditioning and water would hold them; with bLine also a line along Y at 0.55 of the patch with a
	 * band of material 9.
	 * @param Rig The rig
	 * @param Key The patch
	 * @param bLine Whether to lay the line
	 * @return The pad, the lake and their gathers
	 */
	FLakeAndPad MakeLakeAndPad(const FRig& Rig, const FVoxelFarFieldPatchKey& Key, bool bLine)
	{
		FLakeAndPad Out;
		const FVector2D Min = Rig.Frame().SampleOf(Key, 0.0, 0.0).XY;
		const FVector2D Max = Rig.Frame().SampleOf(Key, 1.0, 1.0).XY;
		const FVector2D Size = Max - Min;
		auto HeightAt = [&Rig](const FVector2D& XY) { return Rig.Surface->SampleAltitude(FVoxelFarFieldSample::OfXY(XY), Rig.NoZones); };

		Out.PadCentre = Min + Size * 0.3;
		Out.PadCore = static_cast<float>(0.15 * Size.X);
		Out.Conditioning.Zones.Add(FVoxelConditioningZone(Out.PadCentre, Out.PadCore, static_cast<float>(0.1 * Size.X), HeightAt(Out.PadCentre) + 40.0f, 1.0f));

		const double Cell = 50.0;
		const FVector2D LakeMin = Min + Size * 0.7;
		const FIntPoint Cells(FMath::Max(1, FMath::RoundToInt32(0.25 * Size.X / Cell)), FMath::Max(1, FMath::RoundToInt32(0.25 * Size.Y / Cell)));
		Out.LakeBox = FBox2D(LakeMin, LakeMin + FVector2D(Cells) * Cell);
		const double Level = HeightAt(Out.LakeBox.GetCenter()) + 100.0;
		const FVoxelWaterFrame Frame = FVoxelWaterFrame::FromConfig(*Rig.Config);
		TArray<FVoxelWaterBody> Bodies;
		Bodies.Add(FVoxelWaterBody::MakeLake(21, Level, FVoxelWaterLake::Make(LakeMin, Cell, Cells, TBitArray<>(true, Cells.X * Cells.Y)), Frame, 400.0));
		Out.Water = FVoxelWaterLevels::Make(FVoxelSeaSurface::FromConfig(*Rig.Config), Frame, FVoxelWaterLevels::WholeWorld(), MoveTemp(Bodies));

		if (bLine)
		{
			FVoxelConditioningLineParams Params;
			Params.Id = 77;
			Params.FalloffWidth = static_cast<float>(0.05 * Size.X);
			Params.Surface.BandMaterialID = 9;
			const double LineX = Min.X + 0.55 * Size.X;
			for (int32 Index = -2; Index <= 12; ++Index)
			{
				const FVector2D XY(LineX, Min.Y + 0.1 * Index * Size.Y);
				Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(XY, 0.0), HeightAt(XY), static_cast<float>(0.04 * Size.X)));
			}
			Out.Conditioning.Lines.Add(FVoxelConditioningLine::Make(Params));
		}
		return Out;
	}
}

/**
 * D224 (a): a far-field vertex on a relief world stands at the relief's mean surface, the field's zero with the noise at 0
 * (the generated height plus its column's amplitude times the bias, divided by the pull over the height); with the
 * default bias of 0, at the height bit for bit.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldHeightTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.Height",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldHeightTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	// A bias of 0.5 and of -0.5 with a pull of 1.5, the slope weight on (floor 0.5): the vertex at the relief's mean surface,
	// the field's zero with the noise at 0: the height plus the amplitude times the bias, over the pull above the height
	constexpr float Pull = 1.5f;
	for (const float Bias : { 0.5f, -0.5f })
	{
		const FString Case = FString::Printf(TEXT("bias %g, pull %g"), Bias, Pull);
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, [Bias](FVoxelRelief3DSettings& S)
		{
			S.Bias = Bias;
			S.AboveHeightPull = Pull;
			S.bSlopeWeight = true;
		}));
		const FVoxelFarFieldSettings& Settings = Rig->Settings;
		const UVoxelWorldConfiguration& Config = *Rig->Config;
		TestNotNull(FString::Printf(TEXT("%s: the far field reads the relief"), *Case), Rig->Surface->GetFarFieldRelief());
		int32 Vertices = 0, Off = 0, WithRelief = 0;
		double Worst = 0.0, LargestBiasTerm = 0.0, Tolerance = 0.0;
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Settings))
		{
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Settings, *Rig->Surface, Rig->NoZones, Key, Mesh);
			const double PatchTol = PatchTolerance(Settings, Key);
			Tolerance = FMath::Max(Tolerance, PatchTol);
			for (int32 V = 0; V < Mesh.TerrainSurfaceVertices; ++V)
			{
				const FVector World = Mesh.Origin + FVector(Mesh.Terrain.Positions[V]);
				const FIntPoint IJ = GridOf(Settings, Key, World);
				const FVoxelFarFieldSample Sample = Rig->Frame().SampleOf(Key, static_cast<double>(IJ.X) / Settings.PatchQuads,
					static_cast<double>(IJ.Y) / Settings.PatchQuads);
				float Height = 0.0f;
				const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Rig->Mode, Sample.XY.X, Sample.XY.Y, Config.VoxelSize,
					Config.NoiseParams, &Rig->NoZones, Rig->Surface->Water, &Height);
				// Written out here, not through the helper: over the height the field's vertical term is pulled
				const double BiasTerm = static_cast<double>(Amplitude) * Bias / (Bias > 0.0f ? Pull : 1.0f);
				const double Expected = static_cast<double>(Height) + BiasTerm - Settings.Sink;
				const double Gap = FMath::Abs(World.Z - Expected);
				++Vertices;
				WithRelief += Amplitude > 0.0f ? 1 : 0;
				LargestBiasTerm = FMath::Max(LargestBiasTerm, FMath::Abs(BiasTerm));
				Worst = FMath::Max(Worst, Gap);
				Off += Gap > PatchTol ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %d surface vertices, %d with the relief, largest bias term %.1f uu, worst gap %.4f uu (tolerance up to %.3f), %d off"),
			*Case, Vertices, WithRelief, LargestBiasTerm, Worst, Tolerance, Off));
		TestTrue(FString::Printf(TEXT("%s: vertices checked"), *Case), Vertices > 1000);
		TestTrue(FString::Printf(TEXT("%s: columns with the relief among them"), *Case), WithRelief > Vertices / 4);
		TestTrue(FString::Printf(TEXT("%s: the bias term is past the tolerance (non-vacuous)"), *Case), LargestBiasTerm > 10.0 * Tolerance);
		TestEqual(FString::Printf(TEXT("%s: every surface vertex at the relief's mean surface (the field's zero at noise 0), less the sink"), *Case), Off, 0);
	}

	// The default bias of 0 (the share set to 0.5, so the far field reads the relief): the height, bit for bit
	{
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, [](FVoxelRelief3DSettings& S) { S.bSlopeWeight = true; S.FarFieldRockShare = 0.5f; }));
		const FVoxelFarFieldSettings& Settings = Rig->Settings;
		TestNotNull(TEXT("bias 0: the far field reads the relief (its rock share)"), Rig->Surface->GetFarFieldRelief());
		int32 Vertices = 0, NotHeight = 0;
		FString First;
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Settings))
		{
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Settings, *Rig->Surface, Rig->NoZones, Key, Mesh);
			for (int32 V = 0; V < Mesh.TerrainSurfaceVertices; ++V)
			{
				const FVector World = Mesh.Origin + FVector(Mesh.Terrain.Positions[V]);
				const FIntPoint IJ = GridOf(Settings, Key, World);
				const FVoxelFarFieldSample Sample = Rig->Frame().SampleOf(Key, static_cast<double>(IJ.X) / Settings.PatchQuads,
					static_cast<double>(IJ.Y) / Settings.PatchQuads);
				// The position BuildPatch stores for the height: the drawn point less the patch's origin, as a float vector
				const FVector3f Expected(Rig->Frame().PointAt(Sample, Rig->Surface->SampleAltitude(Sample, Rig->NoZones), Settings.Sink) - Mesh.Origin);
				++Vertices;
				if (FMemory::Memcmp(&Expected.Z, &Mesh.Terrain.Positions[V].Z, sizeof(float)) != 0)
				{
					++NotHeight;
					if (First.IsEmpty())
					{
						First = FString::Printf(TEXT("%s vertex %d: Z %.9g, the height's %.9g"), *Key.ToString(), V, Mesh.Terrain.Positions[V].Z, Expected.Z);
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("bias 0: %d surface vertices, %d off the height"), Vertices, NotHeight));
		TestTrue(TEXT("bias 0: vertices checked"), Vertices > 1000);
		TestEqual(FString::Printf(TEXT("bias 0: every surface vertex at the height, bit for bit (first: %s)"), *First), NotHeight, 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D224 (a): where the relief is strong the far field's material mix carries the rock generation writes on its underside,
 * FarFieldRockShare at the full amplitude and in proportion below it; a column of amplitude 0 keeps the height's mix.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldRockTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.RockWhereStrong",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldRockTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();

	/** What one world's vertices showed */
	struct FRockCounts
	{
		int32 Vertices = 0;
		int32 AmplitudeNotColumn = 0;
		int32 Full = 0;
		int32 Zero = 0;
		int32 Between = 0;
		int32 SingleRock = 0;
		int32 Wrong = 0;
		FString First;
	};
	// Every vertex of the test patches: its amplitude against the column's (GetReliefColumnAmplitude), its mix against the
	// height's mix with the rock placed by the rule
	auto CheckWorld = [this](const FRig& Rig, FRockCounts& C)
	{
		const FVoxelFarFieldSettings& Settings = Rig.Settings;
		const UVoxelWorldConfiguration& Config = *Rig.Config;
		const FVoxelFarFieldSurface& Surface = *Rig.Surface;
		const FVoxelRelief3DParams* Relief = Surface.GetFarFieldRelief();
		if (!TestNotNull(TEXT("the far field reads the relief"), Relief))
		{
			return;
		}
		const int32 Q = Settings.PatchQuads;
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Settings))
		{
			for (int32 J = 0; J <= Q; ++J)
			{
				for (int32 I = 0; I <= Q; ++I)
				{
					const FVoxelFarFieldSample Sample = Rig.Frame().SampleOf(Key, static_cast<double>(I) / Q, static_cast<double>(J) / Q);
					float Continentalness = 0.0f, Amplitude = -1.0f;
					const float Altitude = Surface.SampleTerrainAltitude(Sample, Rig.NoZones, nullptr, &Continentalness, &Amplitude);
					float Height = 0.0f;
					const float Column = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Rig.Mode, Sample.XY.X, Sample.XY.Y, Config.VoxelSize,
						Config.NoiseParams, &Rig.NoZones, Surface.Water, &Height);
					++C.Vertices;
					C.AmplitudeNotColumn += FMemory::Memcmp(&Amplitude, &Column, sizeof(float)) != 0 ? 1 : 0;
					const FVoxelSurfaceMaterialMix Mix = Surface.SampleTerrainMaterialMix(Sample, Altitude, Continentalness, Amplitude, &Rig.NoZones);
					const FVoxelSurfaceMaterialMix Base = Surface.SampleMaterialMix(Sample, Height, 0.0f, &Rig.NoZones);
					FVoxelSurfaceMaterialMix Expected = Base;
					if (Column <= 0.0f)
					{
						++C.Zero;
					}
					else
					{
						C.Full += Column == Relief->Amplitude ? 1 : 0;
						C.Between += Column < Relief->Amplitude ? 1 : 0;
						const float RockWeight = Relief->FarFieldRockShare * FMath::Min(Column / Relief->Amplitude, 1.0f);
						const uint8 Rock = UndersideMaterial(Surface, Sample.XY.X, Sample.XY.Y, Height);
						if (Rock != Base.Materials[0] && (Base.Materials[1] == Base.Materials[0] || RockWeight > Base.Weight))
						{
							C.SingleRock += Base.Materials[1] == Base.Materials[0] && Column == Relief->Amplitude ? 1 : 0;
							Expected.Materials[1] = Rock;
							Expected.Weight = RockWeight;
						}
					}
					if (!SameMix(Mix, Expected))
					{
						++C.Wrong;
						if (C.First.IsEmpty())
						{
							C.First = FString::Printf(TEXT("(%.0f, %.0f) amplitude %.3f: mix %d/%d w %.4f, expected %d/%d w %.4f (height's %d/%d w %.4f)"),
								Sample.XY.X, Sample.XY.Y, Column, Mix.Materials[0], Mix.Materials[1], Mix.Weight, Expected.Materials[0], Expected.Materials[1],
								Expected.Weight, Base.Materials[0], Base.Materials[1], Base.Weight);
						}
					}
				}
			}
		}
	};

	// Every column at the full amplitude (the region mask and the slope weight off, no water, no conditioning)
	{
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, [](FVoxelRelief3DSettings& S) { S.FarFieldRockShare = 0.5f; }));
		FRockCounts C;
		CheckWorld(*Rig, C);
		AddInfo(FString::Printf(TEXT("full amplitude: %d vertices, %d at the full amplitude, %d with one material and the rock in second place at the share, %d wrong (first: %s)"),
			C.Vertices, C.Full, C.SingleRock, C.Wrong, *C.First));
		TestEqual(TEXT("full amplitude: each vertex's amplitude is its column's (GetReliefColumnAmplitude)"), C.AmplitudeNotColumn, 0);
		TestEqual(TEXT("full amplitude: every column at the relief's amplitude"), C.Full, C.Vertices);
		TestTrue(TEXT("full amplitude: vertices of one material taking the rock (non-vacuous)"), C.SingleRock >= 100);
		TestEqual(FString::Printf(TEXT("full amplitude: every mix carries the rock by the rule (first: %s)"), *C.First), C.Wrong, 0);

		// A built patch carries the rock as a quad's second material, and computed the columns' amplitudes
		const FVoxelFarFieldSettings& Settings = Rig->Settings;
		int32 RockVertices = 0, ReliefColumns = 0;
		TSet<uint8> Rocks;
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Settings))
		{
			const FVoxelFarFieldSample Centre = Rig->Frame().SampleOf(Key, 0.5, 0.5);
			Rocks.Add(UndersideMaterial(*Rig->Surface, Centre.XY.X, Centre.XY.Y, Rig->Surface->SampleAltitude(Centre, Rig->NoZones)));
		}
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Settings))
		{
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Settings, *Rig->Surface, Rig->NoZones, Key, Mesh);
			ReliefColumns += Mesh.ReliefColumnSamples;
			for (int32 V = 0; V < Mesh.TerrainSurfaceVertices; ++V)
			{
				const FColor& Colour = Mesh.Terrain.Colors[V];
				RockVertices += Rocks.Contains(Colour.R) && Colour.A < 255 && static_cast<uint8>(Mesh.Terrain.UV1[V].X) != Colour.R ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("full amplitude: built patches hold %d vertices blending to the rock, %d column amplitudes computed"), RockVertices, ReliefColumns));
		TestTrue(TEXT("full amplitude: the built patches blend to the rock"), RockVertices > 100);
		TestTrue(TEXT("full amplitude: the built patches computed the columns' amplitudes"), ReliefColumns > 0);
	}

	// The region mask on (wavelength 6,000) and the slope weight on (floor 0.5): columns of amplitude 0 and between
	{
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, [](FVoxelRelief3DSettings& S)
		{
			S.bRegionMask = true;
			S.MaskWavelength = 6000.0f;
			S.bSlopeWeight = true;
			S.FarFieldRockShare = 0.5f;
		}));
		FRockCounts C;
		CheckWorld(*Rig, C);
		AddInfo(FString::Printf(TEXT("mask and slope weight: %d vertices, %d at amplitude 0, %d between 0 and the full amplitude, %d at it, %d wrong (first: %s)"),
			C.Vertices, C.Zero, C.Between, C.Full, C.Wrong, *C.First));
		TestEqual(TEXT("mask and slope weight: each vertex's amplitude is its column's (GetReliefColumnAmplitude)"), C.AmplitudeNotColumn, 0);
		TestTrue(TEXT("mask and slope weight: columns of amplitude 0 (non-vacuous)"), C.Zero >= 50);
		TestTrue(TEXT("mask and slope weight: columns between 0 and the full amplitude (non-vacuous)"), C.Between >= 50);
		TestEqual(FString::Printf(TEXT("mask and slope weight: at amplitude 0 the height's mix bit for bit, between it the share in proportion (first: %s)"), *C.First),
			C.Wrong, 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D435: a block world's far-field vertex stands on the made top where the patch's vertices resolve the relief, and on the
 * height's block top beyond.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldBlockTopTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.BlockTop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldBlockTopTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	VoxelTesting::FScopedCVar Switch(VoxelReliefReadersTest::ReadersOnHeightCVar, 0);
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	const auto MakeBlocks = [Biomes](TFunction<void(FVoxelRelief3DSettings&)> Edit)
	{
		UVoxelWorldConfiguration* Config = MakePlaneConfig(Biomes, MoveTemp(Edit), EMeshingMode::Cubic);
		Config->WorldOrigin = FVector(1234.5, -543.25, 37.5);
		return MakeRig(Config);
	};
	TUniquePtr<FRig> Plain = MakeBlocks(nullptr);
	const auto KeysOf = [](const FVoxelFarFieldSettings& Settings)
	{
		TArray<FVoxelFarFieldPatchKey> Keys = TestKeys(Settings);
		Keys.Add(KeyAt(Settings, Settings.EdgeLevel - 1, FVector2D(1234.0, -2345.0)));
		Keys.Add(KeyAt(Settings, Settings.EdgeLevel - 1, FVector2D(-21000.0, 17000.0)));
		return Keys;
	};
	struct FCase
	{
		const TCHAR* Name;
		float Bias;
		float Share;
	};
	for (const FCase& Case : { FCase{ TEXT("the defaults"), 0.0f, 0.0f }, FCase{ TEXT("bias 0.5, rock share 0.5"), 0.5f, 0.5f } })
	{
		TUniquePtr<FRig> Rig = MakeBlocks([&Case](FVoxelRelief3DSettings& S) { S.Bias = Case.Bias; S.FarFieldRockShare = Case.Share; });
		const FVoxelFarFieldSettings& Settings = Rig->Settings;
		const UVoxelWorldConfiguration& Config = *Rig->Config;
		const FVoxelRelief3DParams* Relief = Rig->Mode->GetRelief3D();
		if (!TestNotNull(FString::Printf(TEXT("%s: the block world has the relief"), Case.Name), Relief))
		{
			break;
		}
		int32 Vertices[2] = { 0, 0 }, Off[2] = { 0, 0 }, TopNotHeight[2] = { 0, 0 }, Rock[2] = { 0, 0 };
		int32 Patches[2] = { 0, 0 }, ShallowSkirts = 0, OffDiffer = 0, ShallowFine = 0, FineChecked = 0;
		FString First, FirstOff, FineSkirts;
		for (const FVoxelFarFieldPatchKey& Key : KeysOf(Settings))
		{
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Settings, *Rig->Surface, Rig->NoZones, Key, Mesh);
			const double Spacing = Settings.GetPatchArc(Key.Level) / Settings.PatchQuads;
			const int32 Kind = Spacing <= 0.25 * 1000.0 ? 1 : 0; // a quarter of the wavelength
			const double Tolerance = PatchTolerance(Settings, Key);
			double WorstEdgeGap = 0.0;
			++Patches[Kind];
			for (int32 V = 0; V < Mesh.TerrainSurfaceVertices; ++V)
			{
				const FVector World = Mesh.Origin + FVector(Mesh.Terrain.Positions[V]);
				const FIntPoint IJ = GridOf(Settings, Key, World);
				const FVoxelFarFieldSample Sample = Rig->Frame().SampleOf(Key, static_cast<double>(IJ.X) / Settings.PatchQuads,
					static_cast<double>(IJ.Y) / Settings.PatchQuads);
				const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefBlockTop(*Rig->Mode, Sample.XY.X, Sample.XY.Y, Config.VoxelSize,
					Config.NoiseParams, &Rig->NoZones, Rig->Surface->Water, Config.WorldOrigin.X, Config.WorldOrigin.Y, Config.WorldOrigin.Z);
				// Beyond the resolution: the block top of the height, moved by the bias as on a smooth world (over the height, pulled)
				const float Mean = Case.Bias > 0.0f ? Top.Height + Top.Amplitude * Case.Bias / Relief->AboveHeightPull : Top.Height;
				const double MeanTop = FVoxelBlockSurface::BlockTopForHeight(Mean, Config.WorldOrigin.Z, Config.VoxelSize);
				const double Expected = (Kind ? static_cast<double>(Top.Z) : MeanTop) - Settings.Sink;
				++Vertices[Kind];
				TopNotHeight[Kind] += static_cast<double>(Top.Z) != MeanTop ? 1 : 0;
				if (FMath::Abs(World.Z - Expected) > Tolerance)
				{
					++Off[Kind];
					if (First.IsEmpty())
					{
						First = FString::Printf(TEXT("%s vertex %d at Z %.2f, expected %.2f (made top %.2f, mean top %.2f)"), *Key.ToString(), V, World.Z,
							Expected, Top.Z, MeanTop);
					}
				}
				if (IJ.X == 0 || IJ.Y == 0 || IJ.X == Settings.PatchQuads || IJ.Y == Settings.PatchQuads)
				{
					WorstEdgeGap = FMath::Max(WorstEdgeGap, FMath::Abs(static_cast<double>(Top.Z) - MeanTop));
				}
				const uint8 Underside = UndersideMaterial(*Rig->Surface, Sample.XY.X, Sample.XY.Y, static_cast<float>(Expected + Settings.Sink));
				const FColor& Colour = Mesh.Terrain.Colors[V];
				Rock[Kind] += Colour.R == Underside && Colour.A < 255 ? 1 : 0;
			}
			// These patches (spacings 100, 200 and 400, with 3 skirt levels) have neighbours of the other kind
			if (Spacing < 500.0 && Mesh.SkirtDepth < WorstEdgeGap)
			{
				++ShallowSkirts;
			}

			// A finer neighbour on the made top: its surface between this patch's edge vertices, at the finest it may be
			const int32 Fine = 1 << Settings.SkirtLevels;
			if (Spacing / Fine <= 0.25 * 1000.0)
			{
				const FVoxelFarFieldFrame Frame = Rig->Frame();
				const int32 Q = Settings.PatchQuads;
				const auto DrawnZ = [&](double FU, double FV, double AtSpacing)
				{
					return static_cast<double>(Rig->Surface->SampleTerrainAltitude(Frame.SampleOf(Key, FU, FV), Rig->NoZones, nullptr, nullptr, nullptr, AtSpacing));
				};
				double WorstFine = 0.0;
				for (int32 Edge = 0; Edge < 4; ++Edge)
				{
					const auto At = [&](double Along, double AtSpacing)
					{
						const double Across = Edge & 1 ? 1.0 : 0.0;
						return Edge < 2 ? DrawnZ(Along, Across, AtSpacing) : DrawnZ(Across, Along, AtSpacing);
					};
					for (int32 K = 0; K < Q; ++K)
					{
						const double A = At(static_cast<double>(K) / Q, Spacing), B = At(static_cast<double>(K + 1) / Q, Spacing);
						for (int32 S = 1; S < Fine; ++S)
						{
							const double T = static_cast<double>(S) / Fine;
							WorstFine = FMath::Max(WorstFine, FMath::Abs(At((K + T) / Q, Spacing / Fine) - FMath::Lerp(A, B, T)));
						}
					}
				}
				FineSkirts += FString::Printf(TEXT("; spacing %.0f: %.0f under a gap of %.0f"), Spacing, Mesh.SkirtDepth, WorstFine);
				ShallowFine += Mesh.SkirtDepth < WorstFine ? 1 : 0;
				++FineChecked;
			}

			// The switch: the block world with no relief
			FVoxelFarFieldPatchMesh MeshOff, MeshPlain;
			{
				VoxelTesting::FScopedCVar OnHeight(VoxelReliefReadersTest::ReadersOnHeightCVar, 1);
				FVoxelFarField::BuildPatch(Settings, *Rig->Surface, Rig->NoZones, Key, MeshOff);
			}
			FVoxelFarField::BuildPatch(Plain->Settings, *Plain->Surface, Plain->NoZones, Key, MeshPlain);
			FString What;
			if (!SamePatch(MeshOff, MeshPlain, What))
			{
				++OffDiffer;
				FirstOff = FirstOff.IsEmpty() ? FString::Printf(TEXT("%s: %s"), *Key.ToString(), *What) : FirstOff;
			}
		}
		for (int32 Kind = 0; Kind < 2; ++Kind)
		{
			const TCHAR* Name = Kind ? TEXT("a patch that resolves the relief") : TEXT("a patch that does not");
			AddInfo(FString::Printf(TEXT("%s, %s: %d patches, %d vertices, %d where the made top is not the mean surface's block top, %d off, %d with the rock"),
				Case.Name, Name, Patches[Kind], Vertices[Kind], TopNotHeight[Kind], Off[Kind], Rock[Kind]));
			TestTrue(FString::Printf(TEXT("%s, %s: the two tops differ at vertices (non-vacuous)"), Case.Name, Name), TopNotHeight[Kind] >= 200);
			TestEqual(FString::Printf(TEXT("%s, %s: every vertex on the %s (first off: %s)"), Case.Name, Name,
				Kind ? TEXT("made top") : TEXT("mean surface's block top"), *First), Off[Kind], 0);
			if (Case.Share > 0.0f)
			{
				TestTrue(FString::Printf(TEXT("%s, %s: it carries the rock"), Case.Name, Name), Rock[Kind] >= 200);
			}
		}
		TestEqual(FString::Printf(TEXT("%s: a skirt reaches a neighbour's surface of the other kind (patches whose skirt does not)"), Case.Name), ShallowSkirts, 0);
		AddInfo(FString::Printf(TEXT("%s: skirts%s"), Case.Name, *FineSkirts));
		TestTrue(FString::Printf(TEXT("%s: patches with a finer neighbour on the made top (%d)"), Case.Name, FineChecked), FineChecked >= 4);
		TestEqual(FString::Printf(TEXT("%s: a skirt reaches the made top between its edge's vertices (patches whose skirt does not)"), Case.Name), ShallowFine, 0);
		TestEqual(FString::Printf(TEXT("%s: with voxel.Relief.ReadersOnHeight 1 every patch is the plain block world's, bit for bit (first: %s)"),
			Case.Name, *FirstOff), OffDiffer, 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D435: an edge patch on the made top waits for every chunk the ground under it is in: the chunk of the made top of every
 * voxel column of the patch, also where a top between two vertices stands far over or under both, is one of its
 * SurfaceChunks; and every chunk it waits for is one the voxel window loads (the column's surface range with the relief in
 * it, and the window's slack of a chunk and a half), or the patch would never hide.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldBlockHidesTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.BlockHides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldBlockHidesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	VoxelTesting::FScopedCVar Switch(VoxelReliefReadersTest::ReadersOnHeightCVar, 0);
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	const auto MakeBlocks = [Biomes](TFunction<void(FVoxelRelief3DSettings&)> Edit)
	{
		UVoxelWorldConfiguration* Config = MakePlaneConfig(Biomes, MoveTemp(Edit), EMeshingMode::Cubic);
		Config->WorldOrigin = FVector(1234.5, -543.25, 37.5);
		return MakeRig(Config);
	};
	TUniquePtr<FRig> Plain = MakeBlocks(nullptr);
	for (const float Bias : { 0.0f, 0.5f })
	{
		TUniquePtr<FRig> Rig = MakeBlocks([Bias](FVoxelRelief3DSettings& S) { S.Amplitude = 1500.0f; S.Wavelength = 800.0f; S.Bias = Bias; });
		const FVoxelFarFieldSettings& Settings = Rig->Settings;
		const UVoxelWorldConfiguration& Config = *Rig->Config;
		int32 Patches = 0, Columns = 0, NotWaited = 0, NotLoaded = 0, Between = 0, WaitedOn = 0, WaitedPlain = 0;
		FString First;
		for (const FVector2D& Site : { FVector2D(1234.0, -2345.0), FVector2D(-21000.0, 17000.0) })
		{
			const FVoxelFarFieldPatchKey Middle = KeyAt(Settings, Settings.EdgeLevel, Site);
			for (int32 DY = -5; DY <= 5; ++DY)
			{
				for (int32 DX = -5; DX <= 5; ++DX)
				{
					const FVoxelFarFieldPatchKey Key(Middle.Face, Middle.Level, Middle.X + DX, Middle.Y + DY);
					FVoxelFarFieldPatchMesh Mesh, PlainMesh;
					FVoxelFarField::BuildPatch(Settings, *Rig->Surface, Rig->NoZones, Key, Mesh);
					FVoxelFarField::BuildPatch(Plain->Settings, *Plain->Surface, Plain->NoZones, Key, PlainMesh);
					++Patches;
					WaitedOn += Mesh.SurfaceChunks.Num();
					WaitedPlain += PlainMesh.SurfaceChunks.Num();
					const TSet<FIntVector> Waited(Mesh.SurfaceChunks);
					const FVector2D Min = Key.GetBox2D(Settings.GridOrigin, Settings.GetRootTileSize()).Min;
					for (int32 J = 0; J < Config.ChunkSize; ++J)
					{
						for (int32 I = 0; I < Config.ChunkSize; ++I)
						{
							const FVector2D P = Min + FVector2D((I + 0.5) * Config.VoxelSize, (J + 0.5) * Config.VoxelSize);
							const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefBlockTop(*Rig->Mode, P.X, P.Y, Config.VoxelSize, Config.NoiseParams,
								&Rig->NoZones, Rig->Surface->Water, Config.WorldOrigin.X, Config.WorldOrigin.Y, Config.WorldOrigin.Z);
							// The top block's own chunk, whose mesh draws its top face
							const FIntVector Chunk = Rig->ChunkOf(FVector(P, static_cast<double>(Top.Z) - 0.5 * Config.VoxelSize));
							++Columns;
							Between += I % 2 || J % 2 ? 1 : 0;
							if (!Waited.Contains(Chunk))
							{
								++NotWaited;
								if (First.IsEmpty())
								{
									First = FString::Printf(TEXT("%s: the made top %.0f at (%.0f, %.0f) lies in chunk %s"), *Key.ToString(), Top.Z, P.X, P.Y, *Chunk.ToString());
								}
							}
						}
					}
					for (const FIntVector& Chunk : Mesh.SurfaceChunks)
					{
						const double Size = Settings.ChunkWorldSize;
						const FVector2D Low(Config.WorldOrigin.X + Chunk.X * Size, Config.WorldOrigin.Y + Chunk.Y * Size);
						const auto Range = Rig->Mode->GetSurfaceRange(Low, Low + FVector2D(Size, Size), Config.NoiseParams);
						const double Bottom = Config.WorldOrigin.Z + Chunk.Z * Size;
						NotLoaded += Bottom + Size < Range.Min - 1.5 * Size || Bottom > Range.Max + 1.5 * Size ? 1 : 0;
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("bias %.1f: %d edge patches, %d columns (%d between the vertices), %d whose top's chunk the patch does not wait for; %.2f chunks a patch, %.2f with no relief; %d chunks the window does not load"),
			Bias, Patches, Columns, Between, NotWaited, static_cast<double>(WaitedOn) / Patches, static_cast<double>(WaitedPlain) / Patches, NotLoaded));
		TestEqual(FString::Printf(TEXT("bias %.1f: a patch waits for the chunk of every made top under it (columns it does not; first: %s)"), Bias, *First), NotWaited, 0);
		TestEqual(FString::Printf(TEXT("bias %.1f: every chunk a patch waits for is one the window loads"), Bias), NotLoaded, 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D435: SampleTerrainAltitude gives the column's height on every path, whatever the switch, the spacing and the relief.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldOneDecisionTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.OneDecision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldOneDecisionTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	int32 Asked = 0, NotWritten = 0, Far = 0;
	for (const EMeshingMode Meshing : { EMeshingMode::Cubic, EMeshingMode::DualContouring })
	{
		for (const float Share : { -1.0f, 0.0f, 0.5f }) // -1: no relief
		{
			TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, Share < 0.0f ? TFunction<void(FVoxelRelief3DSettings&)>()
				: [Share](FVoxelRelief3DSettings& S) { S.FarFieldRockShare = Share; }, Meshing));
			for (const int32 OnHeight : { 0, 1 })
			{
				VoxelTesting::FScopedCVar Switch(VoxelReliefReadersTest::ReadersOnHeightCVar, OnHeight);
				for (const double Spacing : { 100.0, 1600.0 })
				{
					for (int32 Index = 0; Index < 16; ++Index)
					{
						const FVoxelFarFieldSample Sample = FVoxelFarFieldSample::OfXY(FVector2D(1000.0 + 350.0 * Index, -700.0 * Index));
						float Amplitude = 0.0f;
						float Height = TNumericLimits<float>::Max();
						Rig->Surface->SampleTerrainAltitude(Sample, Rig->NoZones, nullptr, nullptr, &Amplitude, Spacing, &Height);
						++Asked;
						NotWritten += Height == TNumericLimits<float>::Max() ? 1 : 0;
						Far += FMath::Abs(Height - Rig->Surface->SampleAltitude(Sample, Rig->NoZones)) > Rig->Config->VoxelSize ? 1 : 0;
					}
				}
			}
		}
	}
	TestTrue(TEXT("samples were asked"), Asked == 16 * 24);
	TestEqual(FString::Printf(TEXT("the column's height is written on every path (of %d samples)"), Asked), NotWritten, 0);
	TestEqual(TEXT("and is the height, to a block"), Far, 0);
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D435: a body of water or a zone added beside a built patch of a block relief world rebuilds the patch, whose relief it
 * weakens as far as the water margin.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldBlockInvalidateTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.BlockInvalidate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldBlockInvalidateTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	VoxelTesting::FScopedCVar Switch(VoxelReliefReadersTest::ReadersOnHeightCVar, 0);
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	for (const bool bRelief : { true, false })
	{
		const TCHAR* Case = bRelief ? TEXT("with the relief") : TEXT("with no relief");
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, bRelief ? TFunction<void(FVoxelRelief3DSettings&)>([](FVoxelRelief3DSettings&) {}) : nullptr,
			EMeshingMode::Cubic));
		const FVector2D Site(1234.0, -2345.0);
		FVoxelFarFieldSample At;
		At.XY = Site;
		const FVoxelFarFieldView View = Rig->MakeView(Rig->SurfacePoint(At) + FVector(0.0, 0.0, 300.0));
		const auto NoChunk = [](const FIntVector&) { return false; };
		TestTrue(FString::Printf(TEXT("%s: the far field settles"), Case), Rig->Converge(View, NoChunk) > 0);
		TMap<uint64, uint32> Serials;
		Rig->FarField.ForEachPatch([&Serials](const FVoxelFarField::FPatchState& Patch)
		{
			if (Patch.bBuilt)
			{
				Serials.Add(Patch.Key.Pack(), Patch.BuildSerial);
			}
		});
		// Half a voxel inside the +X edge of an edge patch, so the patch beside it lies in the margin (800) alone
		FVoxelFarFieldRegion Region;
		const FBox2D Here = KeyAt(Rig->Settings, Rig->Settings.EdgeLevel, Site).GetBox2D(Rig->Settings.GridOrigin, Rig->Settings.GetRootTileSize());
		const FVector2D Spot(Here.Max.X - 0.5 * Rig->Settings.VoxelSize, Here.GetCenter().Y);
		Region.Box = FBox2D(Spot - FVector2D(10.0), Spot + FVector2D(10.0));
		Rig->FarField.InvalidateRegion(Region);
		TestTrue(FString::Printf(TEXT("%s: it settles again"), Case), Rig->Converge(View, NoChunk) > 0);
		const FVoxelFarFieldFrame Frame = Rig->Frame();
		int32 Rebuilt = 0, Beside = 0, BesideRebuilt = 0, FarRebuilt = 0;
		Rig->FarField.ForEachPatch([&](const FVoxelFarField::FPatchState& Patch)
		{
			const uint32* Serial = Serials.Find(Patch.Key.Pack());
			if (!Serial || !Patch.bBuilt || !Frame.TakesZones(Patch))
			{
				return;
			}
			const double Line = Frame.LeastLineHalfWidth(Patch.Key.Level);
			const bool bRebuilt = Patch.BuildSerial != *Serial;
			if (Frame.Intersects(Patch, Frame.GrownBy(Region, Line)))
			{
				Rebuilt += bRebuilt ? 1 : 0;
			}
			else if (Frame.Intersects(Patch, Frame.GrownBy(Region, 800.0)))
			{
				++Beside;
				BesideRebuilt += bRebuilt ? 1 : 0;
			}
			else if (!Frame.Intersects(Patch, Frame.GrownBy(Region, Line + 800.0)))
			{
				FarRebuilt += bRebuilt ? 1 : 0;
			}
		});
		AddInfo(FString::Printf(TEXT("%s: %d patches at the region rebuilt; of %d within the water margin alone %d; %d beyond"), Case, Rebuilt, Beside, BesideRebuilt, FarRebuilt));
		TestTrue(FString::Printf(TEXT("%s: the patches at the region rebuild"), Case), Rebuilt > 0);
		TestTrue(FString::Printf(TEXT("%s: patches lie within the margin alone"), Case), Beside > 0);
		TestEqual(FString::Printf(TEXT("%s: those rebuild with the relief alone"), Case), BesideRebuilt, bRelief ? Beside : 0);
		TestEqual(FString::Printf(TEXT("%s: none beyond"), Case), FarRebuilt, 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D224 (a), off is free: a world whose far field reads no relief (none, a block world without it, a planet, a smooth relief with no share and
 * no bias) builds its patches as before, computing no column amplitude.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldOffIsFreeTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.OffIsFree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldOffIsFreeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();

	// The terrain samples against SampleAltitude's and SampleMaterialMix's at a list of samples, bit for bit
	auto CheckSamples = [this](const TCHAR* Case, const FVoxelFarFieldSurface& Surface, const TArray<FVoxelFarFieldSample>& Samples)
	{
		const FVoxelConditioning NoZones;
		int32 AltitudeOff = 0, MixOff = 0, AmplitudeOff = 0;
		for (const FVoxelFarFieldSample& Sample : Samples)
		{
			float ContA = 0.0f, ContB = 0.0f, Amplitude = -1.0f;
			const float A = Surface.SampleAltitude(Sample, NoZones, &ContA);
			const float B = Surface.SampleTerrainAltitude(Sample, NoZones, nullptr, &ContB, &Amplitude);
			AltitudeOff += FMemory::Memcmp(&A, &B, sizeof(float)) != 0 || FMemory::Memcmp(&ContA, &ContB, sizeof(float)) != 0 ? 1 : 0;
			AmplitudeOff += Amplitude != 0.0f ? 1 : 0;
			MixOff += SameMix(Surface.SampleMaterialMix(Sample, A, ContA, &NoZones), Surface.SampleTerrainMaterialMix(Sample, B, ContB, Amplitude, &NoZones)) ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("%s: %d samples, %d altitudes off, %d mixes off, %d amplitudes not 0"), Case, Samples.Num(), AltitudeOff, MixOff, AmplitudeOff));
		TestTrue(FString::Printf(TEXT("%s: samples checked"), Case), Samples.Num() >= 200);
		TestNull(FString::Printf(TEXT("%s: the far field reads no relief"), Case), Surface.GetFarFieldRelief());
		TestEqual(FString::Printf(TEXT("%s: the terrain's altitude is SampleAltitude's, bit for bit"), Case), AltitudeOff, 0);
		TestEqual(FString::Printf(TEXT("%s: the terrain's mix is SampleMaterialMix's, bit for bit"), Case), MixOff, 0);
		TestEqual(FString::Printf(TEXT("%s: no amplitude"), Case), AmplitudeOff, 0);
	};
	// The vertices of the test patches, and their builds' column amplitudes
	auto PatchSamples = [](const FRig& Rig, int32* OutReliefColumns)
	{
		TArray<FVoxelFarFieldSample> Samples;
		const int32 Q = Rig.Settings.PatchQuads;
		*OutReliefColumns = 0;
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Rig.Settings))
		{
			for (int32 J = 0; J <= Q; J += 2)
			{
				for (int32 I = 0; I <= Q; I += 2)
				{
					Samples.Add(Rig.Frame().SampleOf(Key, static_cast<double>(I) / Q, static_cast<double>(J) / Q));
				}
			}
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Rig.Settings, *Rig.Surface, Rig.NoZones, Key, Mesh);
			*OutReliefColumns += Mesh.ReliefColumnSamples;
		}
		return Samples;
	};
	const auto WithRelief = [](FVoxelRelief3DSettings& S) { S.bSlopeWeight = true; S.Bias = 0.25f; };

	// A plane and a block world with no relief
	for (const bool bBlocks : { false, true })
	{
		const TCHAR* Case = bBlocks ? TEXT("block world with no relief") : TEXT("plane with no relief");
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, nullptr, bBlocks ? EMeshingMode::Cubic : EMeshingMode::DualContouring));
		int32 ReliefColumns = 0;
		CheckSamples(Case, *Rig->Surface, PatchSamples(*Rig, &ReliefColumns));
		TestEqual(FString::Printf(TEXT("%s: the patches computed no column amplitude"), Case), ReliefColumns, 0);
	}

	// A planet with the relief's asset named: 200 directions
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = EWorldMode::SphericalPlanet;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->VoxelSize = 75.0f;
		Config->ChunkSize = 64;
		Config->WorldRadius = 250000.0f;
		Config->PlanetMaxTerrainHeight = 6500.0f;
		Config->PlanetMaxTerrainDepth = 6500.0f;
		Config->PlanetHeightScale = 6000.0f;
		Config->NoiseParams.Frequency = 2.5e-5f;
		Config->NoiseParams.Octaves = 3;
		Config->bEnableBiomes = true;
		Config->BiomeConfiguration = Biomes;
		Config->bEnableWaterLevel = true;
		Config->WaterRadius = 250000.0f - 500.0f;
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(Config);
		Asset->Settings.Relief3D.bEnabled = true;
		WithRelief(Asset->Settings.Relief3D);
		Config->TerrainShapeConfiguration = Asset;
		const TSharedPtr<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
		const TSharedPtr<const FVoxelFarFieldSurface> Surface = FVoxelFarFieldSurface::Make(*Config, Mode, FVoxelWaterLevels::FromConfig(*Config));
		if (TestNotNull(TEXT("the planet's surface"), Surface.Get()))
		{
			TArray<FVoxelFarFieldSample> Samples;
			FRandomStream Random(2240);
			for (int32 Index = 0; Index < 200; ++Index)
			{
				Samples.Add(FVoxelFarFieldSample::OfDirection(Random.GetUnitVector()));
			}
			CheckSamples(TEXT("planet with the relief's asset"), *Surface, Samples);
		}
		Config->RemoveFromRoot();
	}

	// R18: the relief world with FarFieldRockShare 0 and Bias 0 builds the same patches as the world with no relief asset,
	// computing no column amplitude; control: with the share at 0.5 the patches compute amplitudes and differ
	{
		TUniquePtr<FRig> Off = MakeRig(MakePlaneConfig(Biomes, [](FVoxelRelief3DSettings& S) { S.bSlopeWeight = true; S.FarFieldRockShare = 0.0f; }));
		TUniquePtr<FRig> Plain = MakeRig(MakePlaneConfig(Biomes, nullptr));
		TUniquePtr<FRig> On = MakeRig(MakePlaneConfig(Biomes, [](FVoxelRelief3DSettings& S) { S.bSlopeWeight = true; S.FarFieldRockShare = 0.5f; }));
		TestNull(TEXT("share 0, bias 0: the far field reads no relief"), Off->Surface->GetFarFieldRelief());
		TestNotNull(TEXT("share 0, bias 0: the world has the relief"), Off->Mode->GetRelief3D());
		int32 Patches = 0, Differ = 0, OffColumns = 0, OnColumns = 0, OnDiffer = 0;
		FString First;
		for (const FVoxelFarFieldPatchKey& Key : TestKeys(Off->Settings))
		{
			FVoxelFarFieldPatchMesh MeshOff, MeshPlain, MeshOn;
			FVoxelFarField::BuildPatch(Off->Settings, *Off->Surface, Off->NoZones, Key, MeshOff);
			FVoxelFarField::BuildPatch(Plain->Settings, *Plain->Surface, Plain->NoZones, Key, MeshPlain);
			FVoxelFarField::BuildPatch(On->Settings, *On->Surface, On->NoZones, Key, MeshOn);
			++Patches;
			OffColumns += MeshOff.ReliefColumnSamples;
			OnColumns += MeshOn.ReliefColumnSamples;
			FString What;
			if (!SamePatch(MeshOff, MeshPlain, What))
			{
				++Differ;
				if (First.IsEmpty())
				{
					First = FString::Printf(TEXT("%s: %s"), *Key.ToString(), *What);
				}
			}
			FString OnWhat;
			OnDiffer += SamePatch(MeshOn, MeshPlain, OnWhat) ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("share 0, bias 0: %d patches, %d differ from the plain world's (first: %s), %d column amplitudes; share 0.5: %d amplitudes, %d patches differ"),
			Patches, Differ, *First, OffColumns, OnColumns, OnDiffer));
		TestEqual(FString::Printf(TEXT("share 0, bias 0: every patch is the plain world's, bit for bit (first: %s)"), *First), Differ, 0);
		TestEqual(TEXT("share 0, bias 0: no column amplitude computed"), OffColumns, 0);
		TestTrue(TEXT("control: share 0.5 computes the columns' amplitudes"), OnColumns > 0);
		TestTrue(TEXT("control: share 0.5 changes the patches"), OnDiffer > 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D224 (a): a far-field vertex beside a pad or a lake in its patch has its chunk's amplitude: the one
 * GetReliefColumnAmplitude gives with the patch's conditioning and water (0 in the pad's core, lowered within the water
 * margin of the lake), and its material mix follows the rule from that amplitude.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldLakeAndPadTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.LakeAndPad",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldLakeAndPadTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	// A bias of -0.5, so a vertex's position shows the amplitude its build used (with no pull under the height); every
	// column at the full amplitude but where the pad or the lake lowers it (the region mask and the slope weight off)
	TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, [](FVoxelRelief3DSettings& S) { S.Bias = -0.5f; S.FarFieldRockShare = 0.5f; }));
	const FVoxelFarFieldSettings& Settings = Rig->Settings;
	const UVoxelWorldConfiguration& Config = *Rig->Config;
	const FVoxelFarFieldSurface& Surface = *Rig->Surface;
	const FVoxelRelief3DParams* Relief = Surface.GetFarFieldRelief();
	if (!TestNotNull(TEXT("the far field reads the relief"), Relief))
	{
		Biomes->RemoveFromRoot();
		return false;
	}
	const FVoxelFarFieldPatchKey Key = KeyAt(Settings, Settings.EdgeLevel, FVector2D(1234.0, -2345.0));
	const FLakeAndPad Laid = MakeLakeAndPad(*Rig, Key, false);
	FVoxelFarFieldPatchMesh Mesh;
	FVoxelFarField::BuildPatch(Settings, Surface, Laid.Conditioning, Key, Mesh, &Laid.Water);
	TestEqual(TEXT("the patch took the pad"), Mesh.ZoneCount, 1);

	auto ShareOf = [](const FVoxelSurfaceMaterialMix& Mix, uint8 Material)
	{
		const float Second = Mix.Materials[1] != Mix.Materials[0] ? Mix.Weight : 0.0f;
		return (Mix.Materials[0] == Material ? 1.0f - Second : 0.0f) + (Mix.Materials[1] == Material && Mix.Materials[1] != Mix.Materials[0] ? Second : 0.0f);
	};
	const double Tolerance = PatchTolerance(Settings, Key);
	int32 Vertices = 0, PadCore = 0, PadCoreOff = 0, Margin = 0, MarginOff = 0, Off = 0, MixOff = 0, InLake = 0;
	FString First;
	for (int32 V = 0; V < Mesh.TerrainSurfaceVertices; ++V)
	{
		const FVector World = Mesh.Origin + FVector(Mesh.Terrain.Positions[V]);
		const FIntPoint IJ = GridOf(Settings, Key, World);
		const FVoxelFarFieldSample Sample = Rig->Frame().SampleOf(Key, static_cast<double>(IJ.X) / Settings.PatchQuads,
			static_cast<double>(IJ.Y) / Settings.PatchQuads);
		// The column's amplitude with the patch's conditioning and water, as its chunk's generation request weighs it, and
		// with the sea alone
		float Height = 0.0f, SeaHeight = 0.0f;
		const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Rig->Mode, Sample.XY.X, Sample.XY.Y, Config.VoxelSize,
			Config.NoiseParams, &Laid.Conditioning, Laid.Water, &Height);
		const float SeaAmplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Rig->Mode, Sample.XY.X, Sample.XY.Y, Config.VoxelSize,
			Config.NoiseParams, &Laid.Conditioning, Surface.Water, &SeaHeight);
		const float Altitude = FVoxelRelief3D::MeanSurfaceZ(*Relief, Height, Amplitude);
		const double Gap = FMath::Abs(World.Z - (static_cast<double>(Altitude) - Settings.Sink));
		const bool bOff = Gap > Tolerance;
		++Vertices;
		Off += bOff ? 1 : 0;
		if (FVector2D::Distance(Sample.XY, Laid.PadCentre) < Laid.PadCore)
		{
			++PadCore;
			PadCoreOff += bOff || Amplitude != 0.0f ? 1 : 0;
		}
		if (Amplitude < SeaAmplitude)
		{
			++Margin;
			MarginOff += bOff ? 1 : 0;
		}

		// The mix by the rule from that amplitude, where no water lies over the column (the rock below is read dry)
		FVoxelWaterSample Column;
		if (Laid.Water.Sample(FVector(Sample.XY, Altitude), Column) && Altitude < Column.SurfaceLevel)
		{
			++InLake;
			continue;
		}
		FVoxelSurfaceMaterialMix Expected = Surface.SampleMaterialMix(Sample, Altitude, 0.0f, &Laid.Conditioning, &Laid.Water);
		if (Amplitude > 0.0f)
		{
			const float RockWeight = Relief->FarFieldRockShare * FMath::Min(Amplitude / Relief->Amplitude, 1.0f);
			const uint8 Rock = UndersideMaterial(Surface, Sample.XY.X, Sample.XY.Y, Altitude);
			if (Rock != Expected.Materials[0] && (Expected.Materials[1] == Expected.Materials[0] || RockWeight > Expected.Weight))
			{
				Expected.Materials[1] = Rock;
				Expected.Weight = RockWeight;
			}
		}
		// The vertex's pair (its quad's) and the second's weight in it, as BuildPatch writes them from the vertex's mix
		const uint8 Primary = static_cast<uint8>(Mesh.Terrain.UV1[V].X);
		const uint8 Secondary = Mesh.Terrain.Colors[V].R;
		const float P = ShareOf(Expected, Primary);
		const float S = ShareOf(Expected, Secondary);
		const float Weight = Primary == Secondary ? 0.0f : ((P + S) > 0.0f ? S / (P + S) : 0.0f);
		const uint8 Alpha = static_cast<uint8>(255 - FMath::Clamp(FMath::RoundToInt32(Weight * 255.0f), 0, 255));
		if (Alpha != Mesh.Terrain.Colors[V].A)
		{
			++MixOff;
			if (First.IsEmpty())
			{
				First = FString::Printf(TEXT("(%.0f, %.0f) amplitude %.3f: pair %d/%d alpha %d, expected %d (mix %d/%d w %.4f)"), Sample.XY.X, Sample.XY.Y,
					Amplitude, Primary, Secondary, Mesh.Terrain.Colors[V].A, Alpha, Expected.Materials[0], Expected.Materials[1], Expected.Weight);
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d surface vertices (tolerance %.3f): %d in the pad's core (%d off), %d with the amplitude lowered by the lake (%d off), %d off in all; %d under the lake; %d mixes off (first: %s)"),
		Vertices, Tolerance, PadCore, PadCoreOff, Margin, MarginOff, Off, InLake, MixOff, *First));
	TestTrue(TEXT("vertices in the pad's core (non-vacuous)"), PadCore > 0);
	TestTrue(TEXT("vertices whose amplitude the lake lowers (non-vacuous)"), Margin > 0);
	TestEqual(TEXT("every vertex in the pad's core at amplitude 0 and at the height"), PadCoreOff, 0);
	TestEqual(TEXT("every vertex beside the lake at the mean surface of its chunk's amplitude"), MarginOff, 0);
	TestEqual(TEXT("every vertex at the mean surface of its column's amplitude"), Off, 0);
	TestEqual(FString::Printf(TEXT("every dry vertex's mix by the rule from its column's amplitude (first: %s)"), *First), MixOff, 0);
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D224 (a): where the far field reads the relief, a patch's build gathers the water over its footprint grown by the
 * relief's water margin and the conditioning a voxel past the lines' least half width; elsewhere as before.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldGathersTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.Gathers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldGathersTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	for (const bool bRelief : { false, true })
	{
		const TCHAR* Case = bRelief ? TEXT("relief (share 0.5)") : TEXT("relief with no share and no bias");
		// The regions the builds gather over (declared before the rig: its far field holds the gatherers that fill them)
		TArray<FBox2D> WaterBoxes, ConditioningBoxes;
		TUniquePtr<FRig> Rig = MakeRig(MakePlaneConfig(Biomes, [bRelief](FVoxelRelief3DSettings& S) { S.FarFieldRockShare = bRelief ? 0.5f : 0.0f; }));
		const FVoxelFarFieldSettings& Settings = Rig->Settings;
		const double Margin = 800.0;
		Rig->FarField.SetWaterGatherer([&WaterBoxes](const FVoxelFarFieldRegion& Region)
		{
			WaterBoxes.Add(Region.Box);
			return FVoxelWaterLevels();
		});
		Rig->FarField.SetConditioningGatherer([&ConditioningBoxes](const FVoxelFarFieldRegion& Region, FVoxelConditioning&)
		{
			ConditioningBoxes.Add(Region.Box);
		});
		const FVector Viewer = Rig->SurfacePoint(FVoxelFarFieldSample::OfXY(FVector2D(1234.0, -2345.0))) + FVector(0.0, 0.0, 300.0);
		TestTrue(FString::Printf(TEXT("%s: the selection settles"), Case), Rig->Converge(Rig->MakeView(Viewer), [](const FIntVector&) { return false; }) > 0);

		// A patch's footprint is a root tile halved Level times; each region is one footprint grown by the expected distance
		auto Matches = [&Settings](const FBox2D& Box, TFunctionRef<double(int32 Level)> Grow)
		{
			for (int32 Level = 0; Level <= Settings.EdgeLevel + 2; ++Level)
			{
				const double Size = Settings.GetRootTileSize() / static_cast<double>(1ll << Level);
				if (FMath::IsNearlyEqual(Box.GetSize().X, Size + 2.0 * Grow(Level), 1.0e-6) && FMath::IsNearlyEqual(Box.GetSize().Y, Size + 2.0 * Grow(Level), 1.0e-6))
				{
					return true;
				}
			}
			return false;
		};
		int32 WaterOff = 0, ConditioningOff = 0;
		for (const FBox2D& Box : WaterBoxes)
		{
			WaterOff += Matches(Box, [&](int32) { return bRelief ? Margin : 0.0; }) ? 0 : 1;
		}
		for (const FBox2D& Box : ConditioningBoxes)
		{
			ConditioningOff += Matches(Box, [&](int32 Level) { return Rig->Frame().LeastLineHalfWidth(Level) + (bRelief ? Settings.VoxelSize : 0.0); }) ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("%s: %d water gathers (%d not the footprint grown by %.0f), %d conditioning gathers (%d not grown by the least half width%s)"),
			Case, WaterBoxes.Num(), WaterOff, bRelief ? Margin : 0.0, ConditioningBoxes.Num(), ConditioningOff, bRelief ? TEXT(" and a voxel") : TEXT("")));
		TestTrue(FString::Printf(TEXT("%s: patches gathered"), Case), WaterBoxes.Num() > 10 && ConditioningBoxes.Num() == WaterBoxes.Num());
		TestEqual(FString::Printf(TEXT("%s: the water over the footprint%s"), Case, bRelief ? TEXT(" grown by the water margin") : TEXT("")), WaterOff, 0);
		TestEqual(FString::Printf(TEXT("%s: the conditioning over the footprint grown by the least half width%s"), Case, bRelief ? TEXT(" and a voxel") : TEXT("")),
			ConditioningOff, 0);
	}
	Biomes->RemoveFromRoot();
	return true;
}

/**
 * D224 (a): the patch build's cost with the relief's far-field rock share at 0 and at 0.5, interleaved in one process
 * ("[FarFieldPatchTiming]" lines). The times are logged, not judged; the columns computed are asserted.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefFarFieldTimingTest,
	"VoxelWorlds.Streaming.Relief3D.FarField.Timing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefFarFieldTimingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefFarFieldTest;
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	// The relief at its settings' defaults (the default relief world's: amplitude 1,800, the region mask on, the slope
	// weight on with its floor at 0.5) on a plane of 32 voxels of 100 uu, heights +-2,000, a sea at -200
	auto MakeDefaultReliefWorld = [Biomes](float Share)
	{
		UVoxelWorldConfiguration* Config = MakePlaneConfig(Biomes, nullptr);
		Config->VoxelSize = 100.0f;
		Config->HeightScale = 2000.0f;
		Config->WaterLevel = -200.0f;
		Config->NoiseParams.Frequency = 0.0002f;
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(Config);
		Asset->Settings.Relief3D.bEnabled = true;
		Asset->Settings.Relief3D.FarFieldRockShare = Share;
		Config->TerrainShapeConfiguration = Asset;
		return MakeRig(Config);
	};
	TUniquePtr<FRig> Rigs[2] = { MakeDefaultReliefWorld(0.0f), MakeDefaultReliefWorld(0.5f) };
	const float Shares[2] = { 0.0f, 0.5f };
	const FVoxelFarFieldSettings& Settings = Rigs[0]->Settings;
	const FVector2D Sites[] = { FVector2D(1234.0, -2345.0), FVector2D(-41000.0, 37000.0), FVector2D(98000.0, 19000.0), FVector2D(-19000.0, -121000.0) };
	TArray<FVoxelFarFieldPatchKey> Keys;
	for (const FVector2D& Site : Sites)
	{
		for (int32 Down = 0; Down < 4; ++Down)
		{
			Keys.Add(KeyAt(Settings, Settings.EdgeLevel - Down, Site));
		}
	}
	// One run: every key built once on a world; the mean build time a patch (FVoxelFarFieldPatchMesh::BuildMs) and the
	// columns computed
	auto Run = [&Keys](const FRig& Rig, int32& OutColumns)
	{
		double Ms = 0.0;
		OutColumns = 0;
		for (const FVoxelFarFieldPatchKey& Key : Keys)
		{
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Rig.Settings, *Rig.Surface, Rig.NoZones, Key, Mesh);
			Ms += Mesh.BuildMs;
			OutColumns += Mesh.ReliefColumnSamples;
		}
		return Ms / Keys.Num();
	};
	constexpr int32 Runs = 10;
	TArray<double> Times[2];
	int32 Columns[2] = { 0, 0 };
	for (int32 Arm = 0; Arm < 2; ++Arm)
	{
		int32 Unused = 0;
		Run(*Rigs[Arm], Unused);
	}
	for (int32 RunIndex = 1; RunIndex <= Runs; ++RunIndex)
	{
		for (int32 Arm = 0; Arm < 2; ++Arm)
		{
			const double Ms = Run(*Rigs[Arm], Columns[Arm]);
			Times[Arm].Add(Ms);
			UE_LOG(LogTemp, Display, TEXT("[FarFieldPatchTiming] share=%.1f run=%d ms_per_patch=%.4f relief_columns=%d"), Shares[Arm], RunIndex, Ms, Columns[Arm]);
		}
	}
	double Medians[2];
	for (int32 Arm = 0; Arm < 2; ++Arm)
	{
		TArray<double> Sorted = Times[Arm];
		Sorted.Sort();
		Medians[Arm] = 0.5 * (Sorted[Runs / 2 - 1] + Sorted[Runs / 2]);
		UE_LOG(LogTemp, Display, TEXT("[FarFieldPatchTiming] median share=%.1f ms_per_patch=%.4f patches=%d"), Shares[Arm], Medians[Arm], Keys.Num());
	}
	UE_LOG(LogTemp, Display, TEXT("[FarFieldPatchTiming] ratio=%.4f"), Medians[0] > 0.0 ? Medians[1] / Medians[0] : 0.0);
	TestEqual(TEXT("share 0: no column amplitude computed"), Columns[0], 0);
	TestTrue(TEXT("share 0.5: the columns' amplitudes computed"), Columns[1] > 0);
	Biomes->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
