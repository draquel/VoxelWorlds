// Copyright Daniel Raquel. All Rights Reserved.

// The deep rock (G407): a biome configuration's material below a depth under the surface, on the CPU generator's heightmap
// path. The world: the entrance tests' plane (MakeEntranceWorld: VoxelDemo's terrain, the deep draft's caves, the
// entrances on) with the default ores given materials of their own (Coal 10 from 12 to 60 voxels down, Iron 11 from 15 to
// 100, Gold 12 from 30), so the ores' depths reach under the deep rock's. The chunks: those the tubes of the main window's
// first sites reach, from the surface at a mouth to the arrival in a cave. A voxel's depth is the generator's, from the
// chunk's column heights (FVoxelColumnHeights) as the voxel loop reads them; the world has no 3D relief, so the material
// depth is the vertical depth. DeepRock.Relief takes the same world with the 3D relief (MakeEntranceReliefWorld), where the
// material depth, the vertical depth and the caves' depth differ, each formed as the voxel loop forms it. DeepRock.SurfaceQuery
// holds the surface readers (FVoxelSurfaceQuery::QuerySurfaceConditions, QuerySurfaceMaterialMix's material at a depth) to the
// rule. The GPU's twin is VoxelWorlds.Generation.GPUvsCPUDeepRockParity (VoxelNoiseGeneratorTests.cpp).

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "VoxelCaveEntranceTestHelpers.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelColumnHeights.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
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
		/** Per chunk, each voxel's depth under the surface in voxels, as the generator forms it: the depth the materials read (MaterialDepth) */
		TMap<FIntVector, TArray<float>> Depths;
		/** On the relief's world only: per chunk, each voxel's vertical depth under its column's height (DepthBelowSurface) */
		TMap<FIntVector, TArray<float>> VerticalDepths;
		/** On the relief's world only: per chunk, each voxel's depth the caves read (CaveDepth, FVoxelRelief3D::CaveDepthVoxels) */
		TMap<FIntVector, TArray<float>> CaveDepths;
		/** Whether the world has the 3D relief (MakeEntranceReliefWorld) */
		bool bRelief = false;
		bool bReady = false;

		/**
		 * The entrance world (MakeEntranceWorld), or with bInRelief its twin with the 3D relief (MakeEntranceReliefWorld) and
		 * its own window of cells (10 by 10 from (-5, -5), the relief window of Entrances.ReachesCave): the main window's cache
		 * holds the plane's cells, not the relief world's.
		 */
		explicit FDeepRockWorld(FAutomationTestBase& Test, bool bInRelief = false)
			: S(bInRelief ? MakeEntranceReliefWorld() : MakeEntranceWorld())
			, bRelief(bInRelief)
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

			const TArray<FCellRef> Cells = bRelief ? ComputeWindow(S.Context, FIntPoint(-5, -5), 10, 10) : MainWindowCells(Test, S.Context);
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
				if (Request.Relief3D.bEnabled != bRelief || Request.WorldMode != EWorldMode::InfinitePlane)
				{
					Test.AddError(bRelief
						? TEXT("the relief world's request has no 3D relief or is not a plane")
						: TEXT("the world has the 3D relief or is not a plane: its material depth is not the vertical depth"));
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
				if (bRelief && (Columns.ReliefAmplitudes.Num() != N * N || Columns.HeightGradients.Num() != N * N))
				{
					Test.AddError(FString::Printf(TEXT("chunk %s: %d relief amplitudes and %d height gradients"), *Coord.ToString(),
						Columns.ReliefAmplitudes.Num(), Columns.HeightGradients.Num()));
					return;
				}
				TArray<float>* OutVertical = bRelief ? &VerticalDepths.Add(Coord) : nullptr;
				TArray<float>* OutCave = bRelief ? &CaveDepths.Add(Coord) : nullptr;
				if (bRelief)
				{
					OutVertical->SetNumUninitialized(N * N * N);
					OutCave->SetNumUninitialized(N * N * N);
				}
				const FVoxelRelief3DParams& Relief = Request.Relief3D;
				// The relief's noise at a voxel index as the generator samples it (its FReliefNoise: the chunk's origin plus
				// the index times the voxel size)
				auto ReliefNoise = [&](int32 X, int32 Y, int32 Z)
				{
					return FVoxelRelief3D::Noise(Relief, ChunkWorldPos, FVector3f(X * V, Y * V, Z * V));
				};
				for (int32 Z = 0; Z < N; ++Z)
				{
					for (int32 Y = 0; Y < N; ++Y)
					{
						for (int32 X = 0; X < N; ++X)
						{
							// The voxel's position and depth as the generator's voxel loop forms them
							const int32 Column = X + Y * N;
							const FVector WorldPos = ChunkWorldPos + FVector(X * V, Y * V, Z * V);
							const float Depth = (Columns.Heights[Column] - WorldPos.Z) / V;
							float MaterialDepth = Depth;
							if (bRelief)
							{
								// The generator's three depths on the relief's world, statement for statement: the vertical
								// depth, the caves' (under the lowest ground the relief can make) and in the band the
								// materials' (under the relief's surface, deep on an underside)
								const float Amplitude = Columns.ReliefAmplitudes[Column];
								const float Height = Columns.Heights[Column];
								const float VoxelZ = static_cast<float>(WorldPos.Z);
								(*OutVertical)[X + Y * N + Z * N * N] = Depth;
								(*OutCave)[X + Y * N + Z * N * N] = Amplitude > 0.0f
									? FVoxelRelief3D::CaveDepthVoxels(Relief, Depth, Amplitude, V)
									: Depth;
								if (FVoxelRelief3D::InBand(Relief, Height, VoxelZ, Amplitude))
								{
									const float Field = FVoxelRelief3D::Field(Relief, Height, VoxelZ, Amplitude, ReliefNoise(X, Y, Z));
									if (FMath::Abs(Field) < VOXELGEN_DENSITY_REACH_VOXELS * V)
									{
										const float Step = 2.0f * V;
										const FVector3f NoiseGradient(
											(ReliefNoise(X + 1, Y, Z) - ReliefNoise(X - 1, Y, Z)) / Step,
											(ReliefNoise(X, Y + 1, Z) - ReliefNoise(X, Y - 1, Z)) / Step,
											(ReliefNoise(X, Y, Z + 1) - ReliefNoise(X, Y, Z - 1)) / Step);
										const FVector3f Gradient = FVoxelRelief3D::FieldGradient(Relief, Height, VoxelZ, Amplitude,
											Columns.HeightGradients[Column], NoiseGradient);
										MaterialDepth = FVoxelRelief3D::MaterialDepthVoxels(Field, &Gradient, V);
									}
									else
									{
										MaterialDepth = FVoxelRelief3D::MaterialDepthVoxels(Field, nullptr, V);
									}
								}
							}
							Out[X + Y * N + Z * N * N] = MaterialDepth;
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockReliefTest, "VoxelWorlds.Generation.DeepRock.Relief",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockReliefTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	// The 3D relief's world (MakeEntranceReliefWorld: the entrance world with MakeReliefPlane's relief, amplitude 1800 uu, 24
	// voxels): its tubes' chunks, a sharp line at 20. The rule reads MaterialDepth, the depth every material of the voxel reads
	// (the biome's layers, the height rules, the ores): in the relief's band the depth under the relief's surface, deep on an
	// underside (FVoxelRelief3D::MaterialDepthVoxels), and the vertical depth elsewhere. That is the intended depth: ground the
	// relief raises is shallow rock and takes the surface's materials, ground it carves does not expose the deep rock, an
	// overhang's underside is deep, and the ores the rule gives way to read the same depth. The two other depths of the voxel
	// loop are not it: DepthBelowSurface, the vertical depth under the column's height, which the line's band reads, and the
	// caves' depth (FVoxelRelief3D::CaveDepthVoxels: under the lowest ground the relief can make, 24 voxels less here). The
	// test counts the solid voxels that are not ores where either disagrees with MaterialDepth about being at 20 or deeper, and
	// holds the material to MaterialDepth's side at every solid voxel that is not an ore.
	FDeepRockWorld W(*this, true);
	if (!W.bReady)
	{
		return false;
	}
	FChunks On;
	W.SetDeepRock(true, DeepID, 20.0f, 0.0f);
	W.Generate(On);
	FFailures Failures(*this);
	int64 Solid = 0;
	int64 Deep = 0;
	int64 VerticalDeeper = 0;
	int64 VerticalShallower = 0;
	int64 CaveDeeper = 0;
	int64 CaveShallower = 0;
	int64 VerticalWrong = 0;
	int64 CaveWrong = 0;
	W.ForEach(On, [&](const FIntVector& Coord, int32 Index, const FVoxelData& Voxel, float Depth)
	{
		if (!Voxel.IsSolid() || IsOre(Voxel.MaterialID))
		{
			return;
		}
		++Solid;
		const bool bDeep = Depth >= 20.0f;
		const bool bVerticalDeep = W.VerticalDepths[Coord][Index] >= 20.0f;
		const bool bCaveDeep = W.CaveDepths[Coord][Index] >= 20.0f;
		const bool bIsDeepRock = Voxel.MaterialID == DeepID;
		Deep += bDeep ? 1 : 0;
		// Where a depth disagrees with MaterialDepth: which way, and whether the material took that depth's side
		if (bVerticalDeep != bDeep)
		{
			(bVerticalDeep ? VerticalDeeper : VerticalShallower) += 1;
			VerticalWrong += bIsDeepRock == bVerticalDeep ? 1 : 0;
		}
		if (bCaveDeep != bDeep)
		{
			(bCaveDeep ? CaveDeeper : CaveShallower) += 1;
			CaveWrong += bIsDeepRock == bCaveDeep ? 1 : 0;
		}
		Failures.Expect(bIsDeepRock == bDeep, FString::Printf(TEXT("chunk %s voxel %d at material depth %.3f (vertical %.3f, caves %.3f) has material %d"),
			*Coord.ToString(), Index, Depth, W.VerticalDepths[Coord][Index], W.CaveDepths[Coord][Index], Voxel.MaterialID));
	});
	AddInfo(FString::Printf(TEXT("Relief: %lld solid voxels not ores, %lld at material depth 20 or more; the vertical depth disagrees at %lld (%lld deeper, %lld shallower), the caves' at %lld (%lld deeper, %lld shallower); the material took the vertical depth's side at %lld, the caves' at %lld"),
		Solid, Deep, VerticalDeeper + VerticalShallower, VerticalDeeper, VerticalShallower, CaveDeeper + CaveShallower, CaveDeeper, CaveShallower, VerticalWrong, CaveWrong));
	TestTrue(TEXT("solid voxels at material depth 20 or more (non-vacuous)"), Deep > 0);
	TestTrue(TEXT("solid voxels above material depth 20 (non-vacuous)"), Solid - Deep > 0);
	TestTrue(TEXT("voxels where the vertical depth and the material depth disagree about the line (non-vacuous)"), VerticalDeeper + VerticalShallower > 0);
	TestTrue(TEXT("voxels where the caves' depth and the material depth disagree about the line (non-vacuous)"), CaveDeeper + CaveShallower > 0);
	TestEqual(TEXT("voxels where the material took the vertical depth's side against the material depth"), VerticalWrong, int64(0));
	TestEqual(TEXT("voxels where the material took the caves' depth's side against the material depth"), CaveWrong, int64(0));
	TestEqual(TEXT("voxels off the sharp line's rule at the material depth"), Failures.Count, 0);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelDeepRockSurfaceQueryTest, "VoxelWorlds.Generation.DeepRock.SurfaceQuery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelDeepRockSurfaceQueryTest::RunTest(const FString& Parameters)
{
	using namespace VoxelDeepRockTestUtil;
	// The surface readers apply the deep rock at the depth they are asked for (ApplyDeepRockAtDepth, after the band): with
	// the deep rock on (a sharp line at 20) QuerySurfaceConditions gives the deep rock at depth 40 and the material it gave
	// without the deep rock at depth 5; QuerySurfaceMaterialMix's material at a depth is QuerySurfaceConditions' at that depth,
	// and the mix's own surface shares do not change. With the setting off, whatever its other three values, both readers
	// give at both depths what they give with the settings' defaults, the readers as they were before the deep rock (the
	// default snapshot is off). The biomes: the parity tests' defaults; 64 points over 400 km, heights from -3000 to 6000,
	// half of them with a sea at 0.
	UVoxelBiomeConfiguration* Biomes = VoxelGenerationTestRequests::MakeDefaultParityBiomes();
	const FVoxelBiomeSnapshot Defaults = FVoxelBiomeSnapshot::FromConfig(Biomes);
	Biomes->bEnableDeepRock = false;
	Biomes->DeepRockMaterialID = DeepID;
	Biomes->DeepRockMinDepth = 20.0f;
	Biomes->DeepRockBlendDepth = 0.0f;
	const FVoxelBiomeSnapshot OffSet = FVoxelBiomeSnapshot::FromConfig(Biomes);
	Biomes->bEnableDeepRock = true;
	const FVoxelBiomeSnapshot On = FVoxelBiomeSnapshot::FromConfig(Biomes);
	Biomes->RemoveFromRoot();
	TestTrue(TEXT("the biomes make a valid snapshot"), Defaults.bIsValid && On.bIsValid);
	TestFalse(TEXT("the default snapshot has the deep rock off"), Defaults.bEnableDeepRock);
	TestTrue(TEXT("the snapshot carries the deep rock on"), On.bEnableDeepRock && On.DeepRockMaterialID == DeepID);

	constexpr int32 WorldSeed = 13371337;
	constexpr float VoxelSize = 75.0f;
	constexpr float Shallow = 5.0f;
	constexpr float Deep = 40.0f;
	FFailures Failures(*this);
	int32 Points = 0;
	int32 ShallowFifteen = 0;
	FRandomStream Rand(4242);
	for (int32 Point = 0; Point < 64; ++Point)
	{
		const float X = Rand.FRandRange(-200000.0f, 200000.0f);
		const float Y = Rand.FRandRange(-200000.0f, 200000.0f);
		const float Height = Rand.FRandRange(-3000.0f, 6000.0f);
		const bool bWater = (Point % 2) == 0;
		++Points;
		for (const float Depth : { Shallow, Deep })
		{
			uint8 Material[3] = {};
			uint8 Biome[3] = {};
			uint8 AtDepth[3] = {};
			FVoxelSurfaceMaterialMix Mix[3];
			const FVoxelBiomeSnapshot* Snapshots[3] = { &Defaults, &OffSet, &On };
			for (int32 Which = 0; Which < 3; ++Which)
			{
				FVoxelSurfaceQuery::QuerySurfaceConditions(X, Y, Height, VoxelSize, *Snapshots[Which], WorldSeed, bWater, 0.0f,
					Material[Which], Biome[Which], nullptr, Depth);
				Mix[Which] = FVoxelSurfaceQuery::QuerySurfaceMaterialMix(X, Y, Height, *Snapshots[Which], WorldSeed, bWater, 0.0f,
					nullptr, &AtDepth[Which], Depth, VoxelSize);
			}
			const FString At = FString::Printf(TEXT("point %d (%.0f, %.0f, %.0f) at depth %.0f"), Point, X, Y, Height, Depth);
			// Off: the defaults' results, the reader's and the mix's
			Failures.Expect(Material[1] == Material[0] && Biome[1] == Biome[0] && AtDepth[1] == AtDepth[0],
				FString::Printf(TEXT("%s: off with the values set gives material %d (mix's at the depth %d), the defaults %d (%d)"), *At, Material[1], AtDepth[1], Material[0], AtDepth[0]));
			Failures.Expect(Material[0] != DeepID, FString::Printf(TEXT("%s: the deep rock's material with the setting off"), *At));
			// On: the deep rock under the line, the material of the setting off above it; the biome either way
			Failures.Expect(Material[2] == (Depth >= 20.0f ? DeepID : Material[0]),
				FString::Printf(TEXT("%s: on gives material %d, off %d"), *At, Material[2], Material[0]));
			Failures.Expect(Biome[2] == Biome[0], FString::Printf(TEXT("%s: on gives biome %d, off %d"), *At, Biome[2], Biome[0]));
			ShallowFifteen += (Depth < 20.0f && Material[2] == DeepID) ? 1 : 0;
			// The mix's material at the depth is the reader's, each way; the mix's surface shares are the same on and off
			for (int32 Which = 0; Which < 3; ++Which)
			{
				Failures.Expect(AtDepth[Which] == Material[Which],
					FString::Printf(TEXT("%s, snapshot %d: the mix's material at the depth %d, the reader's %d"), *At, Which, AtDepth[Which], Material[Which]));
				Failures.Expect(Mix[Which].Materials[0] == Mix[0].Materials[0] && Mix[Which].Materials[1] == Mix[0].Materials[1]
					&& Mix[Which].Weight == Mix[0].Weight && Mix[Which].BiomeID == Mix[0].BiomeID,
					FString::Printf(TEXT("%s, snapshot %d: the mix's surface shares moved"), *At, Which));
			}
		}
	}
	AddInfo(FString::Printf(TEXT("SurfaceQuery: %d points at depths %.0f and %.0f, %d checks failed"), Points, Shallow, Deep, Failures.Count));
	TestEqual(TEXT("the deep rock above the line with the setting on"), ShallowFifteen, 0);
	TestEqual(TEXT("reads off the deep rock's rule"), Failures.Count, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
