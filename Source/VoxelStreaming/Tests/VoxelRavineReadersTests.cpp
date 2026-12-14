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

#endif // WITH_DEV_AUTOMATION_TESTS
