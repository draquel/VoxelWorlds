// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionBounds.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionLocalPosition.h"
#include "Materials/MaterialExpressionObjectOrientation.h"
#include "Materials/MaterialExpressionObjectRadius.h"
#include "Materials/MaterialExpressionTransform.h"
#include "VoxelBillboardMeshGenerator.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

// ---------------------------------------------------------------------------
// The cross billboards' master as saved (/VoxelWorlds/Materials/M_Billboard_Master, which the parent's
// Scripts/setup_weather_materials.py writes): its wind, BillboardWind, leans a card by the card's own height (G353).
// The P3 master divided the vertex's height over the instance by ObjectRadius, which on the scatter's instanced
// components is the whole component's bounds radius (62 to 136 m on the demo's block world), not the card's: the lean
// at a card's top stayed under 0.012 mm in a storm. ObjectOrientation is the component's too. The card's own height is
// the instance's local bounds (the mesh's, the same for every instance of a type) and the vertex's local position; the
// instance's up and scale are the local up transformed to the world. What the material does with them is seen on
// screen (Saved/QA/g353/NOTES.md of the change); this test holds the saved asset to the inputs that make it possible.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBillboardMasterWindInputsTest, "VoxelWorlds.Scatter.BillboardMaster.WindReadsTheCard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBillboardMasterWindInputsTest::RunTest(const FString& Parameters)
{
	UMaterial* Master = LoadObject<UMaterial>(nullptr, FVoxelBillboardMeshGenerator::BillboardMaterialPath);
	if (!TestNotNull(TEXT("the billboard master loads"), Master))
	{
		return false;
	}
	const UMaterialEditorOnlyData* EditorData = Master->GetEditorOnlyData();
	if (!TestNotNull(TEXT("the master's editor data"), EditorData))
	{
		return false;
	}

	// The world position offset is the BillboardWind node
	const UMaterialExpressionCustom* Wind = Cast<UMaterialExpressionCustom>(EditorData->WorldPositionOffset.Expression);
	if (!TestNotNull(TEXT("the world position offset is a Custom node"), Wind))
	{
		return false;
	}
	TestEqual(TEXT("the node is BillboardWind"), Wind->Description, FString(TEXT("BillboardWind")));

	bool bReadsBoundsMin = false;
	bool bReadsBoundsMax = false;
	bool bReadsLocalPosition = false;
	bool bReadsInstanceUp = false;
	for (const FCustomInput& Input : Wind->Inputs)
	{
		const UMaterialExpression* Source = Input.Input.Expression;
		if (!Source)
		{
			continue;
		}
		// The primitive's quantities: on an instanced component they are the whole component's, not the card's
		TestFalse(FString::Printf(TEXT("input %s reads ObjectRadius (the component's bounds radius on a HISM)"), *Input.InputName.ToString()),
			Source->IsA<UMaterialExpressionObjectRadius>());
		TestFalse(FString::Printf(TEXT("input %s reads ObjectOrientation (the component's up on a HISM)"), *Input.InputName.ToString()),
			Source->IsA<UMaterialExpressionObjectOrientation>());

		if (const UMaterialExpressionBounds* Bounds = Cast<UMaterialExpressionBounds>(Source))
		{
			if (Bounds->Type == MEILB_InstanceLocal)
			{
				bReadsBoundsMin |= Input.Input.OutputIndex == UMaterialExpressionBounds::BoundsMinOutputIndex;
				bReadsBoundsMax |= Input.Input.OutputIndex == UMaterialExpressionBounds::BoundsMaxOutputIndex;
			}
		}
		if (const UMaterialExpressionLocalPosition* Local = Cast<UMaterialExpressionLocalPosition>(Source))
		{
			bReadsLocalPosition |= Local->LocalOrigin == ELocalPositionOrigin::Instance
				&& Local->IncludedOffsets == EPositionIncludedOffsets::ExcludeOffsets;
		}
		if (const UMaterialExpressionTransform* Transform = Cast<UMaterialExpressionTransform>(Source))
		{
			bReadsInstanceUp |= Transform->TransformSourceType == TRANSFORMSOURCE_Local && Transform->TransformType == TRANSFORM_World;
		}
	}
	TestTrue(TEXT("the card's height: the instance's local bounds' Min"), bReadsBoundsMin);
	TestTrue(TEXT("the card's height: the instance's local bounds' Max"), bReadsBoundsMax);
	TestTrue(TEXT("the vertex's height on the card: its local position in the instance, without offsets"), bReadsLocalPosition);
	TestTrue(TEXT("the instance's up and scale: a vector transformed from local to world"), bReadsInstanceUp);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
