// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Caves.ChunkCost: what the caves cost a chunk on the CPU, by depth under a column's ground, on the world a
// play runs (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.9): each chunk generated on one thread from the streaming's
// own request, with its caves and with them off, alternated, and the generated cave layers the chunk skip lets through.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveTypes.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelWorldConfiguration.h"
#include "IVoxelWorldMode.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if !UE_BUILD_SHIPPING

namespace VoxelCaveCostConsole
{
	/** A run's options */
	struct FOptions
	{
		/** The depths under the column's ground, m, each naming the chunk that holds the point that far down */
		TArray<double> DepthsM = { 0.0, 50.0, 150.0, 250.0 };
		/** The timed generations of each variant a chunk */
		int32 Reps = 5;
		/** The JSON's name after the configuration's */
		FString Tag = TEXT("cost");
	};

	/**
	 * One key=value applied to the options: depths=<m>,<m>,..., reps=<n>, tag=<name>.
	 * @return False for a key it does not know or a value it cannot read
	 */
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options)
	{
		if (Key == TEXT("depths"))
		{
			TArray<FString> Parts;
			Value.ParseIntoArray(Parts, TEXT(","));
			Options.DepthsM.Reset();
			for (const FString& Part : Parts)
			{
				// A depth that is not a number refuses the run (Atod would read it as 0, the ground's chunk)
				const FString Trimmed = Part.TrimStartAndEnd();
				if (!Trimmed.IsNumeric())
				{
					return false;
				}
				Options.DepthsM.Add(FCString::Atod(*Trimmed));
			}
			return Options.DepthsM.Num() > 0;
		}
		if (Key == TEXT("reps"))
		{
			Options.Reps = FMath::Clamp(FCString::Atoi(*Value), 1, 100);
			return true;
		}
		if (Key == TEXT("tag"))
		{
			Options.Tag = Value;
			return !Value.IsEmpty();
		}
		return false;
	}

	/** @return The median of some values (sorted here; 0 with none) */
	double Median(TArray<double> Values)
	{
		if (Values.Num() == 0)
		{
			return 0.0;
		}
		Values.Sort();
		const int32 Half = Values.Num() / 2;
		return Values.Num() % 2 ? Values[Half] : 0.5 * (Values[Half - 1] + Values[Half]);
	}

	/** @return The JSON array of some values with three decimals */
	FString JsonArray(const TArray<double>& Values)
	{
		FString Text;
		for (int32 Index = 0; Index < Values.Num(); ++Index)
		{
			Text += FString::Printf(TEXT("%s%.3f"), Index ? TEXT(", ") : TEXT(""), Values[Index]);
		}
		return FString::Printf(TEXT("[%s]"), *Text);
	}

	/** @return The name of a cave layer's kind */
	const TCHAR* CaveTypeName(ECaveType Type)
	{
		switch (Type)
		{
		case ECaveType::Cheese: return TEXT("cheese");
		case ECaveType::Spaghetti: return TEXT("spaghetti");
		case ECaveType::Noodle: return TEXT("noodle");
		default: return TEXT("?");
		}
	}

	/** @return The voxels of a chunk that are not solid */
	int32 CountAir(const TArray<FVoxelData>& Voxels)
	{
		int32 Air = 0;
		for (const FVoxelData& Voxel : Voxels)
		{
			Air += Voxel.IsSolid() ? 0 : 1;
		}
		return Air;
	}

	/**
	 * Time the chunks of one column on the calling thread (the game thread, blocked for the run) and write the numbers.
	 * @param Manager The play world's chunk manager (a plane or an island)
	 * @param X The column's X, uu
	 * @param Y The column's Y, uu
	 * @param Options The depths, the repetitions and the tag
	 */
	void Run(UVoxelChunkManager& Manager, double X, double Y, const FOptions& Options)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const IVoxelWorldMode* WorldMode = Manager.GetWorldMode();
		if (!WorldMode || (Config.WorldMode != EWorldMode::InfinitePlane && Config.WorldMode != EWorldMode::IslandBowl))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost [%s]: a plane or an island only (a column's depth is along Z); nothing run"),
				*Config.GetName());
			return;
		}
		UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost [%s]: blocks the game thread for %d chunks x %d x 2 generations"),
			*Config.GetName(), Options.DepthsM.Num(), Options.Reps);

		const double Ground = Manager.GetGeneratedSurfacePoint(FVector(X, Y, 0.0)).Z;
		const bool bFloor = WorldMode->GetUndergroundDepth() > 0.0;
		const double FloorZ = bFloor ? WorldMode->GetFloorZ() : -TNumericLimits<double>::Max();
		const IConsoleVariable* SkipVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Gen.CaveLayerSkip"));
		const int32 SkipOn = SkipVariable ? SkipVariable->GetInt() : 1;

		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();

		FString ChunksJson;
		for (int32 DepthIndex = 0; DepthIndex < Options.DepthsM.Num(); ++DepthIndex)
		{
			const double DepthM = Options.DepthsM[DepthIndex];
			const FVector Point(X, Y, Ground - 100.0 * DepthM);
			const FIntVector Chunk = Manager.WorldToChunkCoord(Point);
			const double ChunkWorldSize = Config.GetChunkWorldSize();
			const FVector ChunkOrigin = Config.WorldOrigin + FVector(Chunk) * ChunkWorldSize;
			const FBox ChunkBox(ChunkOrigin, ChunkOrigin + FVector(ChunkWorldSize));
			const bool bPointUnderFloor = bFloor && Point.Z < FloorZ;
			const bool bChunkUnderFloor = bFloor && ChunkBox.Max.Z <= FloorZ;

			// The streaming's request for the chunk (its tunnels' cells stored first) and the same with caves off, as a world with
			// caves off has it: no caves and no store of cave entrances (the store exists only for a world with caves on); the cave
			// configuration's pointer and the floor stay, as they do on such a world
			FVoxelNoiseGenerationRequest Caves;
			Manager.GetGenerationRequestForChunk(Chunk, Caves);
			FVoxelNoiseGenerationRequest Off = Caves;
			Off.bEnableCaves = false;
			Off.CaveEntrances.Reset();

			// The generated layers that meet the chunk: the chunk skip's own decision, as the CPU generator takes it with
			// voxel.Gen.CaveLayerSkip on
			const bool bCavesOn = Caves.bEnableCaves && Caves.CaveConfiguration && Caves.CaveConfiguration->bEnableCaves;
			const FVoxelCaveLayerSkip Skip = FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip(Caves);
			TArray<int32, TInlineAllocator<4>> GeneratedLayers;
			if (Caves.CaveConfiguration)
			{
				Caves.CaveConfiguration->GetGeneratedLayers(GeneratedLayers);
			}
			const double VoxelM = Config.VoxelSize / 100.0;
			FString LayersJson;
			FString LayersText;
			for (int32 K = 0; K < GeneratedLayers.Num(); ++K)
			{
				if (!bCavesOn || (Skip.SkippedLayers & (1u << K)) != 0)
				{
					continue;
				}
				const FCaveLayerConfig& Layer = Caves.CaveConfiguration->CaveLayers[GeneratedLayers[K]];
				LayersJson += FString::Printf(TEXT("%s{\"layer\": %d, \"type\": \"%s\", \"min_m\": %.1f, \"max_m\": %.1f}"), LayersJson.IsEmpty() ? TEXT("") : TEXT(", "),
					GeneratedLayers[K], CaveTypeName(Layer.CaveType), Layer.MinDepth * VoxelM, Layer.MaxDepth * VoxelM);
				LayersText += FString::Printf(TEXT("%sL%d"), LayersText.IsEmpty() ? TEXT("") : TEXT(","), GeneratedLayers[K]);
			}

			// One untimed generation of each first, then the timed ones alternated, the order turned each repetition
			TArray<FVoxelData> Voxels;
			Generator.GenerateChunkCPU(Caves, Voxels);
			Generator.GenerateChunkCPU(Off, Voxels);
			TArray<double> CavesMs, OffMs;
			int32 AirCaves = 0, AirOff = 0;
			for (int32 Rep = 0; Rep < Options.Reps; ++Rep)
			{
				for (int32 Turn = 0; Turn < 2; ++Turn)
				{
					const bool bWithCaves = (Turn == 0) == (Rep % 2 == 0);
					const double Start = FPlatformTime::Seconds();
					Generator.GenerateChunkCPU(bWithCaves ? Caves : Off, Voxels);
					const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
					(bWithCaves ? CavesMs : OffMs).Add(Ms);
					(bWithCaves ? AirCaves : AirOff) = CountAir(Voxels);
				}
			}
			const double MedianCaves = Median(CavesMs);
			const double MedianOff = Median(OffMs);
			const double Ratio = MedianOff > 0.0 ? MedianCaves / MedianOff : 0.0;

			UE_LOG(LogVoxelStreaming, Log,
				TEXT("voxel.World.Caves.ChunkCost [%s] %s: column (%.0f, %.0f) ground %.0f, depth %.0f m: chunk %s (Z %.0f to %.0f)%s: caves %.2f ms, off %.2f ms, ratio %.3f; layers met %s of %d generated; air %d / %d voxels"),
				*Config.GetName(), *Options.Tag, X, Y, Ground, DepthM, *Chunk.ToString(), ChunkBox.Min.Z, ChunkBox.Max.Z,
				bChunkUnderFloor ? TEXT(" UNDER THE FLOOR") : bPointUnderFloor ? TEXT(" (the point under the floor)") : TEXT(""),
				MedianCaves, MedianOff, Ratio, bCavesOn ? (LayersText.IsEmpty() ? TEXT("none") : *LayersText) : TEXT("none (caves off in the world)"),
				GeneratedLayers.Num(), AirCaves, AirOff);

			ChunksJson += FString::Printf(TEXT("%s    {\"depth_m\": %.1f, \"point_z\": %.1f, \"chunk\": [%d, %d, %d], \"chunk_min_z\": %.1f, \"chunk_max_z\": %.1f, ")
				TEXT("\"point_under_floor\": %s, \"chunk_under_floor\": %s, \"ms_caves\": %.3f, \"ms_off\": %.3f, \"ratio\": %.4f, ")
				TEXT("\"ms_caves_all\": %s, \"ms_off_all\": %s, \"generated_layers\": %d, \"layers_met\": [%s], ")
				TEXT("\"skip_depth_min_m\": %.2f, \"skip_depth_max_m\": %.2f, \"air_caves\": %d, \"air_off\": %d}"),
				DepthIndex ? TEXT(",\n") : TEXT(""), DepthM, Point.Z, Chunk.X, Chunk.Y, Chunk.Z, ChunkBox.Min.Z, ChunkBox.Max.Z,
				bPointUnderFloor ? TEXT("true") : TEXT("false"), bChunkUnderFloor ? TEXT("true") : TEXT("false"), MedianCaves, MedianOff, Ratio,
				*JsonArray(CavesMs), *JsonArray(OffMs), GeneratedLayers.Num(), *LayersJson, Skip.DepthMin * VoxelM, Skip.DepthMax * VoxelM,
				AirCaves, AirOff);
		}
		Generator.Shutdown();

		const FString Json = FString::Printf(TEXT("{\n  \"configuration\": \"%s\",\n  \"tag\": \"%s\",\n  \"column\": [%.1f, %.1f],\n  \"ground_z\": %.1f,\n")
			TEXT("  \"floor_z\": %s,\n  \"reps\": %d,\n  \"cave_layer_skip\": %d,\n  \"caves_off_fields\": [\"bEnableCaves\", \"CaveEntrances\"],\n  \"chunks\": [\n%s\n  ]\n}\n"),
			*Config.GetName(), *Options.Tag, X, Y, Ground, bFloor ? *FString::Printf(TEXT("%.1f"), FloorZ) : TEXT("null"), Options.Reps, SkipOn, *ChunksJson);
		const FString Dir = FPaths::ProjectSavedDir() / TEXT("Caves");
		IFileManager::Get().MakeDirectory(*Dir, true);
		const FString Path = Dir / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Options.Tag);
		if (!FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost [%s] %s: the JSON could not be written to %s"),
				*Config.GetName(), *Options.Tag, *Path);
			return;
		}
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.Caves.ChunkCost [%s] %s: voxel.Gen.CaveLayerSkip %d, %d repetitions -> %s"),
			*Config.GetName(), *Options.Tag, SkipOn, Options.Reps, *Path);
	}
}

// Console: voxel.World.Caves.ChunkCost [x y | pawn] [depths=0,50,150,250] [reps=5] [tag=cost]
static FAutoConsoleCommandWithWorldAndArgs GVoxelCaveChunkCostCmd(
	TEXT("voxel.World.Caves.ChunkCost"),
	TEXT("What the caves cost a chunk on the CPU, on every play world that is a plane or an island: ")
	TEXT("voxel.World.Caves.ChunkCost [x y | pawn] [depths=0,50,150,250] [reps=5] [tag=cost]. The column: a point (uu) or the pawn's (the default). ")
	TEXT("For each depth (m under the column's generated ground, the relief's top on a relief world) the chunk that holds the point that far down, ")
	TEXT("its request from the streaming (GetGenerationRequestForChunk), generated on a private CPU generator on the game thread reps times as it is and ")
	TEXT("reps times with caves off (the request's bEnableCaves off and its cave entrances' store taken off, as a world with caves off has them), alternated ")
	TEXT("after one untimed generation of each: the median ms of each, their ratio, the generated cave layers the chunk skip lets through (none for a chunk under ")
	TEXT("the world's floor, which is still timed and said to be under it) and the air voxels of each. Blocks the game thread for its run. ")
	TEXT("Logs a line a depth and writes Saved/Caves/<configuration>_<tag>.json."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost: no PIE/Game world found (start PIE first)"));
			return;
		}
		VoxelCaveCostConsole::FOptions Options;
		TArray<FString> Positional;
		for (const FString& Arg : Args)
		{
			FString Key, Value;
			if (Arg.Split(TEXT("="), &Key, &Value))
			{
				if (!VoxelCaveCostConsole::ApplyKey(Key.ToLower(), Value, Options))
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost: the key %s=%s is not known or not read (depths, reps, tag); nothing run"),
						*Key, *Value);
					return;
				}
			}
			else
			{
				Positional.Add(Arg);
			}
		}
		FVector2D Column;
		if (Positional.Num() >= 2)
		{
			Column = FVector2D(FCString::Atod(*Positional[0]), FCString::Atod(*Positional[1]));
		}
		else if (Positional.Num() == 0 || Positional[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			const APlayerController* PC = TargetWorld->GetFirstPlayerController();
			if (!PC || !PC->GetPawn())
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost: no pawn; give <x> <y>"));
				return;
			}
			const FVector At = PC->GetPawn()->GetActorLocation();
			Column = FVector2D(At.X, At.Y);
		}
		else
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.ChunkCost: give <x> <y> or pawn"));
			return;
		}
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelCaveCostConsole::Run(*CM, Column.X, Column.Y, Options);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
