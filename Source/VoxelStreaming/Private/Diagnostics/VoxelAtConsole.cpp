// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.VoxelAt: one voxel of every play world's resident chunks, its density, material, biome and flags, so the
// route's open rule (voxel.World.Caves.Route, FReader::WetOf) can be compared with what the game holds (G440, G443).
// It reads the chunk the streaming holds and generates nothing.
//
// voxel.World.CollisionAt: at one point, what the pawn's collision holds (a line trace on the pawn capsule's channel)
// against what the voxel readers read in the same column (the resident chunk's voxels, the chunk generated again, the
// route's open rule at its lattice), with the chunk's level of detail and collision state (G456).
// It reads the world only: it fills the cave entrance cells the generation requests read and counts those generation
// requests; no voxel, mesh or collision changes.

#include "VoxelChunkManager.h"
#include "VoxelCollisionManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelAtLine.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "Diagnostics/VoxelCaveRouteRules.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "IVoxelWorldMode.h"
#include "VoxelWorldConfiguration.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"

#if !UE_BUILD_SHIPPING

namespace VoxelAtConsole
{
	/**
	 * The line of the voxel nearest a position (the route's reader's rule: the lattice point from the world's origin, a
	 * voxel apart) as one world's chunk manager holds it: the chunk's voxel with its edits (UVoxelChunkManager::GetVoxelAt),
	 * where the chunk holds voxel data. Generates nothing.
	 * @param Manager The world's chunk manager
	 * @param Position The position asked, world units
	 * @return The line (BuildLine)
	 */
	FString ReadLine(const UVoxelChunkManager& Manager, const FVector& Position)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const double VoxelSize = Config.VoxelSize;
		const FVector Grid = (Position - Config.WorldOrigin) / VoxelSize;
		const FVector Nearest(FMath::RoundToDouble(Grid.X), FMath::RoundToDouble(Grid.Y), FMath::RoundToDouble(Grid.Z));
		// A quarter voxel into the nearest voxel's cell: the chunk's reads floor a position to the voxel at its cell's lower corner
		const FVector ReadAt = Config.WorldOrigin + (Nearest + FVector(0.25)) * VoxelSize;
		const FIntVector Chunk = Manager.WorldToChunkCoord(ReadAt);
		const bool bResident = Manager.HasChunkVoxelData(Chunk);
		return BuildLine(Position, Chunk, bResident, bResident ? Manager.GetChunkLODLevel(Chunk) : INDEX_NONE,
			bResident ? Manager.GetVoxelAt(ReadAt) : FVoxelData::Air());
	}
}

// Console: voxel.World.VoxelAt <x> <y> <z>
static FAutoConsoleCommandWithWorldAndArgs GVoxelWorldVoxelAtCmd(
	TEXT("voxel.World.VoxelAt"),
	TEXT("voxel.World.VoxelAt <x> <y> <z> (uu): for every chunk manager of the play world, one line [VoxelAt] pos=(x,y,z) chunk=(cx,cy,cz) lod=<n> resident=1 ")
	TEXT("density=<0..255> material=<n> biome=<n> water=0|1 cave=0|1 underground=0|1, the voxel nearest the position (the lattice from the world's origin, a ")
	TEXT("voxel apart, as voxel.World.Caves.Route reads it) as its chunk holds it, with the chunk's edits; resident=0 and nothing else where the chunk holds no ")
	TEXT("voxel data. Reads the resident chunk only: generates nothing."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.VoxelAt: no PIE/Game world found (start PIE first)"));
			return;
		}
		if (Args.Num() < 3 || !Args[0].IsNumeric() || !Args[1].IsNumeric() || !Args[2].IsNumeric())
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.VoxelAt: give <x> <y> <z> in world units"));
			return;
		}
		const FVector Position(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]), FCString::Atod(*Args[2]));
		bool bAny = false;
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				bAny = true;
				UE_LOG(LogVoxelStreaming, Log, TEXT("%s"), *VoxelAtConsole::ReadLine(*CM, Position));
			}
		}
		if (!bAny)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.VoxelAt: the play world has no voxel world"));
		}
	}));

namespace VoxelCollisionAtConsole
{
	/** A z, or "none" when there is none */
	FString ZText(const TOptional<double>& Z)
	{
		return Z.IsSet() ? FString::Printf(TEXT("%.1f"), Z.GetValue()) : FString(TEXT("none"));
	}

	/**
	 * The probe on one world: the trace, the resident column, the generated column, the route's cells, logged.
	 * @param Manager The world's chunk manager
	 * @param World The played world
	 * @param Point The point asked, world units
	 * @param UpUU How far over the point the span starts, uu
	 * @param DownUU How far under the point the span ends, uu
	 */
	void Probe(UVoxelChunkManager& Manager, UWorld& World, const FVector& Point, double UpUU, double DownUU)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const double VoxelSize = Config.VoxelSize;
		const double TopZ = Point.Z + UpUU;
		const double BottomZ = Point.Z - DownUU;

		// The trace as the pawn's movement sweeps: the capsule's object type as the channel, its responses, complex collision
		ECollisionChannel Channel = ECC_WorldStatic;
		FCollisionResponseParams Responses;
		FCollisionQueryParams Query(SCENE_QUERY_STAT(VoxelCollisionAt), true);
		FString ChannelSource = TEXT("default");
		const APlayerController* PC = World.GetFirstPlayerController();
		APawn* Pawn = PC ? PC->GetPawn() : nullptr;
		const UPrimitiveComponent* Capsule = Pawn ? Cast<UPrimitiveComponent>(Pawn->GetRootComponent()) : nullptr;
		if (Capsule)
		{
			Channel = Capsule->GetCollisionObjectType();
			Responses = FCollisionResponseParams(Capsule->GetCollisionResponseToChannels());
			Query.AddIgnoredActor(Pawn);
			ChannelSource = Capsule->GetName();
		}
		FHitResult Hit;
		const bool bHit = World.LineTraceSingleByChannel(Hit, FVector(Point.X, Point.Y, TopZ), FVector(Point.X, Point.Y, BottomZ), Channel, Query, Responses);
		TOptional<double> HitZ;
		FString HitName = TEXT("none");
		if (bHit)
		{
			HitZ = Hit.ImpactPoint.Z;
			const UPrimitiveComponent* Component = Hit.GetComponent();
			const AActor* Owner = Component ? Component->GetOwner() : nullptr;
			HitName = FString::Printf(TEXT("%s/%s"), Owner ? *Owner->GetName() : TEXT("none"), Component ? *Component->GetName() : TEXT("none"));
		}

		// The resident column: the voxel lattice column nearest the point (voxel.World.VoxelAt's rule), from the span's top
		// down. The floor is the first solid voxel (density >= VOXEL_SURFACE_THRESHOLD) under an open one, its surface the
		// threshold's crossing between the two (where the mesher puts it)
		const FVector Grid = (Point - Config.WorldOrigin) / VoxelSize;
		const double ColumnX = Config.WorldOrigin.X + FMath::RoundToDouble(Grid.X) * VoxelSize;
		const double ColumnY = Config.WorldOrigin.Y + FMath::RoundToDouble(Grid.Y) * VoxelSize;
		const int32 TopIndex = FMath::CeilToInt32((TopZ - Config.WorldOrigin.Z) / VoxelSize);
		const int32 BottomIndex = FMath::FloorToInt32((BottomZ - Config.WorldOrigin.Z) / VoxelSize);
		TOptional<double> FloorZ;
		TOptional<double> FloorVoxelZ;
		TOptional<double> GenFloorZ;
		bool bSeenOpen = false;
		bool bGenSeenOpen = false;
		int32 AboveDensity = 0;
		int32 GenAboveDensity = 0;
		FIntVector FloorChunk = Manager.WorldToChunkCoord(Point);
		VoxelCaveRouteConsole::FCheckChunks Generated(Manager, Config);
		TArray<FString> VoxelLines;
		for (int32 Index = TopIndex; Index >= BottomIndex; --Index)
		{
			const double Z = Config.WorldOrigin.Z + Index * VoxelSize;
			const FVector At(ColumnX, ColumnY, Z);
			FString Line = VoxelAtConsole::ReadLine(Manager, At);
			const FVector ReadAt = At + FVector(0.25 * VoxelSize);
			const FIntVector Chunk = Manager.WorldToChunkCoord(ReadAt);
			const bool bResident = Manager.HasChunkVoxelData(Chunk);
			if (bResident)
			{
				const int32 Density = Manager.GetVoxelAt(ReadAt).Density;
				const bool bSolid = Density >= VOXEL_SURFACE_THRESHOLD;
				if (bSolid && bSeenOpen && !FloorZ.IsSet())
				{
					const double T = (Density - VOXEL_SURFACE_THRESHOLD) / FMath::Max(1.0, static_cast<double>(Density - AboveDensity));
					FloorZ = Z + T * VoxelSize;
					FloorVoxelZ = Z;
					FloorChunk = Chunk;
				}
				bSeenOpen |= !bSolid;
				AboveDensity = Density;
			}
			// The same voxel in its chunk generated again from the streaming's own request (no edits)
			bool bGenSolid = false;
			if (Generated.TryIsSolidNear(At, bGenSolid))
			{
				const FVector G = (At - Config.WorldOrigin) / VoxelSize;
				const FIntVector V(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
				const int32 N = Config.ChunkSize;
				const FIntVector C(FMath::FloorToInt32(V.X / static_cast<double>(N)), FMath::FloorToInt32(V.Y / static_cast<double>(N)),
					FMath::FloorToInt32(V.Z / static_cast<double>(N)));
				const FIntVector L = V - C * N;
				const int32 GenDensity = Generated.Chunks.FindChecked(C)[L.X + L.Y * N + L.Z * N * N].Density;
				if (bGenSolid && bGenSeenOpen && !GenFloorZ.IsSet())
				{
					const double T = (GenDensity - VOXEL_SURFACE_THRESHOLD) / FMath::Max(1.0, static_cast<double>(GenDensity - GenAboveDensity));
					GenFloorZ = Z + T * VoxelSize;
				}
				bGenSeenOpen |= !bGenSolid;
				GenAboveDensity = GenDensity;
				Line += FString::Printf(TEXT(" gen_density=%d"), GenDensity);
			}
			else
			{
				Line += TEXT(" gen_density=none");
			}
			VoxelLines.Add(MoveTemp(Line));
		}

		// The route's open rule at its lattice of 0.25 m (the reference line's dry=2) in the column of cells nearest the
		// point: the first closed cell under an open one is the route's floor, its top the floor's z
		TOptional<double> RouteFloorZ;
		TOptional<double> RouteTopZ;
		FString RouteCells;
		if (const IVoxelWorldMode* WorldMode = Manager.GetWorldMode())
		{
			constexpr double RouteGrid = 25.0;
			const FBox Box(FVector(Point.X - 4.0 * VoxelSize, Point.Y - 4.0 * VoxelSize, BottomZ - 4.0 * VoxelSize),
				FVector(Point.X + 4.0 * VoxelSize, Point.Y + 4.0 * VoxelSize, TopZ + 4.0 * VoxelSize));
			VoxelCaveRouteConsole::FCheckChunks WetChunks(Manager, Config);
			VoxelCaveRouteConsole::FReader Reader(*WorldMode);
			VoxelCaveRouteConsole::GatherReader(Manager, *WorldMode, Box, RouteGrid, VoxelCaveRouteConsole::EWetRule::Open, WetChunks, Reader);
			const FIntVector Top = Reader.CellOf(FVector(Point.X, Point.Y, TopZ));
			const FIntVector Bottom = Reader.CellOf(FVector(Point.X, Point.Y, BottomZ));
			RouteTopZ = Reader.PositionOf(Top).Z;
			bool bRouteSeenOpen = false;
			for (FIntVector Cell = Top; Cell.Z >= Bottom.Z; --Cell.Z)
			{
				const bool bOpen = Reader.IsOpen(Cell);
				RouteCells.AppendChar(bOpen ? TEXT('o') : TEXT('#'));
				if (!bOpen && bRouteSeenOpen && !RouteFloorZ.IsSet())
				{
					RouteFloorZ = Reader.PositionOf(Cell).Z + 0.5 * RouteGrid;
				}
				bRouteSeenOpen |= bOpen;
			}
		}

		UVoxelCollisionManager* Collision = Manager.GetCollisionManager();
		const bool bResident = Manager.HasChunkVoxelData(FloorChunk);
		const FString Diff = HitZ.IsSet() && FloorZ.IsSet() ? FString::Printf(TEXT("%.1f"), HitZ.GetValue() - FloorZ.GetValue()) : FString(TEXT("none"));
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("[CollisionAt] at=(%.1f, %.1f, %.1f) trace_hit_z=%s hit=%s reader_floor_z=%s diff_uu=%s chunk=(%d, %d, %d) lod=%d has_collision=%d resident=%d collision_lod=%d up_to_date=%d"),
			Point.X, Point.Y, Point.Z, *ZText(HitZ), *HitName, *ZText(FloorZ), *Diff, FloorChunk.X, FloorChunk.Y, FloorChunk.Z,
			bResident ? Manager.GetChunkLODLevel(FloorChunk) : INDEX_NONE, Collision && Collision->HasCollision(FloorChunk) ? 1 : 0, bResident ? 1 : 0,
			Collision ? Collision->GetCollisionLODLevel() : INDEX_NONE, Collision && Collision->IsCollisionUpToDate(FloorChunk) ? 1 : 0);
		const FIntVector HitChunk = bHit ? Manager.WorldToChunkCoord(Hit.ImpactPoint - FVector(0.0, 0.0, 1.0)) : FloorChunk;
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("[CollisionAt.Detail] channel=%d from=%s span=(%.1f..%.1f) column=(%.1f, %.1f) floor_voxel_z=%s gen_floor_z=%s route_floor_z=%s hit_chunk=(%d, %d, %d) hit_chunk_lod=%d hit_chunk_collision=%d hit_normal_z=%s threshold=%d"),
			static_cast<int32>(Channel), *ChannelSource, TopZ, BottomZ, ColumnX, ColumnY, *ZText(FloorVoxelZ), *ZText(GenFloorZ), *ZText(RouteFloorZ),
			HitChunk.X, HitChunk.Y, HitChunk.Z, Manager.HasChunkVoxelData(HitChunk) ? Manager.GetChunkLODLevel(HitChunk) : INDEX_NONE,
			Collision && Collision->HasCollision(HitChunk) ? 1 : 0, bHit ? *FString::Printf(TEXT("%.3f"), Hit.ImpactNormal.Z) : TEXT("none"),
			static_cast<int32>(VOXEL_SURFACE_THRESHOLD));
		// The pawn's own shape swept down the span, its bottom from the span's top to its foot: where the capsule comes to
		// rest over the point (a capsule stands on what lies within its radius, which the line under its centre does not see)
		if (Capsule)
		{
			const FCollisionShape Shape = Capsule->GetCollisionShape();
			const double Half = Shape.IsCapsule() ? Shape.GetCapsuleHalfHeight() : Shape.GetExtent().Z;
			FHitResult Sweep;
			const bool bSwept = World.SweepSingleByChannel(Sweep, FVector(Point.X, Point.Y, TopZ + Half), FVector(Point.X, Point.Y, BottomZ + Half),
				FQuat::Identity, Channel, Shape, Query, Responses);
			UE_LOG(LogVoxelStreaming, Log,
				TEXT("[CollisionAt.Sweep] shape=capsule r=%.1f half=%.1f hit=%d start_penetrating=%d feet_z=%s impact=(%s) impact_normal_z=%s impact_offset_uu=%s"),
				Shape.IsCapsule() ? Shape.GetCapsuleRadius() : 0.0f, Half, bSwept ? 1 : 0, bSwept && Sweep.bStartPenetrating ? 1 : 0,
				bSwept ? *FString::Printf(TEXT("%.1f"), Sweep.Location.Z - Half) : TEXT("none"),
				bSwept ? *FString::Printf(TEXT("%.1f, %.1f, %.1f"), Sweep.ImpactPoint.X, Sweep.ImpactPoint.Y, Sweep.ImpactPoint.Z) : TEXT("none"),
				bSwept ? *FString::Printf(TEXT("%.3f"), Sweep.ImpactNormal.Z) : TEXT("none"),
				bSwept ? *FString::Printf(TEXT("%.1f"), FVector2D(Sweep.ImpactPoint.X - Point.X, Sweep.ImpactPoint.Y - Point.Y).Size()) : TEXT("none"));
		}
		UE_LOG(LogVoxelStreaming, Log, TEXT("[CollisionAt.Route] grid=25 from_z=%s cells=%s (o open, # closed, top down)"),
			*ZText(RouteTopZ), *RouteCells);
		for (const FString& Line : VoxelLines)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("%s"), *Line);
		}
	}
}

// Console: voxel.World.CollisionAt <x> <y> <z> [down=10] [up=2]
static FAutoConsoleCommandWithWorldAndArgs GVoxelWorldCollisionAtCmd(
	TEXT("voxel.World.CollisionAt"),
	TEXT("voxel.World.CollisionAt <x> <y> <z> [down=10] [up=2] (uu; down and up in m): a line trace in the play world on the channel the player pawn's ")
	TEXT("capsule is (ECC_WorldStatic with no pawn), complex collision, from up m over the point to down m under it, against the voxel readers' column over ")
	TEXT("the same span. One line [CollisionAt] at=(x, y, z) trace_hit_z=<z|none> hit=<owner/component> reader_floor_z=<z|none> diff_uu=<n> ")
	TEXT("chunk=(x, y, z) lod=<n> has_collision=0|1 resident=0|1 collision_lod=<n> up_to_date=0|1 (the reader's floor: the resident chunk's first solid ")
	TEXT("voxel under an open one, from the top, at the threshold's crossing; the chunk the one holding it); a line [CollisionAt.Detail] (the generated ")
	TEXT("chunk's floor, the route's floor at 0.25 m with dry=2, the hit's chunk); with a pawn, a line [CollisionAt.Sweep] (its capsule swept down the span: ")
	TEXT("where its feet come to rest, the impact and how far from the point it lies); a line [CollisionAt.Route] (the route's cells, top down); and each voxel ")
	TEXT("of the column as voxel.World.VoxelAt lists it with gen_density=, the voxel generated again. The resident and generated columns are the nearest ")
	TEXT("column of the voxel lattice (75 uu), up to 37 uu off the point in X and Y, so diff_uu on a slope holds the slope over that offset. It fills the cave entrance cells the generation requests ")
	TEXT("read and counts those generation requests; no voxel, mesh or collision changes."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CollisionAt: no PIE/Game world found (start PIE first)"));
			return;
		}
		if (Args.Num() < 3 || !Args[0].IsNumeric() || !Args[1].IsNumeric() || !Args[2].IsNumeric())
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CollisionAt: give <x> <y> <z> in world units, then down=<m> up=<m>"));
			return;
		}
		double DownM = 10.0;
		double UpM = 2.0;
		for (int32 Index = 3; Index < Args.Num(); ++Index)
		{
			FString Key, Value;
			if (!Args[Index].Split(TEXT("="), &Key, &Value) || !Value.IsNumeric() || FCString::Atod(*Value) < 0.0 || (Key != TEXT("down") && Key != TEXT("up")))
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CollisionAt: '%s' is not down=<m> or up=<m> (m, 0 or more); nothing run"), *Args[Index]);
				return;
			}
			(Key == TEXT("down") ? DownM : UpM) = FCString::Atod(*Value);
		}
		const FVector Position(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]), FCString::Atod(*Args[2]));
		bool bAny = false;
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				bAny = true;
				VoxelCollisionAtConsole::Probe(*CM, *TargetWorld, Position, 100.0 * UpM, 100.0 * DownM);
			}
		}
		if (!bAny)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CollisionAt: the play world has no voxel world"));
		}
	}));

#endif // !UE_BUILD_SHIPPING
