// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "VoxelGPUNoiseGenerator.h"
#include "VoxelGeneration.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeBlendDither.h"
#include "VoxelDownLines.h"
#include "VoxelSeaSurface.h"
#include "VoxelNoise.h"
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

// The voxel generation's global compute shaders (the density pass and the post-passes), declared for the GPU generator
// (FVoxelGPUNoiseGenerator) and implemented in VoxelGenerationShaders.cpp. Private to VoxelGeneration.

// ==================== Compute Shader Declaration ====================

static_assert(VOXELGEN_MAX_GPU_CAVE_LAYERS == 4, "the cave layer parameters below are int4 / float4: one lane per layer");

class FGenerateVoxelDensityCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FGenerateVoxelDensityCS);
	SHADER_USE_PARAMETER_STRUCT(FGenerateVoxelDensityCS, FGlobalShader);

	// The region terms (the erosion field and the shape curve) as a variant of the shader: true compiles them, false compiles
	// the height step and the biome gate as they stood before them (VOXELGEN_TERRAIN_REGIONS 0). A world that uses neither
	// gets the false variant, so its GPU output is the same as before the terms existed: their code in the shader, even
	// skipped at run time, moved the height by a rounding in a few voxels (the terrain variety plan's T3).
	class FTerrainRegions : SHADER_PERMUTATION_BOOL("VOXELGEN_TERRAIN_REGIONS");
	// The ravines' cut (D237; Ravines.ush) as a variant of its own: true compiles the ravine globals and the cut after the
	// valleys, false compiles neither (VOXELGEN_RAVINES 0). Chosen per world, not per chunk (the network's HasRavines), so
	// a world without ravines keeps its GPU output (code skipped at run time can still move it through a rounding, G379)
	// and two chunks of a world with ravines never differ by a variant's rounding.
	class FRavines : SHADER_PERMUTATION_BOOL("VOXELGEN_RAVINES");
	// The cave entrances' tubes (D241; CaveEntrances.ush) as a variant of their own: true compiles the tube globals and the
	// carve after the caves and the material, false compiles neither (VOXELGEN_CAVE_ENTRANCES 0). Chosen per world, not
	// per chunk (the request has the world's store), so a world without entrances keeps its GPU output (G379) and two
	// chunks of a world with them never differ by a variant's rounding.
	class FCaveEntrances : SHADER_PERMUTATION_BOOL("VOXELGEN_CAVE_ENTRANCES");
	// The deep rock (G407; GpuDeepRockApplies) as a variant of its own: true compiles its four globals, the rule and its
	// two call sites (the material step and the tube's wall), false compiles none of them (VOXELGEN_DEEP_ROCK 0). Chosen
	// where the biome configuration's setting is on and the chunk takes the biome path on a heightmap world, so a world
	// with it off keeps its GPU output (code skipped at run time moved 207 parity lines by a rounding, G379).
	class FDeepRock : SHADER_PERMUTATION_BOOL("VOXELGEN_DEEP_ROCK");
	using FPermutationDomain = TShaderPermutationDomain<FTerrainRegions, FRavines, FCaveEntrances, FDeepRock>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(FVector3f, ChunkWorldPosition)
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(float, VoxelSize)
		SHADER_PARAMETER(uint32, LODLevel)
		SHADER_PARAMETER(int32, NoiseType)
		SHADER_PARAMETER(int32, NoiseSeed)
		SHADER_PARAMETER(int32, NoiseOctaves)
		SHADER_PARAMETER(float, NoiseFrequency)
		SHADER_PARAMETER(float, NoiseLacunarity)
		SHADER_PARAMETER(float, NoisePersistence)
		SHADER_PARAMETER(int32, NoiseRidged)
		SHADER_PARAMETER(int32, WorldMode)
		SHADER_PARAMETER(float, SeaLevel)
		SHADER_PARAMETER(float, HeightScale)
		SHADER_PARAMETER(float, BaseHeight)
		// Cave parameters — packed into vectors (4 layers → .xyzw components)
		SHADER_PARAMETER(int32, CaveEnabled)
		SHADER_PARAMETER(int32, CaveLayerCount)            // at most VOXELGEN_MAX_GPU_CAVE_LAYERS: one lane of each int4 / float4 below per layer
		SHADER_PARAMETER(FIntVector4, CaveLayerType)        // int4: layer types
		SHADER_PARAMETER(FIntVector4, CaveLayerSeed)        // int4: primary seeds
		SHADER_PARAMETER(FIntVector4, CaveLayerSeed2)       // int4: secondary seeds
		SHADER_PARAMETER(FVector4f, CaveLayerFrequency)     // float4: primary frequencies
		SHADER_PARAMETER(FVector4f, CaveLayerFrequency2)    // float4: secondary frequencies
		SHADER_PARAMETER(FIntVector4, CaveLayerOctaves)     // int4: octave counts
		SHADER_PARAMETER(FVector4f, CaveLayerPersistence)   // float4
		SHADER_PARAMETER(FVector4f, CaveLayerLacunarity)    // float4
		SHADER_PARAMETER(FVector4f, CaveLayerThreshold)     // float4
		SHADER_PARAMETER(FVector4f, CaveLayerCarveStrength) // float4
		SHADER_PARAMETER(FVector4f, CaveLayerCarveFalloff)  // float4
		SHADER_PARAMETER(FVector4f, CaveLayerMinDepth)      // float4
		SHADER_PARAMETER(FVector4f, CaveLayerMaxDepth)      // float4
		SHADER_PARAMETER(FVector4f, CaveLayerDepthFadeWidth)// float4
		SHADER_PARAMETER(FVector4f, CaveLayerVerticalScale) // float4
		// Continentalness parameters
		SHADER_PARAMETER(int32, ContinentalnessEnabled)
		SHADER_PARAMETER(int32, ContinentalnessSeed)
		SHADER_PARAMETER(float, ContinentalnessFrequency)
		SHADER_PARAMETER(int32, ContinentalnessEqualize)
		// The baked curves' sample count: 32 reads the two arrays below, VOXELGEN_FINE_CURVE_SAMPLES the curve tables' first two
		SHADER_PARAMETER(int32, ContinentalnessCurveSamples)
		SHADER_PARAMETER_SCALAR_ARRAY(float, ContinentalnessHeightCurve, [32])
		SHADER_PARAMETER_SCALAR_ARRAY(float, ContinentalnessHeightScaleCurve, [32])
		// The curve tables (UVoxelBiomeConfiguration::BakedGpuCurveTables; TerrainRegions.ush): VOXELGEN_CURVE_TABLE_COUNT tables
		// of VOXELGEN_FINE_CURVE_SAMPLES floats, four to a float4; a stand-in when no fine or region curve is on
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, TerrainCurveTables)
		// The erosion field (UVoxelBiomeConfiguration's Erosion category; TerrainRegions.ush): 1 on a heightmap world whose
		// configuration turns it on, 0 on a planet and otherwise; its seed (the world's plus the offset), frequency, whether
		// it is equalised, and its slot in NoiseOrigins (BuildNoiseOrigins: the last, present only with the field on)
		SHADER_PARAMETER(int32, ErosionEnabled)
		SHADER_PARAMETER(int32, ErosionSeed)
		SHADER_PARAMETER(float, ErosionFrequency)
		SHADER_PARAMETER(int32, ErosionEqualize)
		SHADER_PARAMETER(int32, ErosionNoiseOrigin)
		// The shape curve on the hill noise (D234): 1 on a heightmap world whose configuration turns it on, 0 on a planet and
		// otherwise
		SHADER_PARAMETER(int32, NoiseShapeEnabled)
		// Water level parameters
		SHADER_PARAMETER(int32, WaterLevelEnabled)
		SHADER_PARAMETER(float, WaterLevelHeight)
		// The chunk's water columns (FVoxelChunkWaterColumns): a level per column, or per down-line on a planet, in
		// place of the one level, where a lake or a river reach may reach the chunk. 0: the buffer is a stand-in.
		SHADER_PARAMETER(int32, WaterColumnsEnabled)
		SHADER_PARAMETER(uint32, WaterLineAxisA)
		SHADER_PARAMETER(uint32, WaterLineForward)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, WaterColumnData)
		// Biome / material parameters (Phase B). BiomeData: StructuredBuffer<float4>, GPU_BIOME_FLOAT4_STRIDE(4)
		// float4s per biome; layout mirrors UVoxelBiomeConfiguration::BuildGpuData. BiomeCount==0 → shader
		// falls back to the legacy depth-based material.
		SHADER_PARAMETER(int32, BiomeCount)
		SHADER_PARAMETER(float, BiomeBlendWidth)
		SHADER_PARAMETER(int32, TemperatureSeed)
		SHADER_PARAMETER(float, TemperatureFrequency)
		SHADER_PARAMETER(int32, MoistureSeed)
		SHADER_PARAMETER(float, MoistureFrequency)
		// Climate shaping (ClimateShaping.ush; FVoxelBiomeSnapshot's Shape* functions on the CPU)
		SHADER_PARAMETER(int32, ClimateEqualize)
		SHADER_PARAMETER(float, TemperatureLatitudeWeight)
		SHADER_PARAMETER(float, TemperatureLapseRate)
		SHADER_PARAMETER(int32, EnableUnderwaterMaterials)
		SHADER_PARAMETER(uint32, DefaultUnderwaterMaterial)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, BiomeData)
		// The blend zones' dither (G39): the chunk's first voxel on the world's grid.
		SHADER_PARAMETER(FIntVector, BlendDitherBase)
		// Height material rules (Phase B) — GPU_HEIGHTRULE_FLOAT4_STRIDE(2) float4s each, priority-sorted;
		// HeightRuleCount 0 = disabled.
		SHADER_PARAMETER(int32, HeightRuleCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, HeightRuleData)
		// Ore veins (Phase B) — GPU_OREVEIN_FLOAT4_STRIDE(3) float4s each; the dominant biome's
		// [OreStart,OreCount] range (from BiomeData) indexes into this flat buffer.
		SHADER_PARAMETER(int32, OreVeinCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, OreVeinData)
		// Cave-wall material override (Phase B)
		SHADER_PARAMETER(int32, CaveWallOverrideEnabled)
		SHADER_PARAMETER(uint32, CaveWallMaterialID)
		SHADER_PARAMETER(float, CaveWallMaterialMinDepth)
		// The deep rock (G407): on with the biome configuration's setting on its biome path; the material, the depth
		// and the band in voxels. Declared and read only by the variant with the deep rock (FDeepRock)
		SHADER_PARAMETER(int32, DeepRockEnabled)
		SHADER_PARAMETER(uint32, DeepRockMaterialID)
		SHADER_PARAMETER(float, DeepRockMinDepth)
		SHADER_PARAMETER(float, DeepRockBlendDepth)
		// Terrain conditioning zones (Phase B) — 2 float4s each:
		// [CenterX,CenterY,InnerRadius,FalloffWidth][TargetHeight,Strength,0,0]
		SHADER_PARAMETER(int32, ConditioningZoneCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, ConditioningZoneData)
		// The chunk's conditioning line segments (FVoxelChunkLineSegments): 4 float4s a segment, 0 for most chunks
		SHADER_PARAMETER(int32, ConditioningLineSegmentCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, ConditioningLineData)
		// The chunk's valley segments (FVoxelChunkValleySegments): 3 float4s a segment, 0 for a world with no valleys;
		// a natural height under ValleySeaLevel is left as it is (-MAX_flt with no sea)
		SHADER_PARAMETER(int32, ValleySegmentCount)
		SHADER_PARAMETER(float, ValleySeaLevel)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, ValleyData)
		// The chunk's ravine pieces (FVoxelChunkValleySegments::RavineData): 3 float4s a piece in the valleys' frame, their z
		// slots the predecessor's direction (VoxelValleyCarve::AppendRavineRows); a count of 0 and one zero row for a chunk
		// none reaches. Declared and read only by the variant with ravines (FRavines): null in the variant without
		SHADER_PARAMETER(int32, RavineSegmentCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, RavineData)
		// The chunk's tube rows (FVoxelChunkEntranceSegments): 2 float4s a segment of a tunnel's axis relative to the chunk's
		// origin, [A, radius] [B, 0]; a count of 0 and one zero row for a chunk no tunnel reaches. Declared and read only by
		// the variant with cave entrances (FCaveEntrances): null in the variant without
		SHADER_PARAMETER(int32, CaveEntranceSegmentCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, CaveEntranceData)
		// The steep-face density (FVoxelNoiseGenerationRequest::bSlopeCorrectedDensity), 1 or 0: on a heightmap world,
		// within VOXELGEN_DENSITY_REACH_VOXELS of the surface, the signed distance over the slope divisor of the column's
		// four neighbours' heights (SlopeDensityDivisor); 0 leaves the density the vertical distance
		SHADER_PARAMETER(uint32, SlopeCorrectedDensity)
		// The 3D relief (FVoxelRelief3DParams, Relief3D.ush): one parameter per member the shader reads. Relief3DEnabled 1
		// on a heightmap world with the relief, with or without the steep-face density (as the CPU generator reads it),
		// else 0 and the others unread.
		SHADER_PARAMETER(uint32, Relief3DEnabled)
		SHADER_PARAMETER(float, ReliefAmplitude)
		SHADER_PARAMETER(float, ReliefFrequency)
		SHADER_PARAMETER(float, ReliefVerticalScale)
		SHADER_PARAMETER(float, ReliefBias)
		SHADER_PARAMETER(float, ReliefAboveHeightPull)
		SHADER_PARAMETER(int32, ReliefOctaves)
		SHADER_PARAMETER(int32, ReliefSeed)
		SHADER_PARAMETER(int32, ReliefMaskSeed)
		SHADER_PARAMETER(uint32, ReliefRegionMaskEnabled)
		SHADER_PARAMETER(float, ReliefMaskFrequency)
		SHADER_PARAMETER(float, ReliefMaskThreshold)
		SHADER_PARAMETER(float, ReliefMaskFade)
		SHADER_PARAMETER(uint32, ReliefSlopeWeightEnabled)
		SHADER_PARAMETER(float, ReliefSlopeWeightStart)
		SHADER_PARAMETER(float, ReliefSlopeWeightFull)
		SHADER_PARAMETER(float, ReliefMinSlopeWeight)
		SHADER_PARAMETER(float, ReliefWaterMargin)
		SHADER_PARAMETER(uint32, ReliefSuppressUnderSea)
		// The relief's and the region mask's noise origins: slots in NoiseOrigins (BuildNoiseOrigins)
		SHADER_PARAMETER(int32, ReliefNoiseOrigin)
		SHADER_PARAMETER(int32, ReliefMaskNoiseOrigin)
		// The chunk's keep weights (FVoxelChunkReliefColumns), ChunkSize x ChunkSize; 0: the table is empty (every column
		// keeps 1) and the buffer a stand-in
		SHADER_PARAMETER(int32, ReliefKeepEnabled)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, ReliefKeepData)
		// IslandBowl world-mode params (Phase C) — applied when WorldMode == ISLAND_BOWL (2): edge falloff
		// on the continentalness-modulated height. IslandShape 0=circular/1=rectangle;
		// IslandFalloffType 0=Linear/1=Smooth/2=Squared/3=Exponential.
		SHADER_PARAMETER(int32, IslandShape)
		SHADER_PARAMETER(int32, IslandFalloffType)
		SHADER_PARAMETER(float, IslandRadius)
		SHADER_PARAMETER(float, IslandSizeY)
		SHADER_PARAMETER(float, IslandFalloffWidth)
		SHADER_PARAMETER(float, IslandCenterX)
		SHADER_PARAMETER(float, IslandCenterY)
		SHADER_PARAMETER(float, IslandEdgeHeight)
		// The seabed beyond the edge (WM-E1): FIslandBowlParams::SeabedDepth / SeabedSlopeWidth.
		SHADER_PARAMETER(float, IslandSeabedDepth)
		SHADER_PARAMETER(float, IslandSeabedSlopeWidth)
		// SphericalPlanet world-mode params (spherical Phase 2, SP-B4) — applied when WorldMode == SPHERICAL_PLANET (1),
		// see SphericalPlanet.ush. From the request's SphericalPlanetParams (FVoxelWorldModeFactory) and WaterRadius.
		// Chunk-relative (spherical Phase 6, WM-BP6): the sea as an altitude and the ore key's integer chunk base, formed in
		// double; the shell's quick reject by altitude.
		SHADER_PARAMETER(float, PlanetRadius)
		SHADER_PARAMETER(float, PlanetMaxTerrainHeight)
		SHADER_PARAMETER(float, PlanetMaxTerrainDepth)
		SHADER_PARAMETER(float, PlanetWaterAltitude)
		SHADER_PARAMETER(FIntVector, ChunkBaseInt)
		SHADER_PARAMETER(FVector3f, ChunkBaseFrac)
		// The planet noise's per-chunk origins (spherical Phase 6, WM-BP5): BuildNoiseOrigins, 2 float4s a split.
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, NoiseOrigins)
		SHADER_PARAMETER(int32, TerrainNoiseOrigin)
		SHADER_PARAMETER(int32, ContinentNoiseOrigin)
		SHADER_PARAMETER(int32, TemperatureNoiseOrigin)
		SHADER_PARAMETER(int32, MoistureNoiseOrigin)
		SHADER_PARAMETER(FIntVector4, CaveNoiseOrigin)
		SHADER_PARAMETER(int32, OreNoiseOrigin)
		SHADER_PARAMETER(FVector3f, PlanetAnchorLocal)
		SHADER_PARAMETER(FVector3f, PlanetAnchorDir)
		SHADER_PARAMETER(float, PlanetAnchorDist)
		SHADER_PARAMETER(float, PlanetAnchorAltitude)
		// The cave configuration's underwater minimum depth and biome overrides (GpuCaveCarve), 1 float4 each:
		// [BiomeID, CaveScale, MinDepthOverride, 0].
		SHADER_PARAMETER(float, CaveUnderwaterMinDepth)
		// The cave configuration's bOverridesOnlyDeepen, 0 or 1 (D244): an override only raises a layer's minimum depth.
		SHADER_PARAMETER(int32, CaveOverridesOnlyDeepen)
		// The world's floor (D228): 1 where the request has one (bCaveFloor), 0 otherwise; and the floor's Z less the
		// chunk origin's Z, in single precision. The caves and the cave entrance tubes fade out above it.
		SHADER_PARAMETER(int32, CaveFloorEnabled)
		SHADER_PARAMETER(float, CaveFloorOffsetZ)
		SHADER_PARAMETER(int32, CaveBiomeOverrideCount)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, CaveBiomeOverrideData)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, OutputVoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE"), 4);
	}
};

// ==================== Post-pass compute shaders ====================
// GPU ports of the CPU generation post-passes (FVoxelCPUNoiseGenerator::ApplyWaterFillPass /
// ApplyUndergroundClassificationPass). Dispatched in the same render graph as the density pass so
// the readback returns finished voxel data — the CPU-side post-passes previously ran per readback
// batch and were the traversal frame-spike source. Kernels in VoxelPostPasses.usf; semantics must
// stay bit-identical to the CPU passes (validated by the GPUvsCPU parity tests).

class FVoxelWaterColumnSeedCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterColumnSeedCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterColumnSeedCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(float, VoxelSize)
		SHADER_PARAMETER(float, ChunkWorldZ)
		SHADER_PARAMETER(float, WaterLevel)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

// The fill with a level per column (the hydrology plan's section 5.4; FVoxelChunkWaterColumns): the kernels below read
// the chunk's water columns in place of the one level, dispatched for a chunk a lake or a river reach may reach. The
// kernels of a chunk with one level, and their parameters, are as they were.

/** The plane's column seed with a level per column: each column seeds from its own level. */
class FVoxelWaterColumnSeedColumnsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterColumnSeedColumnsCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterColumnSeedColumnsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(float, VoxelSize)
		SHADER_PARAMETER(float, ChunkWorldZ)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, WaterColumns)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

/** The plane's flood sweep with a level per column: a voxel takes water at or under its own column's level. */
class FVoxelWaterFloodSweepColumnsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterFloodSweepColumnsCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterFloodSweepColumnsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(float, VoxelSize)
		SHADER_PARAMETER(float, ChunkWorldZ)
		SHADER_PARAMETER(uint32, SweepAxis)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, WaterColumns)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

/** The planet's line seed with a level per down-line: each line flags air at or under its own level. */
class FVoxelWaterLineSeedColumnsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterLineSeedColumnsCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterLineSeedColumnsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(float, VoxelSize)
		SHADER_PARAMETER(uint32, LineAxisA)
		SHADER_PARAMETER(uint32, LineForward)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, LineShifts)
		SHADER_PARAMETER(FVector3f, PlanetAnchorLocal)
		SHADER_PARAMETER(FVector3f, PlanetAnchorDir)
		SHADER_PARAMETER(float, PlanetAnchorDist)
		SHADER_PARAMETER(uint32, WaterColumnBase)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, WaterColumns)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

/** The planet's flood sweep with a level per down-line: a voxel takes water at or under its own line's level. */
class FVoxelWaterFloodSweepRadialColumnsCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterFloodSweepRadialColumnsCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterFloodSweepRadialColumnsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(float, VoxelSize)
		SHADER_PARAMETER(uint32, SweepAxis)
		SHADER_PARAMETER(uint32, LineAxisA)
		SHADER_PARAMETER(uint32, LineForward)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, LineShifts)
		SHADER_PARAMETER(FVector3f, PlanetAnchorLocal)
		SHADER_PARAMETER(FVector3f, PlanetAnchorDir)
		SHADER_PARAMETER(float, PlanetAnchorDist)
		SHADER_PARAMETER(uint32, WaterColumnBase)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, WaterColumns)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

// Flood sweep parameters, shared by the plane's sweep (below the WaterLevel plane) and the planet's (inside the sea
// sphere: PlanetChunkOffset and SeaRadiusSq).
BEGIN_SHADER_PARAMETER_STRUCT(FVoxelWaterFloodSweepParameters, )
	SHADER_PARAMETER(uint32, ChunkSize)
	SHADER_PARAMETER(float, VoxelSize)
	SHADER_PARAMETER(float, ChunkWorldZ)
	SHADER_PARAMETER(float, WaterLevel)
	SHADER_PARAMETER(uint32, SweepAxis)
	SHADER_PARAMETER(FVector3f, PlanetAnchorLocal)
	SHADER_PARAMETER(FVector3f, PlanetAnchorDir)
	SHADER_PARAMETER(float, PlanetAnchorDist)
	SHADER_PARAMETER(float, PlanetSeaAltitudeOverAnchor)
	SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
END_SHADER_PARAMETER_STRUCT()

class FVoxelWaterFloodSweepCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterFloodSweepCS);
	using FParameters = FVoxelWaterFloodSweepParameters;
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterFloodSweepCS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

/** The planet's flood sweep: eligibility is the sea sphere instead of the WaterLevel plane (spherical SP-B8). */
class FVoxelWaterFloodSweepRadialCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterFloodSweepRadialCS);
	using FParameters = FVoxelWaterFloodSweepParameters;
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterFloodSweepRadialCS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

// The planet's line passes (spherical Phase 2, SP-B7 / SP-B8 on the GPU): the digital lines along the chunk's local
// down (FVoxelDownLines, uploaded as the CPU passes compute them), the sea sphere, and the cave-flag clear.
BEGIN_SHADER_PARAMETER_STRUCT(FVoxelDownLinesParameters, )
	SHADER_PARAMETER(uint32, ChunkSize)
	SHADER_PARAMETER(float, VoxelSize)
	SHADER_PARAMETER(uint32, ClearCaveFlags)
	SHADER_PARAMETER(uint32, LineAxisA)
	SHADER_PARAMETER(uint32, LineForward)
	SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<int2>, LineShifts)
	SHADER_PARAMETER(FVector3f, PlanetAnchorLocal)
	SHADER_PARAMETER(FVector3f, PlanetAnchorDir)
	SHADER_PARAMETER(float, PlanetAnchorDist)
	SHADER_PARAMETER(float, PlanetSeaAltitudeOverAnchor)
	SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
END_SHADER_PARAMETER_STRUCT()

/** The planet's water seed: one thread per line, ApplyRadialWaterFillPass phase 1. */
class FVoxelWaterLineSeedCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelWaterLineSeedCS);
	using FParameters = FVoxelDownLinesParameters;
	SHADER_USE_PARAMETER_STRUCT(FVoxelWaterLineSeedCS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

/** The planet's underground scan: one thread per line, ApplyUndergroundClassificationPass pass 1 along local down. */
class FVoxelUndergroundLinesCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelUndergroundLinesCS);
	using FParameters = FVoxelDownLinesParameters;
	SHADER_USE_PARAMETER_STRUCT(FVoxelUndergroundLinesCS, FGlobalShader);

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

class FVoxelUndergroundColumnCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelUndergroundColumnCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelUndergroundColumnCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER(uint32, ClearCaveFlags)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

class FVoxelUndergroundMarkCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelUndergroundMarkCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelUndergroundMarkCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ScratchFlags)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};

class FVoxelUndergroundApplyCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVoxelUndergroundApplyCS);
	SHADER_USE_PARAMETER_STRUCT(FVoxelUndergroundApplyCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, ChunkSize)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelData)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, ScratchFlags)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
};
