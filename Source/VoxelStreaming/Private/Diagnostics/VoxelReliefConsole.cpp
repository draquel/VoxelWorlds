// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Relief.Survey: floating rock over a window of a play world with the 3D relief (the terrain variety plan, T2a):
// the relief's noise can leave a piece of rock in the air, and a count of them per square kilometre is how a setting is chosen.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelColumnHeights.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelWorldConfiguration.h"
#include "Async/ParallelFor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if !UE_BUILD_SHIPPING

namespace VoxelReliefConsole
{
	/** The distance between the survey's sites, in uu */
	constexpr double SiteSpacing = 20000.0;
	/** Chunk columns a site holds along each axis: 2 x 2 */
	constexpr int32 SiteChunks = 2;
	/** Sites generated at once: their requests are built on the game thread, then their chunks generate on the workers */
	constexpr int32 BatchSites = 16;
	/** A floating component under this many voxels is small; over MediumMax large */
	constexpr int32 SmallMax = 8;
	constexpr int32 MediumMax = 64;

	/** What one site found */
	struct FSiteResult
	{
		FVector2D Centre = FVector2D::ZeroVector;
		int32 Small = 0;
		int32 Medium = 0;
		int32 Large = 0;
		int32 Columns = 0;
		int32 LiveColumns = 0;
		double AmplitudeSum = 0.0;
		int32 Layers = 0;
		bool bGenerated = true;
	};

	/** A site's requests, built on the game thread: the chunk layers MinZ to MaxZ over 2 x 2 chunk columns, and the one that gives the amplitudes */
	struct FSitePlan
	{
		FVector2D Centre = FVector2D::ZeroVector;
		int32 MinZ = 0;
		int32 MaxZ = 0;
		/** Requests[(CY * SiteChunks + CX) * Layers + (CZ - MinZ)] */
		TArray<FVoxelNoiseGenerationRequest> Requests;
		/** The layer whose requests give the amplitudes: the one holding the mean height */
		int32 AmplitudeLayer = 0;
		bool bValid = false;
	};

	/**
	 * Plans a site: the 2 x 2 chunk columns around its centre, a chunk corner. The layers run from the lowest height less the relief's reach under it to the highest plus the reach over it.
	 * @param CM The chunk manager
	 * @param Config The world's configuration
	 * @param Mode The world mode
	 * @param Centre The site's centre (world XY)
	 * @return The site's plan
	 */
	FSitePlan PlanSite(const UVoxelChunkManager& CM, const UVoxelWorldConfiguration& Config, const IVoxelWorldMode& Mode, const FVector2D& Centre)
	{
		FSitePlan Plan;
		Plan.Centre = Centre;
		const double ChunkWorld = static_cast<double>(Config.ChunkSize) * Config.VoxelSize;
		// The site's chunk columns: the 2 x 2 around its centre, which is a chunk corner (the corner k lies between chunks k - 1 and k)
		const int32 FirstX = FMath::RoundToInt32((Centre.X - Config.WorldOrigin.X) / ChunkWorld) - SiteChunks / 2;
		const int32 FirstY = FMath::RoundToInt32((Centre.Y - Config.WorldOrigin.Y) / ChunkWorld) - SiteChunks / 2;
		float ReachBelow = 0.0f;
		float ReachAbove = 0.0f;
		Mode.GetReliefReach(ReachBelow, ReachAbove);

		double Low = TNumericLimits<double>::Max();
		double High = TNumericLimits<double>::Lowest();
		double HeightSum = 0.0;
		int32 HeightCount = 0;
		for (int32 CY = 0; CY < SiteChunks; ++CY)
		{
			for (int32 CX = 0; CX < SiteChunks; ++CX)
			{
				FVoxelNoiseGenerationRequest Probe;
				CM.GetGenerationRequestForChunk(FIntVector(FirstX + CX, FirstY + CY, 0), Probe);
				const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Probe.BiomeConfiguration);
				FVoxelColumnHeights Columns;
				FVoxelColumnHeights::Build(Probe, Mode, Snapshot, Columns);
				if (Columns.Heights.Num() != Probe.ChunkSize * Probe.ChunkSize)
				{
					return Plan;
				}
				for (const float Height : Columns.Heights)
				{
					Low = FMath::Min(Low, static_cast<double>(Height));
					High = FMath::Max(High, static_cast<double>(Height));
					HeightSum += Height;
					++HeightCount;
				}
			}
		}
		Plan.MinZ = FMath::FloorToInt32((Low - ReachBelow - Config.WorldOrigin.Z) / ChunkWorld);
		Plan.MaxZ = FMath::FloorToInt32((High + ReachAbove - Config.WorldOrigin.Z) / ChunkWorld);
		Plan.AmplitudeLayer = FMath::Clamp(FMath::FloorToInt32((HeightSum / HeightCount - Config.WorldOrigin.Z) / ChunkWorld), Plan.MinZ, Plan.MaxZ);
		const int32 Layers = Plan.MaxZ - Plan.MinZ + 1;
		Plan.Requests.SetNum(SiteChunks * SiteChunks * Layers);
		for (int32 CY = 0; CY < SiteChunks; ++CY)
		{
			for (int32 CX = 0; CX < SiteChunks; ++CX)
			{
				for (int32 CZ = Plan.MinZ; CZ <= Plan.MaxZ; ++CZ)
				{
					CM.GetGenerationRequestForChunk(FIntVector(FirstX + CX, FirstY + CY, CZ),
						Plan.Requests[(CY * SiteChunks + CX) * Layers + (CZ - Plan.MinZ)]);
				}
			}
		}
		Plan.bValid = true;
		return Plan;
	}

	/**
	 * Generates a site's volume on the CPU (the world's own request for each chunk) and counts what floats in it and the
	 * amplitudes of its columns.
	 * @param Generator An initialised CPU generator
	 * @param Mode The world mode (the amplitudes' columns)
	 * @param Plan The site's plan
	 * @return The site's result
	 */
	FSiteResult SurveySite(FVoxelCPUNoiseGenerator& Generator, const IVoxelWorldMode& Mode, const FSitePlan& Plan)
	{
		FSiteResult Result;
		Result.Centre = Plan.Centre;
		const int32 Layers = Plan.MaxZ - Plan.MinZ + 1;
		Result.Layers = Layers;
		if (!Plan.bValid || Plan.Requests.IsEmpty())
		{
			Result.bGenerated = false;
			return Result;
		}
		const int32 N = Plan.Requests[0].ChunkSize;
		const FIntVector Size(SiteChunks * N, SiteChunks * N, Layers * N);
		TArray<uint8> Solid;
		Solid.SetNumZeroed(static_cast<int32>(static_cast<int64>(Size.X) * Size.Y * Size.Z));
		TArray<FVoxelData> Voxels;
		for (int32 CY = 0; CY < SiteChunks; ++CY)
		{
			for (int32 CX = 0; CX < SiteChunks; ++CX)
			{
				for (int32 Layer = 0; Layer < Layers; ++Layer)
				{
					const FVoxelNoiseGenerationRequest& Request = Plan.Requests[(CY * SiteChunks + CX) * Layers + Layer];
					if (!Generator.GenerateChunkCPU(Request, Voxels) || Voxels.Num() != N * N * N)
					{
						Result.bGenerated = false;
						return Result;
					}
					for (int32 Z = 0; Z < N; ++Z)
					{
						for (int32 Y = 0; Y < N; ++Y)
						{
							const int32 Row = (CX * N) + (CY * N + Y) * Size.X + (Layer * N + Z) * Size.X * Size.Y;
							for (int32 X = 0; X < N; ++X)
							{
								Solid[Row + X] = Voxels[X + Y * N + Z * N * N].IsSolid() ? 1 : 0;
							}
						}
					}
				}
			}
		}
		TArray<int32> Sizes;
		FVoxelRelief3D::CountFloatingComponents(Solid, Size, Sizes);
		for (const int32 Component : Sizes)
		{
			(Component < SmallMax ? Result.Small : Component <= MediumMax ? Result.Medium : Result.Large) += 1;
		}
		// The columns' amplitudes, from the chunks of the layer holding the mean height
		for (int32 Chunk = 0; Chunk < SiteChunks * SiteChunks; ++Chunk)
		{
			const FVoxelNoiseGenerationRequest& Request = Plan.Requests[Chunk * Layers + (Plan.AmplitudeLayer - Plan.MinZ)];
			const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
			FVoxelColumnHeights Columns;
			FVoxelColumnHeights::Build(Request, Mode, Snapshot, Columns);
			for (const float Amplitude : Columns.ReliefAmplitudes)
			{
				++Result.Columns;
				if (Amplitude > 0.0f)
				{
					++Result.LiveColumns;
					Result.AmplitudeSum += Amplitude;
				}
			}
		}
		return Result;
	}

	/** Surveys a window of a world; logged and written to Saved/Relief/<configuration>_<tag>.json */
	void Survey(const UVoxelChunkManager& CM, const FVector2D& Centre, double Half, const FString& Tag)
	{
		const UVoxelWorldConfiguration& Config = *CM.GetConfiguration();
		const IVoxelWorldMode* Mode = CM.GetWorldMode();
		if (!Mode || (Config.WorldMode != EWorldMode::InfinitePlane && Config.WorldMode != EWorldMode::IslandBowl))
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.Relief.Survey [%s]: not a plane or an island (a heightmap world)"), *Config.GetName());
			return;
		}
		const FVoxelRelief3DParams* Relief = Mode->GetRelief3D();
		// The lattice: a site's centre in each cell of the window, SiteSpacing apart
		const int32 PerAxis = FMath::Max(1, FMath::FloorToInt32(2.0 * Half / SiteSpacing));
		TArray<FVector2D> Centres;
		for (int32 J = 0; J < PerAxis; ++J)
		{
			for (int32 I = 0; I < PerAxis; ++I)
			{
				const FVector2D Cell = Centre - FVector2D(Half) + FVector2D((I + 0.5) * SiteSpacing, (J + 0.5) * SiteSpacing);
				// A chunk corner, so the site is the 2 x 2 chunk columns around it
				const double ChunkWorld = static_cast<double>(Config.ChunkSize) * Config.VoxelSize;
				Centres.Add(FVector2D(FMath::RoundToDouble((Cell.X - Config.WorldOrigin.X) / ChunkWorld) * ChunkWorld + Config.WorldOrigin.X,
					FMath::RoundToDouble((Cell.Y - Config.WorldOrigin.Y) / ChunkWorld) * ChunkWorld + Config.WorldOrigin.Y));
			}
		}

		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		TArray<FSiteResult> Results;
		Results.Reserve(Centres.Num());
		const double T0 = FPlatformTime::Seconds();
		for (int32 First = 0; First < Centres.Num(); First += BatchSites)
		{
			const int32 Count = FMath::Min(BatchSites, Centres.Num() - First);
			// The requests gather over the world's state on the game thread; the chunks then generate on the workers
			TArray<FSitePlan> Plans;
			Plans.Reserve(Count);
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Plans.Add(PlanSite(CM, Config, *Mode, Centres[First + Index]));
			}
			TArray<FSiteResult> Batch;
			Batch.SetNum(Count);
			ParallelFor(Count, [&](int32 Index) { Batch[Index] = SurveySite(Generator, *Mode, Plans[Index]); });
			Results.Append(Batch);
		}
		Generator.Shutdown();
		const double WallSeconds = FPlatformTime::Seconds() - T0;

		int32 Failed = 0;
		int32 Small = 0, Medium = 0, Large = 0;
		int64 Columns = 0, Live = 0;
		double AmplitudeSum = 0.0;
		int32 SitesWithFloating = 0;
		for (const FSiteResult& Site : Results)
		{
			Failed += Site.bGenerated ? 0 : 1;
			Small += Site.Small;
			Medium += Site.Medium;
			Large += Site.Large;
			Columns += Site.Columns;
			Live += Site.LiveColumns;
			AmplitudeSum += Site.AmplitudeSum;
			SitesWithFloating += (Site.Small + Site.Medium + Site.Large) > 0 ? 1 : 0;
		}
		// The area surveyed: each site's 2 x 2 chunk columns, in square kilometres (1 km = 100000 uu)
		const double SiteSide = SiteChunks * static_cast<double>(Config.ChunkSize) * Config.VoxelSize;
		const double AreaKm2 = Results.Num() * SiteSide * SiteSide / 1.0e10;
		const double PerKm2 = AreaKm2 > 0.0 ? 1.0 / AreaKm2 : 0.0;
		const double LiveShare = Columns > 0 ? static_cast<double>(Live) / Columns : 0.0;
		const double MeanAmplitude = Live > 0 ? AmplitudeSum / Live : 0.0;
		const double MeanAmplitudeAll = Columns > 0 ? AmplitudeSum / Columns : 0.0;
		const double SiteMs = Results.Num() > 0 ? WallSeconds * 1.0e3 / Results.Num() : 0.0;

		FString SiteJson;
		for (const FSiteResult& Site : Results)
		{
			SiteJson += FString::Printf(TEXT("%s  {\"x\": %.0f, \"y\": %.0f, \"layers\": %d, \"small\": %d, \"medium\": %d, \"large\": %d, \"live_columns\": %d, \"columns\": %d%s}"),
				SiteJson.IsEmpty() ? TEXT("") : TEXT(",\n"), Site.Centre.X, Site.Centre.Y, Site.Layers, Site.Small, Site.Medium, Site.Large,
				Site.LiveColumns, Site.Columns, Site.bGenerated ? TEXT("") : TEXT(", \"failed\": true"));
		}
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"centre\": [%.0f, %.0f], \"half\": %.0f, \"site_spacing\": %.0f, \"site_chunks\": %d,\n")
			TEXT(" \"relief\": {\"enabled\": %s, \"amplitude\": %.1f, \"frequency\": %g, \"bias\": %.3f, \"above_height_pull\": %.3f, \"region_mask\": %s, \"slope_weight\": %s},\n")
			TEXT(" \"sites\": %d, \"failed_sites\": %d, \"area_km2\": %.4f, \"wall_ms\": %.0f, \"ms_per_site\": %.1f,\n")
			TEXT(" \"floating\": {\"small_under_8\": %d, \"medium_8_to_64\": %d, \"large_over_64\": %d, \"sites_with_floating\": %d},\n")
			TEXT(" \"floating_per_km2\": {\"small_under_8\": %.3f, \"medium_8_to_64\": %.3f, \"large_over_64\": %.3f},\n")
			TEXT(" \"columns\": %lld, \"live_columns\": %lld, \"live_share\": %.4f, \"mean_amplitude_live\": %.1f, \"mean_amplitude_all\": %.1f,\n")
			TEXT(" \"site_results\": [\n%s\n ]\n}\n"),
			*Config.GetName(), *Tag, Centre.X, Centre.Y, Half, SiteSpacing, SiteChunks,
			Relief ? TEXT("true") : TEXT("false"), Relief ? Relief->Amplitude : 0.0f, Relief ? Relief->Frequency : 0.0f, Relief ? Relief->Bias : 0.0f,
			Relief ? Relief->AboveHeightPull : 0.0f, Relief && Relief->bRegionMask ? TEXT("true") : TEXT("false"), Relief && Relief->bSlopeWeight ? TEXT("true") : TEXT("false"),
			Results.Num(), Failed, AreaKm2, WallSeconds * 1.0e3, SiteMs,
			Small, Medium, Large, SitesWithFloating,
			Small * PerKm2, Medium * PerKm2, Large * PerKm2,
			Columns, Live, LiveShare, MeanAmplitude, MeanAmplitudeAll, *SiteJson);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Relief");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Tag);
		FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Relief.Survey [%s]: (%.0f, %.0f) +- %.0f uu, %d sites (%d failed) over %.3f km2 in %.1f s (%.0f ms a site): floating per km2 under 8 voxels %.2f, 8 to 64 %.2f, over 64 %.2f (%d sites hold any); live columns %.1f%%, mean amplitude %.0f uu -> %s"),
			*Config.GetName(), Centre.X, Centre.Y, Half, Results.Num(), Failed, AreaKm2, WallSeconds, SiteMs,
			Small * PerKm2, Medium * PerKm2, Large * PerKm2, SitesWithFloating, LiveShare * 100.0, MeanAmplitude, *Path);
	}
}

// Console: voxel.World.Relief.Survey [x y | pawn] [half] [tag]
static FAutoConsoleCommandWithWorldAndArgs GVoxelReliefSurveyCmd(
	TEXT("voxel.World.Relief.Survey"),
	TEXT("Floating rock over a window of a plane or island world (the terrain variety plan, T2a): voxel.World.Relief.Survey [x y | pawn] [half=200000] [tag]. ")
	TEXT("On a lattice of sites 20000 uu apart generates the 2 x 2 chunk columns at each site on the CPU, through the layers the relief reaches, with the world's own requests, ")
	TEXT("counts the solid pieces not joined to the volume's bottom or a side (under 8 voxels, 8 to 64, over 64) and the columns with a relief amplitude; ")
	TEXT("the numbers go to Saved/Relief/<configuration>_<tag>.json. A diagnostic: it holds the game thread while it runs."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Survey: no PIE/Game world found (start PIE first)"));
			return;
		}
		FVector2D Centre = FVector2D::ZeroVector;
		int32 Next = 0;
		if (Args.Num() >= 1 && Args[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			const APlayerController* PC = TargetWorld->GetFirstPlayerController();
			if (PC && PC->GetPawn())
			{
				Centre = FVector2D(PC->GetPawn()->GetActorLocation());
			}
			Next = 1;
		}
		else if (Args.Num() >= 2)
		{
			Centre = FVector2D(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]));
			Next = 2;
		}
		const double Half = Args.Num() > Next ? FMath::Max(VoxelReliefConsole::SiteSpacing, FCString::Atod(*Args[Next])) : 200000.0;
		const FString Tag = Args.Num() > Next + 1 ? Args[Next + 1] : TEXT("survey");
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelReliefConsole::Survey(*CM, Centre, Half, Tag);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
