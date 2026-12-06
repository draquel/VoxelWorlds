// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelScatterTypes.h"
#include "VoxelScatterConfiguration.generated.h"

/**
 * Configuration data asset for scatter definitions.
 *
 * Create this as a Data Asset in the Content Browser:
 *   Right-click -> Miscellaneous -> Data Asset -> VoxelScatterConfiguration
 *
 * Then assign it to your VoxelWorldConfiguration's ScatterConfiguration property.
 *
 * @see UVoxelWorldConfiguration
 * @see FScatterDefinition
 */
UCLASS(BlueprintType)
class VOXELCORE_API UVoxelScatterConfiguration : public UDataAsset
{
	GENERATED_BODY()

public:
	UVoxelScatterConfiguration();

	// ==================== Scatter Definitions ====================

	/**
	 * Array of scatter definitions.
	 * Each definition specifies a type of object to scatter (grass, rocks, trees, etc.)
	 * with placement rules, mesh, and variation settings.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter")
	TArray<FScatterDefinition> ScatterDefinitions;

	// ==================== Global Settings ====================

	/**
	 * Target spacing between surface sample points (cm).
	 * Lower = more samples = more potential spawn locations = higher density possible.
	 * Default 100cm gives good coverage without excessive sampling.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Sampling", meta = (ClampMin = "10.0", ClampMax = "500.0"))
	float SurfacePointSpacing = 100.0f;

public:
	/**
	 * Get scatter definition by ID.
	 * @param ScatterID ID to look up
	 * @return Pointer to definition or nullptr if not found
	 */
	const FScatterDefinition* GetScatterDefinition(int32 ScatterID) const;

	/**
	 * Validate configuration and log any issues.
	 * @return True if valid
	 */
	bool ValidateConfiguration() const;

	/** The cross billboards' master material, loaded by this path when a definition names none (FVoxelBillboardMeshGenerator) */
	static constexpr const TCHAR* DefaultBillboardMaterialPath = TEXT("/VoxelWorlds/Materials/M_Billboard_Master.M_Billboard_Master");

	/** At a cook, records the billboard master on each cross billboard (RecordBillboardMaterialsForCook); an editor save clears the records */
	virtual void PreSave(FObjectPreSaveContext SaveContext) override;

	/**
	 * Name the billboard master a cook must take (G349): each CrossBillboard definition's CookedBillboardMaterial becomes
	 * DefaultBillboardMaterialPath, if that asset exists; every other definition's is cleared. PreSave calls it at a cook
	 * only, so the cooked asset carries a soft reference the cooker follows where a type draws as a cross billboard, and
	 * none where no type does.
	 *
	 * @return The number of definitions that recorded it
	 */
	int32 RecordBillboardMaterialsForCook();

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
};
