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

// ---------------------------------------------------------------------------
// The saved master lists only the nodes the script builds. The script empties the graph before it rebuilds it; the
// engine's UMaterialEditingLibrary::DeleteAllMaterialExpressions loops over the material's expression array while each
// delete removes from it, so it skips nodes, and every rebuild before the fix left part of the old graph in the asset
// (19 expressions after G353's first rebuild, 7 of them the previous graph's, ObjectRadius and ObjectOrientation among
// them). Unconnected nodes compile into nothing, but an audit of the master finds them. The count per class is the
// script's (Scripts/setup_weather_materials.py, setup_billboard): change both together.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBillboardMasterOnlyItsGraphTest, "VoxelWorlds.Scatter.BillboardMaster.HoldsOnlyItsGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBillboardMasterOnlyItsGraphTest::RunTest(const FString& Parameters)
{
	UMaterial* Master = LoadObject<UMaterial>(nullptr, FVoxelBillboardMeshGenerator::BillboardMaterialPath);
	if (!TestNotNull(TEXT("the billboard master loads"), Master))
	{
		return false;
	}

	// What setup_billboard builds, by class name: 12 expressions
	const TMap<FString, int32> Expected = {
		{TEXT("MaterialExpressionTextureSampleParameter2D"), 1},	// BaseTexture
		{TEXT("MaterialExpressionLocalPosition"), 1},
		{TEXT("MaterialExpressionBounds"), 1},
		{TEXT("MaterialExpressionConstant3Vector"), 1},				// the local up, (0, 0, 1)
		{TEXT("MaterialExpressionTransform"), 1},					// local to world
		{TEXT("MaterialExpressionObjectPositionWS"), 1},
		{TEXT("MaterialExpressionPerInstanceRandom"), 1},
		{TEXT("MaterialExpressionTime"), 1},
		{TEXT("MaterialExpressionCollectionParameter"), 3},			// WindDirection, WindIntensity, GustFactor
		{TEXT("MaterialExpressionCustom"), 1},						// BillboardWind
	};
	int32 ExpectedTotal = 0;
	for (const TPair<FString, int32>& Pair : Expected)
	{
		ExpectedTotal += Pair.Value;
	}

	TMap<FString, int32> Found;
	for (const UMaterialExpression* Expression : Master->GetExpressions())
	{
		if (!Expression)
		{
			continue;
		}
		TestFalse(FString::Printf(TEXT("%s: no ObjectRadius anywhere in the master"), *Expression->GetName()),
			Expression->IsA<UMaterialExpressionObjectRadius>());
		TestFalse(FString::Printf(TEXT("%s: no ObjectOrientation anywhere in the master"), *Expression->GetName()),
			Expression->IsA<UMaterialExpressionObjectOrientation>());
		Found.FindOrAdd(Expression->GetClass()->GetName())++;
	}

	TestEqual(TEXT("the master's expression count is the script's"), Master->GetExpressions().Num(), ExpectedTotal);
	for (const TPair<FString, int32>& Pair : Found)
	{
		TestEqual(FString::Printf(TEXT("%s nodes"), *Pair.Key), Pair.Value, Expected.FindRef(Pair.Key));
	}
	for (const TPair<FString, int32>& Pair : Expected)
	{
		TestEqual(FString::Printf(TEXT("%s nodes, as the script builds them"), *Pair.Key), Found.FindRef(Pair.Key), Pair.Value);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
