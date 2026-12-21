// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelGPUNoiseGenerator.h"
#include "VoxelGenerationShaders.h"
#include "VoxelGeneration.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeBlendDither.h"
#include "VoxelDownLines.h"
#include "VoxelChunkWaterColumns.h"
#include "VoxelSeaSurface.h"
#include "VoxelNoise.h"
#include "VoxelChunkLineSegments.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelValleyNetwork.h"
#include "VoxelCaveEntrances.h"
#include "VoxelChunkReliefColumns.h"
#include "VoxelRelief3D.h"
#include "VoxelGenerationShared.ush"
#include "SphericalPlanetWorldMode.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphResources.h"
#include "RenderGraphUtils.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "RenderingThread.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "RHIGPUReadback.h"
#include "Misc/App.h"

// Flood rounds: repeated bidirectional axis sweeps converge to the same 6-connected fixpoint as the CPU BFS (monotone
// flag spread). Each round can carry the flood around one more "corner" per axis; ocean-pocket topology converges in
// 1-2 rounds, 8 is margin.
static constexpr int32 FloodSweepRounds = 8;

/**
 * A planet chunk's anchor (spherical Phase 6, WM-BP5 / WM-BP6): its centre, relative to the planet centre in double and in
 * the chunk. The planet shaders work in its frame (PlanetFrame.ush); a centre, not a corner, so it is never the planet
 * centre itself (chunk corners lie on the grid through it).
 *
 * @param Request The chunk's request
 * @param OutRelative The anchor relative to the planet centre
 * @param OutLocal The anchor in the chunk, (ChunkSize / 2) x VoxelSize on each axis
 */
static void GetPlanetChunkAnchor(const FVoxelNoiseGenerationRequest& Request, FVector& OutRelative, FVector3f& OutLocal)
{
	const float Half = static_cast<float>(Request.ChunkSize / 2) * Request.VoxelSize;
	OutLocal = FVector3f(Half, Half, Half);
	OutRelative = Request.GetPlanetAnchorRelative();
}

/**
 * A planet chunk's post-passes (spherical Phase 2, SP-B7 / SP-B8 on the GPU), mirroring the planet branches of
 * FVoxelCPUNoiseGenerator: ApplyRadialWaterFillPass (seed along the lines in local down, flood inside the sea sphere,
 * clear the cave flags) and pass 1 of ApplyUndergroundClassificationPass along the same lines. The lines come from
 * FVoxelDownLines, the geometry the CPU passes use, so both walk the same voxels in the same order.
 *
 * Gating as on the CPU: the water passes only with water on; the seed and flood when the sea surface crosses the
 * chunk's voxel box or the box lies wholly under it (G132; no seeds above the sea); the cave-flag clear whenever the
 * water pass ran, folded into the line scan.
 *
 * With a level per down-line (the chunk's water columns: a lake or a river reach may reach the chunk) the seed and the
 * flood are the column kernels, which read each line's own level in place of the sea sphere, and every line is walked,
 * as on the CPU.
 */
static void AddPlanetLinePassDispatches(
	FRDGBuilder& GraphBuilder,
	const FVoxelNoiseGenerationRequest& Request,
	FRDGBufferRef VoxelBuffer,
	const FVoxelChunkWaterColumns& WaterColumns,
	FRDGBufferSRVRef WaterColumnSRV)
{
	const int32 ChunkSize = Request.ChunkSize;
	const FVoxelDownLines Lines = FVoxelDownLines::Make(ChunkSize, FVoxelDownLines::PlanetChunkDown(Request));
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	// The sea test in the chunk's frame (WM-BP6): DeltaR <= WaterRadius - |anchor|, formed in double.
	FVector AnchorRelative;
	FVector3f AnchorLocal;
	GetPlanetChunkAnchor(Request, AnchorRelative, AnchorLocal);
	const double AnchorDist = AnchorRelative.Size();
	const FVector3f AnchorDir(AnchorRelative / FMath::Max(AnchorDist, UE_DOUBLE_SMALL_NUMBER));
	const float SeaAltitudeOverAnchor = static_cast<float>(Request.WaterRadius - AnchorDist);

	FRDGBufferRef ShiftBuffer = CreateStructuredBuffer(GraphBuilder, TEXT("VoxelDownLineShifts"), sizeof(FIntPoint), ChunkSize,
		Lines.Shifts.GetData(), static_cast<uint64>(ChunkSize) * sizeof(FIntPoint));
	FRDGBufferSRVRef ShiftSRV = GraphBuilder.CreateSRV(ShiftBuffer);
	const FIntVector LineGroups(FMath::DivideAndRoundUp(Lines.NumLines(), 64), 1, 1);
	const FIntVector ColumnGroups(FMath::DivideAndRoundUp(ChunkSize, 8), FMath::DivideAndRoundUp(ChunkSize, 8), 1);

	auto FillLineParameters = [&](FVoxelDownLinesParameters* Params, bool bClearCaveFlags)
	{
		Params->ChunkSize = ChunkSize;
		Params->VoxelSize = Request.VoxelSize; // the base voxel size, as the CPU passes
		Params->ClearCaveFlags = bClearCaveFlags ? 1 : 0;
		Params->LineAxisA = Lines.AxisA;
		Params->LineForward = Lines.bForward ? 1 : 0;
		Params->LineShifts = ShiftSRV;
		Params->PlanetAnchorLocal = AnchorLocal;
		Params->PlanetAnchorDir = AnchorDir;
		Params->PlanetAnchorDist = static_cast<float>(AnchorDist);
		Params->PlanetSeaAltitudeOverAnchor = SeaAltitudeOverAnchor;
		Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
	};

	const auto& ShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);
	const bool bWaterColumns = !WaterColumns.IsEmpty();
	const bool bWaterPass = Request.bEnableWaterLevel || bWaterColumns;
	const FVoxelSeaSurface Sea = FVoxelSeaSurface::MakeSphere(Request.SphericalPlanetParams.PlanetCenter, Request.WaterRadius);
	const FBox VoxelBox(ChunkWorldPos, ChunkWorldPos + FVector((ChunkSize - 1) * Request.VoxelSize));

	if (bWaterColumns)
	{
		// Phase 1: seed along the lines, each to its own level
		{
			FVoxelWaterLineSeedColumnsCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterLineSeedColumnsCS::FParameters>();
			Params->ChunkSize = ChunkSize;
			Params->VoxelSize = Request.VoxelSize;
			Params->LineAxisA = Lines.AxisA;
			Params->LineForward = Lines.bForward ? 1 : 0;
			Params->LineShifts = ShiftSRV;
			Params->PlanetAnchorLocal = AnchorLocal;
			Params->PlanetAnchorDir = AnchorDir;
			Params->PlanetAnchorDist = static_cast<float>(AnchorDist);
			Params->WaterColumnBase = WaterColumns.GetFirstColumn();
			Params->WaterColumns = WaterColumnSRV;
			Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
			TShaderMapRef<FVoxelWaterLineSeedColumnsCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterLineSeedColumns"), Shader, Params, LineGroups);
		}

		// Phase 2: flood, a voxel at or under its own line's level
		TShaderMapRef<FVoxelWaterFloodSweepRadialColumnsCS> SweepShader(ShaderMap);
		for (int32 Round = 0; Round < FloodSweepRounds; ++Round)
		{
			for (const uint32 Axis : { 2u, 0u, 1u })
			{
				FVoxelWaterFloodSweepRadialColumnsCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterFloodSweepRadialColumnsCS::FParameters>();
				Params->ChunkSize = ChunkSize;
				Params->VoxelSize = Request.VoxelSize;
				Params->SweepAxis = Axis;
				Params->LineAxisA = Lines.AxisA;
				Params->LineForward = Lines.bForward ? 1 : 0;
				Params->LineShifts = ShiftSRV;
				Params->PlanetAnchorLocal = AnchorLocal;
				Params->PlanetAnchorDir = AnchorDir;
				Params->PlanetAnchorDist = static_cast<float>(AnchorDist);
				Params->WaterColumnBase = WaterColumns.GetFirstColumn();
				Params->WaterColumns = WaterColumnSRV;
				Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterFloodSweepRadialColumns"), SweepShader, Params, ColumnGroups);
			}
		}
	}
	else if (bWaterPass && !Sea.IsAbove(VoxelBox))
	{
		// Phase 1: seed along the lines
		{
			FVoxelDownLinesParameters* Params = GraphBuilder.AllocParameters<FVoxelDownLinesParameters>();
			FillLineParameters(Params, false);
			TShaderMapRef<FVoxelWaterLineSeedCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterLineSeed"), Shader, Params, LineGroups);
		}

		// Phase 2: flood inside the sea sphere
		TShaderMapRef<FVoxelWaterFloodSweepRadialCS> SweepShader(ShaderMap);
		for (int32 Round = 0; Round < FloodSweepRounds; ++Round)
		{
			for (const uint32 Axis : { 2u, 0u, 1u })
			{
				FVoxelWaterFloodSweepParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterFloodSweepParameters>();
				Params->ChunkSize = ChunkSize;
				Params->VoxelSize = Request.VoxelSize;
				Params->ChunkWorldZ = 0.0f;
				Params->WaterLevel = 0.0f;
				Params->SweepAxis = Axis;
				Params->PlanetAnchorLocal = AnchorLocal;
				Params->PlanetAnchorDir = AnchorDir;
				Params->PlanetAnchorDist = static_cast<float>(AnchorDist);
				Params->PlanetSeaAltitudeOverAnchor = SeaAltitudeOverAnchor;
				Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterFloodSweepRadial"), SweepShader, Params, ColumnGroups);
			}
		}
	}

	// Underground pass 1 along the lines, with the water pass's cave-flag clear (phase 3) folded in
	{
		FVoxelDownLinesParameters* Params = GraphBuilder.AllocParameters<FVoxelDownLinesParameters>();
		FillLineParameters(Params, bWaterPass);
		TShaderMapRef<FVoxelUndergroundLinesCS> Shader(ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelUndergroundLines"), Shader, Params, LineGroups);
	}
}

/**
 * Append the post-pass dispatches (water fill + underground classification) to the render graph,
 * after the density pass has written VoxelBuffer. Shared by DispatchComputeShader (test/editor)
 * and BeginGenerateChunkGPU (streaming) so both paths produce bit-identical finished data —
 * the GPUvsCPU parity tests transitively validate the streaming path.
 *
 * Gating mirrors FVoxelCPUNoiseGenerator::ApplyPostReadbackPasses:
 * - Planets: AddPlanetLinePassDispatches (the radial water fill and the underground scan along local down).
 * - Heightmap modes, water pass: only when water is enabled. Column seeding + flood only when the
 *   chunk straddles the water level (no seeds otherwise); the cave-flag clear (CPU phase 3) runs
 *   whenever the water pass ran, folded into the underground column kernel via ClearCaveFlags.
 * - Underground classification: always (pass 2, the boundary propagation, is the same in every mode).
 * - A chunk with water columns (a lake or a river reach may reach it; FVoxelChunkWaterColumns): the water pass runs
 *   with the column kernels, each column seeding from its own level and the flood passing a voxel at or under its own
 *   column's level, as FVoxelCPUNoiseGenerator::ApplyWaterFillPass does with them.
 *
 * @param WaterColumns The chunk's water columns (empty: one level, the request's)
 * @param WaterColumnSRV Their buffer (null when they are empty)
 */
static void AddVoxelPostPassDispatches(
	FRDGBuilder& GraphBuilder,
	const FVoxelNoiseGenerationRequest& Request,
	FRDGBufferRef VoxelBuffer,
	const FVoxelChunkWaterColumns& WaterColumns,
	FRDGBufferSRVRef WaterColumnSRV)
{
	const int32 ChunkSize = Request.ChunkSize;
	const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
	const FIntVector ColumnGroups(
		FMath::DivideAndRoundUp(ChunkSize, 8),
		FMath::DivideAndRoundUp(ChunkSize, 8),
		1);
	const FIntVector VoxelGroups(
		FMath::DivideAndRoundUp(ChunkSize, 4),
		FMath::DivideAndRoundUp(ChunkSize, 4),
		FMath::DivideAndRoundUp(ChunkSize, 4));

	// The CPU pass intentionally uses the base VoxelSize (not the LOD-effective size) — mirror it.
	const float ChunkWorldZ = static_cast<float>(Request.GetChunkWorldPosition().Z);

	const bool bPlanet = Request.WorldMode == EWorldMode::SphericalPlanet;
	const bool bWaterColumns = !WaterColumns.IsEmpty();
	const bool bWaterPass = (Request.bEnableWaterLevel || bWaterColumns) && !bPlanet;
	// The chunk the water level passes through, or one wholly under it (seeded from its top layer, G129), as the CPU pass
	const bool bChunkAtOrUnderWaterLevel = bWaterPass && !bWaterColumns && Request.WaterLevel >= ChunkWorldZ;

	const auto& ShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);

	if (bPlanet)
	{
		AddPlanetLinePassDispatches(GraphBuilder, Request, VoxelBuffer, WaterColumns, WaterColumnSRV);
	}

	if (bWaterPass && bWaterColumns)
	{
		// Phase 1: column seed, each column from its own level (a column no body covers, or whose level lies under the
		// chunk, seeds nothing)
		{
			FVoxelWaterColumnSeedColumnsCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterColumnSeedColumnsCS::FParameters>();
			Params->ChunkSize = ChunkSize;
			Params->VoxelSize = Request.VoxelSize;
			Params->ChunkWorldZ = ChunkWorldZ;
			Params->WaterColumns = WaterColumnSRV;
			Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
			TShaderMapRef<FVoxelWaterColumnSeedColumnsCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterColumnSeedColumns"), Shader, Params, ColumnGroups);
		}

		// Phase 2: flood, a voxel at or under its own column's level
		TShaderMapRef<FVoxelWaterFloodSweepColumnsCS> SweepShader(ShaderMap);
		for (int32 Round = 0; Round < FloodSweepRounds; ++Round)
		{
			for (const uint32 Axis : { 2u, 0u, 1u })
			{
				FVoxelWaterFloodSweepColumnsCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterFloodSweepColumnsCS::FParameters>();
				Params->ChunkSize = ChunkSize;
				Params->VoxelSize = Request.VoxelSize;
				Params->ChunkWorldZ = ChunkWorldZ;
				Params->SweepAxis = Axis;
				Params->WaterColumns = WaterColumnSRV;
				Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterFloodSweepColumns"), SweepShader, Params, ColumnGroups);
			}
		}
	}

	if (bChunkAtOrUnderWaterLevel)
	{
		// Phase 1: column seed
		{
			FVoxelWaterColumnSeedCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterColumnSeedCS::FParameters>();
			Params->ChunkSize = ChunkSize;
			Params->VoxelSize = Request.VoxelSize;
			Params->ChunkWorldZ = ChunkWorldZ;
			Params->WaterLevel = Request.WaterLevel;
			Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
			TShaderMapRef<FVoxelWaterColumnSeedCS> Shader(ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterColumnSeed"), Shader, Params, ColumnGroups);
		}

		// Phase 2: flood (FloodSweepRounds of bidirectional axis sweeps)
		TShaderMapRef<FVoxelWaterFloodSweepCS> SweepShader(ShaderMap);
		for (int32 Round = 0; Round < FloodSweepRounds; ++Round)
		{
			for (const uint32 Axis : { 2u, 0u, 1u }) // Z first: seeds spread down/laterally fastest
			{
				FVoxelWaterFloodSweepCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelWaterFloodSweepCS::FParameters>();
				Params->ChunkSize = ChunkSize;
				Params->VoxelSize = Request.VoxelSize;
				Params->ChunkWorldZ = ChunkWorldZ;
				Params->WaterLevel = Request.WaterLevel;
				Params->SweepAxis = Axis;
				// The anchor and the sea are read by the planet's sweep only
				Params->PlanetAnchorLocal = FVector3f::ZeroVector;
				Params->PlanetAnchorDir = FVector3f(0.0f, 0.0f, 1.0f);
				Params->PlanetAnchorDist = 1.0f;
				Params->PlanetSeaAltitudeOverAnchor = 0.0f;
				Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelWaterFloodSweep"), SweepShader, Params, ColumnGroups);
			}
		}
	}

	// Underground pass 1 (column scan) + the water pass's cave-flag clear (phase 3) folded in. Planets scanned their
	// lines above.
	if (!bPlanet)
	{
		FVoxelUndergroundColumnCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelUndergroundColumnCS::FParameters>();
		Params->ChunkSize = ChunkSize;
		Params->ClearCaveFlags = bWaterPass ? 1 : 0;
		Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
		TShaderMapRef<FVoxelUndergroundColumnCS> Shader(ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelUndergroundColumn"), Shader, Params, ColumnGroups);
	}

	// Underground pass 2: PropagationDepth two-phase (Jacobi) iterations — mark into scratch from
	// a consistent snapshot, then apply, matching the CPU pass exactly.
	{
		FRDGBufferRef ScratchBuffer = GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), TotalVoxels), TEXT("VoxelUndergroundScratch"));
		TShaderMapRef<FVoxelUndergroundMarkCS> MarkShader(ShaderMap);
		TShaderMapRef<FVoxelUndergroundApplyCS> ApplyShader(ShaderMap);

		constexpr int32 PropagationDepth = 2;
		for (int32 Iteration = 0; Iteration < PropagationDepth; ++Iteration)
		{
			{
				FVoxelUndergroundMarkCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelUndergroundMarkCS::FParameters>();
				Params->ChunkSize = ChunkSize;
				Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
				Params->ScratchFlags = GraphBuilder.CreateUAV(ScratchBuffer);
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelUndergroundMark"), MarkShader, Params, VoxelGroups);
			}
			{
				FVoxelUndergroundApplyCS::FParameters* Params = GraphBuilder.AllocParameters<FVoxelUndergroundApplyCS::FParameters>();
				Params->ChunkSize = ChunkSize;
				Params->VoxelData = GraphBuilder.CreateUAV(VoxelBuffer);
				Params->ScratchFlags = GraphBuilder.CreateUAV(ScratchBuffer);
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VoxelUndergroundApply"), ApplyShader, Params, VoxelGroups);
			}
		}
	}
}

/**
 * Whether the density shader reads a request's 3D relief, as the CPU generator does: the relief on, the steep-face density
 * on (the CPU builds the columns' amplitudes only with it, FVoxelColumnHeights::Build) and a heightmap world.
 * @param Request The chunk's generation request
 * @return Whether the relief applies to the chunk
 */
static bool UsesGpuRelief3D(const FVoxelNoiseGenerationRequest& Request)
{
	return Request.Relief3D.bEnabled && Request.bSlopeCorrectedDensity
		&& (Request.WorldMode == EWorldMode::InfinitePlane || Request.WorldMode == EWorldMode::IslandBowl);
}

/**
 * Whether the density shader reads a request's erosion field (D225), as the CPU does: the biome configuration turns it on
 * and the world is not a planet (a planet ignores it: FSphericalPlanetWorldMode reads neither the field nor the shape).
 * @param Request The chunk's generation request
 * @return Whether the erosion field applies to the chunk
 */
static bool UsesGpuErosion(const FVoxelNoiseGenerationRequest& Request)
{
	return Request.BiomeConfiguration && Request.BiomeConfiguration->bEnableErosion && Request.WorldMode != EWorldMode::SphericalPlanet;
}

/**
 * Whether the density shader reads a request's shape curve on the hill noise (D234), as the CPU does: the biome
 * configuration turns it on and the world is not a planet.
 * @param Request The chunk's generation request
 * @return Whether the noise shape applies to the chunk
 */
static bool UsesGpuNoiseShape(const FVoxelNoiseGenerationRequest& Request)
{
	return Request.BiomeConfiguration && Request.BiomeConfiguration->bEnableNoiseShape && Request.WorldMode != EWorldMode::SphericalPlanet;
}

/**
 * Whether the density shader cuts a request's ravines (D237): its valley network has them, which is a property of the
 * world (a heightmap world whose valley settings turn them on), not of the chunk, so every chunk of the world takes the
 * same variant of the shader, whether a ravine reaches it or not.
 * @param Request The chunk's generation request
 * @return Whether the request's world cuts ravines
 */
static bool UsesGpuRavines(const FVoxelNoiseGenerationRequest& Request)
{
	return Request.Valleys.IsValid() && Request.Valleys->HasRavines();
}

/**
 * Whether the density shader carves a request's cave entrances (D241): the request carries its world's store of cells,
 * which a world has when its entrances are on (FVoxelCaveEntrances::Create), not a chunk, so every chunk of the world
 * takes the same variant of the shader, whether a tunnel reaches it or not.
 * @param Request The chunk's generation request
 * @return Whether the request's world has cave entrances
 */
static bool UsesGpuCaveEntrances(const FVoxelNoiseGenerationRequest& Request)
{
	return Request.CaveEntrances.IsValid();
}

/**
 * Whether a request's chunk takes the density shader's variant with the deep rock (FDeepRock, G407): the biome
 * configuration's setting on, the chunk on the biome path (the shader's BiomeCount > 0) and a heightmap world (the planet
 * branch does not read it), as the CPU generator's heightmap path applies it.
 *
 * @param Request The generation request
 * @return True when the deep rock's variant and parameters are used
 */
static bool UsesGpuDeepRock(const FVoxelNoiseGenerationRequest& Request)
{
	const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;
	return Request.WorldMode != EWorldMode::SphericalPlanet && Request.bEnableBiomes && BiomeConfig
		&& BiomeConfig->BakedGpuBiomeCount > 0 && BiomeConfig->bEnableDeepRock;
}

// ==================== Shared Shader Parameter Setup ====================

/**
 * Allocate and populate the density compute shader parameters from a generation request.
 * Shared by both the delegate-based DispatchComputeShader (test/editor) and the poll-based
 * BeginGenerateChunkGPU (streaming) paths so they dispatch bit-identically — this is what lets the
 * GPUvsCPU parity test transitively validate the streaming path.
 * Must be called on the render thread (allocates RDG parameters + creates the output UAV).
 */
// Create a StructuredBuffer<float4> SRV from a baked float4 array (Phase B biome/material data).
// Empty input → a 1-element dummy so RDG always has a valid resource (the shader gates on the count param).
/**
 * A planet chunk's noise origins (spherical Phase 6, WM-BP5): every planet field's origin at the chunk's anchor (its
 * centre), split per octave in double (FVoxelNoise::SplitOctaves), as VoxelNoise.ush reads them: 2 float4s a split,
 * [asfloat(cell), 0][frac, 0]. The 2D fields (terrain, continentalness, temperature, moisture) at the anchor's point on the
 * datum sphere; each cave layer (as uploaded: enabled layers, at most 4) at the anchor with its altitude scaled
 * (ScaleAltitudeRelative), field 1 then field 2; each baked ore record a streak slot ([direction, 1 - 1 / stretch], or a
 * zero factor for a blob) then its 2 octaves at the anchor through the streak map. The voxels' offsets from the anchor are
 * the shader's (MakePlanetVoxelFrame).
 */
struct FNoiseOrigins
{
	TArray<FVector4f> Data;
	int32 Terrain = 0;
	int32 Continent = 0;
	int32 Temperature = 0;
	int32 Moisture = 0;
	FIntVector4 Cave = FIntVector4(0, 0, 0, 0);
	int32 Ore = 0;
	/** The 3D relief's noise and its region mask's (UsesGpuRelief3D only) */
	int32 Relief = 0;
	int32 ReliefMask = 0;
	/** The erosion field's (UsesGpuErosion only) */
	int32 Erosion = 0;
	FVector AnchorRelative = FVector::ZeroVector;
	FVector3f AnchorLocal = FVector3f::ZeroVector;

	int32 NumSplits() const { return Data.Num() / 2; }

	int32 Add(const FVector& Origin, const FVoxelNoiseParams& Params)
	{
		const int32 Base = NumSplits();
		FVoxelNoiseSplit Splits[FVoxelNoise::MaxOctaves];
		const int32 Count = FVoxelNoise::SplitOctaves(Origin, Params, Splits);
		for (int32 i = 0; i < Count; ++i)
		{
			Data.Add(FVector4f(FMath::AsFloat(static_cast<uint32>(Splits[i].Cell.X)), FMath::AsFloat(static_cast<uint32>(Splits[i].Cell.Y)),
				FMath::AsFloat(static_cast<uint32>(Splits[i].Cell.Z)), 0.0f));
			Data.Add(FVector4f(Splits[i].Frac, 0.0f));
		}
		return Base;
	}
};

/**
 * The chunk's noise origins in every world mode (MP4, D39: heightmap worlds sample the same noise). On a planet the anchor
 * is the chunk's centre and the fields' origins are as above. On a heightmap world the anchor is the chunk's origin corner
 * (a voxel's offset is its index times the voxel size): the 2D fields (terrain, continentalness, temperature, moisture) at
 * (X, Y, 0), each cave layer at (X, Y, Z x VerticalScale), each ore at the corner through its streak map
 * (FVoxelCPUNoiseGenerator::GetPlanetOreSamplePoint, the linear map heightmap ores take since MP4).
 */
static FNoiseOrigins BuildNoiseOrigins(const FVoxelNoiseGenerationRequest& Request)
{
	FNoiseOrigins Out;
	const bool bPlanet = Request.WorldMode == EWorldMode::SphericalPlanet;
	const FSphericalPlanetParams& Planet = Request.SphericalPlanetParams;
	const double R = Planet.PlanetRadius;
	FVector SurfaceOrigin;
	if (bPlanet)
	{
		GetPlanetChunkAnchor(Request, Out.AnchorRelative, Out.AnchorLocal);
		const FVector Dir = FSphericalPlanetWorldMode::GetDirectionFromCenter(Out.AnchorRelative, FVector::ZeroVector);
		SurfaceOrigin = FSphericalPlanetWorldMode::GetNoiseSamplePoint(Dir, R);
	}
	else
	{
		Out.AnchorRelative = Request.GetChunkWorldPosition();
		Out.AnchorLocal = FVector3f::ZeroVector;
		SurfaceOrigin = FVector(Out.AnchorRelative.X, Out.AnchorRelative.Y, 0.0);
	}

	const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;
	const int32 Seed = Request.NoiseParams.Seed;
	Out.Terrain = Out.Add(SurfaceOrigin, Request.NoiseParams);
	if (BiomeConfig && BiomeConfig->bEnableContinentalness)
	{
		Out.Continent = Out.Add(SurfaceOrigin, FVoxelNoise::MakeFieldParams(Seed + BiomeConfig->ContinentalnessSeedOffset, BiomeConfig->ContinentalnessNoiseFrequency));
	}
	// Climate: the seeds and frequencies the shader's TemperatureSeed / MoistureSeed carry (the biome config's, else the
	// no-config defaults)
	const bool bUseBiomes = Request.bEnableBiomes && BiomeConfig && BiomeConfig->BakedGpuBiomeCount > 0;
	Out.Temperature = Out.Add(SurfaceOrigin, bUseBiomes
		? FVoxelNoise::MakeFieldParams(Seed + BiomeConfig->TemperatureSeedOffset, BiomeConfig->TemperatureNoiseFrequency)
		: FVoxelNoise::MakeFieldParams(Seed + 1234, 0.00005f));
	Out.Moisture = Out.Add(SurfaceOrigin, bUseBiomes
		? FVoxelNoise::MakeFieldParams(Seed + BiomeConfig->MoistureSeedOffset, BiomeConfig->MoistureNoiseFrequency)
		: FVoxelNoise::MakeFieldParams(Seed + 5678, 0.00007f));

	if (Request.bEnableCaves && Request.CaveConfiguration && Request.CaveConfiguration->bEnableCaves)
	{
		// Lane k is the k-th generated layer (UVoxelCaveConfiguration::GetGeneratedLayers, D243), as in
		// BuildDensityShaderParameters
		TArray<int32, TInlineAllocator<4>> Generated;
		Request.CaveConfiguration->GetGeneratedLayers(Generated);
		for (int32 LayerIdx = 0; LayerIdx < Generated.Num(); ++LayerIdx)
		{
			const FCaveLayerConfig& Layer = Request.CaveConfiguration->CaveLayers[Generated[LayerIdx]];
			// The layer's VerticalScale acts along local up on a planet (the altitude scaled), along Z on a heightmap world
			// (FVoxelCPUNoiseGenerator::SampleCaveLayer)
			const FVector CaveOrigin = bPlanet
				? FSphericalPlanetWorldMode::ScaleAltitudeRelative(Out.AnchorRelative, R, Layer.VerticalScale)
				: FVector(Out.AnchorRelative.X, Out.AnchorRelative.Y, Out.AnchorRelative.Z * Layer.VerticalScale);
			FVoxelNoiseParams Field;
			Field.NoiseType = EVoxelNoiseType::Simplex;
			Field.Octaves = Layer.Octaves;
			Field.Lacunarity = Layer.Lacunarity;
			Field.Persistence = Layer.Persistence;
			Field.Frequency = Layer.Frequency;
			reinterpret_cast<int32*>(&Out.Cave)[LayerIdx] = Out.Add(CaveOrigin, Field);
			Field.Frequency = Layer.Frequency * Layer.SecondNoiseFrequencyScale;
			Out.Add(CaveOrigin, Field);
		}
	}

	if (bUseBiomes)
	{
		Out.Ore = Out.NumSplits();
		const TArray<FVector4f>& Ores = BiomeConfig->BakedGpuOreVeins;
		for (int32 Record = 0; Record + 2 < Ores.Num(); Record += 3)
		{
			// The baked record (UVoxelBiomeConfiguration::BuildGpuData): [.., Shape][Frequency, .., SeedOffset, ..][StreakStretch, ..]
			FOreVeinConfig Ore;
			Ore.Shape = static_cast<EOreVeinShape>(FMath::RoundToInt32(Ores[Record].W));
			Ore.Frequency = Ores[Record + 1].X;
			Ore.SeedOffset = FMath::RoundToInt32(Ores[Record + 1].Z);
			Ore.StreakStretch = Ores[Record + 2].X;
			const bool bStreak = Ore.Shape == EOreVeinShape::Streak;
			const FVector StreakDir = FVoxelCPUNoiseGenerator::GetPlanetOreStreakDirection(Ore);
			const float Factor = bStreak ? static_cast<float>(1.0 - 1.0 / FMath::Max(Ore.StreakStretch, 1.0f)) : 0.0f;
			Out.Data.Add(FVector4f(FVector3f(StreakDir), Factor));
			Out.Data.Add(FVector4f(0.0f));
			Out.Add(FVoxelCPUNoiseGenerator::GetPlanetOreSamplePoint(Out.AnchorRelative, Ore),
				FVoxelNoise::MakeFieldParams(Seed + Ore.SeedOffset, Ore.Frequency));
		}
	}

	// The 3D relief (FVoxelRelief3D::Noise, RegionMask): the relief's noise at the corner with its Z scaled by the
	// vertical scale, as a cave layer's; the region mask's at (X, Y, 0). Added last, so the other fields' slots are as
	// they are without the relief.
	if (UsesGpuRelief3D(Request))
	{
		const FVoxelRelief3DParams& Relief = Request.Relief3D;
		FVoxelNoiseParams Field;
		Field.NoiseType = EVoxelNoiseType::Simplex;
		Field.Seed = Relief.Seed;
		Field.Frequency = Relief.Frequency;
		Field.Octaves = Relief.Octaves;
		Field.Lacunarity = VOXELGEN_RELIEF_LACUNARITY;
		Field.Persistence = VOXELGEN_RELIEF_PERSISTENCE;
		Out.Relief = Out.Add(FVector(Out.AnchorRelative.X, Out.AnchorRelative.Y, Out.AnchorRelative.Z * Relief.VerticalScale), Field);
		if (Relief.bRegionMask)
		{
			FVoxelNoiseParams Mask = Field;
			Mask.Seed = Relief.MaskSeed;
			Mask.Frequency = Relief.MaskFrequency;
			Mask.Octaves = VOXELGEN_RELIEF_MASK_OCTAVES;
			Out.ReliefMask = Out.Add(FVector(Out.AnchorRelative.X, Out.AnchorRelative.Y, 0.0), Mask);
		}
	}

	// The erosion field (FInfinitePlaneWorldMode::SampleErosion): continentalness's kind of field at (X, Y, 0). Added
	// last and only with the field on, so every other slot is where it is without it.
	if (UsesGpuErosion(Request))
	{
		Out.Erosion = Out.Add(SurfaceOrigin, FVoxelNoise::MakeFieldParams(Seed + BiomeConfig->ErosionSeedOffset, BiomeConfig->ErosionNoiseFrequency));
	}
	return Out;
}

/**
 * A StructuredBuffer<float> SRV from a float array; an empty array gives a 1-element stand-in (the shader gates on its flag).
 */
static FRDGBufferSRVRef CreateFloatStructuredSRV(FRDGBuilder& GraphBuilder, const TArray<float>& Data, const TCHAR* Name)
{
	static const float Dummy = 0.0f;
	const int32 Num = FMath::Max(Data.Num(), 1);
	const void* Src = Data.Num() > 0 ? static_cast<const void*>(Data.GetData()) : static_cast<const void*>(&Dummy);
	FRDGBufferRef Buffer = CreateStructuredBuffer(GraphBuilder, Name, sizeof(float), Num, Src, static_cast<uint64>(Num) * sizeof(float));
	return GraphBuilder.CreateSRV(Buffer);
}

static FRDGBufferSRVRef CreateFloat4StructuredSRV(FRDGBuilder& GraphBuilder, const TArray<FVector4f>& Data, const TCHAR* Name)
{
	static const FVector4f Dummy(0.0f, 0.0f, 0.0f, 0.0f);
	const int32 Num = FMath::Max(Data.Num(), 1);
	const void* Src = Data.Num() > 0 ? static_cast<const void*>(Data.GetData()) : static_cast<const void*>(&Dummy);
	FRDGBufferRef Buffer = CreateStructuredBuffer(GraphBuilder, Name, sizeof(FVector4f), Num, Src, static_cast<uint64>(Num) * sizeof(FVector4f));
	return GraphBuilder.CreateSRV(Buffer);
}

/**
 * The density shader's variant for a request: the region terms (the erosion field, the shape curve) compiled in only
 * where the request uses one of them, the same conditions that set ErosionEnabled and NoiseShapeEnabled; otherwise the
 * variant whose height step and biome gate are the ones from before the terms, so a world without them keeps its GPU output.
 * The ravines' cut likewise only where the request's world has ravines (UsesGpuRavines), so a world without them
 * compiles none of its code, the cave entrances' tubes only where it has entrances (UsesGpuCaveEntrances), and the
 * deep rock only where its setting is on for the chunk's biome path (UsesGpuDeepRock).
 *
 * @param Request The generation request
 * @return The permutation vector to fetch FGenerateVoxelDensityCS with
 */
static FGenerateVoxelDensityCS::FPermutationDomain DensityShaderPermutation(const FVoxelNoiseGenerationRequest& Request)
{
	FGenerateVoxelDensityCS::FPermutationDomain Permutation;
	Permutation.Set<FGenerateVoxelDensityCS::FTerrainRegions>(UsesGpuErosion(Request) || UsesGpuNoiseShape(Request));
	Permutation.Set<FGenerateVoxelDensityCS::FRavines>(UsesGpuRavines(Request));
	Permutation.Set<FGenerateVoxelDensityCS::FCaveEntrances>(UsesGpuCaveEntrances(Request));
	Permutation.Set<FGenerateVoxelDensityCS::FDeepRock>(UsesGpuDeepRock(Request));
	return Permutation;
}

static FGenerateVoxelDensityCS::FParameters* BuildDensityShaderParameters(
	FRDGBuilder& GraphBuilder,
	const FVoxelNoiseGenerationRequest& Request,
	FRDGBufferRef VoxelBuffer,
	const FVoxelChunkWaterColumns& WaterColumns,
	FRDGBufferSRVRef WaterColumnSRV,
	const FVoxelChunkReliefColumns& ReliefKeep)
{
	FGenerateVoxelDensityCS::FParameters* Parameters = GraphBuilder.AllocParameters<FGenerateVoxelDensityCS::FParameters>();
	Parameters->ChunkWorldPosition = FVector3f(Request.GetChunkWorldPosition());
	Parameters->ChunkSize = Request.ChunkSize;
	Parameters->VoxelSize = Request.VoxelSize;
	Parameters->LODLevel = Request.LODLevel;
	Parameters->NoiseType = static_cast<int32>(Request.NoiseParams.NoiseType);
	Parameters->NoiseSeed = Request.NoiseParams.Seed;
	Parameters->NoiseOctaves = Request.NoiseParams.Octaves;
	Parameters->NoiseFrequency = Request.NoiseParams.Frequency;
	Parameters->NoiseLacunarity = Request.NoiseParams.Lacunarity;
	Parameters->NoisePersistence = Request.NoiseParams.Persistence;
	// The terrain sum's ridged mode: off, ridged on the classic gradient table for a planet, ridged on the turned table for
	// a heightmap world (FVoxelNoise::HeightmapGradients, the CPU's rule; D235, G378)
	Parameters->NoiseRidged = !Request.NoiseParams.bRidged ? VOXELGEN_RIDGED_OFF
		: (Request.WorldMode == EWorldMode::SphericalPlanet
			|| FVoxelNoise::HeightmapGradients(Request.NoiseParams) == EVoxelSimplexGradients::Classic)
			? VOXELGEN_RIDGED_CLASSIC : VOXELGEN_RIDGED_TURNED;
	Parameters->WorldMode = static_cast<int32>(Request.WorldMode);
	Parameters->SeaLevel = Request.SeaLevel;
	Parameters->HeightScale = Request.HeightScale;
	Parameters->BaseHeight = Request.BaseHeight;
	Parameters->OutputVoxelData = GraphBuilder.CreateUAV(VoxelBuffer);

	// Continentalness parameters — zero-initialize curve arrays
	Parameters->ContinentalnessEnabled = 0;
	Parameters->ContinentalnessSeed = 0;
	Parameters->ContinentalnessFrequency = 0.00002f;
	Parameters->ContinentalnessEqualize = 0;
	Parameters->ContinentalnessCurveSamples = 0;
	// SHADER_PARAMETER_SCALAR_ARRAY packs floats into FVector4f (4 per element)
	for (int32 i = 0; i < 8; ++i)
	{
		Parameters->ContinentalnessHeightCurve[i] = FVector4f(0.0f);
		Parameters->ContinentalnessHeightScaleCurve[i] = FVector4f(0.0f);
	}

	if (Request.BiomeConfiguration && Request.BiomeConfiguration->bEnableContinentalness)
	{
		const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;
		Parameters->ContinentalnessEnabled = 1;
		Parameters->ContinentalnessSeed = Request.NoiseParams.Seed + BiomeConfig->ContinentalnessSeedOffset;
		Parameters->ContinentalnessFrequency = BiomeConfig->ContinentalnessNoiseFrequency;
		Parameters->ContinentalnessEqualize = BiomeConfig->bEqualizeContinentalness ? 1 : 0;

		const int32 BakedSamples = BiomeConfig->BakedHeightCurve.Num();
		if (BakedSamples <= 32)
		{
			// The 32-sample bake: upload the baked curve arrays to the shader, 4 floats per FVector4f
			const int32 NumSamples = FMath::Min(BakedSamples, 32);
			Parameters->ContinentalnessCurveSamples = NumSamples;
			for (int32 i = 0; i < NumSamples; ++i)
			{
				const int32 VecIdx = i / 4;
				const int32 CompIdx = i % 4;
				reinterpret_cast<float*>(&Parameters->ContinentalnessHeightCurve[VecIdx])[CompIdx] = BiomeConfig->BakedHeightCurve[i];
				reinterpret_cast<float*>(&Parameters->ContinentalnessHeightScaleCurve[VecIdx])[CompIdx] = BiomeConfig->BakedHeightScaleCurve[i];
			}
		}
		else
		{
			// The fine bake: the shader reads the curves from the curve tables' first two
			Parameters->ContinentalnessCurveSamples = BakedSamples;
		}
	}

	// The erosion field and the shape curve (TerrainRegions.ush): read on a heightmap world whose configuration turns them on
	const bool bErosion = UsesGpuErosion(Request);
	const bool bNoiseShape = UsesGpuNoiseShape(Request);
	Parameters->ErosionEnabled = bErosion ? 1 : 0;
	Parameters->ErosionSeed = bErosion ? Request.NoiseParams.Seed + Request.BiomeConfiguration->ErosionSeedOffset : 0;
	Parameters->ErosionFrequency = bErosion ? Request.BiomeConfiguration->ErosionNoiseFrequency : 0.0f;
	Parameters->ErosionEqualize = (bErosion && Request.BiomeConfiguration->bEqualizeErosion) ? 1 : 0;
	Parameters->NoiseShapeEnabled = bNoiseShape ? 1 : 0;

	// The curve tables: the configuration's when the shader reads any of them (the fine bake, the erosion's three, the
	// shape), else the empty array's stand-in. The configuration's are taken when every table the shader reads holds that
	// curve's baked samples; otherwise (its GPU data never built, or built before a curve changed) they are packed here
	// for the chunk.
	TArray<FVector4f> PackedCurveTables;
	const TArray<FVector4f>* CurveTables = &PackedCurveTables;
	const bool bFineContinentalness = Parameters->ContinentalnessCurveSamples > 32;
	if (bFineContinentalness || bErosion || bNoiseShape)
	{
		const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;
		constexpr int32 Float4sPerTable = VOXELGEN_FINE_CURVE_SAMPLES / 4;
		// Each table the shader reads, with the baked curve it must hold
		struct FTableSource
		{
			int32 Table;
			const TArray<float>* Samples;
		};
		TArray<FTableSource, TInlineAllocator<VOXELGEN_CURVE_TABLE_COUNT>> Sources;
		if (bFineContinentalness)
		{
			Sources.Add({ VOXELGEN_CURVE_TABLE_CONT_OFFSET, &BiomeConfig->BakedHeightCurve });
			Sources.Add({ VOXELGEN_CURVE_TABLE_CONT_SCALE, &BiomeConfig->BakedHeightScaleCurve });
		}
		if (bErosion)
		{
			Sources.Add({ VOXELGEN_CURVE_TABLE_ERO_SCALE, &BiomeConfig->BakedErosionHeightScale });
			Sources.Add({ VOXELGEN_CURVE_TABLE_ERO_RIDGE, &BiomeConfig->BakedErosionRidge });
			Sources.Add({ VOXELGEN_CURVE_TABLE_ERO_SHAPE_WEIGHT, &BiomeConfig->BakedErosionShapeWeight });
		}
		if (bNoiseShape)
		{
			Sources.Add({ VOXELGEN_CURVE_TABLE_NOISE_SHAPE, &BiomeConfig->BakedNoiseShape });
		}

		// The configuration's tables hold the curves when they are all there and each table read equals its curve's samples
		const TArray<FVector4f>& Baked = BiomeConfig->BakedGpuCurveTables;
		bool bBakedHoldsCurves = Baked.Num() == VOXELGEN_CURVE_TABLE_COUNT * Float4sPerTable;
		for (const FTableSource& Source : Sources)
		{
			bBakedHoldsCurves = bBakedHoldsCurves && Source.Samples->Num() == VOXELGEN_FINE_CURVE_SAMPLES
				&& FMemory::Memcmp(&Baked[Source.Table * Float4sPerTable], Source.Samples->GetData(), VOXELGEN_FINE_CURVE_SAMPLES * sizeof(float)) == 0;
		}
		if (bBakedHoldsCurves)
		{
			CurveTables = &Baked;
		}
		else
		{
			// Once a process: a configuration in this state stays so for every chunk until its GPU data is built again
			static std::atomic<bool> bWarned(false);
			if (!bWarned.exchange(true))
			{
				UE_LOG(LogVoxelGeneration, Warning,
					TEXT("The biome configuration %s reads curve tables that its GPU data does not hold (BuildGpuData was not called after its curves were baked): packing them for each chunk"),
					*BiomeConfig->GetName());
			}
			if (bFineContinentalness)
			{
				Parameters->ContinentalnessCurveSamples = FMath::Min3(Parameters->ContinentalnessCurveSamples, BiomeConfig->BakedHeightScaleCurve.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
			}
			PackedCurveTables.SetNumZeroed(VOXELGEN_CURVE_TABLE_COUNT * Float4sPerTable);
			for (const FTableSource& Source : Sources)
			{
				UVoxelBiomeConfiguration::PackGpuCurveTable(PackedCurveTables, Source.Table, *Source.Samples);
			}
		}
	}
	Parameters->TerrainCurveTables = CreateFloat4StructuredSRV(GraphBuilder, *CurveTables, TEXT("VoxelTerrainCurveTables"));

	// Water level parameters
	Parameters->WaterLevelEnabled = Request.bEnableWaterLevel ? 1 : 0;
	Parameters->WaterLevelHeight = Request.WaterLevel;

	// Cave parameters — zero-initialize packed vectors
	Parameters->CaveEnabled = 0;
	Parameters->CaveLayerCount = 0;
	Parameters->CaveLayerType = FIntVector4(0, 0, 0, 0);
	Parameters->CaveLayerSeed = FIntVector4(0, 0, 0, 0);
	Parameters->CaveLayerSeed2 = FIntVector4(0, 0, 0, 0);
	Parameters->CaveLayerFrequency = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerFrequency2 = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerOctaves = FIntVector4(0, 0, 0, 0);
	Parameters->CaveLayerPersistence = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerLacunarity = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerThreshold = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerCarveStrength = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerCarveFalloff = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerMinDepth = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerMaxDepth = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerDepthFadeWidth = FVector4f(0, 0, 0, 0);
	Parameters->CaveLayerVerticalScale = FVector4f(0, 0, 0, 0);

	if (Request.bEnableCaves && Request.CaveConfiguration)
	{
		const UVoxelCaveConfiguration* CaveConfig = Request.CaveConfiguration;
		if (CaveConfig->bEnableCaves && CaveConfig->HasEnabledLayers())
		{
			Parameters->CaveEnabled = 1;
			// Lane k is the k-th generated layer (UVoxelCaveConfiguration::GetGeneratedLayers, D243), as in BuildNoiseOrigins
			TArray<int32, TInlineAllocator<4>> Generated;
			CaveConfig->GetGeneratedLayers(Generated);
			for (int32 LayerIdx = 0; LayerIdx < Generated.Num(); ++LayerIdx)
			{
				const FCaveLayerConfig& Layer = CaveConfig->CaveLayers[Generated[LayerIdx]];
				// Pack into vector components: [0]=X, [1]=Y, [2]=Z, [3]=W
				reinterpret_cast<int32*>(&Parameters->CaveLayerType)[LayerIdx] = static_cast<int32>(Layer.CaveType);
				reinterpret_cast<int32*>(&Parameters->CaveLayerSeed)[LayerIdx] = Request.NoiseParams.Seed + Layer.SeedOffset;
				reinterpret_cast<int32*>(&Parameters->CaveLayerSeed2)[LayerIdx] = Request.NoiseParams.Seed + Layer.SecondNoiseSeedOffset;
				reinterpret_cast<float*>(&Parameters->CaveLayerFrequency)[LayerIdx] = Layer.Frequency;
				reinterpret_cast<float*>(&Parameters->CaveLayerFrequency2)[LayerIdx] = Layer.Frequency * Layer.SecondNoiseFrequencyScale;
				reinterpret_cast<int32*>(&Parameters->CaveLayerOctaves)[LayerIdx] = Layer.Octaves;
				reinterpret_cast<float*>(&Parameters->CaveLayerPersistence)[LayerIdx] = Layer.Persistence;
				reinterpret_cast<float*>(&Parameters->CaveLayerLacunarity)[LayerIdx] = Layer.Lacunarity;
				reinterpret_cast<float*>(&Parameters->CaveLayerThreshold)[LayerIdx] = Layer.Threshold;
				reinterpret_cast<float*>(&Parameters->CaveLayerCarveStrength)[LayerIdx] = Layer.CarveStrength;
				reinterpret_cast<float*>(&Parameters->CaveLayerCarveFalloff)[LayerIdx] = Layer.CarveFalloff;
				reinterpret_cast<float*>(&Parameters->CaveLayerMinDepth)[LayerIdx] = Layer.MinDepth;
				reinterpret_cast<float*>(&Parameters->CaveLayerMaxDepth)[LayerIdx] = Layer.MaxDepth;
				reinterpret_cast<float*>(&Parameters->CaveLayerDepthFadeWidth)[LayerIdx] = Layer.DepthFadeWidth;
				reinterpret_cast<float*>(&Parameters->CaveLayerVerticalScale)[LayerIdx] = Layer.VerticalScale;
			}
			Parameters->CaveLayerCount = Generated.Num();
		}
	}

	// ==================== Biome / material (Phase B) ====================
	// Defaults mirror the CPU no-config fallback (VoxelCPUNoiseGenerator: seeds +1234/+5678, default freqs).
	Parameters->BiomeCount = 0;
	Parameters->BiomeBlendWidth = 0.15f;
	Parameters->TemperatureSeed = Request.NoiseParams.Seed + 1234;
	Parameters->TemperatureFrequency = 0.00005f;
	Parameters->MoistureSeed = Request.NoiseParams.Seed + 5678;
	Parameters->MoistureFrequency = 0.00007f;
	Parameters->ClimateEqualize = 0;
	Parameters->TemperatureLatitudeWeight = 0.0f;
	Parameters->TemperatureLapseRate = 0.0f;
	Parameters->EnableUnderwaterMaterials = 0;
	Parameters->BlendDitherBase = FVoxelBiomeBlendDither::GridBase(Request.ChunkCoord, Request.ChunkSize, Request.WorldOrigin, Request.VoxelSize);
	Parameters->DefaultUnderwaterMaterial = 3;

	const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;
	const bool bUseBiomes = Request.bEnableBiomes && BiomeConfig && BiomeConfig->BakedGpuBiomeCount > 0;
	if (bUseBiomes)
	{
		Parameters->BiomeCount = BiomeConfig->BakedGpuBiomeCount;
		Parameters->BiomeBlendWidth = FMath::Max(BiomeConfig->BiomeBlendWidth, 0.01f);
		Parameters->TemperatureSeed = Request.NoiseParams.Seed + BiomeConfig->TemperatureSeedOffset;
		Parameters->TemperatureFrequency = BiomeConfig->TemperatureNoiseFrequency;
		Parameters->MoistureSeed = Request.NoiseParams.Seed + BiomeConfig->MoistureSeedOffset;
		Parameters->MoistureFrequency = BiomeConfig->MoistureNoiseFrequency;
		Parameters->ClimateEqualize = BiomeConfig->bEqualizeClimate ? 1 : 0;
		Parameters->TemperatureLatitudeWeight = BiomeConfig->TemperatureLatitudeWeight;
		Parameters->TemperatureLapseRate = BiomeConfig->TemperatureLapseRate;
		Parameters->EnableUnderwaterMaterials = BiomeConfig->bEnableUnderwaterMaterials ? 1 : 0;
		Parameters->DefaultUnderwaterMaterial = BiomeConfig->DefaultUnderwaterMaterial;
	}
	Parameters->BiomeData = CreateFloat4StructuredSRV(
		GraphBuilder, bUseBiomes ? BiomeConfig->BakedGpuBiomes : TArray<FVector4f>(), TEXT("VoxelBiomeData"));

	// Height material rules + ore veins (Phase B). Baked into BakedGpu* by BuildGpuData; height rules
	// gated by bEnableHeightMaterials, ore ranges already zeroed per-biome when ore veins are disabled.
	Parameters->HeightRuleCount = (bUseBiomes && BiomeConfig->bEnableHeightMaterials) ? BiomeConfig->BakedGpuHeightRuleCount : 0;
	Parameters->OreVeinCount = bUseBiomes ? BiomeConfig->BakedGpuOreVeinCount : 0;
	Parameters->HeightRuleData = CreateFloat4StructuredSRV(
		GraphBuilder, bUseBiomes ? BiomeConfig->BakedGpuHeightRules : TArray<FVector4f>(), TEXT("VoxelHeightRuleData"));
	Parameters->OreVeinData = CreateFloat4StructuredSRV(
		GraphBuilder, bUseBiomes ? BiomeConfig->BakedGpuOreVeins : TArray<FVector4f>(), TEXT("VoxelOreVeinData"));

	// Cave-wall material override (Phase B) — from the cave configuration.
	Parameters->CaveWallOverrideEnabled = 0;
	Parameters->CaveWallMaterialID = 0;
	Parameters->CaveWallMaterialMinDepth = 0.0f;
	if (Request.bEnableCaves && Request.CaveConfiguration && Request.CaveConfiguration->bOverrideCaveWallMaterial)
	{
		Parameters->CaveWallOverrideEnabled = 1;
		Parameters->CaveWallMaterialID = Request.CaveConfiguration->CaveWallMaterialID;
		Parameters->CaveWallMaterialMinDepth = Request.CaveConfiguration->CaveWallMaterialMinDepth;
	}

	// The deep rock (G407): the biome configuration's, on its biome path of a heightmap world only, as the CPU generator's
	// heightmap path reads it; only the variant with the deep rock (FDeepRock, chosen by the same test) declares them.
	Parameters->DeepRockEnabled = 0;
	Parameters->DeepRockMaterialID = 0;
	Parameters->DeepRockMinDepth = 0.0f;
	Parameters->DeepRockBlendDepth = 0.0f;
	if (UsesGpuDeepRock(Request))
	{
		Parameters->DeepRockEnabled = 1;
		Parameters->DeepRockMaterialID = BiomeConfig->DeepRockMaterialID;
		Parameters->DeepRockMinDepth = BiomeConfig->DeepRockMinDepth;
		Parameters->DeepRockBlendDepth = BiomeConfig->DeepRockBlendDepth;
	}

	// The planet noise's per-chunk origins and the anchor they belong to (WM-BP5).
	// (every world mode since MP4: a heightmap chunk's origins at its origin corner)
	const bool bPlanetChunk = Request.WorldMode == EWorldMode::SphericalPlanet;
	const FNoiseOrigins Origins = BuildNoiseOrigins(Request);
	const double AnchorDist = bPlanetChunk ? Origins.AnchorRelative.Size() : 0.0;
	const FVector AnchorDir = bPlanetChunk
		? FSphericalPlanetWorldMode::GetDirectionFromCenter(Origins.AnchorRelative, FVector::ZeroVector)
		: FVector::UpVector;

	// Terrain conditioning zones (Phase B) — gathered game-side per chunk and copied onto the request;
	// flatten the terrain height toward each zone's target before the SDF (matches the CPU order).
	// A planet's zones (spherical SP-B10) are caps on the datum sphere, packed for the planet branch
	// (SphericalPlanet.ush PlanetApplyConditioning) relative to the chunk (WM-BP6): [the zone's datum point minus the
	// anchor's, in double, InnerRadius][FalloffWidth, TargetAltitude, Strength, 0], so the shader measures a short chord.
	// Each world mode uploads only its own kind of zone, as the CPU's ApplyToHeight / ApplyToAltitude skip the other.
	const bool bPlanetZones = Request.WorldMode == EWorldMode::SphericalPlanet;
	TArray<FVector4f> ConditioningData;
	ConditioningData.Reserve(Request.Conditioning.Zones.Num() * 2);
	int32 UploadedZones = 0;
	for (const FVoxelConditioningZone& Zone : Request.Conditioning.Zones)
	{
		if (Zone.IsRadial() != bPlanetZones)
		{
			continue;
		}
		if (bPlanetZones)
		{
			const double R = Request.SphericalPlanetParams.PlanetRadius;
			ConditioningData.Add(FVector4f(FVector3f(Zone.Direction.GetSafeNormal() * R - AnchorDir * R), Zone.InnerRadius));
			ConditioningData.Add(FVector4f(Zone.FalloffWidth, Zone.TargetHeight, Zone.Strength, 0.0f));
		}
		else
		{
			ConditioningData.Add(FVector4f(static_cast<float>(Zone.Center.X), static_cast<float>(Zone.Center.Y), Zone.InnerRadius, Zone.FalloffWidth));
			ConditioningData.Add(FVector4f(Zone.TargetHeight, Zone.Strength, 0.0f, 0.0f));
		}
		++UploadedZones;
	}
	Parameters->ConditioningZoneCount = UploadedZones;
	Parameters->ConditioningZoneData = CreateFloat4StructuredSRV(GraphBuilder, ConditioningData, TEXT("VoxelConditioningData"));

	// Terrain conditioning lines: the chunk's segment list, the same float4s the CPU generator evaluates
	// (FVoxelChunkLineSegments), walked by GpuApplyConditioningLines (ConditioningLines.ush) before the zones. A chunk no
	// line reaches uploads a count of 0.
	FVoxelChunkLineSegments LineSegments;
	FVoxelChunkLineSegments::Build(Request, LineSegments);
	Parameters->ConditioningLineSegmentCount = LineSegments.Num();
	Parameters->ConditioningLineData = CreateFloat4StructuredSRV(GraphBuilder, LineSegments.Data, TEXT("VoxelConditioningLineData"));

	// The valleys: the chunk's valley segments, the same float4s the CPU generator evaluates (FVoxelChunkValleySegments),
	// walked by GpuApplyValleys (Valleys.ush) after the island's falloff. A world with none uploads a count of 0.
	FVoxelChunkValleySegments ValleySegments;
	FVoxelChunkValleySegments::Build(Request, ValleySegments);
	Parameters->ValleySegmentCount = ValleySegments.Num();
	Parameters->ValleySeaLevel = ValleySegments.SeaLevel;
	Parameters->ValleyData = CreateFloat4StructuredSRV(GraphBuilder, ValleySegments.Data, TEXT("VoxelValleyData"));
	// The ravines: the same list's ravine pieces (D237), folded by GpuApplyRavines (Ravines.ush) into the valleys' height in
	// the variant with ravines, which alone declares them: there they are bound (the one zero row when the chunk's list has
	// none); the variant without ravines declares no ravine buffer, so a world without ravines binds none and makes and
	// uploads none per chunk.
	Parameters->RavineSegmentCount = ValleySegments.NumRavines();
	Parameters->RavineData = UsesGpuRavines(Request) ? CreateFloat4StructuredSRV(GraphBuilder, ValleySegments.RavineData, TEXT("VoxelRavineData")) : nullptr;
	// The cave entrances: the chunk's tube rows from the request's store (FVoxelChunkEntranceSegments, the same float4s
	// the CPU generator carves with), carved by GpuCaveEntranceDistance (CaveEntrances.ush) in the variant with cave
	// entrances, which alone declares them: there they are bound (the one zero row when no tunnel reaches the chunk); a
	// world without entrances builds, binds and uploads none.
	FVoxelChunkEntranceSegments EntranceSegments;
	if (UsesGpuCaveEntrances(Request))
	{
		FVoxelChunkEntranceSegments::Build(Request, EntranceSegments);
	}
	Parameters->CaveEntranceSegmentCount = EntranceSegments.Num();
	Parameters->CaveEntranceData = UsesGpuCaveEntrances(Request) ? CreateFloat4StructuredSRV(GraphBuilder, EntranceSegments.Data, TEXT("VoxelCaveEntranceData")) : nullptr;

	// The steep-face density, as the CPU generator reads it (FVoxelColumnHeights::Build): with the flag the line and valley
	// segment lists above were gathered one voxel wider, so a column one voxel outside the chunk sees what reaches it.
	Parameters->SlopeCorrectedDensity = Request.bSlopeCorrectedDensity ? 1u : 0u;

	// The 3D relief (Relief3D.ush), read as the CPU generator reads it (UsesGpuRelief3D): its settings, and the chunk's keep
	// weights (FVoxelChunkReliefColumns, built by the caller beside the water columns) uploaded when the table is not empty.
	const FVoxelRelief3DParams& Relief = Request.Relief3D;
	Parameters->Relief3DEnabled = UsesGpuRelief3D(Request) ? 1u : 0u;
	Parameters->ReliefAmplitude = Relief.Amplitude;
	Parameters->ReliefFrequency = Relief.Frequency;
	Parameters->ReliefVerticalScale = Relief.VerticalScale;
	Parameters->ReliefBias = Relief.Bias;
	Parameters->ReliefAboveHeightPull = Relief.AboveHeightPull;
	Parameters->ReliefOctaves = Relief.Octaves;
	Parameters->ReliefSeed = Relief.Seed;
	Parameters->ReliefMaskSeed = Relief.MaskSeed;
	Parameters->ReliefRegionMaskEnabled = Relief.bRegionMask ? 1u : 0u;
	Parameters->ReliefMaskFrequency = Relief.MaskFrequency;
	Parameters->ReliefMaskThreshold = Relief.MaskThreshold;
	Parameters->ReliefMaskFade = Relief.MaskFade;
	Parameters->ReliefSlopeWeightEnabled = Relief.bSlopeWeight ? 1u : 0u;
	Parameters->ReliefSlopeWeightStart = Relief.SlopeWeightStart;
	Parameters->ReliefSlopeWeightFull = Relief.SlopeWeightFull;
	Parameters->ReliefMinSlopeWeight = Relief.MinSlopeWeight;
	Parameters->ReliefWaterMargin = Relief.WaterMargin;
	Parameters->ReliefSuppressUnderSea = Relief.bSuppressUnderSea ? 1u : 0u;
	const bool bReliefKeep = Parameters->Relief3DEnabled != 0u && ReliefKeep.Keep.Num() == Request.ChunkSize * Request.ChunkSize;
	if (Parameters->Relief3DEnabled != 0u && !bReliefKeep && ReliefKeep.Keep.Num() > 0)
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("BuildDensityShaderParameters: %d relief keep weights for chunk %s, not %d; every column keeps 1"),
			ReliefKeep.Keep.Num(), *Request.ChunkCoord.ToString(), Request.ChunkSize * Request.ChunkSize);
	}
	Parameters->ReliefKeepEnabled = bReliefKeep ? 1 : 0;
	Parameters->ReliefKeepData = CreateFloatStructuredSRV(GraphBuilder, bReliefKeep ? ReliefKeep.Keep : TArray<float>(), TEXT("VoxelReliefKeep"));

	// The chunk's water columns where a lake or a river reach may reach it: the same float4s the CPU generator reads
	// (FVoxelChunkWaterColumns), a level per column or, on a planet, per down-line (the shift rows first, with the
	// lines' axis and direction, so the density pass finds a voxel's line). A chunk with one level uploads nothing: the
	// shader reads the level above, and the parameter stands on the line data's buffer.
	Parameters->WaterColumnsEnabled = WaterColumns.IsEmpty() ? 0 : 1;
	Parameters->WaterLineAxisA = WaterColumns.IsEmpty() ? 2 : WaterColumns.GetLines().AxisA;
	Parameters->WaterLineForward = (!WaterColumns.IsEmpty() && WaterColumns.GetLines().bForward) ? 1 : 0;
	Parameters->WaterColumnData = WaterColumnSRV ? WaterColumnSRV : Parameters->ConditioningLineData;

	// IslandBowl world-mode params (Phase C) — from the request; ignored by the shader unless WorldMode==IslandBowl.
	Parameters->IslandShape = static_cast<int32>(Request.IslandParams.Shape);
	Parameters->IslandFalloffType = static_cast<int32>(Request.IslandParams.FalloffType);
	Parameters->IslandRadius = Request.IslandParams.IslandRadius;
	Parameters->IslandSizeY = Request.IslandParams.SizeY;
	Parameters->IslandFalloffWidth = Request.IslandParams.FalloffWidth;
	Parameters->IslandCenterX = Request.IslandParams.CenterX;
	Parameters->IslandCenterY = Request.IslandParams.CenterY;
	Parameters->IslandEdgeHeight = Request.IslandParams.EdgeHeight;
	Parameters->IslandSeabedDepth = Request.IslandParams.SeabedDepth;
	Parameters->IslandSeabedSlopeWidth = Request.IslandParams.SeabedSlopeWidth;

	// SphericalPlanet world-mode params (spherical Phase 2, SP-B4) — from the request, which
	// FVoxelWorldModeFactory::FillGenerationRequest fills; ignored by the shader unless WorldMode==SphericalPlanet.
	// Chunk-relative (spherical Phase 6, WM-BP6): every value of size R is reduced in double here, the sea to an altitude and
	// the chunk origin to an integer base and a fraction (the ore Rarity key), so the shader sees only small floats.
	// The chunk origin's integer base and fraction: relative to the planet centre on a planet, absolute on a heightmap world
	// (the ore Rarity key hashes the position rounded to whole uu, MP4 on heightmaps too).
	const FSphericalPlanetParams& Planet = Request.SphericalPlanetParams;
	const FVector ChunkPlanetRelative = Request.GetChunkWorldPosition() - (bPlanetChunk ? Planet.PlanetCenter : FVector::ZeroVector);
	const FVector ChunkBase(FMath::FloorToDouble(ChunkPlanetRelative.X), FMath::FloorToDouble(ChunkPlanetRelative.Y), FMath::FloorToDouble(ChunkPlanetRelative.Z));
	Parameters->PlanetRadius = static_cast<float>(Planet.PlanetRadius);
	Parameters->PlanetMaxTerrainHeight = Planet.MaxTerrainHeight;
	Parameters->PlanetMaxTerrainDepth = Planet.MaxTerrainDepth;
	Parameters->PlanetWaterAltitude = static_cast<float>(Request.WaterRadius - Planet.PlanetRadius);
	Parameters->ChunkBaseInt = FIntVector(static_cast<int32>(ChunkBase.X), static_cast<int32>(ChunkBase.Y), static_cast<int32>(ChunkBase.Z));
	Parameters->ChunkBaseFrac = FVector3f(ChunkPlanetRelative - ChunkBase);

	Parameters->NoiseOrigins = CreateFloat4StructuredSRV(GraphBuilder, Origins.Data, TEXT("VoxelNoiseOrigins"));
	Parameters->TerrainNoiseOrigin = Origins.Terrain;
	Parameters->ContinentNoiseOrigin = Origins.Continent;
	Parameters->TemperatureNoiseOrigin = Origins.Temperature;
	Parameters->MoistureNoiseOrigin = Origins.Moisture;
	Parameters->CaveNoiseOrigin = Origins.Cave;
	Parameters->OreNoiseOrigin = Origins.Ore;
	Parameters->ReliefNoiseOrigin = Origins.Relief;
	Parameters->ReliefMaskNoiseOrigin = Origins.ReliefMask;
	Parameters->ErosionNoiseOrigin = Origins.Erosion;
	Parameters->PlanetAnchorLocal = Origins.AnchorLocal;
	Parameters->PlanetAnchorDir = FVector3f(AnchorDir);
	Parameters->PlanetAnchorDist = static_cast<float>(AnchorDist);
	Parameters->PlanetAnchorAltitude = static_cast<float>(AnchorDist - Planet.PlanetRadius);

	// The cave configuration's underwater minimum depth and biome overrides — every world-mode branch applies them as
	// the CPU's CalculateCaveDensity does (GpuCaveCarve).
	TArray<FVector4f> CaveOverrideData;
	Parameters->CaveUnderwaterMinDepth = 0.0f;
	Parameters->CaveOverridesOnlyDeepen = 0;
	if (Request.bEnableCaves && Request.CaveConfiguration)
	{
		Parameters->CaveUnderwaterMinDepth = Request.CaveConfiguration->UnderwaterMinDepth;
		// An override only raises a layer's own minimum depth (D244)
		Parameters->CaveOverridesOnlyDeepen = Request.CaveConfiguration->bOverridesOnlyDeepen ? 1 : 0;
		for (const FBiomeCaveOverride& Override : Request.CaveConfiguration->BiomeOverrides)
		{
			CaveOverrideData.Add(FVector4f(static_cast<float>(Override.BiomeID), Override.CaveScale, Override.MinDepthOverride, 0.0f));
		}
	}
	// The world's floor (D228): its Z less the chunk origin's, formed in double as the CPU generator forms it, so the
	// caves and the tubes fade out over the same voxels (GpuCaveFloorFade)
	Parameters->CaveFloorEnabled = Request.bCaveFloor ? 1 : 0;
	Parameters->CaveFloorOffsetZ = Request.bCaveFloor ? static_cast<float>(Request.CaveFloorZ - Request.GetChunkWorldPosition().Z) : 0.0f;
	Parameters->CaveBiomeOverrideCount = CaveOverrideData.Num();
	Parameters->CaveBiomeOverrideData = CreateFloat4StructuredSRV(GraphBuilder, CaveOverrideData, TEXT("VoxelCaveBiomeOverrideData"));

	return Parameters;
}

// ==================== FVoxelGPUNoiseGenerator Implementation ====================

FVoxelGPUNoiseGenerator::FGenerationResult::~FGenerationResult()
{
	if (DensityReadback)
	{
		delete DensityReadback;
		DensityReadback = nullptr;
	}
}

FVoxelGPUNoiseGenerator::FVoxelGPUNoiseGenerator()
{
}

FVoxelGPUNoiseGenerator::~FVoxelGPUNoiseGenerator()
{
	if (bIsInitialized)
	{
		Shutdown();
	}
}

bool FVoxelGPUNoiseGenerator::CanRunInThisProcess(FString* OutWhyNot)
{
	// FApp::CanEverRender is the renderer's own question (the voxel renderer asks it before it draws): false in a
	// dedicated server process, under -nullrhi and in a commandlet. PIE's dedicated server is a world in the editor's
	// process, which renders.
	if (!FApp::CanEverRender())
	{
		if (OutWhyNot)
		{
			*OutWhyNot = IsRunningDedicatedServer() ? TEXT("a dedicated server process has no renderer")
				: IsRunningCommandlet() ? TEXT("a commandlet does not render")
				: TEXT("the process does not render (-nullrhi)");
		}
		return false;
	}
	// The compute shaders come from the global shader map; GetGlobalShaderMap asserts when it is absent (G289).
	if (GGlobalShaderMap[GShaderPlatformForFeatureLevel[GMaxRHIFeatureLevel]] == nullptr)
	{
		if (OutWhyNot)
		{
			*OutWhyNot = TEXT("the process has no global shader map");
		}
		return false;
	}
	return true;
}

void FVoxelGPUNoiseGenerator::Initialize()
{
	if (bIsInitialized)
	{
		return;
	}

	bIsInitialized = true;
	UE_LOG(LogVoxelGeneration, Log, TEXT("GPU Noise Generator initialized"));
}

void FVoxelGPUNoiseGenerator::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}

	// Wait for any pending render commands
	FlushRenderingCommands();

	FScopeLock Lock(&ResultsLock);
	GenerationResults.Empty();
	bIsInitialized = false;

	UE_LOG(LogVoxelGeneration, Log, TEXT("GPU Noise Generator shutdown"));
}

FVoxelGenerationHandle FVoxelGPUNoiseGenerator::GenerateChunkAsync(
	const FVoxelNoiseGenerationRequest& Request,
	FOnVoxelGenerationComplete OnComplete)
{
	uint64 RequestId = NextRequestId++;
	FVoxelGenerationHandle Handle(RequestId);

	// Create result entry
	TSharedPtr<FGenerationResult> Result = MakeShared<FGenerationResult>();
	Result->ChunkSize = Request.ChunkSize;
	{
		FScopeLock Lock(&ResultsLock);
		GenerationResults.Add(RequestId, Result);
	}

	// Dispatch compute shader on render thread
	DispatchComputeShader(Request, RequestId, Result, OnComplete);

	return Handle;
}

void FVoxelGPUNoiseGenerator::DispatchComputeShader(
	const FVoxelNoiseGenerationRequest& Request,
	uint64 RequestId,
	TSharedPtr<FGenerationResult> Result,
	FOnVoxelGenerationComplete OnComplete)
{
	// Capture request data for lambda
	FVoxelNoiseGenerationRequest CapturedRequest = Request;

	ENQUEUE_RENDER_COMMAND(GenerateVoxelDensity)(
		[CapturedRequest, RequestId, Result, OnComplete](FRHICommandListImmediate& RHICmdList)
		{
			const int32 ChunkSize = CapturedRequest.ChunkSize;
			const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;

			// Create RDG builder following GPU_PIPELINE.md pattern
			FRDGBuilder GraphBuilder(RHICmdList);

			// Create output buffer using RDG pattern from GPU_PIPELINE.md
			FRDGBufferDesc VoxelBufferDesc = FRDGBufferDesc::CreateStructuredDesc(
				sizeof(uint32),
				TotalVoxels
			);
			FRDGBufferRef VoxelBuffer = GraphBuilder.CreateBuffer(VoxelBufferDesc, TEXT("VoxelDensityBuffer"));

			// Populate shader parameters (shared with the streaming BeginGenerateChunkGPU path via
			// BuildDensityShaderParameters — single source of truth so both dispatch bit-identically).
			// The chunk's water columns where a lake or a river reach may reach it (the request carries the bodies): built
			// once and uploaded once, read by the density pass and the fill. Empty, and no buffer, for every other chunk.
			FVoxelChunkWaterColumns WaterColumns;
			FVoxelChunkWaterColumns::Build(CapturedRequest, WaterColumns);
			const FRDGBufferSRVRef WaterColumnSRV = WaterColumns.IsEmpty() ? nullptr
				: CreateFloat4StructuredSRV(GraphBuilder, WaterColumns.Data, TEXT("VoxelWaterColumns"));
			// The chunk's keep weights for the 3D relief (zones, lines, valleys, water bodies), as the CPU generator builds
			// them from the same request; empty without the relief (a stand-in is uploaded).
			FVoxelChunkReliefColumns ReliefKeep;
			if (UsesGpuRelief3D(CapturedRequest))
			{
				FVoxelChunkReliefColumns::Build(CapturedRequest, ReliefKeep);
			}

			FGenerateVoxelDensityCS::FParameters* Parameters = BuildDensityShaderParameters(GraphBuilder, CapturedRequest, VoxelBuffer, WaterColumns, WaterColumnSRV, ReliefKeep);

			// Get shader: the variant with the region terms only where the request uses them
			TShaderMapRef<FGenerateVoxelDensityCS> ComputeShader(GetGlobalShaderMap(GMaxRHIFeatureLevel), DensityShaderPermutation(CapturedRequest));

			// Calculate dispatch dimensions (4x4x4 thread groups)
			const int32 ThreadGroupSize = 4;
			FIntVector GroupCount(
				FMath::DivideAndRoundUp(ChunkSize, ThreadGroupSize),
				FMath::DivideAndRoundUp(ChunkSize, ThreadGroupSize),
				FMath::DivideAndRoundUp(ChunkSize, ThreadGroupSize)
			);

			// Add compute pass using RDG pattern from GPU_PIPELINE.md
			FComputeShaderUtils::AddPass(
				GraphBuilder,
				RDG_EVENT_NAME("GenerateVoxelDensity"),
				ComputeShader,
				Parameters,
				GroupCount
			);

			// Post-passes (water fill + underground classification) — finished data on the GPU
			AddVoxelPostPassDispatches(GraphBuilder, CapturedRequest, VoxelBuffer, WaterColumns, WaterColumnSRV);

			// Extract the buffer to persist it beyond graph execution
			GraphBuilder.QueueBufferExtraction(VoxelBuffer, &Result->OutputBuffer);

			// Execute the graph
			GraphBuilder.Execute();

			// Create handle for callback
			FVoxelGenerationHandle Handle(RequestId);
			Handle.bIsComplete = true;
			Handle.bWasSuccessful = true;

			// Call completion callback on game thread
			if (OnComplete.IsBound())
			{
				AsyncTask(ENamedThreads::GameThread, [OnComplete, Handle]()
				{
					OnComplete.Execute(Handle, true);
				});
			}
		}
	);
}

FVoxelGenerationHandle FVoxelGPUNoiseGenerator::BeginGenerateChunkGPU(const FVoxelNoiseGenerationRequest& Request)
{
	if (!bIsInitialized)
	{
		return FVoxelGenerationHandle();
	}

	const uint64 RequestId = NextRequestId++;

	TSharedPtr<FGenerationResult> Result = MakeShared<FGenerationResult>();
	Result->ChunkSize = Request.ChunkSize;
	Result->TotalVoxels = Request.ChunkSize * Request.ChunkSize * Request.ChunkSize;
	{
		FScopeLock Lock(&ResultsLock);
		GenerationResults.Add(RequestId, Result);
	}

	FVoxelNoiseGenerationRequest CapturedRequest = Request;
	const int32 TotalVoxels = Result->TotalVoxels;
	const uint32 BufferSize = static_cast<uint32>(TotalVoxels) * sizeof(uint32);

	// Dispatch the compute pass and enqueue a non-blocking readback in a single render-graph pass.
	ENQUEUE_RENDER_COMMAND(GenerateVoxelDensityAsync)(
		[CapturedRequest, Result, TotalVoxels, BufferSize](FRHICommandListImmediate& RHICmdList)
		{
			const int32 ChunkSize = CapturedRequest.ChunkSize;

			FRDGBuilder GraphBuilder(RHICmdList);

			FRDGBufferDesc VoxelBufferDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), TotalVoxels);
			FRDGBufferRef VoxelBuffer = GraphBuilder.CreateBuffer(VoxelBufferDesc, TEXT("VoxelDensityBufferAsync"));

			// The chunk's water columns where a lake or a river reach may reach it (the request carries the bodies): built
			// once and uploaded once, read by the density pass and the fill. Empty, and no buffer, for every other chunk.
			FVoxelChunkWaterColumns WaterColumns;
			FVoxelChunkWaterColumns::Build(CapturedRequest, WaterColumns);
			const FRDGBufferSRVRef WaterColumnSRV = WaterColumns.IsEmpty() ? nullptr
				: CreateFloat4StructuredSRV(GraphBuilder, WaterColumns.Data, TEXT("VoxelWaterColumns"));
			// The chunk's keep weights for the 3D relief (zones, lines, valleys, water bodies), as the CPU generator builds
			// them from the same request; empty without the relief (a stand-in is uploaded).
			FVoxelChunkReliefColumns ReliefKeep;
			if (UsesGpuRelief3D(CapturedRequest))
			{
				FVoxelChunkReliefColumns::Build(CapturedRequest, ReliefKeep);
			}

			FGenerateVoxelDensityCS::FParameters* Parameters = BuildDensityShaderParameters(GraphBuilder, CapturedRequest, VoxelBuffer, WaterColumns, WaterColumnSRV, ReliefKeep);

			TShaderMapRef<FGenerateVoxelDensityCS> ComputeShader(GetGlobalShaderMap(GMaxRHIFeatureLevel), DensityShaderPermutation(CapturedRequest));

			const int32 ThreadGroupSize = 4;
			FIntVector GroupCount(
				FMath::DivideAndRoundUp(ChunkSize, ThreadGroupSize),
				FMath::DivideAndRoundUp(ChunkSize, ThreadGroupSize),
				FMath::DivideAndRoundUp(ChunkSize, ThreadGroupSize));

			FComputeShaderUtils::AddPass(
				GraphBuilder,
				RDG_EVENT_NAME("GenerateVoxelDensityAsync"),
				ComputeShader,
				Parameters,
				GroupCount);

			// Post-passes (water fill + underground classification) — the readback below returns
			// finished voxel data, so the game thread / workers do no per-voxel post-processing.
			AddVoxelPostPassDispatches(GraphBuilder, CapturedRequest, VoxelBuffer, WaterColumns, WaterColumnSRV);

			// Enqueue the async GPU→CPU copy into a readback within the same graph (no CPU stall).
			Result->DensityReadback = new FRHIGPUBufferReadback(TEXT("VoxelDensityReadback"));
			AddEnqueueCopyPass(GraphBuilder, Result->DensityReadback, VoxelBuffer, BufferSize);

			GraphBuilder.Execute();

			// Signal readiness AFTER the copy is recorded, so the game-thread poll never calls
			// IsReady() on a readback with no pending fence yet (would spuriously read true → empty data).
			Result->bReadbackEnqueued.store(true, std::memory_order_release);
		});

	return FVoxelGenerationHandle(RequestId);
}

EVoxelGPUReadbackStatus FVoxelGPUNoiseGenerator::PollGenerateChunkGPU(
	const FVoxelGenerationHandle& Handle,
	TArray<FVoxelData>& OutVoxelData)
{
	if (!Handle.IsValid())
	{
		return EVoxelGPUReadbackStatus::Failed;
	}

	TSharedPtr<FGenerationResult> Result;
	{
		FScopeLock Lock(&ResultsLock);
		if (TSharedPtr<FGenerationResult>* Found = GenerationResults.Find(Handle.RequestId))
		{
			Result = *Found;
		}
	}
	if (!Result.IsValid())
	{
		return EVoxelGPUReadbackStatus::Failed;
	}

	// Data already unpacked on the render thread — hand it to the caller.
	if (Result->bDataReady.load(std::memory_order_acquire))
	{
		OutVoxelData = MoveTemp(Result->CachedData);
		return EVoxelGPUReadbackStatus::Ready;
	}

	// The copy hasn't been recorded on the render thread yet — still dispatching.
	if (!Result->bReadbackEnqueued.load(std::memory_order_acquire))
	{
		return EVoxelGPUReadbackStatus::Pending;
	}

	// Readback enqueued; once the GPU fence signals, enqueue a one-shot Lock/Unpack/Unlock on the
	// render thread (mirrors the GPU-DC mesher readback pattern). bLockInFlight is game-thread-only.
	if (!Result->bLockInFlight && Result->DensityReadback && Result->DensityReadback->IsReady())
	{
		Result->bLockInFlight = true;
		const int32 TotalVoxels = Result->TotalVoxels;
		const uint32 BufferSize = static_cast<uint32>(TotalVoxels) * sizeof(uint32);
		TSharedPtr<FGenerationResult> SharedResult = Result;
		ENQUEUE_RENDER_COMMAND(LockVoxelDensityReadback)(
			[SharedResult, TotalVoxels, BufferSize](FRHICommandListImmediate& RHICmdList)
			{
				const void* MappedData = SharedResult->DensityReadback->Lock(BufferSize);
				if (MappedData)
				{
					const uint32* PackedData = static_cast<const uint32*>(MappedData);
					SharedResult->CachedData.SetNum(TotalVoxels);
					for (int32 i = 0; i < TotalVoxels; ++i)
					{
						SharedResult->CachedData[i] = FVoxelData::Unpack(PackedData[i]);
					}
				}
				else
				{
					UE_LOG(LogVoxelGeneration, Warning, TEXT("GPU generation: density readback Lock() returned null"));
				}
				SharedResult->DensityReadback->Unlock();
				delete SharedResult->DensityReadback;
				SharedResult->DensityReadback = nullptr;
				SharedResult->bDataReady.store(true, std::memory_order_release);
			});
	}

	return EVoxelGPUReadbackStatus::Pending;
}

bool FVoxelGPUNoiseGenerator::GenerateChunkCPU(
	const FVoxelNoiseGenerationRequest& Request,
	TArray<FVoxelData>& OutVoxelData)
{
	// Use the CPU generator for blocking generation
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	bool bResult = CPUGenerator.GenerateChunkCPU(Request, OutVoxelData);
	CPUGenerator.Shutdown();
	return bResult;
}

float FVoxelGPUNoiseGenerator::SampleNoiseAt(
	const FVector& WorldPosition,
	const FVoxelNoiseParams& Params)
{
	// Use CPU for single-point sampling
	return FVoxelCPUNoiseGenerator::FBM3D(WorldPosition, Params);
}

bool FVoxelGPUNoiseGenerator::ReadbackToCPU(
	const FVoxelGenerationHandle& Handle,
	TArray<FVoxelData>& OutVoxelData)
{
	if (!Handle.IsValid())
	{
		return false;
	}

	TSharedPtr<FGenerationResult> Result;
	{
		FScopeLock Lock(&ResultsLock);
		TSharedPtr<FGenerationResult>* FoundResult = GenerationResults.Find(Handle.RequestId);
		if (!FoundResult || !(*FoundResult)->OutputBuffer)
		{
			return false;
		}
		Result = *FoundResult;
	}

	// Check if we already have cached data
	if (Result->bReadbackComplete)
	{
		OutVoxelData = Result->CachedData;
		return true;
	}

	const int32 ChunkSize = Result->ChunkSize;
	const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
	const uint32 BufferSize = TotalVoxels * sizeof(uint32);

	// Prepare output array
	OutVoxelData.SetNum(TotalVoxels);
	TArray<FVoxelData>* OutDataPtr = &OutVoxelData;

	// Perform GPU readback on render thread using RDG
	ENQUEUE_RENDER_COMMAND(ReadbackVoxelData)(
		[Result, TotalVoxels, BufferSize, OutDataPtr](FRHICommandListImmediate& RHICmdList)
		{
			FRDGBuilder GraphBuilder(RHICmdList);

			// Register the external buffer with RDG
			FRDGBufferRef SourceBuffer = GraphBuilder.RegisterExternalBuffer(Result->OutputBuffer, TEXT("VoxelSourceBuffer"));

			// Create staging buffer for readback
			FRDGBufferDesc StagingBufferDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), TotalVoxels);
			FRDGBufferRef StagingBuffer = GraphBuilder.CreateBuffer(StagingBufferDesc, TEXT("VoxelStagingBuffer"));

			// Add copy pass
			AddCopyBufferPass(GraphBuilder, StagingBuffer, SourceBuffer);

			// Extract staging buffer
			GraphBuilder.QueueBufferExtraction(StagingBuffer, &Result->StagingBuffer);

			GraphBuilder.Execute();

			// Now read from the extracted staging buffer's RHI resource
			FRHIBuffer* StagingRHIBuffer = Result->StagingBuffer->GetRHI();
			void* MappedData = RHICmdList.LockBuffer(
				StagingRHIBuffer,
				0,
				BufferSize,
				RLM_ReadOnly
			);

			if (MappedData)
			{
				const uint32* PackedData = static_cast<const uint32*>(MappedData);
				for (int32 i = 0; i < TotalVoxels; ++i)
				{
					(*OutDataPtr)[i] = FVoxelData::Unpack(PackedData[i]);
				}

				RHICmdList.UnlockBuffer(StagingRHIBuffer);
			}
		}
	);

	// Wait for readback to complete
	FlushRenderingCommands();

	// Cache the result
	Result->CachedData = OutVoxelData;
	Result->bReadbackComplete = true;

	return true;
}

void FVoxelGPUNoiseGenerator::ReleaseHandle(const FVoxelGenerationHandle& Handle)
{
	if (!Handle.IsValid())
	{
		return;
	}

	// No FlushRenderingCommands here: render commands capture the FGenerationResult as a
	// TSharedPtr, so removing the map entry cannot destroy an object an in-flight command still
	// references (same lifetime pattern as the GPU meshers' ReleaseHandle). The flush this used
	// to do was a full game→render thread sync per released handle — the streaming path releases
	// several per frame, which serialized the game thread against a busy render thread and was
	// the dominant generation-phase frame cost (~2.5ms per release under load). Shutdown and
	// ReleaseAllHandles-style teardown paths still flush.
	FScopeLock Lock(&ResultsLock);
	GenerationResults.Remove(Handle.RequestId);
}
