// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Materials/Material.h"
#include "VoxelBillboardMeshGenerator.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The cross billboard mesh made at runtime (FVoxelBillboardMeshGenerator::GetOrCreateBillboardMesh) as the GPU gets it
// (G352). Two faults drew the block world's billboards wrong: the mesh had no material slot, so an instanced component
// that overrides its material at slot 0 counted no materials (UStaticMeshComponent::GetNumMaterials counts the mesh's
// slots) and, with the billboard master's wind (world position offset), the renderer drew it in neither the velocity
// pass nor the depth prepass, and the base pass's depth test then dropped every pixel; and its tangents were zero, which
// shades one quad of the cross black.
// ---------------------------------------------------------------------------

namespace VoxelBillboardMeshTest
{
	/** The Grass01 tile of DemoCubicScatterConfig's atlas (column 6, row 5 of 9 x 10), inset as the renderer insets it. */
	static UStaticMesh* MakeGrassTileMesh()
	{
		const FVector2f UVMin(6.0f / 9.0f + 0.001f, 5.0f / 10.0f + 0.001f);
		const FVector2f UVMax(7.0f / 9.0f - 0.001f, 6.0f / 10.0f - 0.001f);
		return FVoxelBillboardMeshGenerator::GetOrCreateBillboardMesh(95.0f, 100.0f, UVMin, UVMax);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBillboardMeshMaterialSlotTest, "VoxelWorlds.Scatter.BillboardMesh.MaterialSlot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBillboardMeshMaterialSlotTest::RunTest(const FString& Parameters)
{
	UStaticMesh* Mesh = VoxelBillboardMeshTest::MakeGrassTileMesh();
	if (!TestNotNull(TEXT("billboard mesh made"), Mesh))
	{
		return false;
	}
	const FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
	if (!TestTrue(TEXT("render data with a LOD"), RenderData && RenderData->LODResources.Num() > 0))
	{
		return false;
	}

	// Every section's material index names one of the mesh's material slots
	const int32 NumSlots = Mesh->GetStaticMaterials().Num();
	TestEqual(TEXT("the mesh has one material slot"), NumSlots, 1);
	for (const FStaticMeshSection& Section : RenderData->LODResources[0].Sections)
	{
		TestTrue(FString::Printf(TEXT("section material index %d names a slot (of %d)"), Section.MaterialIndex, NumSlots),
			Section.MaterialIndex >= 0 && Section.MaterialIndex < NumSlots);
	}

	// An instanced component that overrides slot 0, as the scatter renderer does, counts that material as its own
	UHierarchicalInstancedStaticMeshComponent* HISM = NewObject<UHierarchicalInstancedStaticMeshComponent>(GetTransientPackage());
	UMaterialInterface* Override = UMaterial::GetDefaultMaterial(MD_Surface);
	HISM->SetStaticMesh(Mesh);
	HISM->SetMaterial(0, Override);
	TestEqual(TEXT("the component counts one material"), HISM->GetNumMaterials(), 1);
	TestTrue(TEXT("the component's materials hold the override"), HISM->GetMaterials().Contains(Override));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBillboardMeshTangentsTest, "VoxelWorlds.Scatter.BillboardMesh.Tangents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBillboardMeshTangentsTest::RunTest(const FString& Parameters)
{
	UStaticMesh* Mesh = VoxelBillboardMeshTest::MakeGrassTileMesh();
	if (!TestNotNull(TEXT("billboard mesh made"), Mesh))
	{
		return false;
	}
	const FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
	if (!TestTrue(TEXT("render data with a LOD"), RenderData && RenderData->LODResources.Num() > 0))
	{
		return false;
	}

	// Each vertex: a unit tangent at right angles to its normal, along the quad's width (horizontal), and a bitangent
	// down the quad, the way V increases (the tile's top edge has UVMin.Y, its bottom edge UVMax.Y)
	const FStaticMeshVertexBuffer& Vertices = RenderData->LODResources[0].VertexBuffers.StaticMeshVertexBuffer;
	const FPositionVertexBuffer& Positions = RenderData->LODResources[0].VertexBuffers.PositionVertexBuffer;
	TestEqual(TEXT("two quads, eight vertices"), static_cast<int32>(Vertices.GetNumVertices()), 8);
	for (uint32 Index = 0; Index < Vertices.GetNumVertices(); ++Index)
	{
		const FVector3f TangentX = FVector3f(Vertices.VertexTangentX(Index));
		const FVector3f TangentY = FVector3f(Vertices.VertexTangentY(Index));
		const FVector3f TangentZ = FVector3f(Vertices.VertexTangentZ(Index));
		const bool bUnit = FMath::IsNearlyEqual(TangentX.Size(), 1.0f, 0.02f);
		const bool bOrthogonal = FMath::Abs(FVector3f::DotProduct(TangentX, TangentZ)) < 0.02f;
		const bool bHorizontal = FMath::Abs(TangentX.Z) < 0.02f;
		const bool bBitangentDown = TangentY.Z < -0.98f;
		if (!bUnit || !bOrthogonal || !bHorizontal || !bBitangentDown)
		{
			const FVector3f P = Positions.VertexPosition(Index);
			AddError(FString::Printf(TEXT("vertex %u at (%.1f, %.1f, %.1f): tangent (%.2f, %.2f, %.2f), bitangent (%.2f, %.2f, %.2f), normal (%.2f, %.2f, %.2f)"),
				Index, P.X, P.Y, P.Z, TangentX.X, TangentX.Y, TangentX.Z, TangentY.X, TangentY.Y, TangentY.Z, TangentZ.X, TangentZ.Y, TangentZ.Z));
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
