// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/PrimitiveComponent.h"
#include "ChunkRenderData.h"
#include "VoxelVertex.h"
#include "VoxelCoreTypes.h"
#include "VoxelFadeScheduler.h"
#include "VoxelChunkMeshCards.h"
#include "Materials/MaterialRelevance.h"
#include <atomic>
#include "VoxelRegionComponent.generated.h"

class FVoxelSceneProxy;
class FVoxelChunkSceneProxy;
struct FPrimitiveSceneInfoData;
class FVoxelChunkMesh;
class FVoxelChunkPrimitiveInterface;
class IPrimitiveComponent;
struct FPrimitiveSceneDesc;
struct FVoxelChunkDrawInfo;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UVoxelMaterialAtlas;
class UTexture2D;

/**
 * Primitive component for rendering voxel worlds.
 *
 * Creates and manages an FVoxelSceneProxy for GPU-driven rendering.
 * Handles game thread to render thread communication for chunk updates.
 *
 * Thread Safety: All public methods must be called from game thread
 *
 * @see FVoxelSceneProxy
 * @see FVoxelMeshRenderer
 * @see Documentation/RENDERING_SYSTEM.md
 */
UCLASS(ClassGroup = (Voxel), meta = (BlueprintSpawnableComponent))
class VOXELRENDERING_API UVoxelRegionComponent : public UPrimitiveComponent
{
	GENERATED_BODY()

public:
	UVoxelRegionComponent(const FObjectInitializer& ObjectInitializer);
	virtual ~UVoxelRegionComponent();

	// ==================== UPrimitiveComponent Interface ====================

	virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
	virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	virtual void OnRegister() override;
	virtual void OnUnregister() override;

	virtual UMaterialInterface* GetMaterial(int32 ElementIndex) const override;
	virtual void SetMaterial(int32 ElementIndex, UMaterialInterface* Material) override;
	virtual int32 GetNumMaterials() const override { return 1; }

	/**
	 * The terrain, water and fade materials: what the engine's material and shader updates look for (the base returns
	 * none). The chunk primitives (G116) report the same, and cached draw commands depend on it.
	 *
	 * @param OutMaterials       Receives the materials
	 * @param bGetDebugMaterials Unused
	 */
	virtual void GetUsedMaterials(TArray<UMaterialInterface*>& OutMaterials, bool bGetDebugMaterials = false) const override;

	/**
	 * The terrain, fade and water materials' pipeline states as the chunk meshes draw them (the engine's local vertex
	 * factory over the voxel vertices), at high priority, for the engine's PSO precaching: without them a cooked game
	 * created each state at the first draw that needed it (G346). PrecachePSOs runs at registration and when a material
	 * changes; the origin region's component registers at the world's start, before its first chunk.
	 *
	 * @param BasePrecachePSOParams The component's parameters (shadow casting, mobility, passes)
	 * @param OutParams             Receives one entry per material
	 */
	virtual void CollectPSOPrecacheData(const FPSOPrecacheParams& BasePrecachePSOParams, FMaterialInterfacePSOPrecacheParamsList& OutParams) override;

	// ==================== Chunk Management ====================

	/**
	 * Update chunk from CPU vertex/index data: the mesh goes straight to the render thread.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param Vertices CPU vertex array (will be moved)
	 * @param Indices CPU index array (will be moved)
	 * @param LODLevel LOD level of the mesh
	 * @param LocalBounds Local bounds of the mesh
	 * @param PrebuiltCards The Lumen cards its mesh worker fitted (G116, PrebuildVoxelChunkMeshCards); null = fit them here
	 */
	void UpdateChunkBuffersFromCPUData(
		const FIntVector& ChunkCoord,
		TArray<FVoxelVertex>&& Vertices,
		TArray<uint32>&& Indices,
		int32 LODLevel,
		const FBox& LocalBounds,
		const TSharedPtr<const FVoxelPrebuiltChunkMeshCards, ESPMode::ThreadSafe>& PrebuiltCards = nullptr);

	/**
	 * Remove a chunk.
	 * Enqueues removal to render thread.
	 *
	 * @param ChunkCoord Chunk coordinate to remove
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel")
	void RemoveChunk(const FIntVector& ChunkCoord);

	/**
	 * Clear all chunks.
	 * Enqueues clear to render thread.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel")
	void ClearAllChunks();

	/**
	 * Flush all pending chunk operations as a single batched render command.
	 * Called once per frame to consolidate multiple add/remove operations.
	 */
	void FlushPendingOperations();

	// ==================== Mesh-Swap Crossfade ====================
	// Softens every chunk mesh swap (LOD flips AND correction remeshes) by drawing the old
	// and new mesh together for a short dithered crossfade, mesher-agnostic. Controlled by
	// cvars voxel.MeshFade (kill-switch) and voxel.MeshFade.Duration.

	/**
	 * Set the masked fade material used for crossfade draws.
	 * The material must be a Masked-blend variant of the terrain material with scalar
	 * parameters "FadeAlpha" (dither threshold) and "FadeInvert" (0 = dither in, 1 = dither
	 * out) driving OpacityMask via DitherTemporalAA.
	 *
	 * If never called, the component finds it when SetMaterial runs: the world's fade material
	 * (SetWorldFadeMaterial) if it has one, else the base material's companion by name, "<Path>/M_Foo"
	 * looks for "<Path>/M_Foo_Fade" (GetDerivedFadeMaterialPath). No fade material = instant swaps.
	 * A name alone is no reference a cook follows: AVoxelWorldActor records the companion as its
	 * FadeMaterial when its level is cooked, so a packaged game has it (G342).
	 *
	 * @param InFadeMaterial Masked fade material, or nullptr to disable crossfading
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|LOD")
	void SetFadeMaterial(UMaterialInterface* InFadeMaterial);

	/** Get the active fade material (explicit or auto-derived), null if crossfade unavailable */
	UFUNCTION(BlueprintPure, Category = "Voxel|LOD")
	UMaterialInterface* GetFadeMaterial() const { return FadeMaterial; }

	/**
	 * The world's fade material (AVoxelWorldActor::FadeMaterial; the renderer sets it before registration). It comes
	 * before the companion found by name, and a cooked world names it this way (G342). Ignored after an explicit
	 * SetFadeMaterial. A path that does not load logs a warning and the name-derived companion is used.
	 *
	 * @param InFadeMaterial The world's fade material, or a null path for the companion by name
	 */
	void SetWorldFadeMaterial(const FSoftObjectPath& InFadeMaterial);

	/**
	 * The fade companion of a terrain material by name: its base material's (the parents of instances walked)
	 * "<Package>_Fade.<Name>_Fade". Null for an engine material or none. Says nothing of whether the asset exists.
	 *
	 * @param Material The terrain material (an instance or a base material)
	 * @return The companion's path, or a null path
	 */
	static FSoftObjectPath GetDerivedFadeMaterialPath(const UMaterialInterface* Material);

	// ==================== Water Tile Management ====================

	/**
	 * Set water material and forward to render thread.
	 *
	 * @param InMaterial Water material (typically translucent or Single Layer Water), or nullptr to disable
	 */
	void SetWaterMaterial(UMaterialInterface* InMaterial);

	/**
	 * Update water tile from CPU vertex data. Enqueues render command.
	 *
	 * @param TileCoord 2D tile coordinate (XY chunk column)
	 * @param Vertices CPU vertex array (will be moved)
	 * @param Indices CPU index array (will be moved)
	 * @param TileWorldPosition World position of tile origin
	 */
	void UpdateWaterTileFromCPUData(
		const FIntVector2& TileCoord,
		TArray<FVoxelVertex>&& Vertices,
		TArray<uint32>&& Indices,
		const FVector& TileWorldPosition);

	/**
	 * Remove a water tile. Enqueues render command.
	 *
	 * @param TileCoord 2D tile coordinate to remove
	 */
	void RemoveWaterTile(const FIntVector2& TileCoord);

	/**
	 * Clear all water tiles. Enqueues render command.
	 */
	void ClearAllWaterTiles();

	// ==================== Seam Meshes ====================

	/**
	 * Update a single-owner face-seam mesh from CPU vertex data. Enqueues render command.
	 * Positions are owner-local; the proxy applies OwnerWorldPosition.
	 *
	 * @param OwnerChunkCoord Owning (min-coordinate) chunk
	 * @param Axis Face axis: 0 = +X, 1 = +Y, 2 = +Z
	 * @param LODLevel Shared LOD the seam was meshed at
	 * @param Vertices CPU vertex array (will be moved)
	 * @param Indices CPU index array (will be moved)
	 * @param OwnerWorldPosition World position of the owner chunk's origin
	 * @param bCrossfade Crossfade from the bucket it replaces (R24). Also fades a NEW bucket in from
	 *        nothing: when its owner is held by a transition (it stays hidden until the release), or
	 *        when the owner lies beyond voxel.MeshFade.AppearMinDistance (R24 P3).
	 * @param PrebuiltCards The Lumen cards its seams' workers fitted (G116, MergeVoxelPrebuiltChunkMeshCards); null = fit them here
	 * @param PreparedLocalBounds The vertices' owner-local box as the seam workers made it with them (F1, the union of the
	 *        slots' boxes: the same bytes as a pass over the vertices); null = the box from a pass over the vertices here.
	 *        Read by the chunk primitives only: the older region-proxy mode (no chunk primitives) ignores it
	 */
	void UpdateSeamMeshFromCPUData(
		const FIntVector& OwnerChunkCoord,
		uint8 Axis,
		int32 LODLevel,
		TArray<FVoxelVertex>&& Vertices,
		TArray<uint32>&& Indices,
		const FVector& OwnerWorldPosition,
		bool bCrossfade = false,
		const TSharedPtr<const FVoxelPrebuiltChunkMeshCards, ESPMode::ThreadSafe>& PrebuiltCards = nullptr,
		const FBox* PreparedLocalBounds = nullptr);

	/**
	 * Remove one seam bucket. Enqueues render command.
	 * @param bFadeOut Dither the bucket out instead of dropping it (an empty rebuild during a fade-enabled swap).
	 */
	void RemoveSeamMesh(const FIntVector& OwnerChunkCoord, uint8 Axis, bool bFadeOut = false);

	/** Clear all seam meshes. Enqueues render command. */
	void ClearAllSeamMeshes();

	/** Owners with at least one seam bucket, from the game-thread mirror of the proxy's seam map. */
	void GetSeamMeshOwners(TArray<FIntVector>& OutOwners) const;

	/**
	 * Report (once) that a recreated scene proxy dropped the geometry the old one held. The proxy keeps no
	 * copy of chunk meshes, seam buckets or water tiles, so the owner has to send them again. Game thread.
	 *
	 * @param OutChunks Receives the chunks that had a mesh (reset first)
	 * @return True if a proxy was recreated with geometry in it since the last call
	 */
	bool ConsumeLostRenderData(TArray<FIntVector>& OutChunks);

	/**
	 * Whether this component draws, or is about to draw, anything: chunk meshes, seam buckets, water tiles, active fades
	 * or queued chunk operations. On a planet the renderer keeps one component per render region (spherical Phase 6,
	 * WM-BP7) and retires a region's component once this is false.
	 *
	 * @return True while the component holds render content
	 */
	bool HasRenderContent() const;

	// ==================== Coordinated LOD Transitions (R24) ====================

	/**
	 * Hold a chunk interior's crossfade at alpha 0 (previous mesh fully visible, new mesh uploaded
	 * but dithered out). Set before submitting the new mesh; clearing it starts the fade now. A
	 * release on the same tick as other releases keeps them on one alpha. A failsafe releases holds
	 * older than three seconds on its own (the chunk manager's own cap, voxel.MeshFade.SeamHoldMs,
	 * is shorter; this only catches a hold nobody releases).
	 *
	 * @param ChunkCoord Chunk whose interior swap to hold
	 * @param bHold True to hold, false to release
	 */
	void SetChunkFadeHold(const FIntVector& ChunkCoord, bool bHold);

	/**
	 * Hold every seam bucket fade of an owner at alpha 0 (see SetChunkFadeHold).
	 *
	 * @param OwnerChunkCoord Seam bucket owner
	 * @param bHold True to hold, false to release
	 */
	void SetSeamFadeHold(const FIntVector& OwnerChunkCoord, bool bHold);

	/** True if seam bucket swaps crossfade right now (the chunk crossfade prerequisites). */
	bool CanSwapFadeSeams() const;

	// ==================== First-Appearance Fades (R24 P3) ====================

	/**
	 * Set the viewer position that gates first-appearance fades (the chunk manager's streaming
	 * viewer, sent every tick). Until it is set, new geometry appears at once.
	 *
	 * @param ViewerPosition World-space viewer position
	 */
	void SetFadeViewerPosition(const FVector& ViewerPosition);

	/**
	 * True if a first mesh submitted for this chunk now would fade in from nothing: the crossfade is
	 * on (voxel.MeshFade), the chunk has no mesh yet, a viewer is known, the fade cap has room,
	 * and the chunk's cell is at least voxel.MeshFade.AppearMinDistance from the viewer. The chunk
	 * manager holds such a chunk for its seams (SetChunkFadeHold) before submitting it.
	 *
	 * @param ChunkCoord Chunk about to receive its first mesh
	 * @return True if it would appear with a fade
	 */
	bool WillFadeInChunk(const FIntVector& ChunkCoord) const;

	/**
	 * Lifetime first-appearance fade count, for diagnostics.
	 * @param bSeams True for seam buckets, false for chunk interiors
	 */
	int64 GetFadeAppearCount(bool bSeams) const { return FadeAppearCounts[bSeams ? 1 : 0]; }

	/**
	 * Seconds until the owner's seam bucket finishes its running crossfade (0 when not fading, held,
	 * or seam crossfades are off).
	 *
	 * @param OwnerChunkCoord Seam bucket owner
	 * @return Remaining fade time in seconds
	 */
	float GetSeamFadeRemainingSeconds(const FIntVector& OwnerChunkCoord) const;

	/** Active fades (chunk interiors + seam buckets), for diagnostics. */
	int32 GetActiveFadeCount() const { return ActiveFades.Num(); }

	/**
	 * Lifetime crossfade counters, for diagnostics: fades started and, of those, restarts of a fade
	 * that was still running unheld (each drops the mesh it was fading out of).
	 *
	 * @param bSeams True for seam buckets, false for chunk interiors
	 * @param OutStarts Fades started (including restarts)
	 * @param OutMidFadeRestarts Restarts of a running, unheld fade
	 */
	void GetFadeCounters(bool bSeams, int64& OutStarts, int64& OutMidFadeRestarts) const
	{
		OutStarts = FadeStartCounts[bSeams ? 1 : 0];
		OutMidFadeRestarts = FadeMidRestartCounts[bSeams ? 1 : 0];
	}

	/**
	 * The crossfades this component drives, for diagnostics (voxel.MeshFade.Stats): its tick, the scheduler's fades
	 * (alpha, held, appearing), the hold requests, and the proxy's fade state (waits for the render thread).
	 *
	 * @param MaxEntries Fades to list one by one
	 * @param FocusPoint A world point whose chunk's meshes (here and in the proxy) to report and whose drawing the proxy
	 *                   watches from now on, or null to stop watching
	 * @return One line per item
	 */
	FString GetFadeDebugString(int32 MaxEntries, const FVector* FocusPoint = nullptr) const;

	/**
	 * How the scene proxy draws one chunk interior now (diagnostics and tests, world modes review G74). Waits for the
	 * render thread (FlushRenderingCommands): not for per-frame use.
	 *
	 * @param ChunkCoord The chunk
	 * @param OutInfo    Receives what the proxy holds for it (empty when there is no proxy)
	 * @return True if the proxy holds a current mesh for the chunk
	 */
	bool GetChunkDrawInfo(const FIntVector& ChunkCoord, FVoxelChunkDrawInfo& OutInfo) const;

	/**
	 * How the scene proxy draws one owner chunk's seam bucket now (tests: F1's prepared seam vertices against the
	 * conversion). The bucket's own primitive (G116); nothing in the older region proxy's mode. Waits for the render thread
	 * (FlushRenderingCommands): not for per-frame use.
	 *
	 * @param OwnerChunkCoord The bucket's owner chunk
	 * @param OutInfo Receives what the bucket's primitive holds (its current and retained meshes; empty when it has none)
	 * @return True if the bucket's primitive holds a current mesh
	 */
	bool GetSeamDrawInfo(const FIntVector& OwnerChunkCoord, FVoxelChunkDrawInfo& OutInfo) const;

	/**
	 * What this component and its proxy hold for a water tile and when it was last drawn (world modes review G77;
	 * flushes rendering commands). Game thread.
	 *
	 * @param TileCoord The tile (chunk column)
	 * @param Out       Receives the component's side (key, bounds, registration, proxy) and the proxy's line
	 * @return True if the proxy holds a mesh for the tile
	 */
	bool GetWaterTileDrawInfo(const FIntVector2& TileCoord, FString& Out) const;

	// ==================== Chunk Primitives (G116) ====================

	/**
	 * Whether this component draws its chunk meshes and seam buckets as primitives of their own (FVoxelChunkSceneProxy,
	 * voxel.Render.ChunkPrimitives) instead of in its scene proxy, which keeps the water tiles either way. The mode follows
	 * the console variable at the next submit or flush; a change drops what the old mode drew and has the owner send it
	 * again (ConsumeLostRenderData). Game thread.
	 *
	 * @return True while chunk primitives are in use
	 */
	bool IsUsingChunkPrimitives() const { return bUseChunkPrimitives; }

	/** @return The chunk primitives this component has in its scene or queued for it (game thread) */
	int32 GetChunkPrimitiveCount() const { return ChunkPrimitives.Num(); }

	/**
	 * The chunk primitives as the engine's component interface (IPrimitiveComponent, game thread): the module registers
	 * this class's collection of them, so the engine's material and shader updates re-cache the primitives' draw commands
	 * and recreate their render state as they do a component's (FObjectCacheContext::GetPrimitiveComponents).
	 *
	 * @return One interface per chunk interior and seam bucket primitive
	 */
	TArray<IPrimitiveComponent*> GetChunkPrimitiveInterfaces() const;

	// ==================== Configuration ====================

	/**
	 * Set voxel size in world units.
	 * Should be called before chunks are added.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel")
	void SetVoxelSize(float InVoxelSize);

	/** Get voxel size */
	UFUNCTION(BlueprintPure, Category = "Voxel")
	float GetVoxelSize() const { return VoxelSize; }

	/**
	 * Set chunk world size.
	 * Should be called before chunks are added.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel")
	void SetChunkWorldSize(float InChunkWorldSize);

	/** Get chunk world size */
	UFUNCTION(BlueprintPure, Category = "Voxel")
	float GetChunkWorldSize() const { return ChunkWorldSize; }

	/**
	 * Set world origin offset.
	 * All chunk positions are relative to this origin.
	 * Should be called before chunks are added.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel")
	void SetWorldOrigin(const FVector& InWorldOrigin);

	/** Get world origin offset */
	UFUNCTION(BlueprintPure, Category = "Voxel")
	FVector GetWorldOrigin() const { return WorldOrigin; }

	/**
	 * Classify each vertex's face type (top, side, bottom) against the radial direction from a planet centre instead of
	 * world +Z (spherical SP-D3). The renderer sets it for a planet; the scene proxy reads it when it is created (this
	 * recreates the render state when the value changes).
	 *
	 * @param bRadial Planet: the face type against the radial up
	 * @param Center The planet centre
	 */
	void SetRadialFaceUp(bool bRadial, const FVector& Center);

	/** Whether face types are classified against a planet's radial up (SetRadialFaceUp). */
	bool IsRadialFaceUp() const { return bRadialFaceUp; }

	/** The planet centre the radial face up is measured from. */
	FVector GetFaceUpCenter() const { return FaceUpCenter; }

	/**
	 * Whether this world's terrain is drawn through Nanite (D158; the renderer sets it from
	 * UVoxelWorldConfiguration::NaniteTerrain). Auto reads the virtual shadow maps here, once; the meshes submitted after
	 * the call follow it.
	 *
	 * @param Setting The world's setting
	 */
	void SetNaniteTerrain(EVoxelNaniteTerrain Setting);

	/**
	 * @return Whether new chunk meshes are encoded and drawn through Nanite: the world's setting under voxel.Render.Nanite,
	 *         where Nanite can draw (ResolveVoxelNaniteTerrain)
	 */
	bool IsNaniteTerrain() const;

	/**
	 * The material this world's Nanite meshes draw their opaque section with (UVoxelWorldConfiguration::NaniteMaterial;
	 * the renderer sets it). Null: voxel.Render.Nanite.Material's. Read when a Nanite primitive is created.
	 *
	 * @param Material The world's material, or a null path
	 */
	void SetNaniteMaterial(const FSoftObjectPath& Material) { NaniteMaterialPath = Material; }

	/**
	 * The Nanite material a cook recorded for this world (UVoxelWorldConfiguration::CookedNaniteMaterial, G349; the
	 * renderer sets it): voxel.Render.Nanite.Material's at the cook, a reference the cooker followed. Taken for the cvar's
	 * material while the cvar is at its default (ResolveNaniteMaterialPath). Read when a Nanite primitive is created.
	 *
	 * @param Material The recorded material, or a null path (the editor's and an uncooked game's)
	 */
	void SetCookedNaniteMaterial(const FSoftObjectPath& Material) { CookedNaniteMaterialPath = Material; }

	/**
	 * Which material a world's Nanite meshes draw their opaque section with (G349): the world's own NaniteMaterial; else,
	 * while voxel.Render.Nanite.Material is at its default, the material a cook recorded for the world; else the cvar's
	 * value, by its path (a cvar set by anything, the editor's and an uncooked game's way). A null result: the terrain
	 * material.
	 *
	 * @param Own       The world's NaniteMaterial, or a null path
	 * @param Recorded  The cook's record (UVoxelWorldConfiguration::CookedNaniteMaterial), or a null path
	 * @param CvarValue voxel.Render.Nanite.Material's value
	 * @param bCvarSet  Whether anything set the cvar (a console, a command line, an ini), not its default
	 * @return The material's path, or a null path for the terrain material
	 */
	static FSoftObjectPath ResolveNaniteMaterialPath(const FSoftObjectPath& Own, const FSoftObjectPath& Recorded,
		const FString& CvarValue, bool bCvarSet);

	// ==================== Material Atlas ====================

	/**
	 * Set the material atlas for this voxel world.
	 * This binds atlas textures and parameters to the material.
	 *
	 * @param InAtlas The material atlas data asset to use
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Materials")
	void SetMaterialAtlas(UVoxelMaterialAtlas* InAtlas);

	/** Get the current material atlas */
	UFUNCTION(BlueprintPure, Category = "Voxel|Materials")
	UVoxelMaterialAtlas* GetMaterialAtlas() const { return MaterialAtlas; }

	/**
	 * Create a dynamic material instance from a master material.
	 * The instance will be configured with atlas parameters.
	 *
	 * @param MasterMaterial The master material to create an instance from
	 * @return The created dynamic material instance
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Materials")
	UMaterialInstanceDynamic* CreateVoxelMaterialInstance(UMaterialInterface* MasterMaterial);

	/**
	 * Update material parameters from the current atlas.
	 * Call this after changing atlas settings to refresh the material.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Materials")
	void UpdateMaterialAtlasParameters();

	/**
	 * The biome lookup the master materials read as BiomeLUT (FVoxelBiomeLookup: one texel per biome ID with its climate,
	 * for the weather's snow and wetness; the weather plan's P3). Set on the instance at once and on every later one.
	 * @param InLookup The world's lookup texture, or null to leave the material's default
	 */
	void SetBiomeLookup(UTexture2D* InLookup);

	/** Get whether smooth meshing mode is enabled */
	UFUNCTION(BlueprintPure, Category = "Voxel|Materials")
	bool GetUseSmoothMeshing() const { return bUseSmoothMeshing; }

	/** Set smooth meshing mode (triplanar vs packed atlas) */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Materials")
	void SetUseSmoothMeshing(bool bUseSmooth);

	// ==================== Queries ====================

	/**
	 * Check if a chunk is loaded.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return True if chunk has data loaded
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel")
	bool IsChunkLoaded(const FIntVector& ChunkCoord) const;

	/**
	 * Get number of loaded chunks.
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel")
	int32 GetLoadedChunkCount() const;

	/**
	 * Get all loaded chunk coordinates.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel")
	void GetLoadedChunks(TArray<FIntVector>& OutChunks) const;

	/**
	 * Get world bounds for a chunk.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param OutBounds Output bounding box
	 * @return True if chunk exists
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel")
	bool GetChunkBounds(const FIntVector& ChunkCoord, FBox& OutBounds) const;

	// ==================== Statistics ====================

	/**
	 * Get the memory, in bytes, of the chunk meshes currently submitted, as the mesher's vertices and the indices (seam
	 * meshes and water tiles not included): kept on the game thread, with or without a scene proxy.
	 * GetProxyGPUMemoryUsage is what the proxy holds on the GPU.
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Stats")
	int64 GetGPUMemoryUsage() const;

	/**
	 * The bytes of the mesh buffers the scene proxy holds now (FVoxelSceneProxy::GetMeshBufferBytes): the chunk, seam and
	 * water meshes and the ones crossfades retain, as uploaded. Game thread.
	 *
	 * @return The bytes, 0 without a scene proxy
	 */
	int64 GetProxyGPUMemoryUsage() const;

	/** Get the vertex count of the chunk meshes currently held */
	UFUNCTION(BlueprintPure, Category = "Voxel|Stats")
	int64 GetTotalVertexCount() const;

	/** Get the triangle count of the chunk meshes currently held */
	UFUNCTION(BlueprintPure, Category = "Voxel|Stats")
	int64 GetTotalTriangleCount() const;

protected:
	/** Called when scene proxy is created */
	virtual void SendRenderDynamicData_Concurrent() override;

	/** Mark render state dirty */
	void MarkRenderStateDirtyAndNotify();

private:
	/** Get scene proxy pointer (may be null) */
	FVoxelSceneProxy* GetVoxelSceneProxy() const;

	/** Material used for terrain rendering */
	UPROPERTY(EditAnywhere, Category = "Voxel")
	TObjectPtr<UMaterialInterface> VoxelMaterial;

	/** Water material for water tile rendering */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> WaterMaterial;

	/** Material atlas data asset for texture configuration */
	UPROPERTY(EditAnywhere, Category = "Voxel|Materials")
	TObjectPtr<UVoxelMaterialAtlas> MaterialAtlas;

	/** The world's biome lookup for the materials (SetBiomeLookup), or null. */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> BiomeLookup;

	/** Enable smooth meshing mode (triplanar projection with Texture2DArrays) vs cubic (packed atlas) */
	UPROPERTY(EditAnywhere, Category = "Voxel|Materials")
	bool bUseSmoothMeshing = false;

	/** Dynamic material instance created from the master material */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> DynamicMaterialInstance;

	/** The terrain material Nanite primitives draw with (runtime Nanite): an instance of voxel.Render.Nanite.Material
	 *  with the terrain material's parameters, or null for the terrain material itself */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> NaniteMaterialInstance;

	/** Voxel size in world units */
	UPROPERTY(EditAnywhere, Category = "Voxel", meta = (ClampMin = "1"))
	float VoxelSize = 100.0f;

	/** Chunk world size */
	UPROPERTY(EditAnywhere, Category = "Voxel", meta = (ClampMin = "100"))
	float ChunkWorldSize = 3200.0f;

	/** World origin offset - all chunk positions are relative to this */
	UPROPERTY(VisibleAnywhere, Category = "Voxel")
	FVector WorldOrigin = FVector::ZeroVector;

	/** Face types against a planet's radial up (SetRadialFaceUp) */
	bool bRadialFaceUp = false;

	/** The planet centre for the radial face up */
	FVector FaceUpCenter = FVector::ZeroVector;

	/** The world's Nanite material (SetNaniteMaterial); null for voxel.Render.Nanite.Material's */
	FSoftObjectPath NaniteMaterialPath;

	/** The Nanite material a cook recorded for the world (SetCookedNaniteMaterial); null in the editor and an uncooked game */
	FSoftObjectPath CookedNaniteMaterialPath;

	/** The world's Nanite setting (SetNaniteTerrain); Off until the renderer sets it */
	EVoxelNaniteTerrain NaniteTerrain = EVoxelNaniteTerrain::Off;

	/** Whether the project drew shadows with virtual shadow maps when the setting was applied (Auto's input) */
	bool bNaniteAutoVirtualShadows = false;

	/** The material IDs the atlas draws masked (the leaves), one bit each: their triangles go to the Nanite meshes' masked
	 *  section (D162; SetMaterialAtlas) */
	uint64 NaniteMaskedMaterials[4] = { 0, 0, 0, 0 };

	/** Cached chunk data for game thread tracking */
	struct FChunkInfo
	{
		FBox Bounds;
		int32 LODLevel = 0;

		/** This chunk's share of the statistics, subtracted when its mesh is replaced or removed. */
		int64 VertexCount = 0;
		int64 TriangleCount = 0;
		int64 GPUMemory = 0;
	};

	/**
	 * Replace a chunk's contribution to the statistics with a new mesh's (game thread, ChunkInfoLock held).
	 * @param Info          The chunk's tracking entry (fresh or existing)
	 * @param VertexCount   New mesh vertex count
	 * @param TriangleCount New mesh triangle count
	 * @param GPUMemory     New mesh GPU bytes
	 */
	void SetChunkStats(FChunkInfo& Info, int64 VertexCount, int64 TriangleCount, int64 GPUMemory);

	/** Game thread chunk tracking */
	TMap<FIntVector, FChunkInfo> ChunkInfoMap;

	/**
	 * Set by CreateSceneProxy when it replaces a proxy that held geometry (see ConsumeLostRenderData).
	 * Guarded by ChunkInfoLock: CreateSceneProxy can run off the game thread during concurrent render-state creation.
	 */
	bool bRenderDataLost = false;

	/**
	 * Game-thread mirror of the seam buckets submitted to the proxy: owner -> bitmask of live slots.
	 * Lets diagnostics ask which owners have seam geometry without touching render-thread state.
	 */
	TMap<FIntVector, uint8> SeamBucketSlotMasks;

	/** Water tiles sent to the proxy (HasRenderContent). */
	TSet<FIntVector2> WaterTileKeys;

	/**
	 * Each water tile's world box, part of the component's bounds (CalcBounds; guarded by ChunkInfoLock). A region
	 * component whose chunks hold no mesh (air above a lake at the water tiles' Z-0 layer) used to bound only a
	 * chunk-sized box at its location, so the engine culled its water tiles: a lake drawn without water in a block of
	 * chunk columns at a region's corner (world modes review G77).
	 */
	TMap<FIntVector2, FBox> WaterTileWorldBounds;

	// ==================== Batched Render Operations ====================
	// Instead of sending individual render commands, we batch operations
	// and flush them once per frame to reduce render command overhead

	/** Pending chunk data to add (batched) */
	struct FPendingChunkAdd
	{
		FIntVector ChunkCoord;
		TArray<FVoxelVertex> Vertices;
		TArray<uint32> Indices;
		int32 LODLevel;
		FBox LocalBounds;
		FVector ChunkWorldPosition;
		/** Crossfade this swap (chunk already had a mesh and fading is enabled) */
		bool bCrossfade = false;
	};
	TArray<FPendingChunkAdd> PendingAdds;

	/** Pending chunk removals (batched) */
	TArray<FIntVector> PendingRemovals;

	/** Whether we have pending operations to flush */
	bool HasPendingOperations() const { return PendingAdds.Num() > 0 || PendingRemovals.Num() > 0; }

	// ==================== Mesh-Swap Crossfade State ====================

	/** Masked fade material (explicit via SetFadeMaterial, the world's, or auto-derived from the base material name) */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> FadeMaterial;

	/** True once SetFadeMaterial was called explicitly — auto-derivation stops overriding it */
	bool bExplicitFadeMaterial = false;

	/** The world's fade material (SetWorldFadeMaterial); null for the companion by name */
	FSoftObjectPath WorldFadeMaterialPath;

	/** WorldFadeMaterialPath's warning given once (a path that does not load) */
	bool bWorldFadeMaterialWarned = false;

	/** MID pools (GC owners). "In" MIDs have FadeInvert=0, "Out" MIDs FadeInvert=1. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> FadeInMIDPool;

	UPROPERTY(Transient)
	TArray<TObjectPtr<UMaterialInstanceDynamic>> FadeOutMIDPool;

	/** Currently unused pool entries, ready for reuse */
	TArray<UMaterialInstanceDynamic*> FreeFadeInMIDs;
	TArray<UMaterialInstanceDynamic*> FreeFadeOutMIDs;

	/** Entries retired this tick — reusable next tick, after the render thread stops referencing them */
	TArray<UMaterialInstanceDynamic*> CoolingFadeInMIDs;
	TArray<UMaterialInstanceDynamic*> CoolingFadeOutMIDs;

	/** The fade MIDs of one active mesh-swap crossfade (its clock lives in FadeScheduler) */
	struct FActiveChunkFade
	{
		UMaterialInstanceDynamic* InMID = nullptr;   // owned by FadeInMIDPool
		UMaterialInstanceDynamic* OutMID = nullptr;  // owned by FadeOutMIDPool
	};

	/**
	 * Active crossfades — chunk interiors and seam buckets — keyed like FadeScheduler
	 * (FVoxelFadeScheduler::ChunkKey / SeamKey). Transitioning geometry only: a few dozen.
	 */
	TMap<FIntVector4, FActiveChunkFade> ActiveFades;

	/** See GetFadeCounters: [0] chunk interiors, [1] seam buckets. */
	int64 FadeStartCounts[2] = { 0, 0 };
	int64 FadeMidRestartCounts[2] = { 0, 0 };

	/** See GetFadeAppearCount: [0] chunk interiors, [1] seam buckets. */
	int64 FadeAppearCounts[2] = { 0, 0 };

	/** Streaming viewer for the appearance distance gate (SetFadeViewerPosition). */
	FVector FadeViewerPosition = FVector::ZeroVector;
	bool bHasFadeViewer = false;

	/** Fade timing (start, hold, release, alpha) for every entry in ActiveFades. */
	FVoxelFadeScheduler FadeScheduler;

	/** Hold requests (R24): a fade that starts for one of these starts held at alpha 0. */
	TSet<FIntVector> ChunkFadeHolds;

	/** Seam bucket owners whose fades start held (every slot of the owner). */
	TSet<FIntVector> SeamFadeHolds;

	/** Fades released this tick, waiting for one batched proxy command (sent by FlushPendingOperations / the fade tick). */
	TArray<FIntVector4> PendingHoldReleases;

	/** True if crossfading is possible right now (cvar on, fade material set, proxy alive) */
	bool CanSwapFade() const;

	/**
	 * Start (or restart) a crossfade for a chunk interior or seam bucket whose mesh is about to be
	 * replaced. Enqueues the fade-state attach, which must precede the swap command.
	 * @return False if no fade was started (cap reached or MIDs unavailable) — swap instantly.
	 */
	bool StartFade(const FIntVector4& Key);

	/**
	 * Fade decision for a chunk interior submit: a swap crossfades (an appearing chunk keeps fading in
	 * with its new mesh in place), a first mesh tries an appearance fade.
	 * @param Key          Interior fade key
	 * @param bMeshExisted The chunk already had a mesh
	 * @return True if the submit carries a fade (the proxy keeps the fade state through the swap)
	 */
	bool StartChunkMeshFade(const FIntVector4& Key, bool bMeshExisted);

	/**
	 * Start a first-appearance fade (R24 P3) for geometry that has no mesh yet: only a fade-in MID,
	 * held if a hold is requested for it. Enqueues the fade-state attach before the mesh lands.
	 * @param Key         Interior or seam bucket key
	 * @param bBypassGate Fade regardless of distance and the known viewer (a bucket joining a held transition)
	 * @return False if refused (near the viewer, fades off, cap, MID failure) — show the mesh at once.
	 */
	bool StartAppearFade(const FIntVector4& Key, bool bBypassGate);

	/** Distance from the fade viewer to the nearest point of a chunk's cell (the appearance gate's measure). */
	double GetFadeViewerDistance(const FIntVector& ChunkCoord) const;

	/** Drop a fade without waiting for completion (geometry removed / fade disabled). */
	void CancelFade(const FIntVector4& Key, bool bClearRenderState);

	/** Drop every fade (material change, clear-all). Render-side state is cleared by the caller's command. */
	void CancelAllFades();

	/** Release one held fade (it starts fading now) and queue the proxy-side held-flag clear. */
	void ReleaseHeldFade(const FIntVector4& Key);

	/** Send queued hold releases to the proxy in one command. */
	void FlushHoldReleases();

	/** Enqueue the proxy command that ends a fade (releases the retained previous mesh). */
	void EnqueueClearFadeState(const FIntVector4& Key);

	/** Per-tick fade driver: advances FadeAlpha on the MIDs, batches alphas to the proxy, completes finished fades. */
	void AdvanceFades();

	/** Get a pooled fade MID (creating if needed), atlas parameters freshly copied, FadeInvert/FadeAlpha initialized. */
	UMaterialInstanceDynamic* AcquireFadeMID(bool bInvert);

	/** Return a fade's MIDs to the cooling lists */
	void RetireFadeMIDs(FActiveChunkFade& Fade);

	/** Resolve FadeMaterial unless explicitly set: the world's (SetWorldFadeMaterial), else the base's ("M_Foo" -> "M_Foo_Fade") */
	void RefreshDerivedFadeMaterial();

	/** Send the fade material + its relevance to a scene proxy (explicit target — CreateSceneProxy syncs before SceneProxy is assigned) */
	void PushFadeMaterialToProxy(FVoxelSceneProxy* TargetProxy);

	// ==================== Chunk Primitives (G116) ====================
	// A primitive per chunk interior mesh and seam bucket, registered in the scene without a component (FPrimitiveSceneDesc,
	// FSceneInterface::BatchAddPrimitives) and drawn on the static path. A submit creates the new primitive at once and
	// queues it; FlushPendingOperations hands the queued removals, then the queued adds, to the scene in two batches.

	/** One chunk interior's or seam bucket's primitive and the game thread's reference to the mesh it draws */
	struct FChunkPrimitive
	{
		/** An FVoxelChunkSceneProxy, or an FVoxelChunkNaniteSceneProxy when bNanite (runtime Nanite) */
		FPrimitiveSceneProxy* Proxy = nullptr;
		/** The proxy's scene record (FPrimitiveSceneDesc::PrimitiveSceneData) */
		FPrimitiveSceneInfoData* SceneData = nullptr;
		bool bNanite = false;
		/** @return The proxy as an FVoxelChunkSceneProxy, null for none or a Nanite one (fades and draw info are its) */
		FVoxelChunkSceneProxy* GetChunkProxy() const;
		TSharedPtr<FVoxelChunkMesh, ESPMode::ThreadSafe> Mesh;
		/** The mesh its crossfade dithers out (step 2), until the fade ends */
		TSharedPtr<FVoxelChunkMesh, ESPMode::ThreadSafe> Previous;
		/** Created and queued, not yet handed to the scene */
		bool bPendingAdd = false;
		/** The slot as the engine's component interface (GetChunkPrimitiveInterfaces), for the slot's life */
		TSharedPtr<FVoxelChunkPrimitiveInterface> Interface;
	};

	/** A primitive queued for the scene, with where it sits and its box relative to there */
	struct FPendingChunkPrimitive
	{
		FIntVector4 Key;
		FPrimitiveSceneProxy* Proxy = nullptr;
		FPrimitiveSceneInfoData* SceneData = nullptr;
		FVector Origin = FVector::ZeroVector;
		FBox LocalBox = FBox(ForceInit);
	};

	/** The primitives, keyed like FadeScheduler (FVoxelFadeScheduler::ChunkKey, SeamKey) */
	TMap<FIntVector4, FChunkPrimitive> ChunkPrimitives;

	/** Queued for the scene: adds, and removals of primitives already in it */
	TArray<FPendingChunkPrimitive> PendingPrimitiveAdds;
	TArray<FPrimitiveSceneProxy*> PendingPrimitiveRemovals;

	/** The mode in use (IsUsingChunkPrimitives), whether its primitives were created with ray tracing geometry, and the
	 *  Lumen cards their meshes take (G116, voxel.Render.LumenCards and its tuning) */
	bool bUseChunkPrimitives = false;
	bool bChunkPrimitiveRayTracing = false;
	FVoxelChunkMeshCardSettings ChunkPrimitiveCards;

	/** The bytes of the chunk meshes' buffers alive now (the meshes add and remove theirs on the render thread) */
	TSharedPtr<std::atomic<int64>, ESPMode::ThreadSafe> ChunkMeshBytes;

	/** The terrain and fade materials' relevances, computed for their Source (a primitive's creation needs them) */
	FMaterialRelevance ChunkMaterialRelevance;
	const UMaterialInterface* ChunkMaterialRelevanceSource = nullptr;
	FMaterialRelevance ChunkFadeMaterialRelevance;
	const UMaterialInterface* ChunkFadeMaterialRelevanceSource = nullptr;

	/**
	 * The water tiles as sent, while chunk primitives are in use: a recreated scene proxy gets them from here
	 * (CreateSceneProxy), so it loses nothing the owner has to send again
	 */
	struct FWaterTileCopy
	{
		TArray<FVoxelVertex> Vertices;
		TArray<uint32> Indices;
		FVector TileWorldPosition = FVector::ZeroVector;
	};
	TMap<FIntVector2, FWaterTileCopy> WaterTileCopies;

	/** Follow voxel.Render.ChunkPrimitives and voxel.Render.RayTracing: a change drops the old mode's content and marks it lost */
	void EnsureChunkPrimitiveMode();

	/**
	 * Replace a chunk interior's or seam bucket's primitive with a new one drawing this mesh (queued for the next flush).
	 *
	 * @param Key         FadeScheduler's key of the chunk or bucket
	 * @param Vertices    The mesher's vertices, relative to Origin (moved)
	 * @param Indices     Triangle indices (moved)
	 * @param LODLevel    The mesh's LOD
	 * @param LocalBounds Its box relative to Origin
	 * @param Origin      The chunk's (the seam owner chunk's) world position
	 * @param bFade       The submit carries the fade FadeScheduler and ActiveFades hold for Key (step 2)
	 * @param PrebuiltCards The Lumen cards its mesh worker fitted (null = fit them here)
	 */
	void SubmitChunkPrimitive(const FIntVector4& Key, TArray<FVoxelVertex>&& Vertices, TArray<uint32>&& Indices, int32 LODLevel,
		const FBox& LocalBounds, const FVector& Origin, bool bFade, const TSharedPtr<const FVoxelPrebuiltChunkMeshCards, ESPMode::ThreadSafe>& PrebuiltCards = nullptr);

	/**
	 * Replace Key's primitive with one drawing Mesh (step 2). With bFade the new primitive starts with Key's fade and draws
	 * dynamically until it ends: an appearance from nothing, or a crossfade from the mesh on screen (the replaced one, or
	 * the one a held fade keeps); a null Mesh fades the replaced one out to nothing (a seam bucket that dissolved).
	 *
	 * @param Key   FadeScheduler's key of the chunk or bucket
	 * @param Mesh  The new mesh, or null
	 * @param bFade The submit carries Key's fade
	 */
	void SubmitChunkPrimitiveMesh(const FIntVector4& Key, const TSharedPtr<FVoxelChunkMesh, ESPMode::ThreadSafe>& Mesh, bool bFade);

	/** End Key's fade on its primitive (step 2): it draws its cached static batches from the next frame, and one fading to
	 *  nothing leaves the scene. */
	void ClearChunkPrimitiveFade(const FIntVector4& Key);

	/** Remove a chunk interior's or seam bucket's primitive (queued for the next flush). */
	void RemoveChunkPrimitive(const FIntVector4& Key);

	/** Remove every chunk primitive, or the seam buckets' alone (queued for the next flush). */
	void RemoveAllChunkPrimitives(bool bSeamsOnly);

	/** Queue an entry's primitive for removal (or delete it, never added, on the render thread) and drop its mesh reference. */
	void RetireChunkPrimitive(FChunkPrimitive& Primitive);

	/** Hand the queued removals, then the queued adds, to the scene. */
	void FlushChunkPrimitives();

	/** A queued primitive's scene description: at its origin, culled by its box */
	void FillChunkPrimitiveSceneDesc(const FPendingChunkPrimitive& Pending, FPrimitiveSceneDesc& OutDesc);

	/** @return Key's primitive as queued for the scene: its origin and box from the meshes it draws */
	FPendingChunkPrimitive MakePendingChunkPrimitive(const FIntVector4& Key, const FChunkPrimitive& Primitive) const;

	/** The engine's recreation of one primitive's render state (FVoxelChunkPrimitiveInterface): out of the scene at once,
	 *  and a new primitive over the same meshes into it at once */
	friend class FVoxelChunkPrimitiveInterface;
	void DestroyChunkPrimitiveRenderState(const FIntVector4& Key);
	void CreateChunkPrimitiveRenderState(const FIntVector4& Key);

	/**
	 * A new primitive drawing Mesh for Key, with Previous and Key's fade when bFading, into the slot (game thread): an
	 * FVoxelChunkNaniteSceneProxy when the mesh has a Nanite resource and no fade runs (runtime Nanite, D154), an
	 * FVoxelChunkSceneProxy otherwise
	 */
	void CreateChunkPrimitive(FChunkPrimitive& Primitive, const FIntVector4& Key, const TSharedPtr<FVoxelChunkMesh, ESPMode::ThreadSafe>& Mesh,
		const TSharedPtr<FVoxelChunkMesh, ESPMode::ThreadSafe>& Previous, bool bFading);

	/** @return The material Nanite primitives draw with (NaniteMaterialInstance, or the terrain material) */
	UMaterialInterface* GetNaniteMaterial();

	/** Copy every parameter of the terrain material, as it resolves them, onto NaniteMaterialInstance (when there is one) */
	void SyncNaniteMaterialParameters();

	/** Meshes whose Nanite encode runs on a task (runtime Nanite, voxel.Render.Nanite.Async), with their slot */
	TArray<TPair<FIntVector4, TSharedPtr<FVoxelChunkMesh, ESPMode::ThreadSafe>>> PendingNaniteEncodes;

	/**
	 * Game thread, each tick while encodes run: take the finished ones and swap each slot still drawing that mesh, with no
	 * fade running, to its Nanite primitive (a fade that ends later swaps then, D154)
	 */
	void ProcessNaniteEncodes();

	/** Critical section for chunk info access */
	mutable FCriticalSection ChunkInfoLock;

	/** Cached total bounds */
	mutable FBox CachedTotalBounds;
	mutable bool bTotalBoundsDirty = true;

	/** CalcBounds produced new bounds that the render scene has not received yet (sent once per tick). */
	mutable bool bRenderBoundsStale = false;

	/**
	 * Have the next tick send the bounds to the render scene (TickComponent: UpdateBounds, then MarkRenderTransformDirty
	 * when they moved), and make sure a tick comes: the component ticks only while fades run, so a region whose content
	 * changes without a fade (a water tile added to a region with no chunk mesh, a chunk with voxel.MeshFade 0) never
	 * refreshed the scene's copy of its bounds, which stayed the registration-time box at the region's origin, and the
	 * engine culled the region wherever that box was out of view (world modes review G77).
	 */
	void RequestRenderBoundsRefresh();

	/** The bounds last pushed to the render scene (MarkRenderTransformDirty), to skip no-op updates. */
	FBox LastSentRenderBounds = FBox(ForceInit);

	/** Statistics: totals over the chunks in ChunkInfoMap (each mesh counted once, removed on unload) */
	int64 CachedVertexCount = 0;
	int64 CachedTriangleCount = 0;
	int64 CachedGPUMemory = 0;
};
