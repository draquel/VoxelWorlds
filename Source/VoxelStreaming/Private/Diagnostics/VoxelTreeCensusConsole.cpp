// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Trees.Census: what the standing voxel trees of a block world stand on, against the ground generation makes
// under them, caves and cave entrances included (D435). It reads and changes nothing.

#include "VoxelChunkManager.h"
#include "VoxelChunkManagerPrivate.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "IVoxelWorldMode.h"
#include "VoxelTreeInjector.h"
#include "VoxelWorldConfiguration.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if !UE_BUILD_SHIPPING

namespace VoxelTreeCensusConsole
{
	/** Chunk columns along each side of a tile: the trees are asked for a tile at a time */
	constexpr int32 TileChunks = 8;
	/** How far under a base a gap is measured, in blocks: a deeper one is counted at this size */
	constexpr int32 MaxGapBlocks = 128;
	/** Trees the JSON names of those with a gap and of the sunk ones */
	constexpr int32 MaxListed = 200;

	/** What the census counts */
	struct FCounts
	{
		/** Positions the square's chunk columns draw, the trees generation plants at them, and the standing ones */
		int64 Drawn = 0;
		int64 Generated = 0;
		int64 Standing = 0;
		/** Standing trees with a generated block under the base and none on it */
		int64 OnGround = 0;
		/** Standing trees with no generated block under the base, and those by the gap's size in blocks */
		int64 Gap = 0;
		TMap<int32, int64> GapBlocks;
		/** Standing trees with a generated block over the base, where the trunk goes on (one can have a gap as well) */
		int64 Sunk = 0;
		/** The trees with a gap or sunk, as JSON records */
		FString Listed;
		int32 NumListed = 0;
	};

	/** Reads the generated blocks under and over a standing tree's base and counts it */
	void CountTree(const UVoxelChunkManager& CM, const FVoxelTreeInstance& Tree, FCounts& Counts)
	{
		const auto IsGround = [&CM](const FIntVector& Voxel) { return CM.IsUnderGeneratedGround(CM.GlobalVoxelToWorldCentre(Voxel)); };
		const FIntVector& Base = Tree.BaseVoxel;
		++Counts.Standing;
		int32 Gap = 0;
		while (Gap < MaxGapBlocks && !IsGround(Base - FIntVector(0, 0, Gap + 1)))
		{
			++Gap;
		}
		const bool bSunk = IsGround(Base + FIntVector(0, 0, 1));
		if (Gap > 0)
		{
			++Counts.Gap;
			++Counts.GapBlocks.FindOrAdd(Gap);
		}
		Counts.Sunk += bSunk ? 1 : 0;
		Counts.OnGround += Gap == 0 && !bSunk ? 1 : 0;
		if ((Gap > 0 || bSunk) && Counts.NumListed < MaxListed)
		{
			const FVector At = CM.GlobalVoxelToWorldCentre(Base);
			Counts.Listed += FString::Printf(TEXT("%s  {\"x\": %.0f, \"y\": %.0f, \"z\": %.0f, \"template\": %d, \"gap_blocks\": %d, \"sunk\": %s}"),
				Counts.NumListed == 0 ? TEXT("") : TEXT(",\n"), At.X, At.Y, At.Z, Tree.TemplateIndex, Gap, bSunk ? TEXT("true") : TEXT("false"));
			++Counts.NumListed;
		}
	}

	/**
	 * Counts the trees of a square of one world; logged and written to Saved/Trees/<configuration>_<tag>.json.
	 * @param CM The world's chunk manager
	 * @param Centre The square's centre (world XY)
	 * @param Half Half its side: every chunk column it touches is counted whole
	 * @param Tag The file's tag
	 */
	void Census(const UVoxelChunkManager& CM, const FVector2D& Centre, double Half, const FString& Tag)
	{
		const UVoxelWorldConfiguration& Config = *CM.GetConfiguration();
		if (!CM.HasVoxelTrees())
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.Trees.Census [%s]: this world has no voxel trees (cubic meshing, TreeMode VoxelData or Both, templates)"), *Config.GetName());
			return;
		}
		const double ChunkWorld = Config.GetChunkWorldSize();
		const auto ColumnOf = [&](double X, double Y)
		{
			return FIntPoint(FMath::FloorToInt32((X - Config.WorldOrigin.X) / ChunkWorld), FMath::FloorToInt32((Y - Config.WorldOrigin.Y) / ChunkWorld));
		};
		const FIntPoint Min = ColumnOf(Centre.X - Half, Centre.Y - Half);
		const FIntPoint Max = ColumnOf(Centre.X + Half, Centre.Y + Half);

		const double Start = FPlatformTime::Seconds();
		FCounts Counts;
		TArray<FVoxelTreeInstance> Trees;
		for (int32 TileY = Min.Y; TileY <= Max.Y; TileY += TileChunks)
		{
			for (int32 TileX = Min.X; TileX <= Max.X; TileX += TileChunks)
			{
				const FIntPoint Last(FMath::Min(TileX + TileChunks - 1, Max.X), FMath::Min(TileY + TileChunks - 1, Max.Y));
				for (int32 Y = TileY; Y <= Last.Y; ++Y)
				{
					for (int32 X = TileX; X <= Last.X; ++X)
					{
						Counts.Drawn += CM.ComputePlantedVoxelTrees(FIntPoint(X, Y), Trees);
						Counts.Generated += Trees.Num();
					}
				}
				// The circle around the tile, then the trees whose bases lie in the tile
				const FVector2D Origin(Config.WorldOrigin.X, Config.WorldOrigin.Y);
				const FVector2D Low = Origin + FVector2D(TileX, TileY) * ChunkWorld;
				const FVector2D High = Origin + FVector2D(Last.X + 1, Last.Y + 1) * ChunkWorld;
				CM.FindVoxelTreesNear(FVector(0.5 * (Low + High), 0.0), static_cast<float>(0.5 * FVector2D::Distance(Low, High)), Trees);
				for (const FVoxelTreeInstance& Tree : Trees)
				{
					const FVector At = CM.GlobalVoxelToWorldCentre(Tree.BaseVoxel);
					if (At.X > Low.X && At.X < High.X && At.Y > Low.Y && At.Y < High.Y)
					{
						CountTree(CM, Tree, Counts);
					}
				}
			}
		}
		const double Seconds = FPlatformTime::Seconds() - Start;

		Counts.GapBlocks.KeySort(TLess<int32>());
		FString GapJson;
		for (const TPair<int32, int64>& Entry : Counts.GapBlocks)
		{
			GapJson += FString::Printf(TEXT("%s\"%d\": %lld"), GapJson.IsEmpty() ? TEXT("") : TEXT(", "), Entry.Key, Entry.Value);
		}
		const FIntPoint Columns = Max - Min + FIntPoint(1, 1);
		const int64 Refused = Counts.Drawn - Counts.Generated;
		const int64 NotStanding = Counts.Generated - Counts.Standing;
		const bool bRelief = CM.GetWorldMode() && CM.GetWorldMode()->GetRelief3D() != nullptr;
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"centre\": [%.0f, %.0f], \"half\": %.0f, \"chunk_columns\": [%d, %d], \"relief\": %s, \"wall_ms\": %.0f,\n")
			TEXT(" \"positions_drawn\": %lld, \"positions_refused\": %lld, \"generated\": %lld, \"not_standing\": %lld, \"standing\": %lld,\n")
			TEXT(" \"on_ground\": %lld, \"sunk\": %lld, \"gap\": %lld, \"gap_blocks\": {%s},\n")
			TEXT(" \"listed\": [\n%s\n ]\n}\n"),
			*Config.GetName(), *Tag, Centre.X, Centre.Y, Half, Columns.X, Columns.Y, bRelief ? TEXT("true") : TEXT("false"), Seconds * 1.0e3,
			Counts.Drawn, Refused, Counts.Generated, NotStanding, Counts.Standing,
			Counts.OnGround, Counts.Sunk, Counts.Gap, *GapJson, *Counts.Listed);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Trees");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Tag);
		if (!FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Trees.Census [%s]: could not write %s"), *Config.GetName(), *Path);
		}
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Trees.Census [%s]: (%.0f, %.0f) +- %.0f uu, %d x %d chunk columns in %.1f s: %lld positions drawn, %lld refused, %lld trees generated, %lld of them not standing (not loaded, felled or left out); of the %lld standing %lld on ground, %lld with a gap under the trunk, %lld sunk -> %s"),
			*Config.GetName(), Centre.X, Centre.Y, Half, Columns.X, Columns.Y, Seconds, Counts.Drawn, Refused, Counts.Generated, NotStanding, Counts.Standing,
			Counts.OnGround, Counts.Gap, Counts.Sunk, *Path);
	}
}

// Console: voxel.World.Trees.Census [x y | pawn] [half] [tag]
static FAutoConsoleCommandWithWorldAndArgs GVoxelTreeCensusCmd(
	TEXT("voxel.World.Trees.Census"),
	TEXT("What a block world's voxel trees stand on (D435): voxel.World.Trees.Census [x y | pawn] [half=100000] [tag=census]. ")
	TEXT("Over the chunk columns of the square: the positions drawn, refused and planted, and for every standing tree (its chunks loaded) the generated ground, caves and entrances included, ")
	TEXT("under and over its base: on ground, a gap under the trunk and its size in blocks, sunk. ")
	TEXT("The numbers and the first trees with a gap or sunk go to Saved/Trees/<configuration>_<tag>.json. A diagnostic: it holds the game thread while it runs."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Trees.Census: no PIE/Game world found (start PIE first)"));
			return;
		}
		FVector2D Centre = FVector2D::ZeroVector;
		int32 Next = 0;
		if (Args.Num() >= 1 && Args[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			const APlayerController* PC = TargetWorld->GetFirstPlayerController();
			if (!PC || !PC->GetPawn())
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Trees.Census: no player pawn to centre on"));
				return;
			}
			Centre = FVector2D(PC->GetPawn()->GetActorLocation());
			Next = 1;
		}
		else if (Args.Num() >= 2)
		{
			Centre = FVector2D(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]));
			Next = 2;
		}
		const double Half = Args.Num() > Next ? FMath::Max(1.0, FCString::Atod(*Args[Next])) : 100000.0;
		const FString Tag = Args.Num() > Next + 1 ? Args[Next + 1] : TEXT("census");
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelTreeCensusConsole::Census(*CM, Centre, Half, Tag);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
