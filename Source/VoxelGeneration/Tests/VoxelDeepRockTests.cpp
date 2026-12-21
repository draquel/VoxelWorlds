// Copyright Daniel Raquel. All Rights Reserved.

// The deep rock (G407): a biome configuration's material below a depth under the surface, on the CPU generator's heightmap
// path. The world: the entrance tests' plane (MakeEntranceWorld: VoxelDemo's terrain, the deep draft's caves, the
// entrances on) with the default ores given materials of their own (Coal 10 from 12 to 60 voxels down, Iron 11 from 15 to
// 100, Gold 12 from 30), so the ores' depths reach under the deep rock's. The chunks: those the tubes of the main window's
// first sites reach, from the surface at a mouth to the arrival in a cave. A voxel's depth is the generator's, from the
// chunk's column heights (FVoxelColumnHeights) as the voxel loop reads them; the world has no 3D relief, so the material
// depth is the vertical depth. The GPU's twin is VoxelWorlds.Generation.GPUvsCPUDeepRockParity (VoxelNoiseGeneratorTests.cpp).

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "VoxelCaveEntranceTestHelpers.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelColumnHeights.h"
#include "InfinitePlaneWorldMode.h"

namespace VoxelDeepRockTestUtil
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/** The deep rock's material in the tests (a free ID: no biome, ore or rule of the world gives it) */
	constexpr uint8 DeepID = 15;
	/** The cave wall material of the walls test */
	constexpr uint8 WallID = 9;
	/** The three ores' materials */
	constexpr uint8 OreIDs[3] = { 10, 11, 12 };
	/** The sites whose tubes' chunks are generated */
	constexpr int32 SiteCount = 3;

	inline bool IsOre(uint8 Material)
	{
		return Material == OreIDs[0] || Material == OreIDs[1] || Material == OreIDs[2];
	}

	/** The world, its chunks and each voxel's depth */
	struct FDeepRockWorld
	{
		FStoreWorld S;
		UVoxelBiomeConfiguration* Biomes = nullptr;
		TArray<FIntVector> Coords;
		/** Per chunk, each voxel's depth under the surface in voxels, as the generator forms it */
		TMap<FIntVector, TArray<float>> Depths;
		bool bReady = false;

		explicit FDeepRockWorld(FAutomationTestBase& Test)
			: S(MakeEntranceWorld())
		{
			if (!S.Store.IsValid())
			{
				Test.AddError(TEXT("the entrance world makes no store"));
				return;
			}
			Biomes = S.World.Config->BiomeConfiguration;
			if (!Biomes || Biomes->GlobalOreVeins.Num() != 3)
			{
				Test.AddError(TEXT("the entrance world's biomes do not hold the three default ores"));
				return;
			}
			for (int32 Ore = 0; Ore < 3; ++Ore)
			{
				Biomes->GlobalOreVeins[Ore].MaterialID = OreIDs[Ore];
			}
			Biomes->RebuildCaches();

			const TArray<FCellRef> Cells = MainWindowCells(Test, S.Context);
			StoreAll(*S.Store, Cells);
			const FSiteList Sites = FirstSites(Cells, SiteCount, 6);
			if (Sites.Num() < SiteCount)
			{
				Test.AddError(FString::Printf(TEXT("vacuous: %d sites of 6 points or more in the window"), Sites.Num()));
				return;
			}
			const FGrid Grid(S.Config());
			TSet<FIntVector> Set;
			for (const FVoxelCaveEntranceSite* Site : Sites)
			{
				AddChunksAlong(*Site, Grid, S.R() + 2.0 * S.V(), Set);
			}
			Coords = Set.Array();
			Coords.Sort([](const FIntVector& A, const FIntVector& B)
			{
				return A.Z != B.Z ? A.Z < B.Z : (A.Y != B.Y ? A.Y < B.Y : A.X < B.X);
			});

			for (const FIntVector& Coord : Coords)
			{
				const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coord);
				if (Request.Relief3D.bEnabled || Request.WorldMode != EWorldMode::InfinitePlane)
				{
					Test.AddError(TEXT("the world has the 3D relief or is not a plane: its material depth is not the vertical depth"));
					return;
				}
				const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
				const FInfinitePlaneWorldMode Mode(TerrainParams);
				FVoxelColumnHeights Columns;
				FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
				const int32 N = Request.ChunkSize;
				const float V = Request.VoxelSize;
				if (Columns.Heights.Num() != N * N)
				{
					Test.AddError(FString::Printf(TEXT("chunk %s: %d column heights"), *Coord.ToString(), Columns.Heights.Num()));
					return;
				}
				const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
				TArray<float>& Out = Depths.Add(Coord);
				Out.SetNumUninitialized(N * N * N);
				for (int32 Z = 0; Z < N; ++Z)
				{
					for (int32 Y = 0; Y < N; ++Y)
					{
						for (int32 X = 0; X < N; ++X)
						{
							// The voxel's position and depth as the generator's voxel loop forms them
							const FVector WorldPos = ChunkWorldPos + FVector(X * V, Y * V, Z * V);
							const float Depth = (Columns.Heights[X + Y * N] - WorldPos.Z) / V;
							Out[X + Y * N + Z * N * N] = Depth;
						}
					}
				}
			}
			Test.AddInfo(FString::Printf(TEXT("%d sites, %d chunks"), Sites.Num(), Coords.Num()));
			bReady = Coords.Num() > 0;
		}

		/** Sets the deep rock's four values on the world's biomes */
		void SetDeepRock(bool bEnable, uint8 Material, float MinDepth, float BlendDepth)
		{
			Biomes->bEnableDeepRock = bEnable;
			Biomes->DeepRockMaterialID = Material;
			Biomes->DeepRockMinDepth = MinDepth;
			Biomes->DeepRockBlendDepth = BlendDepth;
		}

		/** The chunks with the store (and without it when OutWithout is given) */
		void Generate(FChunks& OutWith, FChunks* OutWithout = nullptr)
		{
			FChunks Unused;
			GeneratePairs(S, S.Store, S.Context, Coords, OutWith, OutWithout ? *OutWithout : Unused,
				TFunction<void(FVoxelNoiseGenerationRequest&)>(), OutWithout != nullptr);
		}

		/** Calls Visit(Coord, Index, Voxel, Depth) for every voxel of the chunks */
		template<typename FVisit>
		void ForEach(const FChunks& Chunks, FVisit&& Visit) const
		{
			for (const FIntVector& Coord : Coords)
			{
				const TArray<FVoxelData>* Voxels = Chunks.Find(Coord);
				const TArray<float>& D = Depths[Coord];
				if (!Voxels || Voxels->Num() != D.Num())
				{
					continue;
				}
				for (int32 Index = 0; Index < D.Num(); ++Index)
				{
					Visit(Coord, Index, (*Voxels)[Index], D[Index]);
				}
			}
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockOffTest, "VoxelWorlds.Generation.DeepRock.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	FDeepRockWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	// The setting off with its defaults, then off with the other three values set: the same bytes, and no deep rock
	FChunks Defaults;
	W.SetDeepRock(false, 2, 80.0f, 4.0f);
	W.Generate(Defaults);
	FChunks Set;
	W.SetDeepRock(false, DeepID, 20.0f, 4.0f);
	W.Generate(Set);

	FFailures Failures(*this);
	int64 Compared = 0;
	int64 Deep = 0;
	int64 Fifteen = 0;
	W.ForEach(Set, [&](const FIntVector& Coord, int32 Index, const FVoxelData& Voxel, float Depth)
	{
		const FVoxelData& Base = Defaults[Coord][Index];
		++Compared;
		Deep += (Voxel.IsSolid() && Depth > 22.0f) ? 1 : 0;
		Fifteen += Voxel.MaterialID == DeepID ? 1 : 0;
		if (Voxel.MaterialID != Base.MaterialID || Voxel.Density != Base.Density || Voxel.BiomeID != Base.BiomeID || Voxel.Metadata != Base.Metadata)
		{
			Failures.Add(FString::Printf(TEXT("chunk %s voxel %d: (%d, %d, %d, %d) with the values set, (%d, %d, %d, %d) with the defaults"), *Coord.ToString(), Index,
				Voxel.MaterialID, Voxel.Density, Voxel.BiomeID, Voxel.Metadata, Base.MaterialID, Base.Density, Base.BiomeID, Base.Metadata));
		}
	});
	AddInfo(FString::Printf(TEXT("Off: %lld voxels compared, %lld solid deeper than 22 voxels"), Compared, Deep));
	TestTrue(TEXT("the chunks reach under the deep rock's depth (non-vacuous)"), Deep > 0);
	TestEqual(TEXT("voxels of the deep rock's material with the setting off"), Fifteen, int64(0));
	TestEqual(TEXT("voxels that differ from the defaults with the setting off"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockDepthTest, "VoxelWorlds.Generation.DeepRock.Depth",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockDepthTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	FDeepRockWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	// A sharp line: every solid voxel at depth 20 or deeper that is not an ore is the deep rock, none above it is
	FChunks On;
	W.SetDeepRock(true, DeepID, 20.0f, 0.0f);
	W.Generate(On);
	FFailures Failures(*this);
	int64 Deep = 0;
	int64 Shallow = 0;
	W.ForEach(On, [&](const FIntVector& Coord, int32 Index, const FVoxelData& Voxel, float Depth)
	{
		if (!Voxel.IsSolid())
		{
			return;
		}
		if (Depth >= 20.0f)
		{
			if (!IsOre(Voxel.MaterialID))
			{
				++Deep;
				Failures.Expect(Voxel.MaterialID == DeepID, FString::Printf(TEXT("chunk %s voxel %d at depth %.3f has material %d"), *Coord.ToString(), Index, Depth, Voxel.MaterialID));
			}
		}
		else
		{
			++Shallow;
			Failures.Expect(Voxel.MaterialID != DeepID, FString::Printf(TEXT("chunk %s voxel %d at depth %.3f is the deep rock"), *Coord.ToString(), Index, Depth));
		}
	});
	AddInfo(FString::Printf(TEXT("Depth: %lld solid voxels not ores at depth 20 or more, %lld solid above it"), Deep, Shallow));
	TestTrue(TEXT("solid voxels under the depth (non-vacuous)"), Deep > 0);
	TestTrue(TEXT("solid voxels above the depth (non-vacuous)"), Shallow > 0);
	TestEqual(TEXT("voxels off the sharp line's rule"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockBlendTest, "VoxelWorlds.Generation.DeepRock.Blend",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockBlendTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	FDeepRockWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	// A band of 4 about 20: nothing above 18 is the deep rock, everything not an ore under 22 is, and between both occur
	FChunks On;
	W.SetDeepRock(true, DeepID, 20.0f, 4.0f);
	W.Generate(On);
	FFailures Failures(*this);
	int64 Above = 0;
	int64 Below = 0;
	int64 BandDeep = 0;
	int64 BandOther = 0;
	W.ForEach(On, [&](const FIntVector& Coord, int32 Index, const FVoxelData& Voxel, float Depth)
	{
		if (!Voxel.IsSolid())
		{
			return;
		}
		if (Depth < 18.0f)
		{
			++Above;
			Failures.Expect(Voxel.MaterialID != DeepID, FString::Printf(TEXT("chunk %s voxel %d at depth %.3f, above the band, is the deep rock"), *Coord.ToString(), Index, Depth));
		}
		else if (Depth > 22.0f)
		{
			if (!IsOre(Voxel.MaterialID))
			{
				++Below;
				Failures.Expect(Voxel.MaterialID == DeepID, FString::Printf(TEXT("chunk %s voxel %d at depth %.3f, under the band, has material %d"), *Coord.ToString(), Index, Depth, Voxel.MaterialID));
			}
		}
		else if (!IsOre(Voxel.MaterialID))
		{
			(Voxel.MaterialID == DeepID ? BandDeep : BandOther) += 1;
		}
	});
	AddInfo(FString::Printf(TEXT("Blend: %lld solid voxels above depth 18, %lld not ores under 22; in the band %lld of the deep rock and %lld of another material"),
		Above, Below, BandDeep, BandOther));
	TestTrue(TEXT("solid voxels above the band (non-vacuous)"), Above > 0);
	TestTrue(TEXT("solid voxels under the band (non-vacuous)"), Below > 0);
	TestTrue(TEXT("the band holds the deep rock"), BandDeep > 0);
	TestTrue(TEXT("the band holds another material"), BandOther > 0);
	TestEqual(TEXT("voxels off the band's rule"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockOresTest, "VoxelWorlds.Generation.DeepRock.Ores",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockOresTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	FDeepRockWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	// The ores run after the deep rock and win: each ore's voxels are as many with the deep rock on as off. Coal (10, 12 to
	// 60 voxels down) and Iron (11, 15 to 100) occur in these chunks and both reach under the band; Gold (12, from 30, the
	// rarest) gives no voxel here, so its count is logged and not relied on.
	FChunks Off;
	W.SetDeepRock(false, 2, 80.0f, 4.0f);
	W.Generate(Off);
	FChunks On;
	W.SetDeepRock(true, DeepID, 20.0f, 4.0f);
	W.Generate(On);
	int64 OffCounts[3] = {};
	int64 OnCounts[3] = {};
	int64 DeepOres = 0;
	int64 Fifteen = 0;
	auto Count = [](const FVoxelData& Voxel, int64* Counts)
	{
		for (int32 Ore = 0; Ore < 3; ++Ore)
		{
			Counts[Ore] += Voxel.MaterialID == OreIDs[Ore] ? 1 : 0;
		}
	};
	W.ForEach(Off, [&](const FIntVector&, int32, const FVoxelData& Voxel, float) { Count(Voxel, OffCounts); });
	W.ForEach(On, [&](const FIntVector&, int32, const FVoxelData& Voxel, float Depth)
	{
		Count(Voxel, OnCounts);
		DeepOres += (IsOre(Voxel.MaterialID) && Depth > 22.0f) ? 1 : 0;
		Fifteen += Voxel.MaterialID == DeepID ? 1 : 0;
	});
	AddInfo(FString::Printf(TEXT("Ores: off %lld, %lld, %lld; on %lld, %lld, %lld; %lld ore voxels under the band, %lld of the deep rock"),
		OffCounts[0], OffCounts[1], OffCounts[2], OnCounts[0], OnCounts[1], OnCounts[2], DeepOres, Fifteen));
	TestTrue(TEXT("ore voxels under the deep rock's band (non-vacuous)"), DeepOres > 0);
	TestTrue(TEXT("the deep rock shows with the setting on (non-vacuous)"), Fifteen > 0);
	for (int32 Ore = 0; Ore < 2; ++Ore)
	{
		TestTrue(*FString::Printf(TEXT("material %d occurs with the deep rock off (non-vacuous)"), OreIDs[Ore]), OffCounts[Ore] > 0);
		TestEqual(*FString::Printf(TEXT("material %d's voxels with the deep rock on and off"), OreIDs[Ore]), OnCounts[Ore], OffCounts[Ore]);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockWallsTest, "VoxelWorlds.Generation.DeepRock.Walls",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockWallsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	FDeepRockWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	// The cave wall override on: a cave's wall and a tube's wall under the band are the deep rock, above it the wall
	// material. A wall voxel is one of the wall material with the deep rock off: a cave's where the chunk without the store
	// has it, a tube's where only the chunk with the store has it.
	UVoxelCaveConfiguration* Caves = W.S.World.Config->CaveConfiguration;
	Caves->bOverrideCaveWallMaterial = true;
	Caves->CaveWallMaterialID = WallID;
	FChunks OffWith;
	FChunks OffWithout;
	W.SetDeepRock(false, 2, 80.0f, 4.0f);
	W.Generate(OffWith, &OffWithout);
	FChunks On;
	W.SetDeepRock(true, DeepID, 20.0f, 4.0f);
	W.Generate(On);
	Caves->bOverrideCaveWallMaterial = false;

	FFailures Failures(*this);
	int64 CaveDeep = 0, CaveShallow = 0, TubeDeep = 0, TubeShallow = 0;
	W.ForEach(On, [&](const FIntVector& Coord, int32 Index, const FVoxelData& Voxel, float Depth)
	{
		if (!Voxel.IsSolid() || OffWith[Coord][Index].MaterialID != WallID)
		{
			return;
		}
		const bool bCave = OffWithout[Coord][Index].MaterialID == WallID;
		const TCHAR* Kind = bCave ? TEXT("cave") : TEXT("tube");
		if (Depth > 22.0f)
		{
			(bCave ? CaveDeep : TubeDeep) += 1;
			Failures.Expect(Voxel.MaterialID == DeepID, FString::Printf(TEXT("chunk %s voxel %d, a %s wall at depth %.3f, has material %d"), *Coord.ToString(), Index, Kind, Depth, Voxel.MaterialID));
		}
		else if (Depth < 18.0f)
		{
			(bCave ? CaveShallow : TubeShallow) += 1;
			Failures.Expect(Voxel.MaterialID == WallID, FString::Printf(TEXT("chunk %s voxel %d, a %s wall at depth %.3f, has material %d"), *Coord.ToString(), Index, Kind, Depth, Voxel.MaterialID));
		}
	});
	AddInfo(FString::Printf(TEXT("Walls: cave walls %lld under the band and %lld above it; tube walls %lld under and %lld above"),
		CaveDeep, CaveShallow, TubeDeep, TubeShallow));
	TestTrue(TEXT("cave wall voxels under the band (non-vacuous)"), CaveDeep > 0);
	TestTrue(TEXT("cave wall voxels above the band (non-vacuous)"), CaveShallow > 0);
	TestTrue(TEXT("tube wall voxels under the band (non-vacuous)"), TubeDeep > 0);
	TestTrue(TEXT("tube wall voxels above the band (non-vacuous)"), TubeShallow > 0);
	TestEqual(TEXT("wall voxels off the deep rock's rule"), Failures.Count, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
