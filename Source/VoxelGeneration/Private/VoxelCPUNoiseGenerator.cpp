// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCPUNoiseGenerator.h"
#include "VoxelHash.h"
#include "VoxelGeneration.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelChunkLineSegments.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelColumnHeights.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelBiomeRegistry.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelDeepRock.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelSeaSurface.h"
#include "VoxelDownLines.h"
#include "VoxelChunkWaterColumns.h"
#include "VoxelNoise.h"
#include "VoxelRelief3D.h"
#include "Async/Async.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarCaveLayerSkip(
	TEXT("voxel.Gen.CaveLayerSkip"), 1,
	TEXT("1: a heightmap chunk the CPU generator makes skips the generated cave layers that cannot reach any of its voxels, and makes no cave call ")
	TEXT("where none can (FVoxelCaveLayerSkip). 0: every voxel under the ground samples every generated layer, as before the skip. ")
	TEXT("The same bytes either way. Read at each chunk on the generation threads. A/B and tests."),
	ECVF_Default);

namespace VoxelCPUNoiseGeneratorPrivate
{
	/**
	 * Whether any column's relief band reaches a chunk's voxels: the band's test (FVoxelRelief3D::InBand) at the chunk's
	 * top voxel for the bound under the height and at its bottom voxel for the bound over it. Both bounds are monotonic in
	 * Z, so a column that fails here has no voxel in its band.
	 * @param Relief The relief
	 * @param Columns The chunk's columns, with their amplitudes
	 * @param ChunkWorldPos The chunk's origin
	 * @param ChunkSize The chunk's voxels along an axis
	 * @param VoxelSize The voxel size
	 * @return Whether a voxel of the chunk may be in its column's band
	 */
	static bool ReliefBandReachesChunk(const FVoxelRelief3DParams& Relief, const FVoxelColumnHeights& Columns, const FVector& ChunkWorldPos,
		int32 ChunkSize, float VoxelSize)
	{
		// The lowest and the highest voxel's Z as the voxel loop forms them
		const float LowZ = static_cast<float>(ChunkWorldPos.Z);
		const float HighZ = static_cast<float>((ChunkWorldPos + FVector(0.0f, 0.0f, (ChunkSize - 1) * VoxelSize)).Z);
		for (int32 Column = 0; Column < Columns.ReliefAmplitudes.Num(); ++Column)
		{
			const float Amplitude = Columns.ReliefAmplitudes[Column];
			if (Amplitude <= 0.0f)
			{
				continue;
			}
			const float Height = Columns.Heights[Column];
			const float Reach = FVoxelRelief3D::Reach(Relief, Amplitude);
			if (Height - HighZ <= Reach && (LowZ - Height) * Relief.AboveHeightPull <= Reach)
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * The relief's noise over a chunk and a voxel beyond each face, each position sampled once (FVoxelRelief3D::Noise, at
	 * the chunk's origin plus the index times the voxel size): a voxel's six neighbours are other voxels' own samples.
	 */
	struct FReliefNoise
	{
		/** Marks a position not sampled yet (the noise is in [-1, 1]) */
		static constexpr float Unsampled = 2.0f;

		/**
		 * A cache over one chunk, every position unsampled.
		 * @param InRelief The relief (held by reference)
		 * @param InOrigin The chunk's origin
		 * @param InChunkSize The chunk's voxels along an axis
		 * @param InVoxelSize The voxel size
		 * @param bAllocate Whether the chunk samples the relief at all (nothing is allocated otherwise)
		 */
		FReliefNoise(const FVoxelRelief3DParams& InRelief, const FVector& InOrigin, int32 InChunkSize, float InVoxelSize, bool bAllocate)
			: Relief(InRelief), Origin(InOrigin), Span(InChunkSize + 2), VoxelSize(InVoxelSize)
		{
			if (bAllocate)
			{
				Values.Init(Unsampled, Span * Span * Span);
			}
		}

		/**
		 * The relief's noise at a voxel index, sampled on the first read and kept.
		 * @param X The voxel's index along X, -1 to the chunk size
		 * @param Y Along Y
		 * @param Z Along Z
		 * @return The noise there
		 */
		float At(int32 X, int32 Y, int32 Z)
		{
			float& Value = Values[(X + 1) + (Y + 1) * Span + (Z + 1) * Span * Span];
			if (Value == Unsampled)
			{
				Value = FVoxelRelief3D::Noise(Relief, Origin, FVector3f(X * VoxelSize, Y * VoxelSize, Z * VoxelSize));
			}
			return Value;
		}

	private:
		const FVoxelRelief3DParams& Relief;
		FVector Origin;
		int32 Span;
		float VoxelSize;
		TArray<float> Values;
	};
}

FVoxelCaveLayerSkip FVoxelCaveLayerSkip::Compute(const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns)
{
	FVoxelCaveLayerSkip Skip;
	const UVoxelCaveConfiguration* Caves = Request.CaveConfiguration;
	if (!Caves)
	{
		return Skip;
	}
	TArray<int32, TInlineAllocator<4>> Generated;
	Caves->GetGeneratedLayers(Generated);
	Skip.GeneratedLayers = Generated.Num();
	const int32 ChunkSize = Request.ChunkSize;
	const int32 NumColumns = ChunkSize * ChunkSize;
	if (Generated.Num() == 0 || NumColumns <= 0 || Columns.Heights.Num() != NumColumns)
	{
		return Skip;
	}

	// The voxel size the voxel loop divides the depth by, and the lowest and the highest voxel's Z as it forms them
	// (every LOD is generated at the base voxel size)
	const float VoxelSize = Request.VoxelSize;
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	const float LowZ = static_cast<float>(ChunkWorldPos.Z);
	const float HighZ = static_cast<float>((ChunkWorldPos + FVector(0.0f, 0.0f, (ChunkSize - 1) * VoxelSize)).Z);

	float MinHeight = TNumericLimits<float>::Max();
	float MaxHeight = TNumericLimits<float>::Lowest();
	for (const float Height : Columns.Heights)
	{
		MinHeight = FMath::Min(MinHeight, Height);
		MaxHeight = FMath::Max(MaxHeight, Height);
	}

	// A column with the relief: the caves read the depth less Amplitude * (1 - Bias) / V (FVoxelRelief3D::CaveDepthVoxels),
	// as the voxel loop does where the relief's amplitudes are the chunk's. The greatest such shift lowers the least depth;
	// the least lowers nothing unless it is under 0 (a bias over 1), when it raises the greatest depth.
	float MaxShift = 0.0f;
	float MinShift = 0.0f;
	const FVoxelRelief3DParams& Relief = Request.Relief3D;
	if (Relief.bEnabled && Columns.ReliefAmplitudes.Num() == NumColumns)
	{
		for (const float Amplitude : Columns.ReliefAmplitudes)
		{
			if (Amplitude > 0.0f)
			{
				const float Shift = Amplitude * (1.0f - Relief.Bias) / VoxelSize;
				MaxShift = FMath::Max(MaxShift, Shift);
				MinShift = FMath::Min(MinShift, Shift);
			}
		}
	}
	Skip.DepthMax = (MaxHeight - LowZ) / VoxelSize - MinShift;
	Skip.DepthMin = (MinHeight - HighZ) / VoxelSize - MaxShift;

	// A chunk whose highest voxel is at or under the world's floor: the floor's fade is 0 at every voxel, so no layer adds
	// anything (D228). The highest voxel's height over the floor as the voxel loop forms it.
	if (Request.bCaveFloor)
	{
		const float FloorOffsetZ = static_cast<float>(Request.CaveFloorZ - ChunkWorldPos.Z);
		if ((static_cast<float>(ChunkSize - 1) * VoxelSize - FloorOffsetZ) / VoxelSize <= 0.0f)
		{
			Skip.SkippedLayers = static_cast<uint8>((1u << Generated.Num()) - 1u);
			return Skip;
		}
	}

	// A layer adds nothing to a voxel above its lowest minimum depth less its fade, or under its maximum depth plus its fade
	// (CalculateCaveDensity's two depth tests); one voxel of margin either side
	for (int32 K = 0; K < Generated.Num(); ++K)
	{
		const FCaveLayerConfig& Layer = Caves->CaveLayers[Generated[K]];
		const float Fade = Layer.DepthFadeWidth;
		const float LowestMinDepth = Caves->GetLowestMinDepth(Layer);
		const bool bAbove = Skip.DepthMax < LowestMinDepth - Fade - 1.0f;
		const bool bUnder = Layer.MaxDepth > 0.0f && Skip.DepthMin > Layer.MaxDepth + Fade + 1.0f;
		if (bAbove || bUnder)
		{
			Skip.SkippedLayers |= static_cast<uint8>(1u << K);
		}
	}
	return Skip;
}

FVoxelCaveLayerSkip FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip(const FVoxelNoiseGenerationRequest& Request)
{
	FVoxelCaveLayerSkip NoSkip;
	if (Request.CaveConfiguration)
	{
		TArray<int32, TInlineAllocator<4>> Generated;
		Request.CaveConfiguration->GetGeneratedLayers(Generated);
		NoSkip.GeneratedLayers = Generated.Num();
	}
	if (Request.WorldMode != EWorldMode::InfinitePlane && Request.WorldMode != EWorldMode::IslandBowl)
	{
		return NoSkip;
	}

	// The column heights as GenerateChunkCPU's world modes and GenerateChunkHeightmap work them out
	const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
	const FVoxelBiomeSnapshot BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
	FVoxelColumnHeights Columns;
	if (Request.WorldMode == EWorldMode::InfinitePlane)
	{
		const FInfinitePlaneWorldMode WorldMode(TerrainParams);
		FVoxelColumnHeights::Build(Request, WorldMode, BiomeSnapshot, Columns);
	}
	else
	{
		const FIslandBowlWorldMode WorldMode(TerrainParams, Request.IslandParams);
		FVoxelColumnHeights::Build(Request, WorldMode, BiomeSnapshot, Columns);
	}
	if (Columns.Heights.Num() != Request.ChunkSize * Request.ChunkSize)
	{
		return NoSkip;
	}
	return FVoxelCaveLayerSkip::Compute(Request, Columns);
}

FVoxelCPUNoiseGenerator::FVoxelCPUNoiseGenerator()
{
}

FVoxelCPUNoiseGenerator::~FVoxelCPUNoiseGenerator()
{
	if (bIsInitialized)
	{
		Shutdown();
	}
}

void FVoxelCPUNoiseGenerator::Initialize()
{
	if (bIsInitialized)
	{
		return;
	}

	bIsInitialized = true;
	UE_LOG(LogVoxelGeneration, Log, TEXT("CPU Noise Generator initialized"));
}

void FVoxelCPUNoiseGenerator::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}

	FScopeLock Lock(&ResultsLock);
	StoredResults.Empty();
	bIsInitialized = false;

	UE_LOG(LogVoxelGeneration, Log, TEXT("CPU Noise Generator shutdown"));
}

FVoxelGenerationHandle FVoxelCPUNoiseGenerator::GenerateChunkAsync(
	const FVoxelNoiseGenerationRequest& Request,
	FOnVoxelGenerationComplete OnComplete)
{
	uint64 RequestId = NextRequestId++;
	FVoxelGenerationHandle Handle(RequestId);

	// CPU implementation just runs synchronously on a background thread
	TArray<FVoxelData> VoxelData;
	bool bSuccess = GenerateChunkCPU(Request, VoxelData);

	if (bSuccess)
	{
		FScopeLock Lock(&ResultsLock);
		StoredResults.Add(RequestId, MoveTemp(VoxelData));
	}

	Handle.bIsComplete = true;
	Handle.bWasSuccessful = bSuccess;

	// Call completion callback (async to match GPU behavior pattern)
	if (OnComplete.IsBound())
	{
		AsyncTask(ENamedThreads::GameThread, [OnComplete, Handle, bSuccess]()
		{
			OnComplete.Execute(Handle, bSuccess);
		});
	}

	return Handle;
}

bool FVoxelCPUNoiseGenerator::GenerateChunkCPU(
	const FVoxelNoiseGenerationRequest& Request,
	TArray<FVoxelData>& OutVoxelData)
{
	const int32 ChunkSize = Request.ChunkSize;
	const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
	// Always generate at base VoxelSize regardless of LOD level
	// LOD stride is applied during meshing, not generation
	const float VoxelSize = Request.VoxelSize;
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();

	OutVoxelData.SetNum(TotalVoxels);

	// The chunk's water columns where a lake or a river reach may reach it (the request carries the bodies): a level
	// per column or per down-line, read by the density loop and the fill. Empty for every other chunk.
	FVoxelChunkWaterColumns WaterColumns;
	FVoxelChunkWaterColumns::Build(Request, WaterColumns);

	// Check world mode and delegate to appropriate generation method
	if (Request.WorldMode == EWorldMode::InfinitePlane)
	{
		// Create world mode with terrain parameters
		FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		FInfinitePlaneWorldMode WorldMode(TerrainParams);

		if (!GenerateChunkHeightmap(Request, WorldMode, WaterColumns, OutVoxelData))
		{
			return false;
		}
	}
	else if (Request.WorldMode == EWorldMode::IslandBowl)
	{
		// Create island bowl world mode with terrain and island parameters
		FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);

		// The request carries the island params as FVoxelWorldModeFactory built them (absolute centre).
		FIslandBowlWorldMode WorldMode(TerrainParams, Request.IslandParams);

		if (!GenerateChunkHeightmap(Request, WorldMode, WaterColumns, OutVoxelData))
		{
			return false;
		}
	}
	else if (Request.WorldMode == EWorldMode::SphericalPlanet)
	{
		// Create spherical planet world mode
		FWorldModeTerrainParams TerrainParams(0.0f, Request.HeightScale, Request.BaseHeight);

		FSphericalPlanetWorldMode WorldMode(TerrainParams, Request.SphericalPlanetParams);

		GenerateChunkSphericalPlanet(Request, WorldMode, WaterColumns, OutVoxelData);
	}
	else
	{
		// EWorldMode has exactly the three values above
		checkNoEntry();
	}

	// Post-generation: mark water voxels via column scan
	ApplyWaterFillPass(Request, WaterColumns, OutVoxelData);

	// Post-generation: classify underground air (caves, enclosed voids)
	ApplyUndergroundClassificationPass(Request, OutVoxelData);

	return true;
}

bool FVoxelCPUNoiseGenerator::GenerateChunkHeightmap(
	const FVoxelNoiseGenerationRequest& Request,
	const IVoxelWorldMode& WorldMode,
	const FVoxelChunkWaterColumns& WaterColumns,
	TArray<FVoxelData>& OutVoxelData)
{
	// The one heightmap body (code review CR2, CORE-23): the plane's and the island's differ only in the height
	// (FVoxelColumnHeights: the island composes its edge falloff on the base height); everything else is one text.
	const int32 ChunkSize = Request.ChunkSize;
	// Always generate at base VoxelSize for voxel positioning
	// LOD stride is applied during meshing, not generation
	const float VoxelSize = Request.VoxelSize;
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	// The blend zones' dither keys (G39): the chunk's first voxel on the world's grid, plus each voxel's local index.
	const FIntVector DitherBase = FVoxelBiomeBlendDither::GridBase(Request.ChunkCoord, ChunkSize, Request.WorldOrigin, VoxelSize);
	const int32 DitherSeed = Request.NoiseParams.Seed;

	// Get biome configuration (may be null if biomes disabled)
	const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;

	// Hoisted biome snapshot for the columns' heights (plain data; FInfinitePlaneWorldMode::SampleTerrainColumn takes
	// this instead of the UObject: continentalness, and the erosion field and the shape curve where they are on) and the
	// climate's shaping in the loop.
	const FVoxelBiomeSnapshot BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(BiomeConfig);

	// Set up biome noise parameters from configuration
	FVoxelNoiseParams TempNoiseParams;
	TempNoiseParams.NoiseType = EVoxelNoiseType::Simplex;
	TempNoiseParams.Octaves = 2;  // Fewer octaves for smoother biome transitions
	TempNoiseParams.Persistence = 0.5f;
	TempNoiseParams.Lacunarity = 2.0f;

	FVoxelNoiseParams MoistureNoiseParams;
	MoistureNoiseParams.NoiseType = EVoxelNoiseType::Simplex;
	MoistureNoiseParams.Octaves = 2;
	MoistureNoiseParams.Persistence = 0.5f;
	MoistureNoiseParams.Lacunarity = 2.0f;

	// Use configuration values if available, otherwise use defaults.
	// (Continentalness noise params are built inside FInfinitePlaneWorldMode::ComputeEffectiveTerrainParams
	// — the single source of truth shared with the modes' analytic height.)
	if (BiomeConfig)
	{
		TempNoiseParams.Seed = Request.NoiseParams.Seed + BiomeConfig->TemperatureSeedOffset;
		TempNoiseParams.Frequency = BiomeConfig->TemperatureNoiseFrequency;
		MoistureNoiseParams.Seed = Request.NoiseParams.Seed + BiomeConfig->MoistureSeedOffset;
		MoistureNoiseParams.Frequency = BiomeConfig->MoistureNoiseFrequency;
	}
	else
	{
		// Defaults matching original FVoxelBiomeRegistry behavior
		TempNoiseParams.Seed = Request.NoiseParams.Seed + 1234;
		TempNoiseParams.Frequency = 0.00005f;
		MoistureNoiseParams.Seed = Request.NoiseParams.Seed + 5678;
		MoistureNoiseParams.Frequency = 0.00007f;
	}

	// The height once per column: the height depends on (X, Y) alone, so the noise,
	// the continentalness, the island's falloff, the valleys, the conditioning lines and the zones are worked out for
	// each column before the loop, which reads the column's height, its continentalness and the surface the lines leave
	// there (the band, the caves' minimum depth).
	FVoxelColumnHeights Columns;
	FVoxelColumnHeights::Build(Request, WorldMode, BiomeSnapshot, Columns);
	if (Columns.Heights.Num() != ChunkSize * ChunkSize)
	{
		UE_LOG(LogVoxelGeneration, Error, TEXT("GenerateChunkHeightmap: %d column heights for chunk %s, not %d; the generation fails"),
			Columns.Heights.Num(), *Request.ChunkCoord.ToString(), ChunkSize * ChunkSize);
		return false;
	}
	const bool bLineSurfaces = Columns.LineColumns.HasSurfaces();
	const FVoxelChunkLineSurface NoLineSurface;
	// The steep-face density (the request's flag): a slope divisor a column, empty without the flag. An array of another
	// size is not read: the chunk takes the vertical distance, with a warning.
	const bool bSlopeDivisors = Columns.SlopeDivisors.Num() == ChunkSize * ChunkSize;
	if (!bSlopeDivisors && Columns.SlopeDivisors.Num() > 0)
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("GenerateChunkHeightmap: %d slope divisors for chunk %s, not %d; the chunk's density takes the vertical distance"),
			Columns.SlopeDivisors.Num(), *Request.ChunkCoord.ToString(), ChunkSize * ChunkSize);
	}
	// The 3D relief (the terrain variety plan): a voxel in its column's band takes the field (FVoxelRelief3D::Field) over its
	// gradient's length; every other voxel, and every voxel of a column of amplitude 0, keeps the density above. A chunk
	// whose Z range no column's band reaches samples no noise.
	const FVoxelRelief3DParams& Relief = Request.Relief3D;
	const bool bRelief = Relief.bEnabled
		&& Columns.ReliefAmplitudes.Num() == ChunkSize * ChunkSize
		&& Columns.HeightGradients.Num() == ChunkSize * ChunkSize
		&& VoxelCPUNoiseGeneratorPrivate::ReliefBandReachesChunk(Relief, Columns, ChunkWorldPos, ChunkSize, VoxelSize);
	VoxelCPUNoiseGeneratorPrivate::FReliefNoise ReliefNoise(Relief, ChunkWorldPos, ChunkSize, VoxelSize, bRelief);
	// The caves of a column with the relief read the depth under the lowest ground the relief can make there, in the
	// band and under it (FVoxelRelief3D::CaveDepthVoxels): the column's amplitude alone, no noise, so a chunk the band
	// does not reach takes it too.
	const bool bReliefCaves = Relief.bEnabled && Columns.ReliefAmplitudes.Num() == ChunkSize * ChunkSize;
	// A ravine's wall reads the depth under the ground it was cut from (D240): a column's shift is added to the depth the
	// biome's layers (and the world mode's) are chosen by, and to nothing else. Empty when no ravine piece reaches the chunk.
	const bool bRavineShift = Columns.RavineMaterialShift.Num() == ChunkSize * ChunkSize;

	// The water over each column: the request's one level, or with a lake or a river reach near the column's own row
	// (FVoxelChunkWaterColumns: the level its terrain is compared with, a lake's minimum cave depth).
	const bool bWaterColumns = !WaterColumns.IsEmpty();

	// The cave entrances' tubes (D241): the chunk's rows from the request's store, built once. A chunk with no row (every
	// world without entrances, and every chunk no tunnel reaches) does none of the carve. V in the carve is VoxelSize, the
	// voxel size the terrain's own density conversion takes here.
	FVoxelChunkEntranceSegments EntranceSegments;
	FVoxelChunkEntranceSegments::Build(Request, EntranceSegments);
	const bool bEntrances = EntranceSegments.Num() > 0;
	// The tube's wall rule (VoxelCaveEntranceCarve): the cave configuration's wall material with caves on, as the shader's
	// CaveWallOverrideEnabled
	const bool bEntranceWall = bEntrances && Request.bEnableCaves && Request.CaveConfiguration && Request.CaveConfiguration->bOverrideCaveWallMaterial;
	const uint8 EntranceWallID = bEntranceWall ? Request.CaveConfiguration->CaveWallMaterialID : 0;

	// The chunk skip (FVoxelCaveLayerSkip): the generated cave layers that cannot reach any voxel of the chunk are not
	// sampled, and a chunk that none can reach makes no cave call (its carve would be 0 at every voxel). Only that call
	// changes: the tube's carve, the cave wall rule and the passes after the loop run as they do without the skip, and
	// the bytes are the same either way (voxel.Gen.CaveLayerSkip 0 turns it off).
	uint8 SkippedCaveLayers = 0;
	bool bCaveCalls = Request.bEnableCaves;
	if (bCaveCalls && CVarCaveLayerSkip.GetValueOnAnyThread() != 0)
	{
		const FVoxelCaveLayerSkip CaveSkip = FVoxelCaveLayerSkip::Compute(Request, Columns);
		SkippedCaveLayers = CaveSkip.SkippedLayers;
		bCaveCalls = Request.CaveConfiguration && Request.CaveConfiguration->bEnableCaves && !CaveSkip.SkipsEveryLayer();
	}

	// The world's floor (D228): a voxel's height over it in voxels, (Z * V - (FloorZ - the chunk's Z)) / V in single
	// precision as the shader forms it (CaveFloorOffsetZ), scales the caves' carve and the tube's (GetCaveFloorFade). Without
	// a floor every voxel takes the default, which changes nothing.
	const bool bCaveFloor = Request.bCaveFloor;
	const float CaveFloorOffsetZ = bCaveFloor ? static_cast<float>(Request.CaveFloorZ - ChunkWorldPos.Z) : 0.0f;

	// The climate and the biome blend once per column: temperature and moisture are
	// sampled at the column's (X, Y) with Z = 0, and the temperature's lapse reads the column's height, so the blend and
	// its dominant biome depend on the column alone. Each column's are worked out here, by the biome configuration when
	// the chunk has one and by the static registry otherwise, with the same calls and arguments the voxel loop made;
	// the loop reads them. The dither keys, the materials, the caves and the ores stay per voxel.
	const bool bBiomeConfigPath = Request.bEnableBiomes && BiomeConfig && BiomeConfig->IsValid();
	const bool bBiomeRegistryPath = !bBiomeConfigPath && Request.bEnableBiomes;
	// The deep rock (G407): the biome configuration's path only, read from the snapshot
	const bool bDeepRock = bBiomeConfigPath && BiomeSnapshot.bEnableDeepRock;
	TArray<FBiomeBlend> ColumnBlends;
	TArray<uint8> ColumnBiomeIDs;
	if (bBiomeConfigPath || bBiomeRegistryPath)
	{
		ColumnBlends.SetNum(ChunkSize * ChunkSize);
		ColumnBiomeIDs.SetNumZeroed(ChunkSize * ChunkSize);
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				const int32 ColumnIndex = X + Y * ChunkSize;
				// The column's position as the voxel loop forms it; X and Y alone are read, so Z is 0.
				const FVector ColumnPos = ChunkWorldPos + FVector(
					X * VoxelSize,
					Y * VoxelSize,
					0.0f
				);
				// Sample biome noise at X,Y (2D, constant for a column)
				// Use 3D function with Z=0 for 2D sampling
				const FVector BiomeSamplePos(ColumnPos.X, ColumnPos.Y, 0.0f);
				if (bBiomeConfigPath)
				{
					// Shaped as every climate reader shapes it (equalised, the lapse over the column's height)
					const float TerrainHeight = Columns.Heights[ColumnIndex];
					const float Continentalness = Columns.Continentalness[ColumnIndex];
					const float Temperature = BiomeSnapshot.ShapeTemperature(FBM3D(BiomeSamplePos, TempNoiseParams), TerrainHeight, 0.0f, false);
					const float Moisture = BiomeSnapshot.ShapeMoisture(FBM3D(BiomeSamplePos, MoistureNoiseParams));

					// Get blended biome selection for smooth transitions; the column's erosion gates the biomes' erosion
					// ranges where the configuration has the field (0, and not read, without it)
					ColumnBlends[ColumnIndex] = BiomeConfig->GetBiomeBlend(Temperature, Moisture, Continentalness, Columns.Erosion[ColumnIndex]);
				}
				else
				{
					// Fallback to static registry if no BiomeConfiguration provided
					const float Temperature = FBM3D(BiomeSamplePos, TempNoiseParams);
					const float Moisture = FBM3D(BiomeSamplePos, MoistureNoiseParams);

					ColumnBlends[ColumnIndex] = FVoxelBiomeRegistry::GetBiomeBlend(Temperature, Moisture, 0.15f);
				}
				// The dominant biome ID
				ColumnBiomeIDs[ColumnIndex] = ColumnBlends[ColumnIndex].GetDominantBiome();
			}
		}
	}

	for (int32 Z = 0; Z < ChunkSize; ++Z)
	{
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				// Calculate world position for this voxel (using base VoxelSize)
				FVector WorldPos = ChunkWorldPos + FVector(
					X * VoxelSize,
					Y * VoxelSize,
					Z * VoxelSize
				);
				// The voxel's height over the world's floor, in voxels (D228)
				const float VoxelsAboveFloor = bCaveFloor
					? (static_cast<float>(Z) * VoxelSize - CaveFloorOffsetZ) / VoxelSize
					: TNumericLimits<float>::Max();

				// The column's generated height (the noise, continentalness, the island's falloff, the valleys, the
				// lines and the zones: FVoxelColumnHeights); its continentalness went into the column's biome blend above.
				const float TerrainHeight = Columns.Heights[X + Y * ChunkSize];
				// The surface the lines leave at this column: the band's material and depth, the caves' minimum depth.
				const FVoxelChunkLineSurface& LineSurface = bLineSurfaces ? Columns.LineColumns.Surfaces[X + Y * ChunkSize] : NoLineSurface;
				float LineCaveDepth = LineSurface.MinCaveDepth;

				// The water over this column: whether a body covers it, its level, and over a lake's footprint the
				// lake's minimum cave depth, which deepens the caves' as a line's does.
				bool bColumnWater = Request.bEnableWaterLevel;
				float ColumnWaterLevel = Request.WaterLevel;
				if (bWaterColumns)
				{
					const FVector4f& WaterRow = WaterColumns.GetRow(X + Y * ChunkSize);
					bColumnWater = WaterRow.X != FVoxelChunkWaterColumns::NoWater;
					ColumnWaterLevel = WaterRow.X;
					LineCaveDepth = FMath::Max(LineCaveDepth, WaterRow.Z);
				}

				// Calculate signed distance to surface
				float SignedDistance = FInfinitePlaneWorldMode::CalculateSignedDistance(
					WorldPos.Z, TerrainHeight);

				// Calculate depth below surface (in voxels): the vertical depth under the column's height, which the
				// underwater test's column, the line band and every voxel outside the relief's band read
				const float DepthBelowSurface = (TerrainHeight - WorldPos.Z) / VoxelSize;
				// The depth the materials (the biomes', the height rules', the legacy path's, the ores') read: the vertical
				// depth, and in the relief's band the depth under the relief's surface, deep on an underside
				// (FVoxelRelief3D::MaterialDepthVoxels).
				float MaterialDepth = DepthBelowSurface;
				// The depth the caves (their carve and their wall material's minimum depth) read: the vertical depth, and in
				// a column with the relief the depth under the lowest ground the relief can make there, in the band and
				// under it, so a cave stays its minimum depth under the relief's surface (FVoxelRelief3D::CaveDepthVoxels).
				const float ReliefAmplitude = bReliefCaves ? Columns.ReliefAmplitudes[X + Y * ChunkSize] : 0.0f;
				const float CaveDepth = ReliefAmplitude > 0.0f
					? FVoxelRelief3D::CaveDepthVoxels(Relief, DepthBelowSurface, ReliefAmplitude, VoxelSize)
					: DepthBelowSurface;

				// Convert to density. With the steep-face density the distance over the column's slope divisor, so across
				// a steep face the density ramps across the face rather than straight up; in each column its zero, the surface,
				// does not move, and the depth below the surface and everything after it keep the vertical distance.
				uint8 Density;
				const int32 ReliefColumn = X + Y * ChunkSize;
				const float VoxelZ = static_cast<float>(WorldPos.Z);
				if (bRelief && FVoxelRelief3D::InBand(Relief, TerrainHeight, VoxelZ, Columns.ReliefAmplitudes[ReliefColumn]))
				{
					// The relief's field at the voxel. Within the density's reach, over its gradient's length: the noise's
					// gradient by central differences of the voxel's six neighbours (positions from the chunk's origin, so
					// a neighbouring chunk reads the same ones), the height's from the column. Beyond it the density is
					// saturated either way.
					const float Amplitude = Columns.ReliefAmplitudes[ReliefColumn];
					const float Field = FVoxelRelief3D::Field(Relief, TerrainHeight, VoxelZ, Amplitude, ReliefNoise.At(X, Y, Z));
					if (FMath::Abs(Field) < VOXELGEN_DENSITY_REACH_VOXELS * VoxelSize)
					{
						const float Step = 2.0f * VoxelSize;
						const FVector3f NoiseGradient(
							(ReliefNoise.At(X + 1, Y, Z) - ReliefNoise.At(X - 1, Y, Z)) / Step,
							(ReliefNoise.At(X, Y + 1, Z) - ReliefNoise.At(X, Y - 1, Z)) / Step,
							(ReliefNoise.At(X, Y, Z + 1) - ReliefNoise.At(X, Y, Z - 1)) / Step);
						const FVector3f Gradient = FVoxelRelief3D::FieldGradient(Relief, TerrainHeight, VoxelZ, Amplitude,
							Columns.HeightGradients[ReliefColumn], NoiseGradient);
						Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(Field / FVoxelRelief3D::GradientDivisor(Gradient), VoxelSize);
						MaterialDepth = FVoxelRelief3D::MaterialDepthVoxels(Field, &Gradient, VoxelSize);
					}
					else
					{
						Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(Field, VoxelSize);
						MaterialDepth = FVoxelRelief3D::MaterialDepthVoxels(Field, nullptr, VoxelSize);
					}
				}
				else
				{
					Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(
						bSlopeDivisors ? SignedDistance / Columns.SlopeDivisors[X + Y * ChunkSize] : SignedDistance, VoxelSize);
				}

				// The depth the biome's layers and the world mode's material are chosen by: the material depth, plus on a ravine
				// the part of its cut still open over the column, scaled by the wall's share (D240). The caves, the ores and the
				// height rules keep the material depth.
				const float LayerDepth = bRavineShift
					? MaterialDepth + Columns.RavineMaterialShift[X + Y * ChunkSize] / VoxelSize
					: MaterialDepth;

				// Save pre-cave density to detect cave carving (solid → air transition)
				const uint8 PreCaveDensity = Density;

				// Determine material and biome
				uint8 MaterialID = 0;
				uint8 BiomeID = 0;
				// Whether an ore vein gave the voxel its material: an ore is never replaced by a cave wall material, so the
				// tube's wall rule below leaves it
				bool bOreVoxel = false;

				if (bBiomeConfigPath)
				{
					// The column's biome blend and its dominant biome (the pass before the loop)
					const FBiomeBlend& Blend = ColumnBlends[X + Y * ChunkSize];
					BiomeID = ColumnBiomeIDs[X + Y * ChunkSize];

					// Cave carving: subtract density for underground cavities
					float CaveDensity = 0.0f;
					if (bCaveCalls && Density >= VOXEL_SURFACE_THRESHOLD && CaveDepth > 0.0f)
					{
						const bool bUnderwater = bColumnWater && TerrainHeight < ColumnWaterLevel;
						CaveDensity = CalculateCaveDensity(WorldPos, CaveDepth, BiomeID, Request.CaveConfiguration, Request.NoiseParams.Seed, bUnderwater, nullptr, LineCaveDepth, SkippedCaveLayers, VoxelsAboveFloor);
						if (CaveDensity > 0.0f)
						{
							float NewDensity = FMath::Max(0.0f, static_cast<float>(Density) - CaveDensity * 255.0f);
							Density = static_cast<uint8>(FMath::Clamp(NewDensity, 0.0f, 255.0f));
						}
					}

					// Get material considering blend weights and water level
					if (bColumnWater)
					{
						MaterialID = BiomeConfig->GetBlendedMaterialWithWater(
							Blend, LayerDepth, TerrainHeight, ColumnWaterLevel, FVoxelBlendDitherKey(DitherBase + FIntVector(X, Y, Z), DitherSeed));
					}
					else
					{
						MaterialID = BiomeConfig->GetBlendedMaterial(Blend, LayerDepth, FVoxelBlendDitherKey(DitherBase + FIntVector(X, Y, Z), DitherSeed));
					}

					// Apply height-based material overrides (snow at peaks, rock at altitude, etc.)
					// Height rules still apply after water (snow on peaks even if base is underwater)
					MaterialID = BiomeConfig->ApplyHeightMaterialRules(MaterialID, WorldPos.Z, MaterialDepth);

					// A conditioning line's band: its material to the band's depth, after the height rules and before
					// the cave walls and the ores.
					if (LineSurface.HasBandAt(DepthBelowSurface))
					{
						MaterialID = static_cast<uint8>(LineSurface.BandMaterial);
					}

					// Cave wall material override (solid voxels near cave boundaries)
					if (Request.bEnableCaves && Request.CaveConfiguration
						&& Request.CaveConfiguration->bOverrideCaveWallMaterial
						&& CaveDensity > 0.0f && CaveDensity < 1.0f
						&& Density >= VOXEL_SURFACE_THRESHOLD
						&& CaveDepth >= Request.CaveConfiguration->CaveWallMaterialMinDepth)
					{
						MaterialID = Request.CaveConfiguration->CaveWallMaterialID;
					}

					// The deep rock: a solid voxel at the configuration's depth or deeper, dithered over its band, takes the
					// deep rock in place of every material before it; the ores after it still win (G407).
					if (bDeepRock && Density >= VOXEL_SURFACE_THRESHOLD
						&& VoxelDeepRock::Applies(MaterialDepth, BiomeSnapshot.DeepRockMinDepth, BiomeSnapshot.DeepRockBlendDepth, DitherBase + FIntVector(X, Y, Z)))
					{
						MaterialID = BiomeSnapshot.DeepRockMaterialID;
					}

					// Apply ore vein overrides (only for solid voxels well below surface)
					// Use depth > 10 to ensure ores aren't visible on smooth terrain surfaces
					// (smooth mesher scans up to 8 voxels for material selection)
					if (Density >= VOXEL_SURFACE_THRESHOLD && MaterialDepth > 10.0f)
					{
						TArray<FOreVeinConfig> ApplicableOres;
						BiomeConfig->GetOreVeinsForBiome(BiomeID, ApplicableOres);

						uint8 OreMaterial = 0;
						if (CheckOreVeinPlacement(WorldPos, MaterialDepth, ApplicableOres, Request.NoiseParams.Seed, OreMaterial))
						{
							MaterialID = OreMaterial;
							bOreVoxel = true;
						}
					}
				}
				else if (bBiomeRegistryPath)
				{
					// Fallback to static registry if no BiomeConfiguration provided: the column's blend from the pass
					const FBiomeBlend& Blend = ColumnBlends[X + Y * ChunkSize];
					BiomeID = ColumnBiomeIDs[X + Y * ChunkSize];
					MaterialID = FVoxelBiomeRegistry::GetBlendedMaterial(Blend, LayerDepth, FVoxelBlendDitherKey(DitherBase + FIntVector(X, Y, Z), DitherSeed));
					if (LineSurface.HasBandAt(DepthBelowSurface))
					{
						MaterialID = static_cast<uint8>(LineSurface.BandMaterial);
					}

					// Cave carving for fallback path
					if (bCaveCalls && Density >= VOXEL_SURFACE_THRESHOLD && CaveDepth > 0.0f)
					{
						const bool bUnderwater = bColumnWater && TerrainHeight < ColumnWaterLevel;
						float CaveDensity = CalculateCaveDensity(WorldPos, CaveDepth, BiomeID, Request.CaveConfiguration, Request.NoiseParams.Seed, bUnderwater, nullptr, LineCaveDepth, SkippedCaveLayers, VoxelsAboveFloor);
						if (CaveDensity > 0.0f)
						{
							float NewDensity = FMath::Max(0.0f, static_cast<float>(Density) - CaveDensity * 255.0f);
							Density = static_cast<uint8>(FMath::Clamp(NewDensity, 0.0f, 255.0f));
						}
					}
				}
				else
				{
					// Legacy behavior: use world mode's material assignment
					// The world mode takes its depth in uu
					MaterialID = WorldMode.GetMaterialAtDepth(WorldPos, TerrainHeight, LayerDepth * VoxelSize);
					if (LineSurface.HasBandAt(DepthBelowSurface))
					{
						MaterialID = static_cast<uint8>(LineSurface.BandMaterial);
					}

					// Cave carving for non-biome path
					if (bCaveCalls && Density >= VOXEL_SURFACE_THRESHOLD && CaveDepth > 0.0f)
					{
						const bool bUnderwater = bColumnWater && TerrainHeight < ColumnWaterLevel;
						float CaveDensity = CalculateCaveDensity(WorldPos, CaveDepth, 0, Request.CaveConfiguration, Request.NoiseParams.Seed, bUnderwater, nullptr, LineCaveDepth, SkippedCaveLayers, VoxelsAboveFloor);
						if (CaveDensity > 0.0f)
						{
							float NewDensity = FMath::Max(0.0f, static_cast<float>(Density) - CaveDensity * 255.0f);
							Density = static_cast<uint8>(FMath::Clamp(NewDensity, 0.0f, 255.0f));
						}
					}
				}

				// The tube's carve, after the caves of every path and before the flags: a voxel solid before the caves and
				// air after the tube carries the cave and underground flags as a cave's does, so the water fill keeps it dry.
				// Then the voxels still solid within 1.5 voxels of the tube take the cave wall material, after the ores and
				// with no minimum depth (the lip is at the surface), except an ore voxel, which keeps its ore: an ore is never
				// replaced by a cave wall material, here as at the noise caves' walls, where the ores run after the override.
				// P is the voxel less the chunk's origin, in single precision.
				// Over a world's floor the tube fades out as the caves do, and carves nothing at or under it (D228).
				// Where the deep rock's rule holds the wall takes the deep rock in place of the cave wall material (G407).
				if (bEntrances)
				{
					const float EntranceDistance = EntranceSegments.DistanceAt(FVector3f(X * VoxelSize, Y * VoxelSize, Z * VoxelSize));
					const float EntranceFloorFade = VoxelsAboveFloor < VOXELGEN_CAVE_FLOOR_FADE_VOXELS ? GetCaveFloorFade(VoxelsAboveFloor) : 1.0f;
					if (VoxelCaveEntranceCarve::Apply(EntranceDistance, VoxelSize, Density, EntranceFloorFade)
						&& bEntranceWall && !bOreVoxel && Density >= VOXEL_SURFACE_THRESHOLD && EntranceDistance < 1.5f * VoxelSize)
					{
						MaterialID = (bDeepRock && VoxelDeepRock::Applies(MaterialDepth, BiomeSnapshot.DeepRockMinDepth,
							BiomeSnapshot.DeepRockBlendDepth, DitherBase + FIntVector(X, Y, Z)))
							? BiomeSnapshot.DeepRockMaterialID : EntranceWallID;
					}
				}

				int32 Index = X + Y * ChunkSize + Z * ChunkSize * ChunkSize;

				// Set cave flag and underground flag if cave carving converted solid to air.
				// Cave flag: temporary barrier for water fill (cleared in Phase 3).
				// Underground flag: persistent — used by scatter filtering and water plane.
				const bool bCaveCarved = (PreCaveDensity >= VOXEL_SURFACE_THRESHOLD && Density < VOXEL_SURFACE_THRESHOLD);
				const uint8 InitMetadata = bCaveCarved
					? ((FVoxelData::VOXEL_FLAG_CAVE | FVoxelData::VOXEL_FLAG_UNDERGROUND) << 4)
					: 0;
				OutVoxelData[Index] = FVoxelData(MaterialID, Density, BiomeID, InitMetadata);
			}
		}
	}
	return true;
}

float FVoxelCPUNoiseGenerator::SampleNoiseAt(
	const FVector& WorldPosition,
	const FVoxelNoiseParams& Params)
{
	return FBM3D(WorldPosition, Params);
}

bool FVoxelCPUNoiseGenerator::ReadbackToCPU(
	const FVoxelGenerationHandle& Handle,
	TArray<FVoxelData>& OutVoxelData)
{
	if (!Handle.IsValid() || !Handle.bWasSuccessful)
	{
		return false;
	}

	FScopeLock Lock(&ResultsLock);
	TArray<FVoxelData>* StoredData = StoredResults.Find(Handle.RequestId);
	if (StoredData)
	{
		OutVoxelData = *StoredData;
		return true;
	}

	return false;
}

void FVoxelCPUNoiseGenerator::ReleaseHandle(const FVoxelGenerationHandle& Handle)
{
	if (!Handle.IsValid())
	{
		return;
	}

	FScopeLock Lock(&ResultsLock);
	StoredResults.Remove(Handle.RequestId);
}

float FVoxelCPUNoiseGenerator::FBM3D(const FVector& Position, const FVoxelNoiseParams& Params)
{
	// One noise for every world mode (world modes review MP4, WM-MP6 / WM-MP7, decision D39; GenerationVersion 3): the
	// hashed lattice with split-origin sampling and the continuous Simplex kernel the planet has had since spherical Phase
	// 6 and G43. The heightmap fields (terrain, continentalness, climate, caves, ores, the surface queries, the map) all
	// come through here, so they have no 256-unit period, are exact to float precision at any distance from the origin
	// and do not step across the simplex lattice's boundaries. The classic table noise lives with the tests that measure
	// what it did (Tests/VoxelClassicNoiseControl; CR1, CORE-02).
	return FVoxelNoise::FBM3D(Position, Params);
}

void FVoxelCPUNoiseGenerator::GenerateChunkSphericalPlanet(
	const FVoxelNoiseGenerationRequest& Request,
	const FSphericalPlanetWorldMode& WorldMode,
	const FVoxelChunkWaterColumns& WaterColumns,
	TArray<FVoxelData>& OutVoxelData)
{
	const int32 ChunkSize = Request.ChunkSize;
	const float VoxelSize = Request.VoxelSize;
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	// The blend zones' dither keys (G39): the chunk's first voxel on the world's grid, plus each voxel's local index.
	const FIntVector DitherBase = FVoxelBiomeBlendDither::GridBase(Request.ChunkCoord, ChunkSize, Request.WorldOrigin, VoxelSize);
	const int32 DitherSeed = Request.NoiseParams.Seed;
	const FSphericalPlanetParams& PlanetParams = WorldMode.GetPlanetParams();
	const FVector PlanetCenter = PlanetParams.PlanetCenter;
	const double PlanetRadius = PlanetParams.PlanetRadius;
	// The chunk origin relative to the centre, in double: the ore Rarity hash keys on it (SP-H3), as the GPU's
	// PlanetChunkOffset does.
	const FVector ChunkPlanetRelative = ChunkWorldPos - PlanetCenter;
	// The sea as an altitude (WM-BP4): every comparison with the terrain is between altitudes, never between two radii of
	// size R in float.
	const double WaterAltitude = Request.WaterRadius - PlanetRadius;

	// Get biome configuration (may be null if biomes disabled)
	const UVoxelBiomeConfiguration* BiomeConfig = Request.BiomeConfiguration;

	// Hoisted continentalness snapshot for the per-voxel radial height (plain data), as in the heightmap modes: the
	// planet's surface function (FSphericalPlanetWorldMode::SampleRadialDisplacement) takes it, and GetSurfacePoint
	// applies the same.
	const FVoxelBiomeSnapshot BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(BiomeConfig);

	// Climate: the heightmap modes' 2-octave fields (seeds and frequencies), sampled by the planet noise (WM-BP5)
	const FVoxelNoiseParams TempNoiseParams = BiomeConfig
		? FVoxelNoise::MakeFieldParams(Request.NoiseParams.Seed + BiomeConfig->TemperatureSeedOffset, BiomeConfig->TemperatureNoiseFrequency)
		: FVoxelNoise::MakeFieldParams(Request.NoiseParams.Seed + 1234, 0.00005f);
	const FVoxelNoiseParams MoistureNoiseParams = BiomeConfig
		? FVoxelNoise::MakeFieldParams(Request.NoiseParams.Seed + BiomeConfig->MoistureSeedOffset, BiomeConfig->MoistureNoiseFrequency)
		: FVoxelNoise::MakeFieldParams(Request.NoiseParams.Seed + 5678, 0.00007f);

	// Terrain conditioning. The lines: the chunk's segment list (the floats the GPU uploads), in the frame of the chunk's
	// anchor. A planet has no columns, so a voxel first tests the list's bounds, then walks the list. A chunk no line
	// reaches pays the count test. The zones after them.
	FVoxelChunkLineSegments LineSegments;
	if (Request.Conditioning.Lines.Num() > 0)
	{
		FVoxelChunkLineSegments::Build(Request, LineSegments);
	}
	const bool bLines = LineSegments.Num() > 0;
	const bool bZones = Request.Conditioning.Zones.Num() > 0;
	const FVector AnchorDirection = FSphericalPlanetWorldMode::GetDirectionFromCenter(Request.GetPlanetAnchorRelative(), FVector::ZeroVector);
	// The valleys (the valleys plan's V5): the chunk's valley segments in the lines' frame, the floats the GPU uploads,
	// carved into the natural altitude before the conditioning. A voxel first tests the list's bounds.
	FVoxelChunkValleySegments ValleySegments;
	if (Request.Valleys.IsValid())
	{
		FVoxelChunkValleySegments::Build(Request, ValleySegments);
	}
	const bool bValleys = ValleySegments.Num() > 0;
	// The water over each voxel's down-line: the request's one sea, or with a lake or a river reach near the line's own
	// row (FVoxelChunkWaterColumns: the level as an altitude, a lake's minimum cave depth). A planet chunk has no columns.
	const bool bWaterColumns = !WaterColumns.IsEmpty();

	for (int32 Z = 0; Z < ChunkSize; ++Z)
	{
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				// Calculate world position for this voxel
				FVector WorldPos = ChunkWorldPos + FVector(
					X * VoxelSize,
					Y * VoxelSize,
					Z * VoxelSize
				);

				// The voxel relative to the centre, its distance and direction, all in double (WM-BP4)
				const FVector PlanetRelativePos = ChunkPlanetRelative + FVector(X * VoxelSize, Y * VoxelSize, Z * VoxelSize);
				const double DistFromCenter = PlanetRelativePos.Size();
				const FVector Direction = DistFromCenter > UE_KINDA_SMALL_NUMBER ? PlanetRelativePos / DistFromCenter : FVector::UpVector;

				// The surface along this direction: terrain noise and continentalness sampled on the datum sphere, the
				// displacement modulated by continentalness as in the heightmap modes (SP-B1, SP-B5). The sampled
				// continentalness is reused for the biome blend below.
				float Continentalness = 0.0f;
				float TerrainAltitude = FSphericalPlanetWorldMode::SampleRadialDisplacement(
					Direction, PlanetRadius, WorldMode.GetTerrainParams(), Request.NoiseParams, &BiomeSnapshot, &Continentalness);

				// Terrain conditioning (spherical SP-B10, D15): the planet lines, then the planet zones (caps on the datum
				// sphere), blend the altitude along this direction toward their targets before the SDF, as the heightmap
				// generators blend the column height, so density, depth, the underwater test, caves and materials all
				// follow the conditioned ground. A line reads the voxel's point on the datum sphere less the anchor's,
				// the shader's SurfaceOffset, formed in double.
				// The lines also leave a surface along this direction: the band's material and depth, the caves'
				// minimum depth.
				FVoxelChunkLineSurface LineSurface;
				if (bLines || bValleys)
				{
					const FVector3f SurfaceOffset((Direction - AnchorDirection) * PlanetRadius);
					if (bValleys && ValleySegments.MayReach(SurfaceOffset))
					{
						TerrainAltitude = ValleySegments.Apply(SurfaceOffset, TerrainAltitude);
					}
					if (bLines && LineSegments.MayReach(SurfaceOffset))
					{
						TerrainAltitude = LineSegments.Apply(SurfaceOffset, TerrainAltitude, LineSurface);
					}
				}
				if (bZones)
				{
					TerrainAltitude = Request.Conditioning.ApplyZonesToAltitude(Direction, PlanetRadius, TerrainAltitude);
				}
				// The voxel's altitude above the datum, |P - C| - R in double (WM-BP4): the signed distance, the depth and
				// the height rules all read altitudes, quantities of the relief's size, so nothing of size R cancels in
				// float (at R 1e8 a float radius is 8 uu coarse: 13 density steps of terraces).
				const double VoxelAltitude = DistFromCenter - PlanetRadius;

				// Signed distance to the surface (with the shell's quick reject), then density
				const float SignedDistance = FSphericalPlanetWorldMode::ShellSignedDistanceAtAltitude(VoxelAltitude, TerrainAltitude, PlanetParams);
				uint8 Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(SignedDistance, VoxelSize);

				// Depth below surface is radial (terrain altitude - voxel altitude)
				float DepthBelowSurface = static_cast<float>((static_cast<double>(TerrainAltitude) - VoxelAltitude) / VoxelSize);

				// Height-material rules read the voxel's altitude above the datum, as they read Z in the heightmap modes
				// (SP-B2; the radius put every surface past the snow line). Caves under the sea keep their underwater
				// minimum depth (SP-B6).
				const float Altitude = static_cast<float>(VoxelAltitude);
				bool bLineWater = Request.bEnableWaterLevel;
				float LineWaterAltitude = static_cast<float>(WaterAltitude);
				bool bUnderwater = Request.bEnableWaterLevel && TerrainAltitude < WaterAltitude;
				if (bWaterColumns)
				{
					const FVector4f& WaterRow = WaterColumns.GetRowOf(FIntVector(X, Y, Z));
					bLineWater = WaterRow.X != FVoxelChunkWaterColumns::NoWater;
					LineWaterAltitude = WaterRow.X;
					bUnderwater = bLineWater && TerrainAltitude < LineWaterAltitude;
					LineSurface.MinCaveDepth = FMath::Max(LineSurface.MinCaveDepth, WaterRow.Z);
				}

				// Save pre-cave density to detect cave carving (solid → air transition)
				const uint8 PreCaveDensity = Density;

				// Determine material and biome
				uint8 MaterialID = 0;
				uint8 BiomeID = 0;

				if (Request.bEnableBiomes && BiomeConfig && BiomeConfig->IsValid())
				{
					// Temperature and moisture are sampled like the terrain, on the datum sphere, so biomes keep their size
					// in uu whatever the radius (SP-B1)
					float Temperature, Moisture;
					FSphericalPlanetWorldMode::SampleClimate(Direction, PlanetRadius, TempNoiseParams, MoistureNoiseParams, Temperature, Moisture);
					// Shaped as every climate reader shapes it: equalised, toward latitude, the lapse over the column's altitude
					Temperature = BiomeSnapshot.ShapeTemperature(Temperature, TerrainAltitude, static_cast<float>(Direction.Z), true);
					Moisture = BiomeSnapshot.ShapeMoisture(Moisture);

					// A planet has no erosion field, whatever the configuration says: no biome's erosion range is read
					FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlendWithoutErosion(Temperature, Moisture, Continentalness);
					BiomeID = Blend.GetDominantBiome();

					// Cave carving: subtract density for underground cavities
					float CaveDensity = 0.0f;
					if (Request.bEnableCaves && Density >= VOXEL_SURFACE_THRESHOLD && DepthBelowSurface > 0.0f)
					{
						CaveDensity = CalculateCaveDensity(WorldPos, DepthBelowSurface, BiomeID, Request.CaveConfiguration, Request.NoiseParams.Seed, bUnderwater, &PlanetParams, LineSurface.MinCaveDepth);
						if (CaveDensity > 0.0f)
						{
							float NewDensity = FMath::Max(0.0f, static_cast<float>(Density) - CaveDensity * 255.0f);
							Density = static_cast<uint8>(FMath::Clamp(NewDensity, 0.0f, 255.0f));
						}
					}

					// Get material considering blend weights and water level
					// For spherical planets: underwater if the terrain's altitude is under the sea's (WM-BP4: altitudes)
					if (bLineWater)
					{
						MaterialID = BiomeConfig->GetBlendedMaterialWithWater(
							Blend, DepthBelowSurface, TerrainAltitude, LineWaterAltitude,
							FVoxelBlendDitherKey(DitherBase + FIntVector(X, Y, Z), DitherSeed));
					}
					else
					{
						MaterialID = BiomeConfig->GetBlendedMaterial(Blend, DepthBelowSurface, FVoxelBlendDitherKey(DitherBase + FIntVector(X, Y, Z), DitherSeed));
					}

					// Height rules by altitude above the datum (SP-B2)
					MaterialID = BiomeConfig->ApplyHeightMaterialRules(MaterialID, Altitude, DepthBelowSurface);

					// A conditioning line's band, as in the heightmap modes: after the height rules, before the cave
					// walls and the ores.
					if (LineSurface.HasBandAt(DepthBelowSurface))
					{
						MaterialID = static_cast<uint8>(LineSurface.BandMaterial);
					}

					// Cave wall material override (solid voxels near cave boundaries)
					if (Request.bEnableCaves && Request.CaveConfiguration
						&& Request.CaveConfiguration->bOverrideCaveWallMaterial
						&& CaveDensity > 0.0f && CaveDensity < 1.0f
						&& Density >= VOXEL_SURFACE_THRESHOLD
						&& DepthBelowSurface >= Request.CaveConfiguration->CaveWallMaterialMinDepth)
					{
						MaterialID = Request.CaveConfiguration->CaveWallMaterialID;
					}

					// Apply ore vein overrides (only for solid voxels well below surface)
					// Use depth > 10 to ensure ores aren't visible on smooth terrain surfaces
					// (smooth mesher scans up to 8 voxels for material selection)
					if (Density >= VOXEL_SURFACE_THRESHOLD && DepthBelowSurface > 10.0f)
					{
						TArray<FOreVeinConfig> ApplicableOres;
						BiomeConfig->GetOreVeinsForBiome(BiomeID, ApplicableOres);

						uint8 OreMaterial = 0;
						if (CheckOreVeinPlacement(WorldPos, DepthBelowSurface, ApplicableOres, Request.NoiseParams.Seed, OreMaterial, &PlanetRelativePos))
						{
							MaterialID = OreMaterial;
						}
					}
				}
				else if (Request.bEnableBiomes)
				{
					float Temperature, Moisture;
					FSphericalPlanetWorldMode::SampleClimate(Direction, PlanetRadius, TempNoiseParams, MoistureNoiseParams, Temperature, Moisture);

					FBiomeBlend Blend = FVoxelBiomeRegistry::GetBiomeBlend(Temperature, Moisture, 0.15f);
					BiomeID = Blend.GetDominantBiome();
					MaterialID = FVoxelBiomeRegistry::GetBlendedMaterial(Blend, DepthBelowSurface, FVoxelBlendDitherKey(DitherBase + FIntVector(X, Y, Z), DitherSeed));
					if (LineSurface.HasBandAt(DepthBelowSurface))
					{
						MaterialID = static_cast<uint8>(LineSurface.BandMaterial);
					}

					// Cave carving for fallback path
					if (Request.bEnableCaves && Density >= VOXEL_SURFACE_THRESHOLD && DepthBelowSurface > 0.0f)
					{
						float CaveDensity = CalculateCaveDensity(WorldPos, DepthBelowSurface, BiomeID, Request.CaveConfiguration, Request.NoiseParams.Seed, bUnderwater, &PlanetParams, LineSurface.MinCaveDepth);
						if (CaveDensity > 0.0f)
						{
							float NewDensity = FMath::Max(0.0f, static_cast<float>(Density) - CaveDensity * 255.0f);
							Density = static_cast<uint8>(FMath::Clamp(NewDensity, 0.0f, 255.0f));
						}
					}
				}
				else
				{
					MaterialID = WorldMode.GetMaterialAtDepth(WorldPos, TerrainAltitude, DepthBelowSurface * VoxelSize);
					if (LineSurface.HasBandAt(DepthBelowSurface))
					{
						MaterialID = static_cast<uint8>(LineSurface.BandMaterial);
					}

					// Cave carving for non-biome path
					if (Request.bEnableCaves && Density >= VOXEL_SURFACE_THRESHOLD && DepthBelowSurface > 0.0f)
					{
						float CaveDensity = CalculateCaveDensity(WorldPos, DepthBelowSurface, 0, Request.CaveConfiguration, Request.NoiseParams.Seed, bUnderwater, &PlanetParams, LineSurface.MinCaveDepth);
						if (CaveDensity > 0.0f)
						{
							float NewDensity = FMath::Max(0.0f, static_cast<float>(Density) - CaveDensity * 255.0f);
							Density = static_cast<uint8>(FMath::Clamp(NewDensity, 0.0f, 255.0f));
						}
					}
				}

				int32 Index = X + Y * ChunkSize + Z * ChunkSize * ChunkSize;

				const bool bCaveCarved = (PreCaveDensity >= VOXEL_SURFACE_THRESHOLD && Density < VOXEL_SURFACE_THRESHOLD);
				const uint8 InitMetadata = bCaveCarved
					? ((FVoxelData::VOXEL_FLAG_CAVE | FVoxelData::VOXEL_FLAG_UNDERGROUND) << 4)
					: 0;
				OutVoxelData[Index] = FVoxelData(MaterialID, Density, BiomeID, InitMetadata);
			}
		}
	}
}
