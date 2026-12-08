// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UStaticMesh;
class UMaterialInstanceDynamic;
class UTexture2D;

/**
 * Generates runtime cross-billboard meshes for cubic scatter (grass, flowers).
 *
 * Each billboard consists of two quads intersecting at 90 degrees,
 * pivot at bottom center. Meshes are cached by size to avoid re-creation.
 *
 * Thread Safety: Must be called from game thread only (creates UObjects).
 */
class VOXELSCATTER_API FVoxelBillboardMeshGenerator
{
public:
	/**
	 * Get or create a cross-billboard static mesh of the given size.
	 * Meshes are cached by (Width, Height, UVMin, UVMax) key.
	 *
	 * @param Width Width of each quad in cm
	 * @param Height Height of each quad in cm
	 * @param UVMin Minimum UV coordinate (default 0,0 for full texture)
	 * @param UVMax Maximum UV coordinate (default 1,1 for full texture)
	 * @return Static mesh with 2 intersecting quads, a tangent basis and one material slot (BillboardMaterialSlotName,
	 *         holding no material: the instanced component's override draws; its UV channel data, the texture streamer's
	 *         density, set here for every build, G352), or nullptr on failure
	 */
	static UStaticMesh* GetOrCreateBillboardMesh(float Width, float Height,
		FVector2f UVMin = FVector2f(0.0f, 0.0f), FVector2f UVMax = FVector2f(1.0f, 1.0f));

	/** The cross mesh's one material slot, which its polygon group names (G352) */
	static const FName BillboardMaterialSlotName;

	/**
	 * Create a billboard material instance from a texture.
	 * Uses an alpha-tested, two-sided material: the parent is the type's recorded material (a cooked game's, G349) if
	 * it loads, else BillboardMaterialPath's master, else a material made at runtime (with a warning: in a cooked game
	 * it has no shaders of its own).
	 *
	 * @param Texture The billboard texture (with alpha channel)
	 * @param Outer Outer object for the material instance
	 * @param Material The type's recorded material (FScatterDefinition::CookedBillboardMaterial), or a null path
	 * @return Material instance, or nullptr on failure
	 */
	static UMaterialInstanceDynamic* CreateBillboardMaterial(UTexture2D* Texture, UObject* Outer,
		const FSoftObjectPath& Material = FSoftObjectPath());

	/**
	 * The master a type's billboards draw with: its recorded material (FScatterDefinition::CookedBillboardMaterial, which a
	 * cook writes, G349), else BillboardMaterialPath. What the renderer loads ahead (G287) and CreateBillboardMaterial
	 * takes first.
	 *
	 * @param Recorded The type's recorded material, or a null path
	 * @return The path of the master to draw with
	 */
	static FSoftObjectPath GetBillboardMaterialPath(const FSoftObjectPath& Recorded);

	/** The billboard master material CreateBillboardMaterial uses when it exists (the scatter renderer loads it ahead, G287) */
	static const TCHAR* const BillboardMaterialPath;

private:
	/** Cache key from width/height */
	static int64 MakeCacheKey(float Width, float Height);

	/** Cached billboard meshes by size key */
	static TMap<int64, TWeakObjectPtr<UStaticMesh>> CachedMeshes;
};
