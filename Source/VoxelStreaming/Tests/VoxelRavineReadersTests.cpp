// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "VoxelFarField.h"
#include "VoxelTreeInjector.h"
#include "VoxelTreeTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelValleyNetwork.h"
#include "InfinitePlaneWorldMode.h"
// The generation suite's requests (header only): the ravine world, its layered biome and its stacks of chunks
#include "../../VoxelGeneration/Tests/VoxelGenerationTestRequests.h"

// ---------------------------------------------------------------------------
// A ravine's wall shows the ground's layers (D240) in the readers that take their own depth, as in the voxels.
//
// - Generation.Ravines.WallMaterialReaders: the noise plane with ravines and the layered biome (grass to 1 voxel, dirt to
//   4, stone under) of Ravines.WallMaterial, the 3 x 3 chunk stacks about its deep piece. At the columns whose wall reads
//   more than 4.5 voxels under the ground it was cut from (the deep layer at the surface), the far field's material
//   (FVoxelFarFieldSurface::SampleConditions) and its mix's leading material (SampleMaterialMix), and the tree injector's
//   surface material (ComputeTreePositionsForChunk, read through three templates each allowing one material), are the
//   chunk's top voxel's there. Vacuous under 50 such points.
// ---------------------------------------------------------------------------

namespace VoxelRavineReadersTest
{
	using namespace VoxelGenerationTestRequests;

	/** The trees each source chunk is asked for: enough random columns that the deep wall holds 50 or more */
	constexpr float TreesPerChunk = 512.0f;

	/** The tree injector read none of the layers' materials at a column (no material of the test's biome is 255) */
	constexpr uint8 NoLayer = 255;

	/**
	 * A tree template that stands on one material alone, on any slope (its placement reads that material and nothing else
	 * that a ravine changes).
	 * @param Material The material
	 * @return The template
	 */
	FVoxelTreeTemplate OnlyOn(uint8 Material)
	{
		FVoxelTreeTemplate Template;
		Template.AllowedMaterials = { Material };
		Template.MaxSlopeDegrees = 90.0f;
		return Template;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineWallMaterialReadersTest,
	"VoxelWorlds.Generation.Ravines.WallMaterialReaders",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineWallMaterialReadersTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineReadersTest;
	FHeldRequest Held;
	FValleyParityWorld World(Held.Hold(MakeLayeredBiomes()));
	AddRavines(World);
	FVoxelValleySegment Piece;
	if (!TestTrue(TEXT("a ravine cut more than 1500 uu deep is found"), FindDeepRavinePiece(World, 1500.0, Piece)))
	{
		return false;
	}
	const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));
	const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeShared<FInfinitePlaneWorldMode>(World.Terrain);
	Mode->SetValleyNetwork(World.Network);
	const FVoxelNoiseGenerationRequest Base = World.MakeRequest(FVector(Middle, 0.0));
	const int32 N = Base.ChunkSize;
	const float VoxelSize = Base.VoxelSize;
	const FIntPoint MiddleChunk = ChunkOf(World, Middle);
	const TSharedPtr<const FVoxelValleyNetwork> Ravines = FVoxelSurfaceQuery::GetRavineNetwork(*Mode);
	if (!TestTrue(TEXT("the plane's world mode reports its ravines"), Ravines.IsValid()))
	{
		return false;
	}

	// The far field's surface over the plane, as FVoxelFarFieldSurface::Make makes a heightmap world's (no sea)
	const TSharedRef<FVoxelFarFieldSurface> Surface = MakeShared<FVoxelFarFieldSurface>();
	Surface->WorldMode = Mode;
	Surface->NoiseParams = World.Noise;
	Surface->Biomes = FVoxelBiomeSnapshot::FromConfig(World.BiomeConfig);
	Surface->VoxelSize = VoxelSize;
	Surface->bHeightmap = true;
	Surface->WorldSeed = World.Noise.Seed;
	Surface->WorldOrigin = World.PlaneOrigin;
	Surface->Ravines = Ravines;
	const FVoxelConditioning NoConditioning;

	// The tree injector's material at its random columns: one run per material, each with a template allowing that
	// material alone (the same columns in every run: one template, so the same random draws)
	const uint8 Layers[3] = { EVoxelMaterial::Grass, EVoxelMaterial::Dirt, EVoxelMaterial::Stone };

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	int32 Points = 0, VoxelNotDeep = 0, FarFieldWrong = 0, MixWrong = 0, TreeWrong = 0, TreeColumns = 0;
	TArray<FString> Wrong;
	for (int32 DY = -1; DY <= 1; ++DY)
	{
		for (int32 DX = -1; DX <= 1; ++DX)
		{
			const FIntPoint Chunk = MiddleChunk + FIntPoint(DX, DY);
			FChunkStack Stack;
			if (!TestTrue(TEXT("a stack of chunks generates"), GenerateStack(Generator, Base, *Mode, Chunk, Stack)))
			{
				continue;
			}
			// Each column the injector asked about (a template allowing every material), then the material it read there: the
			// one run whose template took it (NoLayer: none of the three)
			TMap<FIntPoint, uint8> TreeMaterial;
			auto TreeColumnsOf = [&](const FVoxelTreeTemplate& Template)
			{
				TArray<FIntVector> Positions;
				TArray<int32> TemplateIDs;
				TArray<uint32> Seeds;
				FVoxelTreeInjector::ComputeTreePositionsForChunk(FIntVector(Chunk.X, Chunk.Y, 0), N, VoxelSize, World.PlaneOrigin, World.Noise.Seed,
					World.Noise, *Mode, TreesPerChunk, { Template }, World.BiomeConfig, false, 0.0f, Positions, TemplateIDs, Seeds);
				TArray<FIntPoint> Columns;
				for (const FIntVector& Position : Positions)
				{
					Columns.Add(FIntPoint(Position.X - Chunk.X * N, Position.Y - Chunk.Y * N));
				}
				return Columns;
			};
			FVoxelTreeTemplate Anywhere;
			Anywhere.MaxSlopeDegrees = 90.0f;
			for (const FIntPoint& Column : TreeColumnsOf(Anywhere))
			{
				TreeMaterial.Add(Column, NoLayer);
			}
			for (const uint8 Layer : Layers)
			{
				for (const FIntPoint& Column : TreeColumnsOf(OnlyOn(Layer)))
				{
					TreeMaterial.Add(Column, Layer);
				}
			}
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = 0; X < N; ++X)
				{
					const int32 Top = Stack.TopOf(X, Y);
					if (Top < 0)
					{
						continue;
					}
					const FVector P = Stack.PositionOf(X, Y, Top);
					const FVoxelFarFieldSample Sample = FVoxelFarFieldSample::OfXY(FVector2D(P.X, P.Y));
					const float Height = Surface->SampleAltitude(Sample, NoConditioning);
					// The wall reads its layers this far under the ground it was cut from; the top voxel under its surface by
					// less than a voxel more: past the deep layer's start by half a voxel, both read the deep layer
					const float Shift = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Ravines, static_cast<float>(P.X), static_cast<float>(P.Y), Height, VoxelSize);
					if (Shift <= WallSubsurfaceDepth + 0.5f)
					{
						continue;
					}
					++Points;
					const uint8 Voxel = Stack.At(X, Y, Top).MaterialID;
					VoxelNotDeep += Voxel != EVoxelMaterial::Stone ? 1 : 0;
					uint8 FarMaterial = 0, FarBiome = 0;
					Surface->SampleConditions(Sample, Height, 0.0f, FarMaterial, FarBiome);
					const FVoxelSurfaceMaterialMix Mix = Surface->SampleMaterialMix(Sample, Height, 0.0f);
					FarFieldWrong += FarMaterial != Voxel ? 1 : 0;
					MixWrong += Mix.Materials[0] != Voxel ? 1 : 0;
					const uint8* Tree = TreeMaterial.Find(FIntPoint(X, Y));
					if (Tree)
					{
						++TreeColumns;
						TreeWrong += *Tree != Voxel ? 1 : 0;
					}
					if ((FarMaterial != Voxel || Mix.Materials[0] != Voxel || (Tree && *Tree != Voxel)) && Wrong.Num() < 8)
					{
						Wrong.Add(FString::Printf(TEXT("(%.0f, %.0f): voxel %d, far field %d, mix %d, tree %d (shift %.2f voxels)"), P.X, P.Y, Voxel, FarMaterial,
							Mix.Materials[0], Tree ? *Tree : -1, Shift));
					}
				}
			}
		}
	}
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("[WallMaterialReaders] %d wall columns read the deep layer at the surface (%d voxels not stone): far field %d differ, its mix %d; the trees asked at %d of them, %d differ"),
		Points, VoxelNotDeep, FarFieldWrong, MixWrong, TreeColumns, TreeWrong));
	for (const FString& Line : Wrong)
	{
		AddInfo(Line);
	}
	TestTrue(FString::Printf(TEXT("50 wall columns or more read the deep layer at the surface (%d)"), Points), Points >= 50);
	TestTrue(FString::Printf(TEXT("the trees are asked at 50 of them or more (%d)"), TreeColumns), TreeColumns >= 50);
	TestEqual(TEXT("the chunk's top voxel there is the deep material"), VoxelNotDeep, 0);
	TestEqual(TEXT("the far field's material is the chunk's voxel's"), FarFieldWrong, 0);
	TestEqual(TEXT("the far field's mix leads with the chunk's voxel's material"), MixWrong, 0);
	TestEqual(TEXT("the tree injector's surface material is the chunk's voxel's"), TreeWrong, 0);
	return true;
}

// ---------------------------------------------------------------------------
// The ravine readers' check (G380) in the readers: the same answers with the check and without.
//
// - Generation.Ravines.ReaderCheckReaders: WallMaterialReaders' world, two plane world modes, one holding a network made
//   with the check and one a network made without it (voxel.World.Valleys.RavineReaderCheck 0), each with its far field
//   surface. At every second column of the 3 x 3 chunks about the deep piece and a 64 x 64 grid over the 2 x 2 valley
//   tiles, read in turn on the two: the map's material, the surface sample's material, biome and position, the
//   conditions' material and biome, the far field's conditions and its material mix are the same. Vacuous under 50
//   samples whose shift is over the subsurface layer's depth.
// ---------------------------------------------------------------------------

namespace VoxelRavineReadersTest
{
	/** @return A float's bits */
	inline uint32 FloatBits(float Value)
	{
		uint32 Bits = 0;
		FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
		return Bits;
	}

	/** One world mode's readers: the mode, its far field surface */
	struct FReaders
	{
		TSharedPtr<FInfinitePlaneWorldMode> Mode;
		TSharedPtr<FVoxelFarFieldSurface> Surface;
	};

	/**
	 * A plane world mode holding a network, and its far field surface made as WallMaterialReaders makes it.
	 * @param World The ravine world
	 * @param Network The network the mode holds
	 * @return The readers; the surface null when the mode reports no ravine network
	 */
	FReaders MakeReaders(const FValleyParityWorld& World, const TSharedPtr<FVoxelValleyNetwork>& Network)
	{
		FReaders Out;
		Out.Mode = MakeShared<FInfinitePlaneWorldMode>(World.Terrain);
		Out.Mode->SetValleyNetwork(Network);
		const TSharedPtr<const FVoxelValleyNetwork> Ravines = FVoxelSurfaceQuery::GetRavineNetwork(*Out.Mode);
		if (!Ravines.IsValid())
		{
			return Out;
		}
		Out.Surface = MakeShared<FVoxelFarFieldSurface>();
		Out.Surface->WorldMode = Out.Mode;
		Out.Surface->NoiseParams = World.Noise;
		Out.Surface->Biomes = FVoxelBiomeSnapshot::FromConfig(World.BiomeConfig);
		Out.Surface->VoxelSize = World.VoxelSize;
		Out.Surface->bHeightmap = true;
		Out.Surface->WorldSeed = World.Noise.Seed;
		Out.Surface->WorldOrigin = World.PlaneOrigin;
		Out.Surface->Ravines = Ravines;
		return Out;
	}

	/** What one world mode's readers answer at a column */
	struct FReadersAnswer
	{
		uint8 MapMaterial = 0;
		FVoxelSurfaceSample Sample;
		uint8 ConditionsMaterial = 0, ConditionsBiome = 0;
		float FarHeight = 0.0f;
		uint8 FarMaterial = 0, FarBiome = 0;
		FVoxelSurfaceMaterialMix Mix;

		/** @return Whether two answers are the same (the floats by their bits) */
		bool SameAs(const FReadersAnswer& Other) const
		{
			return MapMaterial == Other.MapMaterial
				&& Sample.MaterialID == Other.Sample.MaterialID && Sample.BiomeID == Other.Sample.BiomeID
				&& FMemory::Memcmp(&Sample.Position, &Other.Sample.Position, sizeof(FVector)) == 0
				&& ConditionsMaterial == Other.ConditionsMaterial && ConditionsBiome == Other.ConditionsBiome
				&& FloatBits(FarHeight) == FloatBits(Other.FarHeight)
				&& FarMaterial == Other.FarMaterial && FarBiome == Other.FarBiome
				&& Mix.Materials[0] == Other.Mix.Materials[0] && Mix.Materials[1] == Other.Mix.Materials[1]
				&& FloatBits(Mix.Weight) == FloatBits(Other.Mix.Weight) && Mix.BiomeID == Other.Mix.BiomeID;
		}
	};

	/**
	 * Every reader of one world mode at a column.
	 * @param World The ravine world
	 * @param Readers The mode and its far field surface
	 * @param P The column (world X, Y)
	 * @return The answers
	 */
	FReadersAnswer ReadAt(const FValleyParityWorld& World, const FReaders& Readers, const FVector2D& P)
	{
		const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(World.BiomeConfig);
		const FVoxelWaterLevels Water;
		const FVoxelConditioning NoConditioning;
		const float VoxelSize = World.VoxelSize;
		FReadersAnswer Out;
		Out.Sample = FVoxelSurfaceQuery::SampleSurfacePoint(*Readers.Mode, FVector(P.X, P.Y, 0.0), VoxelSize, World.Noise, Snapshot, Water);
		FVoxelTerrainSurfacePoint Surface;
		Surface.Position = Out.Sample.Position;
		Surface.Altitude = Readers.Mode->GetAltitude(Out.Sample.Position);
		FVoxelSurfaceQuery::QuerySurfaceConditionsAt(*Readers.Mode, Surface, 0.0f, VoxelSize, World.Noise, Snapshot, Water, Out.ConditionsMaterial, Out.ConditionsBiome);
		Out.MapMaterial = FVoxelSurfaceQuery::QueryMapSurfaceMaterial(*Readers.Mode, Out.Sample.Position, FVector::UpVector, Surface.Altitude, VoxelSize,
			World.Noise, Snapshot, true, Water, nullptr, FVoxelNoiseParams(), FVoxelNoiseParams());
		const FVoxelFarFieldSample FarSample = FVoxelFarFieldSample::OfXY(P);
		Out.FarHeight = Readers.Surface->SampleAltitude(FarSample, NoConditioning);
		Readers.Surface->SampleConditions(FarSample, Out.FarHeight, 0.0f, Out.FarMaterial, Out.FarBiome);
		Out.Mix = Readers.Surface->SampleMaterialMix(FarSample, Out.FarHeight, 0.0f);
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineReaderCheckReadersTest,
	"VoxelWorlds.Generation.Ravines.ReaderCheckReaders",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineReaderCheckReadersTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineReadersTest;
	FHeldRequest Held;
	FValleyParityWorld World(Held.Hold(MakeLayeredBiomes()));
	AddRavines(World);
	const TSharedPtr<FVoxelValleyNetwork> Checked = World.Network;
	TSharedPtr<FVoxelValleyNetwork> Full;
	{
		const FScopedRavineReaderCheck Off(0);
		Full = MakeShared<FVoxelValleyNetwork>(MakeRavineParitySettings(), World.Ground);
	}
	if (!TestTrue(TEXT("one network checks the reach and the other does not"), Checked->ChecksRavineReach() && !Full->ChecksRavineReach()))
	{
		return false;
	}
	FVoxelValleySegment Piece;
	if (!TestTrue(TEXT("a ravine cut more than 1500 uu deep is found"), FindDeepRavinePiece(World, 1500.0, Piece)))
	{
		return false;
	}
	const FReaders CheckedReaders = MakeReaders(World, Checked);
	const FReaders FullReaders = MakeReaders(World, Full);
	if (!TestTrue(TEXT("both plane world modes report their ravines"), CheckedReaders.Surface.IsValid() && FullReaders.Surface.IsValid()))
	{
		return false;
	}

	// The samples: every second column of the 3 x 3 chunks about the deep piece, a 64 x 64 grid over the 2 x 2 tiles
	const int32 N = World.ChunkSize;
	const float VoxelSize = World.VoxelSize;
	TArray<FVector2D> Samples;
	const FIntPoint MiddleChunk = ChunkOf(World, FVector2D(0.5 * (Piece.A + Piece.B)));
	for (int32 DY = -1; DY <= 1; ++DY)
	{
		for (int32 DX = -1; DX <= 1; ++DX)
		{
			const FIntPoint Chunk = MiddleChunk + FIntPoint(DX, DY);
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = (Y % 2); X < N; X += 2)
				{
					Samples.Add(FVector2D(World.PlaneOrigin.X + Chunk.X * World.ChunkWorldSize + X * VoxelSize,
						World.PlaneOrigin.Y + Chunk.Y * World.ChunkWorldSize + Y * VoxelSize));
				}
			}
		}
	}
	const int32 ColumnSamples = Samples.Num();
	{
		const FVoxelValleySettings& Settings = Checked->GetSettings();
		const double Side = static_cast<double>(Settings.TileCells) * Settings.CellSize;
		const FIntPoint OriginTile = Checked->TileOf(Checked->CellOf(FVector2D(World.PlaneOrigin)));
		const FVector2D Low(OriginTile.X * Side, OriginTile.Y * Side);
		constexpr int32 Grid = 64;
		const double Step = 2.0 * Side / Grid;
		for (int32 J = 0; J < Grid; ++J)
		{
			for (int32 I = 0; I < Grid; ++I)
			{
				Samples.Add(Low + FVector2D((I + 0.5) * Step, (J + 0.5) * Step));
			}
		}
	}

	int32 Deep = 0, Differ = 0;
	TArray<FString> Wrong;
	for (int32 Index = 0; Index < Samples.Num(); ++Index)
	{
		const FVector2D& P = Samples[Index];
		const bool bCheckedFirst = Index % 2 == 0;
		const FReadersAnswer First = ReadAt(World, bCheckedFirst ? CheckedReaders : FullReaders, P);
		const FReadersAnswer Second = ReadAt(World, bCheckedFirst ? FullReaders : CheckedReaders, P);
		const FReadersAnswer& OnChecked = bCheckedFirst ? First : Second;
		const FReadersAnswer& OnFull = bCheckedFirst ? Second : First;
		const float Shift = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Full, static_cast<float>(P.X), static_cast<float>(P.Y), OnFull.FarHeight, VoxelSize);
		Deep += Shift > WallSubsurfaceDepth ? 1 : 0;
		if (!OnChecked.SameAs(OnFull))
		{
			++Differ;
			if (Wrong.Num() < 8)
			{
				Wrong.Add(FString::Printf(TEXT("(%.3f, %.3f): map %d / %d, sample %d %d / %d %d, conditions %d %d / %d %d, far field %d %d / %d %d, mix %d %d %.9g / %d %d %.9g (shift %.2f voxels)"),
					P.X, P.Y, OnChecked.MapMaterial, OnFull.MapMaterial, OnChecked.Sample.MaterialID, OnChecked.Sample.BiomeID, OnFull.Sample.MaterialID, OnFull.Sample.BiomeID,
					OnChecked.ConditionsMaterial, OnChecked.ConditionsBiome, OnFull.ConditionsMaterial, OnFull.ConditionsBiome,
					OnChecked.FarMaterial, OnChecked.FarBiome, OnFull.FarMaterial, OnFull.FarBiome,
					OnChecked.Mix.Materials[0], OnChecked.Mix.Materials[1], OnChecked.Mix.Weight, OnFull.Mix.Materials[0], OnFull.Mix.Materials[1], OnFull.Mix.Weight, Shift));
			}
		}
	}
	AddInfo(FString::Printf(TEXT("[ReaderCheckReaders] samples=%d (%d columns, %d on the grid) deep=%d differ=%d"),
		Samples.Num(), ColumnSamples, Samples.Num() - ColumnSamples, Deep, Differ));
	for (const FString& Line : Wrong)
	{
		AddInfo(Line);
	}
	TestTrue(FString::Printf(TEXT("50 samples or more have a shift over the subsurface layer's depth (%d)"), Deep), Deep >= 50);
	TestEqual(TEXT("every reader answers the same with the check and without"), Differ, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
