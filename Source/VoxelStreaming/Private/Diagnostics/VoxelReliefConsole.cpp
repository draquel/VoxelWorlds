// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Relief.Survey: floating rock over a window of a play world with the 3D relief (the terrain variety plan, T2a):
// the relief's noise can leave a piece of rock in the air, and a count of them per square kilometre is how a setting is chosen.
// voxel.Relief.ReadersOnHeight: the measurement switch that puts the generated rung's readers back on the height (T2b).

#include "VoxelChunkManager.h"
#include "VoxelChunkManagerPrivate.h"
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

// The generated rung's readers on a relief world (GetGeneratedSurfacePoint and the relief-top samples) answer with the
// relief's top (the made top on a block world, D435); at 1 they answer with the height, as before the relief was read, so
// a cost or a behaviour can be measured before and after in one editor by alternating it. Read through
// UVoxelChunkManager::HasGeneratedRelief, and by a block world's far field (FVoxelFarFieldSurface::GetFarFieldRelief), on
// any thread.
TAutoConsoleVariable<int32> CVarReliefReadersOnHeight(
	TEXT("voxel.Relief.ReadersOnHeight"),
	0,
	TEXT("A measurement switch for worlds with the 3D relief (the terrain variety plan, T2b): 1 = the generated rung's readers ")
	TEXT("(GetGeneratedSurfacePoint, the relief-top samples: spawn, standing things on the ground) answer with the generated height, ")
	TEXT("as before the relief was read, and a block world's far field and map draw the height; 0 (default) = with the relief's top. For alternating before-and-after measurements in ")
	TEXT("one editor: set it in every run (it persists across PIE). The voxels and the readers of the voxels do not change. ")
	TEXT("A change rebuilds nothing already placed: spawned things, trees, navigation tiles, far field patches, map tiles and other caches keep what they read. ")
	TEXT("Every process of a session (the server and each client) must hold the same value. Not in Shipping."),
	ECVF_Default);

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

	/** One floating component, as the survey records it (the JSON keeps every one, so a count can be checked at its position) */
	struct FComponentRecord
	{
		/** The voxel count */
		int32 Voxels = 0;
		/** The mean of its voxels' positions (world uu) */
		FVector Position = FVector::ZeroVector;
		/** The least and the greatest depth of its voxels under their own column's height, in voxels (negative: above the height) */
		float MinDepth = 0.0f;
		float MaxDepth = 0.0f;
		/** The deepest the relief reaches in its columns, in voxels, for reading the depths against */
		float ReachVoxels = 0.0f;
		/** A voxel lies in a chunk whose request carries water bodies */
		bool bBodyChunk = false;
		/** A voxel lies under the request's water level */
		bool bUnderSea = false;
		/** A voxel is in the volume's top layer */
		bool bTouchesTop = false;
		/** At least one voxel is at or above (its column's height - its column's reach below - 1 voxel): floating in the open, else in a cave */
		bool bOpen = false;
	};

	/** What one site found */
	struct FSiteResult
	{
		FVector2D Centre = FVector2D::ZeroVector;
		/** Floating in the open, by size: under 8 voxels, 8 to 64, over 64 */
		int32 Small = 0;
		int32 Medium = 0;
		int32 Large = 0;
		/** Floating wholly deeper than the relief reaches (rock left in caves), not in the classes */
		int32 InCaves = 0;
		TArray<FComponentRecord> Components;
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
		/** The first chunk column's coordinates */
		int32 FirstX = 0;
		int32 FirstY = 0;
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
	 * @param bLegacy The first survey's volume: no margin under the reach
	 * @return The site's plan
	 */
	FSitePlan PlanSite(const UVoxelChunkManager& CM, const UVoxelWorldConfiguration& Config, const IVoxelWorldMode& Mode, const FVector2D& Centre, bool bLegacy)
	{
		FSitePlan Plan;
		Plan.Centre = Centre;
		const double ChunkWorld = static_cast<double>(Config.ChunkSize) * Config.VoxelSize;
		// The site's chunk columns: the 2 x 2 around its centre, which is a chunk corner (the corner k lies between chunks k - 1 and k)
		const int32 FirstX = FMath::RoundToInt32((Centre.X - Config.WorldOrigin.X) / ChunkWorld) - SiteChunks / 2;
		const int32 FirstY = FMath::RoundToInt32((Centre.Y - Config.WorldOrigin.Y) / ChunkWorld) - SiteChunks / 2;
		Plan.FirstX = FirstX;
		Plan.FirstY = FirstY;
		float ReachBelow = 0.0f;
		float ReachAbove = 0.0f;
		Mode.GetReliefReach(ReachBelow, ReachAbove);
		// The volume's bottom is 2 voxels under every column's (height - reach below), so the ground is joined to it
		// (the legacy count stopped at the reach alone)
		const double BottomMargin = bLegacy ? 0.0 : 2.0 * Config.VoxelSize;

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
		Plan.MinZ = FMath::FloorToInt32((Low - ReachBelow - BottomMargin - Config.WorldOrigin.Z) / ChunkWorld);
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
	 * amplitudes of its columns. A solid voxel deeper than (its column's height - its column's reach below - 16 voxels) is
	 * anchored: ground known to be joined to the world's depth, so caves cannot cut it off (not in the legacy count, which
	 * has only the bottom layer and the sides). A floating component with a voxel at or above (its column's height - its
	 * column's reach below - 1 voxel) floats in the open; a component wholly deeper is rock left in a cave.
	 * @param Generator An initialised CPU generator
	 * @param Mode The world mode (the amplitudes' columns)
	 * @param Plan The site's plan
	 * @param bLegacy No anchors
	 * @return The site's result
	 */
	FSiteResult SurveySite(FVoxelCPUNoiseGenerator& Generator, const IVoxelWorldMode& Mode, const FSitePlan& Plan, bool bLegacy)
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
		const float VoxelSize = Plan.Requests[0].VoxelSize;
		const FVector Origin = Plan.Requests[0].WorldOrigin;
		const FIntVector Size(SiteChunks * N, SiteChunks * N, Layers * N);
		// The columns' heights and reach below, from the chunks of the layer holding the mean height (also the amplitudes)
		TArray<float> ColumnHeight;
		TArray<float> ColumnReach;
		ColumnHeight.SetNumZeroed(Size.X * Size.Y);
		ColumnReach.SetNumZeroed(Size.X * Size.Y);
		for (int32 CY = 0; CY < SiteChunks; ++CY)
		{
			for (int32 CX = 0; CX < SiteChunks; ++CX)
			{
				const FVoxelNoiseGenerationRequest& Request = Plan.Requests[(CY * SiteChunks + CX) * Layers + (Plan.AmplitudeLayer - Plan.MinZ)];
				const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
				FVoxelColumnHeights Columns;
				FVoxelColumnHeights::Build(Request, Mode, Snapshot, Columns);
				const bool bAmplitudes = Columns.ReliefAmplitudes.Num() == N * N;
				for (int32 Y = 0; Y < N; ++Y)
				{
					for (int32 X = 0; X < N; ++X)
					{
						const int32 Local = X + Y * N;
						const float Amplitude = bAmplitudes ? Columns.ReliefAmplitudes[Local] : 0.0f;
						const int32 Column = (CX * N + X) + (CY * N + Y) * Size.X;
						ColumnHeight[Column] = Columns.Heights[Local];
						ColumnReach[Column] = bAmplitudes ? FVoxelRelief3D::Reach(Request.Relief3D, Amplitude) : 0.0f;
						++Result.Columns;
						if (Amplitude > 0.0f)
						{
							++Result.LiveColumns;
							Result.AmplitudeSum += Amplitude;
						}
					}
				}
			}
		}

		const int64 Total = static_cast<int64>(Size.X) * Size.Y * Size.Z;
		TArray<uint8> Solid;
		TArray<uint8> Anchored;
		Solid.SetNumZeroed(static_cast<int32>(Total));
		if (!bLegacy)
		{
			Anchored.SetNumZeroed(static_cast<int32>(Total));
		}
		const auto VoxelZ = [&](int32 Z) { return Origin.Z + (static_cast<double>(Plan.MinZ) * N + Z) * VoxelSize; };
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
						const double WorldZ = VoxelZ(Layer * N + Z);
						for (int32 Y = 0; Y < N; ++Y)
						{
							const int32 Row = (CX * N) + (CY * N + Y) * Size.X + (Layer * N + Z) * Size.X * Size.Y;
							for (int32 X = 0; X < N; ++X)
							{
								const bool bSolid = Voxels[X + Y * N + Z * N * N].IsSolid();
								Solid[Row + X] = bSolid ? 1 : 0;
								if (bSolid && !bLegacy)
								{
									const int32 Column = (CX * N + X) + (CY * N + Y) * Size.X;
									Anchored[Row + X] = WorldZ < ColumnHeight[Column] - ColumnReach[Column] - 16.0f * VoxelSize ? 1 : 0;
								}
							}
						}
					}
				}
			}
		}
		TArray<TArray<int32>> Components;
		FVoxelRelief3D::FindFloatingComponents(Solid, Size, Anchored, Components);
		const int32 LayerSize = Size.X * Size.Y;
		for (const TArray<int32>& Component : Components)
		{
			FComponentRecord Record;
			Record.Voxels = Component.Num();
			Record.MinDepth = TNumericLimits<float>::Max();
			Record.MaxDepth = TNumericLimits<float>::Lowest();
			FVector Sum = FVector::ZeroVector;
			for (const int32 Index : Component)
			{
				const int32 Z = Index / LayerSize;
				const int32 X = (Index % LayerSize) % Size.X;
				const int32 Y = (Index % LayerSize) / Size.X;
				const int32 Column = X + Y * Size.X;
				const double WorldZ = VoxelZ(Z);
				Sum += FVector(Origin.X + (static_cast<double>(Plan.FirstX) * N + X) * VoxelSize,
					Origin.Y + (static_cast<double>(Plan.FirstY) * N + Y) * VoxelSize, WorldZ);
				const float Depth = static_cast<float>((ColumnHeight[Column] - WorldZ) / VoxelSize);
				const float ReachVoxels = ColumnReach[Column] / VoxelSize;
				Record.MinDepth = FMath::Min(Record.MinDepth, Depth);
				Record.MaxDepth = FMath::Max(Record.MaxDepth, Depth);
				Record.ReachVoxels = FMath::Max(Record.ReachVoxels, ReachVoxels);
				Record.bOpen |= Depth <= ReachVoxels + 1.0f;
				Record.bTouchesTop |= Z == Size.Z - 1;
				const FVoxelNoiseGenerationRequest& Request = Plan.Requests[((Y / N) * SiteChunks + (X / N)) * Layers + (Z / N)];
				Record.bBodyChunk |= Request.WaterBodies.IsValid();
				Record.bUnderSea |= Request.bEnableWaterLevel && WorldZ < Request.WaterLevel;
			}
			Record.Position = Sum / Component.Num();
			if (Record.bOpen)
			{
				(Record.Voxels < SmallMax ? Result.Small : Record.Voxels <= MediumMax ? Result.Medium : Result.Large) += 1;
			}
			else
			{
				++Result.InCaves;
			}
			Result.Components.Add(Record);
		}
		return Result;
	}

	/** Surveys a window of a world; logged and written to Saved/Relief/<configuration>_<tag>.json */
	void Survey(const UVoxelChunkManager& CM, const FVector2D& Centre, double Half, const FString& Tag, bool bLegacy)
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
				Plans.Add(PlanSite(CM, Config, *Mode, Centres[First + Index], bLegacy));
			}
			TArray<FSiteResult> Batch;
			Batch.SetNum(Count);
			ParallelFor(Count, [&](int32 Index) { Batch[Index] = SurveySite(Generator, *Mode, Plans[Index], bLegacy); });
			Results.Append(Batch);
		}
		Generator.Shutdown();
		const double WallSeconds = FPlatformTime::Seconds() - T0;

		int32 Failed = 0;
		int32 Small = 0, Medium = 0, Large = 0, InCaves = 0;
		int64 Columns = 0, Live = 0;
		double AmplitudeSum = 0.0;
		int32 SitesWithFloating = 0;
		for (const FSiteResult& Site : Results)
		{
			Failed += Site.bGenerated ? 0 : 1;
			Small += Site.Small;
			Medium += Site.Medium;
			Large += Site.Large;
			InCaves += Site.InCaves;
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
		// Every floating component (open or in a cave), so a count can be checked by going to a piece
		FString ComponentJson;
		for (const FSiteResult& Site : Results)
		{
			for (const FComponentRecord& C : Site.Components)
			{
				ComponentJson += FString::Printf(TEXT("%s  {\"voxels\": %d, \"open\": %s, \"x\": %.0f, \"y\": %.0f, \"z\": %.0f, \"min_depth\": %.1f, \"max_depth\": %.1f, \"reach_voxels\": %.1f, \"body_chunk\": %s, \"under_sea\": %s, \"touches_top\": %s}"),
					ComponentJson.IsEmpty() ? TEXT("") : TEXT(",\n"), C.Voxels, C.bOpen ? TEXT("true") : TEXT("false"), C.Position.X, C.Position.Y, C.Position.Z,
					C.MinDepth, C.MaxDepth, C.ReachVoxels, C.bBodyChunk ? TEXT("true") : TEXT("false"), C.bUnderSea ? TEXT("true") : TEXT("false"), C.bTouchesTop ? TEXT("true") : TEXT("false"));
			}
		}
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"legacy\": %s, \"centre\": [%.0f, %.0f], \"half\": %.0f, \"site_spacing\": %.0f, \"site_chunks\": %d,\n")
			TEXT(" \"relief\": {\"enabled\": %s, \"amplitude\": %.1f, \"frequency\": %g, \"bias\": %.3f, \"above_height_pull\": %.3f, \"region_mask\": %s, \"slope_weight\": %s},\n")
			TEXT(" \"sites\": %d, \"failed_sites\": %d, \"area_km2\": %.4f, \"wall_ms\": %.0f, \"ms_per_site\": %.1f,\n")
			TEXT(" \"floating_in_the_open\": {\"small_under_8\": %d, \"medium_8_to_64\": %d, \"large_over_64\": %d, \"sites_with_floating\": %d, \"in_caves\": %d},\n")
			TEXT(" \"floating_in_the_open_per_km2\": {\"small_under_8\": %.3f, \"medium_8_to_64\": %.3f, \"large_over_64\": %.3f, \"in_caves\": %.3f},\n")
			TEXT(" \"columns\": %lld, \"live_columns\": %lld, \"live_share\": %.4f, \"mean_amplitude_live\": %.1f, \"mean_amplitude_all\": %.1f,\n")
			TEXT(" \"site_results\": [\n%s\n ],\n \"components\": [\n%s\n ]\n}\n"),
			*Config.GetName(), *Tag, bLegacy ? TEXT("true") : TEXT("false"), Centre.X, Centre.Y, Half, SiteSpacing, SiteChunks,
			Relief ? TEXT("true") : TEXT("false"), Relief ? Relief->Amplitude : 0.0f, Relief ? Relief->Frequency : 0.0f, Relief ? Relief->Bias : 0.0f,
			Relief ? Relief->AboveHeightPull : 0.0f, Relief && Relief->bRegionMask ? TEXT("true") : TEXT("false"), Relief && Relief->bSlopeWeight ? TEXT("true") : TEXT("false"),
			Results.Num(), Failed, AreaKm2, WallSeconds * 1.0e3, SiteMs,
			Small, Medium, Large, SitesWithFloating, InCaves,
			Small * PerKm2, Medium * PerKm2, Large * PerKm2, InCaves * PerKm2,
			Columns, Live, LiveShare, MeanAmplitude, MeanAmplitudeAll, *SiteJson, *ComponentJson);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Relief");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Tag);
		FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Relief.Survey [%s]: (%.0f, %.0f) +- %.0f uu, %d sites (%d failed) over %.3f km2 in %.1f s (%.0f ms a site): floating in the open per km2 under 8 voxels %.2f, 8 to 64 %.2f, over 64 %.2f (%d sites hold any), in caves %.2f; live columns %.1f%%, mean amplitude %.0f uu -> %s"),
			*Config.GetName(), Centre.X, Centre.Y, Half, Results.Num(), Failed, AreaKm2, WallSeconds, SiteMs,
			Small * PerKm2, Medium * PerKm2, Large * PerKm2, SitesWithFloating, InCaves * PerKm2, LiveShare * 100.0, MeanAmplitude, *Path);
	}
}

// Console: voxel.World.Relief.Survey [x y | pawn] [half] [tag]
static FAutoConsoleCommandWithWorldAndArgs GVoxelReliefSurveyCmd(
	TEXT("voxel.World.Relief.Survey"),
	TEXT("Floating rock over a window of a plane or island world (the terrain variety plan, T2a): voxel.World.Relief.Survey [x y | pawn] [half=200000] [tag] [legacy]. ")
	TEXT("On a lattice of sites 20000 uu apart generates the 2 x 2 chunk columns at each site on the CPU, through the layers the relief reaches, with the world's own requests, ")
	TEXT("counts the solid pieces not joined to the volume's bottom, a side or ground deeper than the relief reaches, floating in the open (under 8 voxels, 8 to 64, over 64) and in caves, and the columns with a relief amplitude; ")
	TEXT("legacy: the first survey's volume and rule (the bottom layer and the sides alone); ")
	TEXT("the numbers go to Saved/Relief/<configuration>_<tag>.json. A diagnostic: it holds the game thread while it runs."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& AllArgs, UWorld* World)
	{
		TArray<FString> Args = AllArgs;
		const bool bLegacy = Args.RemoveAll([](const FString& Arg) { return Arg.Equals(TEXT("legacy"), ESearchCase::IgnoreCase); }) > 0;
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
				VoxelReliefConsole::Survey(*CM, Centre, Half, Tag, bLegacy);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
