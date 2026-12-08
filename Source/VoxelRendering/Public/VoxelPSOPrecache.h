// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "PSOPrecache.h"

class UMaterialInterface;
class UPrimitiveComponent;

/**
 * The voxel engine's requests to the engine's PSO precaching (G346). The engine precaches a component's pipeline states
 * when its class reports them (UPrimitiveComponent::CollectPSOPrecacheData); the terrain's region component, the far
 * field's patches and the procedural meshes of the seas and water bodies reported none, so a cooked game created each of
 * their states at its first draw (a frame of 0.4 to 0.5 s at the start). The region and patch components report theirs
 * through these helpers; the procedural mesh components, an engine class, are requested for by their owners.
 */
namespace VoxelPSOPrecache
{
	/**
	 * The vertex factory data the terrain's chunk meshes draw with: the engine's local vertex factory, with the
	 * declaration InitVoxelLocalVertexFactory builds where the platform has no manual vertex fetch (with it, the
	 * declaration holds the position alone, and the type's default is the same on D3D12, where the stride is no part of
	 * the pipeline state).
	 *
	 * @return One entry for the chunk meshes' vertex factory
	 */
	VOXELRENDERING_API FPSOPrecacheVertexFactoryDataList GetChunkVertexFactoryDataList();

	/**
	 * Append one precache entry per distinct material of Materials (none for a null one).
	 *
	 * @param Materials          The materials drawn
	 * @param VertexFactoryData  The vertex factories they are drawn with
	 * @param Params             The component's precache parameters (UPrimitiveComponent::SetupPrecachePSOParams)
	 * @param Priority           The requests' priority: High for a mesh drawn at once
	 * @param OutParams          Receives the entries
	 * @return The number of entries appended
	 */
	VOXELRENDERING_API int32 AddMaterials(TConstArrayView<UMaterialInterface*> Materials, const FPSOPrecacheVertexFactoryDataList& VertexFactoryData,
		const FPSOPrecacheParams& Params, EPSOPrecachePriority Priority, FMaterialInterfacePSOPrecacheParamsList& OutParams);

	/**
	 * Request the pipeline states of Materials as Component draws them through the engine's local vertex factory, at high
	 * priority: for a component whose class reports none (UProceduralMeshComponent). Its own PrecachePSOs, which its
	 * SetMaterial calls, requests nothing; call this after the materials are set. Does nothing where component precaching
	 * is off (r.PSOPrecache.Components 0, the editor without -game, a server).
	 *
	 * @param Component  The component that draws the materials (its precache parameters: shadow casting, mobility, passes)
	 * @param Materials  The materials it draws
	 * @return The number of materials requested
	 */
	VOXELRENDERING_API int32 RequestLocalVertexFactoryMaterials(UPrimitiveComponent* Component, TConstArrayView<UMaterialInterface*> Materials);
}
