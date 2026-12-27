// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "InfinitePlaneWorldMode.h"
#include "VoxelBlockSurface.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelRelief3D.h"
#include "VoxelSeaSurface.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTreeInjector.h"
#include "VoxelWaterLevels.h"

// ---------------------------------------------------------------------------
// Voxel trees on a block world with the 3D relief (D435): a tree roots at the made top of its column
// (FVoxelSurfaceQuery::GetReliefBlockTop), and whether the ground refuses it is decided where its position is computed, so
// every chunk it reaches decides the same. The block relief plane (MakeReliefBlockPlane: chunks of 32 voxels of 75 uu,
// heights +-600, amplitude 1800, no region mask, no slope weight), no caves, over the 27 chunks at -1..1 on each axis,
// which hold the relief's whole band.
//
// - Generation.Trees.Relief.OnTheGround: at 40 trees a chunk, for every position in the block's columns the generated
//   voxel at the base and the one under it are solid and none over the base is; the root is off the height's block top at
//   some. At 3 trees a chunk the injected chunks hold the trunk's material at every base.
// - Generation.Trees.Relief.OneDecision: the 27 chunks with their trees are byte-identical generated in two orders. Every
//   canopy and trunk voxel in them is written by a tree whose base voxel holds its trunk (a base outside the block is read
//   in its own chunk), and every voxel a tree's stamp writes over generated air is a tree's voxel in the chunk that holds
//   it: no chunk leaves out a tree another one plants. Trees over chunk borders in X, Y and Z are among them.
// - Generation.Trees.Relief.RulesAtTheTop: with a slope limit of 30 degrees, a least elevation and a sea, the trees are
//   those of the open rules whose made top passes: the slope of its normal, its Z over the least elevation and the sea.
// - Generation.Trees.Relief.OffIsIdentical: with the relief off, the 27 chunks with their trees are the ones made before
//   trees read the relief: their CRC against the one recorded then, dry and with a sea ("[TreeReliefOff]" lines, one a
//   chunk).
// ---------------------------------------------------------------------------

namespace VoxelTreeReliefTest
{
	/** The block of chunks is -1..1 on each axis */
	constexpr int32 BlockRadius = 1;

	/** The plane world mode of a request's terrain, with its relief when the request has it on */
	TSharedRef<FInfinitePlaneWorldMode> MakeMode(const FVoxelNoiseGenerationRequest& Request)
	{
		TSharedRef<FInfinitePlaneWorldMode> Mode = MakeShared<FInfinitePlaneWorldMode>(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
		if (Request.Relief3D.bEnabled)
		{
			Mode->SetRelief3D(Request.Relief3D);
		}
		return Mode;
	}

	/** Two templates of one size each, planted anywhere: an oak and a cone with a cross trunk */
	TArray<FVoxelTreeTemplate> MakeOpenTemplates()
	{
		FVoxelTreeTemplate Oak;
		Oak.TrunkHeight = 6;
		Oak.TrunkHeightVariance = 0;
		Oak.CanopyRadius = 3;
		Oak.CanopyRadiusVariance = 0;
		Oak.MaxSlopeDegrees = 90.0f;
		FVoxelTreeTemplate Cone = Oak;
		Cone.TemplateID = 1;
		Cone.TrunkHeight = 8;
		Cone.CanopyShape = ETreeCanopyShape::Cone;
		return { Oak, Cone };
	}

	/** A world with voxel trees, its chunks generated on the CPU as they are asked for */
	struct FTreeWorld
	{
		FVoxelNoiseGenerationRequest Request;
		TSharedRef<FInfinitePlaneWorldMode> Mode;
		TArray<FVoxelTreeTemplate> Templates;
		float Density = 3.0f;
		FVoxelCPUNoiseGenerator Generator;
		/** The generated chunks, without trees */
		TMap<FIntVector, TArray<FVoxelData>> Ground;
		/** The generated chunks with their trees */
		TMap<FIntVector, TArray<FVoxelData>> Planted;

		FTreeWorld(const FVoxelNoiseGenerationRequest& InRequest, const TArray<FVoxelTreeTemplate>& InTemplates, float InDensity)
			: Request(InRequest), Mode(MakeMode(InRequest)), Templates(InTemplates), Density(InDensity)
		{
			Generator.Initialize();
		}
		~FTreeWorld() { Generator.Shutdown(); }

		/** @return A chunk's generated voxels, without trees */
		const TArray<FVoxelData>& GroundOf(const FIntVector& Chunk)
		{
			if (const TArray<FVoxelData>* Found = Ground.Find(Chunk))
			{
				return *Found;
			}
			FVoxelNoiseGenerationRequest At = Request;
			At.ChunkCoord = Chunk;
			TArray<FVoxelData> Voxels;
			if (!Generator.GenerateChunkCPU(At, Voxels) || Voxels.Num() != At.ChunkSize * At.ChunkSize * At.ChunkSize)
			{
				Voxels.Init(FVoxelData::Air(), At.ChunkSize * At.ChunkSize * At.ChunkSize);
			}
			return Ground.Add(Chunk, MoveTemp(Voxels));
		}

		/** @return A chunk's voxels with its trees, as the chunk manager injects them with no conditioning */
		const TArray<FVoxelData>& PlantedOf(const FIntVector& Chunk)
		{
			if (const TArray<FVoxelData>* Found = Planted.Find(Chunk))
			{
				return *Found;
			}
			TArray<FVoxelData> Voxels = GroundOf(Chunk);
			FVoxelTreeInjector::InjectTrees(Chunk, Request.ChunkSize, Request.VoxelSize, Request.WorldOrigin, Request.NoiseParams.Seed, Templates, Request.NoiseParams, *Mode,
				Density, Request.BiomeConfiguration, Request.bEnableWaterLevel, Request.WaterLevel, Voxels);
			return Planted.Add(Chunk, MoveTemp(Voxels));
		}

		/** @return The trees whose bases lie in the chunk columns within Radius of the origin's */
		TArray<FVoxelTreeInstance> TreesWithin(int32 Radius) const
		{
			TArray<FVoxelTreeInstance> Out;
			for (int32 CY = -Radius; CY <= Radius; ++CY)
			{
				for (int32 CX = -Radius; CX <= Radius; ++CX)
				{
					TArray<FIntVector> Positions;
					TArray<int32> TemplateIDs;
					TArray<uint32> Seeds;
					FVoxelTreeInjector::ComputeTreePositionsForChunk(FIntVector(CX, CY, 0), Request.ChunkSize, Request.VoxelSize, Request.WorldOrigin, Request.NoiseParams.Seed,
						Request.NoiseParams, *Mode, Density, Templates, Request.BiomeConfiguration, Request.bEnableWaterLevel, Request.WaterLevel, Positions, TemplateIDs, Seeds);
					for (int32 Index = 0; Index < Positions.Num(); ++Index)
					{
						Out.Add({ Positions[Index], TemplateIDs[Index], Seeds[Index] });
					}
				}
			}
			return Out;
		}

		FIntVector ChunkOf(const FIntVector& Voxel) const
		{
			const int32 N = Request.ChunkSize;
			return FIntVector(FMath::FloorToInt32(static_cast<double>(Voxel.X) / N), FMath::FloorToInt32(static_cast<double>(Voxel.Y) / N),
				FMath::FloorToInt32(static_cast<double>(Voxel.Z) / N));
		}

		int32 IndexOf(const FIntVector& Voxel) const
		{
			const int32 N = Request.ChunkSize;
			const FIntVector Local = Voxel - ChunkOf(Voxel) * N;
			return Local.X + Local.Y * N + Local.Z * N * N;
		}

		FVoxelData GroundAt(const FIntVector& Voxel) { return GroundOf(ChunkOf(Voxel))[IndexOf(Voxel)]; }
		FVoxelData PlantedAt(const FIntVector& Voxel) { return PlantedOf(ChunkOf(Voxel))[IndexOf(Voxel)]; }

		bool IsInBlock(const FIntVector& Voxel) const
		{
			const FIntVector Chunk = ChunkOf(Voxel);
			return FMath::Max3(FMath::Abs(Chunk.X), FMath::Abs(Chunk.Y), FMath::Abs(Chunk.Z)) <= BlockRadius;
		}

		/** @return A column's made top, by the function the trees root at (the column asked at its middle) */
		FVoxelReliefTop TopAt(int32 X, int32 Y) const
		{
			const double V = Request.VoxelSize;
			const FVoxelWaterLevels Water = Request.bEnableWaterLevel ? FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(Request.WaterLevel)) : FVoxelWaterLevels();
			return FVoxelSurfaceQuery::GetReliefBlockTop(*Mode, Request.WorldOrigin.X + (X + 0.5) * V, Request.WorldOrigin.Y + (Y + 0.5) * V, Request.VoxelSize, Request.NoiseParams,
				nullptr, Water, Request.WorldOrigin.X, Request.WorldOrigin.Y, Request.WorldOrigin.Z);
		}
	};

	/** @return The block's 27 chunk coordinates, X fastest */
	TArray<FIntVector> BlockChunks()
	{
		TArray<FIntVector> Out;
		for (int32 Z = -BlockRadius; Z <= BlockRadius; ++Z)
		{
			for (int32 Y = -BlockRadius; Y <= BlockRadius; ++Y)
			{
				for (int32 X = -BlockRadius; X <= BlockRadius; ++X)
				{
					Out.Add(FIntVector(X, Y, Z));
				}
			}
		}
		return Out;
	}

	bool IsTreeVoxel(const FVoxelData& Voxel)
	{
		return Voxel.IsSolid() && (Voxel.MaterialID == EVoxelMaterial::Wood || Voxel.MaterialID == EVoxelMaterial::Leaves);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTreeReliefOnTheGroundTest,
	"VoxelWorlds.Generation.Trees.Relief.OnTheGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTreeReliefOnTheGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTreeReliefTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeReliefBlockPlane();
	{
		FTreeWorld World(Request, MakeOpenTemplates(), 40.0f);
		const TArray<FVoxelTreeInstance> Trees = World.TreesWithin(BlockRadius);
		int32 BaseInAir = 0, AirUnder = 0, GroundOver = 0, OutOfBlock = 0, OffTheHeight = 0;
		for (const FVoxelTreeInstance& Tree : Trees)
		{
			const FIntVector& Base = Tree.BaseVoxel;
			if (!World.IsInBlock(Base) || !World.IsInBlock(Base - FIntVector(0, 0, 1)))
			{
				++OutOfBlock;
				continue;
			}
			BaseInAir += World.GroundAt(Base).IsSolid() ? 0 : 1;
			AirUnder += World.GroundAt(Base - FIntVector(0, 0, 1)).IsSolid() ? 0 : 1;
			bool bOver = false;
			for (int32 Z = Base.Z + 1; Z < (BlockRadius + 1) * Request.ChunkSize; ++Z)
			{
				bOver |= World.GroundAt(FIntVector(Base.X, Base.Y, Z)).IsSolid();
			}
			GroundOver += bOver ? 1 : 0;
			const float Height = FVoxelSurfaceQuery::GetSurfaceHeight(*World.Mode, static_cast<float>(Base.X * Request.VoxelSize), static_cast<float>(Base.Y * Request.VoxelSize),
				Request.NoiseParams);
			OffTheHeight += FVoxelBlockSurface::TopSolidLayerForHeight(Height, Request.WorldOrigin.Z, Request.VoxelSize) != Base.Z ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("%d trees of %d drawn: base in air %d, air under the base %d, ground over the base %d, off the height's block top %d"),
			Trees.Num(), 40 * 9, BaseInAir, AirUnder, GroundOver, OffTheHeight));
		TestTrue(TEXT("not vacuous: at least 300 trees"), Trees.Num() >= 300);
		TestEqual(TEXT("every base lies in the block"), OutOfBlock, 0);
		TestEqual(TEXT("every base's voxel is generated ground, which the trunk replaces"), BaseInAir, 0);
		TestEqual(TEXT("every voxel under a base is generated ground"), AirUnder, 0);
		TestEqual(TEXT("no base has generated ground over it"), GroundOver, 0);
		TestTrue(TEXT("not vacuous: the relief moves half the roots or more"), OffTheHeight * 2 >= Trees.Num());
	}
	{
		FTreeWorld World(Request, MakeOpenTemplates(), 3.0f);
		const TArray<FVoxelTreeInstance> Trees = World.TreesWithin(BlockRadius);
		int32 NoTrunk = 0;
		for (const FVoxelTreeInstance& Tree : Trees)
		{
			const FVoxelData Voxel = World.PlantedAt(Tree.BaseVoxel);
			NoTrunk += Voxel.IsSolid() && Voxel.MaterialID == World.Templates[Tree.TemplateIndex].TrunkMaterialID ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("%d trees planted, %d bases without their trunk"), Trees.Num(), NoTrunk));
		TestTrue(TEXT("not vacuous: at least 20 trees"), Trees.Num() >= 20);
		TestEqual(TEXT("every base's voxel is the trunk"), NoTrunk, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTreeReliefOneDecisionTest,
	"VoxelWorlds.Generation.Trees.Relief.OneDecision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTreeReliefOneDecisionTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTreeReliefTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeReliefBlockPlane();
	FTreeWorld Forward(Request, MakeOpenTemplates(), 3.0f);
	FTreeWorld Backward(Request, MakeOpenTemplates(), 3.0f);
	const TArray<FIntVector> Chunks = BlockChunks();
	for (int32 Index = 0; Index < Chunks.Num(); ++Index)
	{
		Forward.PlantedOf(Chunks[Index]);
		Backward.PlantedOf(Chunks[Chunks.Num() - 1 - Index]);
	}
	int32 Differ = 0;
	for (const FIntVector& Chunk : Chunks)
	{
		const TArray<FVoxelData>& A = Forward.PlantedOf(Chunk);
		const TArray<FVoxelData>& B = Backward.PlantedOf(Chunk);
		Differ += A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * A.GetTypeSize()) == 0 ? 0 : 1;
	}
	TestEqual(TEXT("the 27 chunks are the same in both orders"), Differ, 0);

	// Every voxel the trees that can reach the block write, by voxel, with whether the tree's base holds its trunk
	const int32 Reach = BlockRadius + FVoxelTreeInjector::GetSourceChunkRadius(Forward.Templates, Request.ChunkSize);
	const TArray<FVoxelTreeInstance> Trees = Forward.TreesWithin(Reach);
	TMap<FIntVector, bool> Written;
	int32 WithoutTrunk = 0, OverABorder = 0, OverALayer = 0, LeftOut = 0;
	for (const FVoxelTreeInstance& Tree : Trees)
	{
		TArray<FVoxelTreeVoxel> Voxels;
		FVoxelTreeInjector::CollectTreeVoxels(Tree.BaseVoxel, Forward.Templates[Tree.TemplateIndex], Tree.Seed, Voxels);
		if (!Voxels.ContainsByPredicate([&Forward](const FVoxelTreeVoxel& Voxel) { return Forward.IsInBlock(Voxel.GlobalVoxel); }))
		{
			continue;
		}
		const FVoxelData Base = Forward.PlantedAt(Tree.BaseVoxel);
		const bool bTrunk = Base.IsSolid() && Base.MaterialID == Forward.Templates[Tree.TemplateIndex].TrunkMaterialID;
		WithoutTrunk += bTrunk ? 0 : 1;
		const FIntVector Home = Forward.ChunkOf(Tree.BaseVoxel);
		bool bBorder = false, bLayer = false;
		for (const FVoxelTreeVoxel& Voxel : Voxels)
		{
			if (!Forward.IsInBlock(Voxel.GlobalVoxel))
			{
				continue;
			}
			bool& bOwned = Written.FindOrAdd(Voxel.GlobalVoxel, false);
			bOwned |= bTrunk;
			const FIntVector Chunk = Forward.ChunkOf(Voxel.GlobalVoxel);
			bBorder |= Chunk.X != Home.X || Chunk.Y != Home.Y;
			bLayer |= Chunk.Z != Home.Z;
			LeftOut += !Forward.GroundAt(Voxel.GlobalVoxel).IsSolid() && !IsTreeVoxel(Forward.PlantedAt(Voxel.GlobalVoxel)) ? 1 : 0;
		}
		OverABorder += bBorder ? 1 : 0;
		OverALayer += bLayer ? 1 : 0;
	}
	int32 TreeVoxels = 0, NoOwner = 0, GroundIsTree = 0;
	const int32 N = Request.ChunkSize;
	for (const FIntVector& Chunk : Chunks)
	{
		const TArray<FVoxelData>& Voxels = Forward.PlantedOf(Chunk);
		const TArray<FVoxelData>& Ground = Forward.GroundOf(Chunk);
		for (int32 Index = 0; Index < Voxels.Num(); ++Index)
		{
			GroundIsTree += IsTreeVoxel(Ground[Index]) ? 1 : 0;
			if (IsTreeVoxel(Voxels[Index]))
			{
				++TreeVoxels;
				const bool* bOwned = Written.Find(Chunk * N + FIntVector(Index % N, (Index / N) % N, Index / (N * N)));
				NoOwner += bOwned && *bOwned ? 0 : 1;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d trees, %d over a border in X or Y, %d over one in Z; %d tree voxels in the block; trees without a trunk %d, voxels of no planted tree %d, voxels left out %d"),
		Trees.Num(), OverABorder, OverALayer, TreeVoxels, WithoutTrunk, NoOwner, LeftOut));
	TestEqual(TEXT("generation writes no tree material of its own"), GroundIsTree, 0);
	TestTrue(TEXT("not vacuous: trees over a border in X or Y, and over one in Z"), OverABorder >= 5 && OverALayer >= 3);
	TestTrue(TEXT("not vacuous: tree voxels in the block"), TreeVoxels >= 1000);
	TestEqual(TEXT("every tree that reaches the block has its trunk in its base's chunk"), WithoutTrunk, 0);
	TestEqual(TEXT("every canopy and trunk voxel belongs to a tree whose base voxel holds its trunk"), NoOwner, 0);
	TestEqual(TEXT("no chunk leaves out a voxel of a tree over generated air"), LeftOut, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTreeReliefRulesTest,
	"VoxelWorlds.Generation.Trees.Relief.RulesAtTheTop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTreeReliefRulesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTreeReliefTest;
	constexpr float Density = 40.0f;
	constexpr float MaxSlope = 30.0f;
	constexpr float MinElevation = 300.0f;
	constexpr float Sea = 200.0f;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeReliefBlockPlane();
	const TArray<FVoxelTreeInstance> Open = FTreeWorld(Request, MakeOpenTemplates(), Density).TreesWithin(BlockRadius);

	// The oak keeps a slope limit and a least elevation, the cone stands anywhere over the sea
	FVoxelNoiseGenerationRequest WithSea = Request;
	WithSea.bEnableWaterLevel = true;
	WithSea.WaterLevel = Sea;
	TArray<FVoxelTreeTemplate> Templates = MakeOpenTemplates();
	Templates[0].MaxSlopeDegrees = MaxSlope;
	Templates[0].MinElevation = MinElevation;
	const FTreeWorld World(WithSea, Templates, Density);
	const TArray<FVoxelTreeInstance> Ruled = World.TreesWithin(BlockRadius);

	TArray<FVoxelTreeInstance> Expected;
	int32 TooSteep = 0, TooLow = 0, Drowned = 0;
	for (const FVoxelTreeInstance& Tree : Open)
	{
		const FVoxelReliefTop Top = World.TopAt(Tree.BaseVoxel.X, Tree.BaseVoxel.Y);
		const float Slope = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Top.Normal.Z, -1.0f, 1.0f)));
		const bool bDrowned = Top.Z < Sea;
		const bool bSteep = Tree.TemplateIndex == 0 && Slope > MaxSlope;
		const bool bLow = Tree.TemplateIndex == 0 && Top.Z < MinElevation;
		Drowned += bDrowned ? 1 : 0;
		TooSteep += bSteep && !bDrowned && !bLow ? 1 : 0;
		TooLow += bLow && !bDrowned && !bSteep ? 1 : 0;
		if (!bDrowned && !bSteep && !bLow)
		{
			Expected.Add(Tree);
		}
	}
	AddInfo(FString::Printf(TEXT("%d open, %d by the rules, %d expected; refused by the sea %d, the slope alone %d, the elevation alone %d"),
		Open.Num(), Ruled.Num(), Expected.Num(), Drowned, TooSteep, TooLow));
	TestTrue(TEXT("not vacuous: each rule refuses a tree and some stand"), Drowned > 0 && TooSteep > 0 && TooLow > 0 && Expected.Num() > 0);
	bool bSame = Ruled.Num() == Expected.Num();
	for (int32 Index = 0; bSame && Index < Ruled.Num(); ++Index)
	{
		bSame = Ruled[Index].BaseVoxel == Expected[Index].BaseVoxel && Ruled[Index].TemplateIndex == Expected[Index].TemplateIndex && Ruled[Index].Seed == Expected[Index].Seed;
	}
	TestTrue(TEXT("the trees are the open rules' whose made top passes"), bSame);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTreeReliefOffIsIdenticalTest,
	"VoxelWorlds.Generation.Trees.Relief.OffIsIdentical",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTreeReliefOffIsIdenticalTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTreeReliefTest;
	struct FCase
	{
		const TCHAR* Name;
		bool bSea;
		/** The CRC over the 27 chunks' CRCs, recorded on the code before trees read the relief */
		uint32 Recorded;
	};
	for (const FCase& Case : { FCase{ TEXT("dry"), false, 0xda3ae968u }, FCase{ TEXT("sea"), true, 0x5ddc96d3u } })
	{
		FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeReliefBlockPlane();
		Request.Relief3D = FVoxelRelief3DParams();
		Request.bEnableWaterLevel = Case.bSea;
		Request.WaterLevel = 0.0f;
		// The default templates' variance and slope limit, dense enough that the stamp's scan skips trees under others' leaves
		TArray<FVoxelTreeTemplate> Templates;
		Templates.AddDefaulted(2);
		Templates[1].TrunkRadius = 1;
		Templates[1].CanopyShape = ETreeCanopyShape::Cone;
		FTreeWorld World(Request, Templates, 12.0f);
		TArray<uint32> Crcs;
		int32 TreeVoxels = 0;
		for (const FIntVector& Chunk : BlockChunks())
		{
			const TArray<FVoxelData>& Voxels = World.PlantedOf(Chunk);
			Crcs.Add(FCrc::MemCrc32(Voxels.GetData(), Voxels.Num() * Voxels.GetTypeSize()));
			int32 InChunk = 0;
			for (const FVoxelData& Voxel : Voxels)
			{
				InChunk += IsTreeVoxel(Voxel) ? 1 : 0;
			}
			TreeVoxels += InChunk;
			AddInfo(FString::Printf(TEXT("[TreeReliefOff] %s (%d,%d,%d) crc=%08x tree_voxels=%d"), Case.Name, Chunk.X, Chunk.Y, Chunk.Z, Crcs.Last(), InChunk));
		}
		const uint32 Total = FCrc::MemCrc32(Crcs.GetData(), Crcs.Num() * Crcs.GetTypeSize());
		AddInfo(FString::Printf(TEXT("[TreeReliefOff] %s total crc=%08x tree_voxels=%d trees=%d"), Case.Name, Total, TreeVoxels, World.TreesWithin(BlockRadius).Num()));
		TestTrue(FString::Printf(TEXT("%s: not vacuous: tree voxels in the block"), Case.Name), TreeVoxels >= 1000);
		TestTrue(FString::Printf(TEXT("%s: the chunks are the recorded ones (%08x, recorded %08x)"), Case.Name, Total, Case.Recorded), Total == Case.Recorded);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
