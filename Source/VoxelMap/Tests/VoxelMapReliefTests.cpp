// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "Engine/World.h"
#include "TimerManager.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBlockSurface.h"
#include "VoxelChunkManager.h"
#include "VoxelMapSubsystem.h"
#include "VoxelMapTileFrame.h"
#include "VoxelMapTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelFarField.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelValleyConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldModeFactory.h"
// The generation suite's requests (header only): the ravine world, its layered biome and its deep piece
#include "../../VoxelGeneration/Tests/VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The map on a world with the 3D relief (D233, and D435 on block worlds). The worlds: the small plane (chunks of 32 voxels
// of 50 uu, heights +-800), the default biomes, the relief at amplitude 300, wavelength 1000 (a quarter of it is 250), 2
// octaves, no region mask, no slope weight, a water margin of 800.
//
// - Map.Relief3D.BlockTop: the relief world as blocks, over an origin off the grid's zero, its sea at 0 through the
//   terrain. A tile at levels 0, 1 and 2 (a pixel every 50, 100 and 200 uu, which resolve the relief) draws water exactly
//   where the made top (FVoxelSurfaceQuery::GetReliefBlockTop) of the pixel's column lies under the sea, and at level 3 (400
//   uu, which does not) exactly where the generated height does, with pixels present where the two disagree.
//   A changed region within the relief's water margin of a tile at levels 0 to 2 redraws it (MeetsConditioningRegion), at
//   level 3 only one that meets it.
//   With voxel.Relief.ReadersOnHeight at 1 every level draws the height's image, byte for byte (the images' CRC recorded on
//   VoxelWorlds 5dcaa88, before the map read the relief); with it at 0 levels 0 to 2 do not and level 3 does.
// - Map.Relief3D.RavineLayers: blocks with ravines and the relief, one biome in three layers (grass, dirt, stone). A
//   ravine's wall reads its layers at the depth the column was cut (D240), worked out from the column's height and not
//   from the made top. About a deep piece, where the two would give two layers, the map's pixel at levels 0 and 1 and the
//   far field's quad have the material of UVoxelChunkManager::QuerySurfacePoint(Generated), and that is the chunk's top
//   block's where the wall reads the deep layer.
// - Map.Relief3D.SmoothUnchanged: a smooth relief world's tiles at levels 0, 1 and 3 are byte for byte the ones drawn
//   before the block worlds' map read the relief: the images' CRC recorded on VoxelWorlds 5dcaa88.
// ---------------------------------------------------------------------------

namespace VoxelMapReliefTest
{
	const TCHAR* const ReadersOnHeightCVar = TEXT("voxel.Relief.ReadersOnHeight");

	/** Pump the map's tile tasks (and its timers) until nothing waits or draws. */
	bool DrainMap(UVoxelMapSubsystem* Map, UWorld* World, double TimeoutSeconds = 60.0)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		int32 IdleRounds = 0;
		while (FPlatformTime::Seconds() < Deadline)
		{
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			++GFrameCounter;
			World->GetTimerManager().Tick(0.1f);
			IdleRounds = Map->GetDebugStats().Contains(TEXT("waiting=0 drawing=0")) ? IdleRounds + 1 : 0;
			if (IdleRounds >= 12)
			{
				return true;
			}
			FPlatformProcess::Sleep(0.005f);
		}
		return false;
	}

	/** Whether a pixel is drawn as water: the drawer's blue (20, 80, 180) darkened with depth, which no land colour is. */
	bool IsWaterColour(const FColor& Colour)
	{
		return Colour.B >= 50 && Colour.B > 2 * Colour.G - 3 && Colour.G >= 3 * Colour.R && Colour.R <= 20;
	}

	/** The world of these tests (see the head of the file); its manager is not started */
	void Configure(VoxelTesting::FTestChunkWorld& W, bool bBlocks, bool bRelief, bool bSea, UVoxelBiomeConfiguration* Biomes)
	{
		W.ConfigureSmallPlane();
		UVoxelWorldConfiguration& Config = *W.Config;
		Config.bEnableBiomes = true;
		Config.BiomeConfiguration = Biomes;
		Config.bEnableWaterLevel = bSea;
		Config.WaterLevel = 0.0f;
		if (bBlocks)
		{
			Config.MeshingMode = EMeshingMode::Cubic;
			Config.WorldOrigin = FVector(1234.5, -543.25, 37.5);
		}
		if (bRelief)
		{
			UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(&Config);
			FVoxelRelief3DSettings& S = Asset->Settings.Relief3D;
			S.bEnabled = true;
			S.Amplitude = 300.0f;
			S.Wavelength = 1000.0f;
			S.Octaves = 2;
			S.Bias = 0.0f;
			S.bRegionMask = false;
			S.bSlopeWeight = false;
			S.bSuppressUnderSea = false;
			S.WaterMargin = 800.0f;
			Config.TerrainShapeConfiguration = Asset;
		}
	}

	/** The default biomes (rooted; the caller removes them from the root) */
	UVoxelBiomeConfiguration* MakeBiomes()
	{
		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>();
		Biomes->AddToRoot();
		Biomes->InitializeDefaults();
		return Biomes;
	}

	/** Draw the tiles again and return their images (an empty one where a tile has none) */
	TArray<TArray<FColor>> Draw(VoxelTesting::FTestChunkWorld& W, UVoxelMapSubsystem* Map, const TArray<FVoxelMapTileId>& Ids)
	{
		// Resolves the map's world on the first call
		Map->RequestTilesInRadius(FVector::ZeroVector, 100.0f);
		Map->RequestView(EVoxelMapRequester::WorldMap, Ids);
		Map->RedrawAllTiles(false);
		DrainMap(Map, W.World);
		TArray<TArray<FColor>> Images;
		for (const FVoxelMapTileId& Id : Ids)
		{
			const FVoxelMapTile* Tile = Map->FindTile(Id);
			Images.Add(Tile ? Tile->PixelData : TArray<FColor>());
		}
		return Images;
	}

	/** @return Whether two images hold the same bytes */
	bool SameImage(const TArray<FColor>& A, const TArray<FColor>& B)
	{
		return A.Num() == B.Num() && A.Num() > 0 && FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FColor)) == 0;
	}
}

/** D435: a block world's map reads the made top where a pixel resolves the relief, and the height beyond. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMapReliefBlockTopTest,
	"VoxelWorlds.Map.Relief3D.BlockTop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMapReliefBlockTopTest::RunTest(const FString& Parameters)
{
	using namespace VoxelMapReliefTest;
	VoxelTesting::FScopedCVar Switch(ReadersOnHeightCVar, 0);
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelMapReliefBlocks"));
	Configure(W, /*bBlocks*/ true, /*bRelief*/ true, /*bSea*/ true, Biomes);
	W.StartManager();
	UVoxelMapSubsystem* Map = W.World->GetSubsystem<UVoxelMapSubsystem>();
	if (!TestNotNull(TEXT("the world has a map"), Map))
	{
		Biomes->RemoveFromRoot();
		return false;
	}

	// Four tiles a level
	TArray<FVoxelMapTileId> Ids;
	for (int32 Level = 0; Level <= 3; ++Level)
	{
		for (const FIntPoint& Coord : { FIntPoint(0, 0), FIntPoint(-3, 2), FIntPoint(5, -4), FIntPoint(-7, -6) })
		{
			Ids.Add(FVoxelMapTileId(Coord, Level));
		}
	}
	const TArray<TArray<FColor>> On = Draw(W, Map, Ids);

	const UVoxelWorldConfiguration& Config = *W.Config;
	const IVoxelWorldMode& Mode = *W.Manager->GetWorldMode();
	const FVoxelNoiseParams Noise = Config.GetNoiseParams();
	const FVoxelWaterLevels Water = W.Manager->GetWaterLevels();
	const FVoxelMapTileFrame Frame = Map->GetTileFrame();
	// A change half the water margin past a tile's apron reaches the tiles that draw the made top, whose relief it weakens
	for (int32 Level = 0; Level <= 3; ++Level)
	{
		const FVoxelMapTileId Id(FIntPoint(0, 0), Level);
		const FBox Bounds = Frame.GetTileBounds(Id);
		double Least = 0.0;
		const double Edge = Frame.GetConditioningRegion(Id, Least).Box.Max.X;
		const auto Reaches = [&](double Past)
		{
			const FVector2D Min(Edge + Past, Bounds.GetCenter().Y);
			return Frame.MeetsConditioningRegion(Id, FVoxelConditioningRegion::OfBox(FBox2D(Min, Min + FVector2D(100.0))));
		};
		TestEqual(FString::Printf(TEXT("level %d: a change within the water margin of the tile reaches it where it draws the made top"), Level), Reaches(400.0), Level <= 2);
		TestFalse(FString::Printf(TEXT("level %d: one beyond the margin does not"), Level), Reaches(850.0));
	}
	const FVoxelConditioning None;
	for (int32 Level = 0; Level <= 3; ++Level)
	{
		const double Spacing = Config.VoxelSize * static_cast<double>(1 << Level);
		const bool bResolves = Spacing <= 250.0; // a quarter of the wavelength
		int32 Pixels = 0, Wrong = 0, WaterPixels = 0, Disagree = 0, Images = 0;
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			if (Ids[Index].Level != Level)
			{
				continue;
			}
			++Images;
			if (!TestEqual(FString::Printf(TEXT("level %d: a tile is drawn"), Level), On[Index].Num(), Config.ChunkSize * Config.ChunkSize))
			{
				continue;
			}
			for (int32 PY = 0; PY < Config.ChunkSize; ++PY)
			{
				for (int32 PX = 0; PX < Config.ChunkSize; ++PX)
				{
					const FVoxelMapTileSample Sample = Frame.SampleAt(Ids[Index], PX + 1, PY + 1);
					// The pixel's column, asked at its middle
					const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefBlockTop(Mode, Sample.X + 0.5 * Config.VoxelSize, Sample.Y + 0.5 * Config.VoxelSize,
						Config.VoxelSize, Noise, nullptr, Water, Config.WorldOrigin.X, Config.WorldOrigin.Y, Config.WorldOrigin.Z);
					const float Height = Frame.Altitude(Mode, Sample, Noise, None);
					const bool bTopWet = Top.Z < Config.WaterLevel;
					const bool bHeightWet = Height < Config.WaterLevel;
					const bool bWater = IsWaterColour(On[Index][PY * Config.ChunkSize + PX]);
					++Pixels;
					WaterPixels += bWater ? 1 : 0;
					Disagree += bTopWet != bHeightWet ? 1 : 0;
					Wrong += bWater != (bResolves ? bTopWet : bHeightWet) ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("level %d (a pixel every %.0f uu): %d pixels, %d drawn as water, %d where the made top and the height lie either side of the sea, %d wrong"),
			Level, Spacing, Pixels, WaterPixels, Disagree, Wrong));
		TestTrue(FString::Printf(TEXT("level %d: the made top and the height disagree somewhere (non-vacuous)"), Level), Disagree >= 20);
		TestEqual(FString::Printf(TEXT("level %d: a pixel is water where the %s lies under the sea (pixels off)"), Level,
			bResolves ? TEXT("made top") : TEXT("height")), Wrong, 0);
	}

	// The switch: the height at every level, the images drawn before the map read the relief (four tiles a level, their
	// bytes one after the other), recorded on VoxelWorlds 5dcaa88
	const uint32 Recorded[] = { 0x3b8ceb5cu, 0xefa78dbau, 0xf1d6f326u, 0x3b4c9b87u };
	TArray<TArray<FColor>> Off;
	{
		VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
		Off = Draw(W, Map, Ids);
	}
	uint32 Crcs[4] = { 0, 0, 0, 0 };
	int32 OnSameResolved = 0, OnDifferBeyond = 0;
	for (int32 Index = 0; Index < Ids.Num(); ++Index)
	{
		Crcs[Ids[Index].Level] = FCrc::MemCrc32(Off[Index].GetData(), Off[Index].Num() * sizeof(FColor), Crcs[Ids[Index].Level]);
		const bool bSame = SameImage(On[Index], Off[Index]);
		OnSameResolved += Ids[Index].Level <= 2 && bSame ? 1 : 0;
		OnDifferBeyond += Ids[Index].Level > 2 && !bSame ? 1 : 0;
	}
	for (int32 Level = 0; Level <= 3; ++Level)
	{
		UE_LOG(LogTemp, Display, TEXT("[MapReliefBlocksOnHeight] level=%d crc=0x%08x"), Level, Crcs[Level]);
		TestEqual(FString::Printf(TEXT("voxel.Relief.ReadersOnHeight 1, level %d: the images are the recorded ones"), Level), Crcs[Level], Recorded[Level]);
	}
	TestEqual(TEXT("a level that resolves the relief draws another image than the height's (tiles that do not)"), OnSameResolved, 0);
	TestEqual(TEXT("a level that does not resolve the relief draws the height's image (tiles off)"), OnDifferBeyond, 0);
	W.Stop();
	Biomes->RemoveFromRoot();
	return true;
}

/** D435, D240: a ravine's wall under the relief shows the ground's layers in the map and the far field as in the chunks. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMapReliefRavineLayersTest,
	"VoxelWorlds.Map.Relief3D.RavineLayers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMapReliefRavineLayersTest::RunTest(const FString& Parameters)
{
	using namespace VoxelMapReliefTest;
	namespace Requests = VoxelGenerationTestRequests;
	VoxelTesting::FScopedCVar Switch(ReadersOnHeightCVar, 0);
	UVoxelBiomeConfiguration* Biomes = Requests::MakeLayeredBiomes();
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	// The ravine world of the generation tests, on a grid origin near the world's (the map's tiles are floats)
	Requests::FValleyParityWorld Ravine(Biomes, FVector(1234.5, -543.25, 37.5));
	Requests::AddRavines(Ravine);
	FVoxelValleySegment Piece;
	if (!TestTrue(TEXT("a ravine cut more than 1500 uu deep is found"), Requests::FindDeepRavinePiece(Ravine, 1500.0, Piece)))
	{
		return false;
	}
	const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelMapReliefRavines"));
	W.ConfigureSmallPlane();
	UVoxelWorldConfiguration& Config = *W.Config;
	Config.MeshingMode = EMeshingMode::Cubic;
	Config.WorldOrigin = Ravine.PlaneOrigin;
	Config.VoxelSize = Ravine.VoxelSize;
	Config.ChunkSize = Ravine.ChunkSize;
	Config.NoiseParams = Ravine.Noise;
	Config.HeightScale = Ravine.Terrain.HeightScale;
	Config.BaseHeight = Ravine.Terrain.BaseHeight;
	Config.bEnableBiomes = true;
	Config.BiomeConfiguration = Biomes;
	UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>(&Config);
	Valleys->Settings = Requests::MakeRavineParitySettings();
	Config.ValleyConfiguration = Valleys;
	UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>(&Config);
	FVoxelRelief3DSettings& S = Shape->Settings.Relief3D;
	S.bEnabled = true;
	S.Amplitude = 1200.0f;
	S.Wavelength = 3300.0f;
	S.Octaves = 2;
	S.Bias = 0.0f;
	S.bRegionMask = false;
	S.bSlopeWeight = false;
	S.bSuppressUnderSea = false;
	S.FarFieldRockShare = 0.0f;
	Config.TerrainShapeConfiguration = Shape;
	W.StartManager();
	const IVoxelWorldMode& Mode = *W.Manager->GetWorldMode();
	const TSharedPtr<const FVoxelValleyNetwork> Network = FVoxelSurfaceQuery::GetRavineNetwork(Mode);
	UVoxelMapSubsystem* Map = W.World->GetSubsystem<UVoxelMapSubsystem>();
	if (!TestTrue(TEXT("the world has ravines, the relief and a map"), Network.IsValid() && Mode.GetRelief3D() && Map))
	{
		return false;
	}
	const float V = Config.VoxelSize;
	const FVector& Origin = Config.WorldOrigin;

	// What the ground's readers answer at a column, and whether the made top would give another layer than the height
	struct FColumn
	{
		uint8 Material = 0;
		bool bTelling = false;
		float Shift = 0.0f;
		float Top = 0.0f;
	};
	TMap<FIntPoint, FColumn> Known;
	const auto LayerAt = [](float Depth) { return Depth <= Requests::WallSurfaceDepth ? 0 : Depth <= Requests::WallSubsurfaceDepth ? 1 : 2; };
	const auto ColumnAt = [&](const FVector2D& P) -> const FColumn&
	{
		const FIntPoint Cell(FMath::FloorToInt32((P.X - Origin.X) / V), FMath::FloorToInt32((P.Y - Origin.Y) / V));
		if (const FColumn* Found = Known.Find(Cell))
		{
			return *Found;
		}
		const FVector Corner(Origin.X + Cell.X * static_cast<double>(V), Origin.Y + Cell.Y * static_cast<double>(V), 0.0);
		const FVector Point = Corner + FVector(0.5 * V, 0.5 * V, 0.0);
		FVoxelSurfaceSample Sample;
		W.Manager->QuerySurfacePoint(Point, EVoxelSurfaceLayer::Generated, Sample);
		const FVoxelReliefTop Top = W.Manager->GetGeneratedReliefTop(Point.X, Point.Y);
		const float X = static_cast<float>(Corner.X), Y = static_cast<float>(Corner.Y);
		FColumn Column;
		Column.Material = Sample.MaterialID;
		Column.Top = Top.Z;
		Column.Shift = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Network, X, Y, Top.Height, V);
		Column.bTelling = LayerAt(Column.Shift) != LayerAt(FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Network, X, Y, Top.Z, V));
		return Known.Add(Cell, Column);
	};

	// The map: a pixel's material is the one whose colour, darkened, is the pixel's
	const uint8 Layers[3] = { EVoxelMaterial::Grass, EVoxelMaterial::Dirt, EVoxelMaterial::Stone };
	const auto MaterialOf = [&Layers](const FColor& Pixel)
	{
		uint8 Best = 0;
		float Least = MAX_flt;
		for (const uint8 Layer : Layers)
		{
			const FColor C = FVoxelMaterialRegistry::GetMaterialColor(Layer);
			const float Bright = static_cast<float>(Pixel.R + Pixel.G + Pixel.B) / (C.R + C.G + C.B);
			const float Off = FMath::Abs(Pixel.R - C.R * Bright) + FMath::Abs(Pixel.G - C.G * Bright) + FMath::Abs(Pixel.B - C.B * Bright);
			if (Off < Least)
			{
				Least = Off;
				Best = Layer;
			}
		}
		return Best;
	};
	const double ChunkWorld = Config.ChunkSize * static_cast<double>(V);
	for (int32 Level = 0; Level <= 1; ++Level)
	{
		const double TileWorld = ChunkWorld * (1 << Level);
		const FIntPoint At(FMath::FloorToInt32((Middle.X - Origin.X) / TileWorld), FMath::FloorToInt32((Middle.Y - Origin.Y) / TileWorld));
		TArray<FVoxelMapTileId> Ids;
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				Ids.Add(FVoxelMapTileId(At + FIntPoint(DX, DY), Level));
			}
		}
		const TArray<TArray<FColor>> Images = Draw(W, Map, Ids);
		const FVoxelMapTileFrame Frame = Map->GetTileFrame();
		int32 Pixels = 0, Telling = 0, Wrong = 0, WrongTelling = 0;
		for (int32 Index = 0; Index < Ids.Num(); ++Index)
		{
			if (!TestEqual(FString::Printf(TEXT("map level %d: a tile is drawn"), Level), Images[Index].Num(), Config.ChunkSize * Config.ChunkSize))
			{
				continue;
			}
			for (int32 PY = 0; PY < Config.ChunkSize; ++PY)
			{
				for (int32 PX = 0; PX < Config.ChunkSize; ++PX)
				{
					const FVoxelMapTileSample Sample = Frame.SampleAt(Ids[Index], PX + 1, PY + 1);
					const FColumn& Column = ColumnAt(FVector2D(Sample.X + 0.5 * V, Sample.Y + 0.5 * V));
					const bool bWrong = MaterialOf(Images[Index][PY * Config.ChunkSize + PX]) != Column.Material;
					++Pixels;
					Telling += Column.bTelling ? 1 : 0;
					Wrong += bWrong ? 1 : 0;
					WrongTelling += bWrong && Column.bTelling ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("map level %d: %d pixels, %d where the made top would give another layer than the column's height; %d not the ground's material, %d of them there"),
			Level, Pixels, Telling, Wrong, WrongTelling));
		TestTrue(FString::Printf(TEXT("map level %d: 50 telling pixels or more"), Level), Telling >= 50);
		TestEqual(FString::Printf(TEXT("map level %d: a pixel has the ground's material (pixels off)"), Level), Wrong, 0);
	}

	// The far field: the edge patches about the piece. A quad whose corners all stand on one material is that material
	const TSharedPtr<IVoxelWorldMode> FarMode = FVoxelWorldModeFactory::Create(Config);
	const TSharedPtr<const FVoxelFarFieldSurface> Surface = FVoxelFarFieldSurface::Make(Config, FarMode, FVoxelWaterLevels::FromConfig(Config));
	FVoxelFarFieldSettings Settings;
	Settings.bHeightmap = true;
	Settings.GridOrigin = Origin;
	Settings.ChunkWorldSize = ChunkWorld;
	Settings.VoxelSize = V;
	Settings.PatchQuads = 16;
	Settings.Sink = V;
	Settings.RootChunks = 64;
	Settings.FarDistance = 150000.0;
	Settings.Bounds = FarMode->GetWorldBounds();
	Settings.MinAltitude = Settings.Bounds.MinZ;
	Settings.MaxAltitude = Settings.Bounds.MaxZ;
	Settings.EdgeLevel = FVoxelFarFieldSettings::ComputeHeightmapEdgeLevel(Settings.RootChunks);
	const FVoxelConditioning None;
	int32 Quads = 0, TellingQuads = 0, WrongQuads = 0;
	const FIntPoint AtPatch(FMath::FloorToInt32((Middle.X - Origin.X) / ChunkWorld), FMath::FloorToInt32((Middle.Y - Origin.Y) / ChunkWorld));
	for (int32 DY = -8; DY <= 8; ++DY)
	{
		for (int32 DX = -8; DX <= 8; ++DX)
		{
			const FVoxelFarFieldPatchKey Key(FVoxelFarFieldPatchKey::HeightmapFace, Settings.EdgeLevel, AtPatch.X + DX, AtPatch.Y + DY);
			FVoxelFarFieldPatchMesh Mesh;
			FVoxelFarField::BuildPatch(Settings, *Surface, None, Key, Mesh);
			for (int32 T = 0; T + 5 < Settings.PatchQuads * Settings.PatchQuads * 6 && T + 5 < Mesh.Terrain.Triangles.Num(); T += 6)
			{
				int32 Telling = 0, Corners = 0;
				bool bOne = true;
				uint8 Ground = 0;
				for (int32 K = 0; K < 6; ++K)
				{
					const FVector P = Mesh.Origin + FVector(Mesh.Terrain.Positions[Mesh.Terrain.Triangles[T + K]]);
					// A vertex stands on its column's corner: asked a little inside, so rounding cannot name the column beside it
					const FColumn& Column = ColumnAt(FVector2D(P.X + 0.25 * V, P.Y + 0.25 * V));
					bOne &= Corners == 0 || Column.Material == Ground;
					Ground = Column.Material;
					Telling += Column.bTelling ? 1 : 0;
					++Corners;
				}
				if (!bOne)
				{
					continue;
				}
				++Quads;
				TellingQuads += Telling > 0 ? 1 : 0;
				WrongQuads += FMath::RoundToInt32(Mesh.Terrain.UV1[Mesh.Terrain.Triangles[T]].X) != Ground
					|| Mesh.Terrain.Colors[Mesh.Terrain.Triangles[T]].R != Ground ? 1 : 0;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("far field: %d quads on one material, %d with a corner where the made top would give another layer; %d not the ground's material"),
		Quads, TellingQuads, WrongQuads));
	TestTrue(TEXT("far field: 50 telling quads or more"), TellingQuads >= 50);
	TestEqual(TEXT("far field: a quad on one material has it (quads off)"), WrongQuads, 0);

	// The chunks: where the wall reads the deep layer at its surface, the chunk's top block is stone, as the readers say
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	FVoxelNoiseGenerationRequest Request = Ravine.MakeRequest(FVector(Middle, 0.0));
	Request.Relief3D = *Mode.GetRelief3D();
	int32 Deep = 0, DeepTelling = 0, ChunkOff = 0;
	for (int32 DY = -2; DY <= 2; ++DY)
	{
		for (int32 DX = -2; DX <= 2; ++DX)
		{
			Requests::FChunkStack Stack;
			const FIntPoint Chunk = AtPatch + FIntPoint(DX, DY);
			if (!TestTrue(TEXT("a stack of chunks generates"), Requests::GenerateStack(Generator, Request, *FarMode, Chunk, Stack)))
			{
				continue;
			}
			for (int32 Y = 0; Y < Config.ChunkSize; ++Y)
			{
				for (int32 X = 0; X < Config.ChunkSize; ++X)
				{
					const int32 TopZ = Stack.TopOf(X, Y);
					const FVector P = Stack.PositionOf(X, Y, FMath::Max(TopZ, 0));
					const FColumn& Column = ColumnAt(FVector2D(P.X + 0.5 * V, P.Y + 0.5 * V));
					// The stack is as tall as the heights: a top out of it is not the chunk's
					if (TopZ < 0 || FMath::Abs(P.Z + V - Column.Top) > 0.5 || Column.Shift <= Requests::WallSubsurfaceDepth + 0.5f)
					{
						continue;
					}
					++Deep;
					DeepTelling += Column.bTelling ? 1 : 0;
					ChunkOff += Stack.At(X, Y, TopZ).MaterialID != Column.Material ? 1 : 0;
				}
			}
		}
	}
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("chunks: %d columns whose wall reads the deep layer, %d of them telling, %d whose top block is not the readers' material"), Deep, DeepTelling, ChunkOff));
	TestTrue(TEXT("chunks: 50 telling columns or more"), DeepTelling >= 50);
	TestEqual(TEXT("chunks: the top block has the ground's material as the readers answer it"), ChunkOff, 0);
	W.Stop();
	return true;
}

/** A smooth relief world's map is unchanged by the block worlds' read: the images recorded before it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMapReliefSmoothUnchangedTest,
	"VoxelWorlds.Map.Relief3D.SmoothUnchanged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMapReliefSmoothUnchangedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelMapReliefTest;
	// Recorded on VoxelWorlds 5dcaa88 (before the block worlds' map read the relief), levels 0, 1 and 3
	const uint32 Recorded[] = { 0x6573a868u, 0xab332ba2u, 0xb1f9a9d2u };
	UVoxelBiomeConfiguration* Biomes = MakeBiomes();
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelMapReliefSmooth"));
	Configure(W, /*bBlocks*/ false, /*bRelief*/ true, /*bSea*/ true, Biomes);
	W.StartManager();
	UVoxelMapSubsystem* Map = W.World->GetSubsystem<UVoxelMapSubsystem>();
	if (!TestNotNull(TEXT("the world has a map"), Map))
	{
		Biomes->RemoveFromRoot();
		return false;
	}
	TestTrue(TEXT("the world has the relief"), W.Manager->GetWorldMode() && W.Manager->GetWorldMode()->GetRelief3D());
	const TArray<FVoxelMapTileId> Ids = { FVoxelMapTileId(FIntPoint(-3, 2), 0), FVoxelMapTileId(FIntPoint(1, 1), 1), FVoxelMapTileId(FIntPoint(-1, 0), 3) };
	const TArray<TArray<FColor>> Images = Draw(W, Map, Ids);
	for (int32 Index = 0; Index < Ids.Num(); ++Index)
	{
		const uint32 Crc = FCrc::MemCrc32(Images[Index].GetData(), Images[Index].Num() * sizeof(FColor));
		UE_LOG(LogTemp, Display, TEXT("[MapReliefSmooth] level=%d pixels=%d crc=0x%08x"), Ids[Index].Level, Images[Index].Num(), Crc);
		TestEqual(FString::Printf(TEXT("level %d: a tile is drawn"), Ids[Index].Level), Images[Index].Num(), W.Config->ChunkSize * W.Config->ChunkSize);
		TestEqual(FString::Printf(TEXT("level %d: the image is the recorded one"), Ids[Index].Level), Crc, Recorded[Index]);
	}
	W.Stop();
	Biomes->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
