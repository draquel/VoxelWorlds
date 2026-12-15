// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelCaveTypes.h"
#include "VoxelCoreTypes.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"

class IVoxelWorldMode;
class UVoxelCaveConfiguration;
class UVoxelWorldConfiguration;

/**
 * The fixed values of the cave entrances' rule (D241), in world units and degrees: what FVoxelCaveEntrances::ComputeCell
 * walks and tests by. The settings (FVoxelCaveEntranceSettings) hold the rest.
 */
namespace VoxelCaveEntranceRules
{
	/** The length of one step of a tunnel's walk */
	inline constexpr float StepLength = 150.0f;
	/** How far a tunnel's heading wanders either way */
	inline constexpr float WanderDegrees = 20.0f;
	/** The length along the tunnel over which the wander's noise goes through one unit */
	inline constexpr float WanderPeriod = 4000.0f;
	/** The whole spread of the seeded jitter on a heading that follows the slope (half of it either way) */
	inline constexpr float HeadingJitterDegrees = 30.0f;
	/** How far over the water's surface a column's ground must stand */
	inline constexpr float WaterMargin = 200.0f;
	/** How far a column must be from any water body's footprint (a lake, a pond, a river reach; not the sea) */
	inline constexpr float WaterBodyClearance = 2000.0f;
	/** How far past the tunnel's radius a column must be from any conditioning */
	inline constexpr float ConditioningClearance = 500.0f;
	/** The ground over a step's tube under which the step must pass the column rules */
	inline constexpr float ShallowCover = 500.0f;
	/** How many steps in the open in a row (counted from the third step) make a tunnel come out of the ground */
	inline constexpr int32 OpenStepsToSurface = 3;
}

/** Why a candidate of a cell is not the cell's site (None: it is the site, or it was not walked because an earlier one reached) */
enum class EVoxelCaveEntranceReject : uint8
{
	/** The site, or a candidate not walked because a steeper one reached a cave */
	None,
	/** The cell has no site: its hash is over the settings' probability (every candidate carries it) */
	Probability,
	/** The column's ground is under the water's surface plus VoxelCaveEntranceRules::WaterMargin */
	UnderWater,
	/** A water body's footprint lies within VoxelCaveEntranceRules::WaterBodyClearance */
	WaterBody,
	/** Conditioning (a line's profile, a cleared point, a heightmap zone's weight) lies within the radius plus VoxelCaveEntranceRules::ConditioningClearance */
	Conditioning,
	/** The ground's slope is outside the settings' range */
	Slope,
	/** The walk came out into the open: VoxelCaveEntranceRules::OpenStepsToSurface steps in the open in a row */
	Surfaced,
	/** The walk reached no cave within the settings' longest tunnel */
	TooLong,
	/** The walk went under the world's floor */
	Floor,
	/** A step with less than VoxelCaveEntranceRules::ShallowCover of ground over its tube failed a column rule at its column */
	ShallowStep,
};

/** A cell's site: the mouth its tunnel opens at, the tunnel's walk and where it reached a cave. */
struct FVoxelCaveEntranceSite
{
	/** The lattice cell the site belongs to */
	FIntPoint Cell = FIntPoint::ZeroValue;
	/** Which of the cell's candidates it is (its index k, 0 for the first) */
	int32 Candidate = 0;
	/** The mouth: the candidate's X and Y, its ground (the relief's top where the world has the 3D relief) as Z */
	FVector Mouth = FVector::ZeroVector;
	/** The ground's slope at the mouth, in degrees */
	float SlopeDegrees = 0.0f;
	/** The tunnel's heading at the mouth before its wander, in degrees in [0, 360) */
	float HeadingDegrees = 0.0f;
	/** The step that stood in a cave: solid without the caves, air with them */
	FVector Arrival = FVector::ZeroVector;
	/** The generated height at the arrival's column less the arrival's Z */
	float ArrivalDepth = 0.0f;
	/** The tunnel's length along its walk to the arrival */
	float Length = 0.0f;
	/** The tube's axis: the mouth lifted by the tunnel's radius, then each step of the walk, the arrival last */
	TArray<FVector> Points;
	/** Points' box grown by the tunnel's radius */
	FBox Bounds = FBox(ForceInit);
};

/** What the rule gives for one lattice cell: its site if it has one, and what became of each of its candidates. */
struct FVoxelCaveEntranceCell
{
	/** The lattice cell */
	FIntPoint Cell = FIntPoint::ZeroValue;
	/** Whether a candidate's tunnel reached a cave */
	bool bHasSite = false;
	/** The site, valid while bHasSite */
	FVoxelCaveEntranceSite Site;
	/**
	 * One entry a candidate, in k's order, on every cell: why it is not the site (None for the site and for a candidate
	 * not walked; None for every candidate of a cell computed with no world mode, which has no site)
	 */
	TArray<EVoxelCaveEntranceReject> CandidateRejects;
	/** One entry a candidate, in k's order: its ground's slope in degrees (0 where a column rule or the probability rejected it before the slope was taken) */
	TArray<float> CandidateSlopes;
};

/**
 * Everything a cell's computation reads, as values: the world mode, the generation's parameters, the caves, the
 * sanitised entrance settings, and the conditioning and water gathered for the cell's gather bounds
 * (FVoxelCaveEntrances::GetCellGatherBounds). Copied onto a worker, it lets the rule run on any thread.
 */
struct FVoxelCaveEntranceContext
{
	/** The world mode, as the chunk manager holds it */
	TSharedPtr<const IVoxelWorldMode> WorldMode;
	/** The terrain noise (its seed hashes the cells) */
	FVoxelNoiseParams Noise;
	/** The world's voxel size */
	float VoxelSize = 100.0f;
	/** Whether the world's biomes are on */
	bool bEnableBiomes = false;
	/** The world's cave configuration when its caves are on, else null (no tunnel then reaches a cave). Not owned: kept alive by the world's configuration */
	const UVoxelCaveConfiguration* Caves = nullptr;
	/** The entrance settings, sanitised (FVoxelCaveEntranceSettings::Sanitized) */
	FVoxelCaveEntranceSettings Settings;
	/** The conditioning gathered over the cell's gather bounds */
	FVoxelConditioning Conditioning;
	/** The water levels gathered over the cell's gather bounds (grown as the 3D relief asks, FVoxelRelief3D::GrowWaterGatherBox) */
	FVoxelWaterLevels Water;
	/** The Z of the voxel grid's origin (the world configuration's WorldOrigin.Z): where the relief's top is walked */
	double GridOriginZ = 0.0;
	/** The world's floor (IVoxelWorldMode::GetWorldBounds().MinZ): a tunnel under it is dropped */
	double FloorZ = -1.0e9;
};

/**
 * What the shallow-step probe (FVoxelCaveEntrances::ProbeShallowSteps) found along one site's walk: a check for tests and
 * surveys, not part of the rule.
 */
struct FVoxelCaveEntranceShallowProbe
{
	/** The steps looked at: every point of the walk after the lifted mouth */
	int32 Steps = 0;
	/** The steps whose cover (the column's ground less the step's Z and the radius) is under VoxelCaveEntranceRules::ShallowCover */
	int32 Shallow = 0;
	/** One line for each shallow step whose column fails a column rule: the step (1 the first), its cover and the rule */
	TArray<FString> Violations;
};

/**
 * Cave entrances (D227, D241): seeded tunnels from the surface that end in a cave, on the heightmap worlds meshed smooth
 * (the infinite plane and the island) whose caves are on with an enabled layer. The settings are on the cave
 * configuration (FVoxelCaveEntranceSettings); this is where the worlds they apply to are decided, the save
 * fingerprint's term, and the rule that gives a lattice cell its site (ComputeCell). A world that has not turned them
 * on generates what it did and has no term.
 */
class VOXELGENERATION_API FVoxelCaveEntrances
{
public:
	/** The version of the fingerprint's term: moves when what the settings mean changes */
	static constexpr int32 Version = 1;

	/**
	 * The worlds cave entrances apply to: an infinite plane or an island with smooth meshing, caves on in the world and in
	 * its cave configuration, with at least one enabled layer. A planet and a block world ignore them (the settings warning
	 * says so).
	 *
	 * @param Config The world's configuration
	 * @return True when the world's caves can have entrances
	 */
	static bool AppliesToWorld(const UVoxelWorldConfiguration& Config);

	/**
	 * The save fingerprint's term of the entrance settings.
	 *
	 * @param Config The world's configuration
	 * @return "CaveEntrances=%d:%08X" (the version and the hash of the sanitised settings' description) when AppliesToWorld
	 *         and the entrances are on, else empty
	 */
	static FString GetFingerprintTerm(const UVoxelWorldConfiguration& Config);

	/**
	 * The lattice cell holding a world position: squares of the settings' cell size from the world's zero (not from
	 * the grid's origin).
	 *
	 * @param Settings The sanitised settings
	 * @param X World X
	 * @param Y World Y
	 * @return The cell (floor of X and Y over the cell size)
	 */
	static FIntPoint CellAt(const FVoxelCaveEntranceSettings& Settings, double X, double Y);

	/**
	 * The bounds a cell's conditioning and water are gathered over: the cell's square grown by the longest tunnel, the
	 * water body clearance, the tunnel's radius and two voxels, so that every column the rule tests (its candidates',
	 * its steps' and the discs around them) lies inside.
	 *
	 * @param Settings The sanitised settings
	 * @param VoxelSize The world's voxel size
	 * @param Cell The cell
	 * @return The bounds in world XY
	 */
	static FBox2D GetCellGatherBounds(const FVoxelCaveEntranceSettings& Settings, float VoxelSize, const FIntPoint& Cell);

	/**
	 * The rule for one cell (D241): the cell's candidates are hashed from the seed, each tested at its column (over the
	 * water, clear of water bodies and conditioning, inside the slope range), and the valid ones walked from the steepest
	 * down; the first whose tunnel reaches a cave is the cell's site. A walk descends at the settings' angle in steps,
	 * heading up the slope on steep ground, and is dropped where it comes into the open, goes under the floor, runs past
	 * the longest tunnel, or has a shallow step whose column fails a column rule. A pure function of the context: safe on
	 * any thread, the same result each time and whichever cells were computed before.
	 *
	 * @param Context What the cell's computation reads (its conditioning and water gathered for GetCellGatherBounds)
	 * @param Cell The cell
	 * @return The cell's result; no site when the context has no world mode
	 */
	static TSharedRef<const FVoxelCaveEntranceCell> ComputeCell(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell);

	/**
	 * Where a cell's candidate stands: hashed from the seed, the cell and the candidate's index into the cell's inner 80 %,
	 * as ComputeCell places it.
	 *
	 * @param Settings The sanitised settings
	 * @param Seed The world's noise seed
	 * @param Cell The cell
	 * @param Candidate The candidate's index k (0 for the first)
	 * @return The candidate's world X and Y
	 */
	static FVector2D CandidatePoint(const FVoxelCaveEntranceSettings& Settings, int32 Seed, const FIntPoint& Cell, int32 Candidate);

	/**
	 * A check for tests and surveys, not part of the rule: the column rules at a column, conditioning looked for on a 100 uu
	 * grid over the disc of the tunnel's radius plus VoxelCaveEntranceRules::ConditioningClearance (a line's profile over 0,
	 * a cleared point, a heightmap zone's weight over 0), independent of the rule's own reach computation.
	 *
	 * @param Context The cell's context
	 * @param X World X of the column
	 * @param Y World Y of the column
	 * @param Ground The column's ground
	 * @return Empty when the column passes, else the first rule it fails: "(a)" the ground under the water plus the margin,
	 *         "(b)" a water body within the clearance, "(c)" conditioning in the disc, with where
	 */
	static FString ProbeColumn(const FVoxelCaveEntranceContext& Context, double X, double Y, double Ground);

	/**
	 * A check for tests and surveys, not part of the rule: every step of a site's walk whose cover (its column's ground, asked
	 * directly, less the step's Z and the radius) is under VoxelCaveEntranceRules::ShallowCover must pass ProbeColumn. The
	 * rule computes the same test its own way; this one shares none of that computation.
	 *
	 * @param Context The context the site's cell was computed from
	 * @param Site The site
	 * @return The steps looked at, the shallow ones, and a line for each shallow step that fails (none on a correct rule)
	 */
	static FVoxelCaveEntranceShallowProbe ProbeShallowSteps(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site);
};
