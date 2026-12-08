// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelPSOPrecache.h"
#include "VoxelLocalVertexFactory.h"
#include "Components/PrimitiveComponent.h"
#include "Materials/MaterialInterface.h"
#include "PSOPrecacheMaterial.h"
#include "LocalVertexFactory.h"
#include "Misc/App.h"

FPSOPrecacheVertexFactoryDataList VoxelPSOPrecache::GetChunkVertexFactoryDataList()
{
	FPSOPrecacheVertexFactoryDataList List;
	const FVertexFactoryType* Type = &FLocalVertexFactory::StaticType;
	if (Type->SupportsManualVertexFetch(GMaxRHIFeatureLevel))
	{
		List.Add(FPSOPrecacheVertexFactoryData(Type));
		return List;
	}

	// Without manual vertex fetch the vertex factory binds every attribute from the interleaved buffer: the declaration
	// is built from the chunk meshes' own stream components. Only the buffer's address names a stream, so any buffer does.
	static FVertexBuffer DeclarationOnlyBuffer;
	FLocalVertexFactory::FDataType Data;
	FillVoxelLocalVertexFactoryData(&DeclarationOnlyBuffer, /*bPositionOnly*/ false, nullptr, nullptr, nullptr, Data);
	FVertexDeclarationElementList Elements;
	FLocalVertexFactory::GetVertexElements(GMaxRHIFeatureLevel, EVertexInputStreamType::Default, /*bSupportsManualVertexFetch*/ false, Data, Elements);
	List.Add(FPSOPrecacheVertexFactoryData(Type, Elements));
	return List;
}

int32 VoxelPSOPrecache::AddMaterials(TConstArrayView<UMaterialInterface*> Materials, const FPSOPrecacheVertexFactoryDataList& VertexFactoryData,
	const FPSOPrecacheParams& Params, EPSOPrecachePriority Priority, FMaterialInterfacePSOPrecacheParamsList& OutParams)
{
	int32 Added = 0;
	TArray<UMaterialInterface*, TInlineAllocator<4>> Seen;
	for (UMaterialInterface* Material : Materials)
	{
		if (!Material || Seen.Contains(Material))
		{
			continue;
		}
		Seen.Add(Material);
		FMaterialInterfacePSOPrecacheParams Entry;
		Entry.Priority = Priority;
		Entry.MaterialInterface = Material;
		Entry.VertexFactoryDataList = VertexFactoryData;
		Entry.PSOPrecacheParams = Params;
		AddMaterialInterfacePSOPrecacheParamsToList(Entry, OutParams);
		++Added;
	}
	return Added;
}

int32 VoxelPSOPrecache::RequestLocalVertexFactoryMaterials(UPrimitiveComponent* Component, TConstArrayView<UMaterialInterface*> Materials)
{
#if UE_WITH_PSO_PRECACHING
	if (!Component || !FApp::CanEverRender() || !IsComponentPSOPrecachingEnabled())
	{
		return 0;
	}
	FPSOPrecacheParams Params;
	Component->SetupPrecachePSOParams(Params);
	// The procedural meshes' vertex factory is the engine's local one over its own buffers: with manual vertex fetch the
	// type's default declaration is theirs (Windows); without it the requests may not match their draws
	FPSOPrecacheVertexFactoryDataList VertexFactoryData;
	VertexFactoryData.Add(FPSOPrecacheVertexFactoryData(&FLocalVertexFactory::StaticType));
	FMaterialInterfacePSOPrecacheParamsList List;
	const int32 Requested = AddMaterials(Materials, VertexFactoryData, Params, EPSOPrecachePriority::High, List);
	if (Requested > 0)
	{
		TArray<FMaterialPSOPrecacheRequestID> RequestIDs;
		FGraphEventArray Events;
		PrecacheMaterialPSOs(List, RequestIDs, Events);
	}
	return Requested;
#else
	return 0;
#endif
}
