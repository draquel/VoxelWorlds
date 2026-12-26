// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Misc/ScopeRWLock.h"
#include "VoxelCaveTypes.h"
#include "VoxelCoreTypes.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"
#include <atomic>

class IVoxelWorldMode;
class UVoxelCaveConfiguration;
class UVoxelWorldConfiguration;
struct FVoxelNoiseGenerationRequest;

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
	/** The headings' turn, in degrees: index i is turned by this times ceil(i / 2), to one side for odd i, the other for even (D246) */
	inline constexpr float HeadingTurnDegrees = 40.0f;
	/** How far each heading's wander phase moves from the candidate's, a heading index at a time */
	inline constexpr float HeadingPhaseStep = 37.0f;
	/** Whether the tube's floor is probed at half the radius to either side of the centre line as well */
	inline constexpr bool bProbeTubeSides = true;
	/**
	 * Whether the rule refuses a heading whose arrival is a pocket (FVoxelCaveEntrances::IsPocket's Pocket), taking the
	 * candidate's next deepest arrival instead (D247, G418)
	 */
	inline constexpr bool bRefusePockets = true;
	/**
	 * The most voxels a pocket fill may hold, whatever the tube and the voxel (G430): it changes no cap on a 75 uu voxel
	 * for a width to 1600, and bounds the fill at a small voxel (the formula gives about 1.4 million at 1600 on 10 uu)
	 */
	inline constexpr int32 PocketFillCeiling = 16384;
	/**
	 * The cells FVoxelCaveEntrances::IsPocket's fill may hold before it stops and answers Capped, for a site of either kind
	 * (through the floor or at its centre; a check, not part of the rule). The cap grows with the tube so that in open cave
	 * air the fill always reaches past T = R + 2V of the axis first. Of the grid's three axes one makes an angle with the
	 * tube's last segment whose sine is at least sqrt(2/3), so n = ceil(sqrt(1.5) T / V) + 1 voxels along it, on the side
	 * away from the axis, lead from the fill's first voxel to one more than n V sqrt(2/3) > T from the segment's line (the
	 * axis near its arrival is nearly straight: the walk turns about 1.5 degrees a step). A 6-connected fill takes every
	 * voxel within n steps of its first before any farther one, and there are (2n + 1)(2n^2 + 2n + 3) / 3 of those: the cap
	 * (575 at the default width of 350 on a 75 uu voxel, 4089 at a width of 1200 on it, 7175 at 1600), held to
	 * PocketFillCeiling: a small voxel's fill then answers Capped where the formula's would have told (G430).
	 *
	 * @param Width The tunnel's width, world units (the sanitised settings')
	 * @param VoxelSize The voxel size, world units (7, the cells one step from the first, where it is not over 0)
	 * @return The cap, in voxels
	 */
	inline int32 PocketFillCap(double Width, double VoxelSize)
	{
		const double Tube = 0.5 * FMath::Max(Width, 0.0) + 2.0 * FMath::Max(VoxelSize, 0.0);
		const double Steps = VoxelSize > 0.0 ? FMath::Min(FMath::Sqrt(1.5) * Tube / VoxelSize, 1.0e6) : 0.0;
		const int64 N = VoxelSize > 0.0 ? FMath::CeilToInt64(Steps) + 1 : 1;
		const int64 Cells = (2 * N + 1) * (2 * N * N + 2 * N + 3) / 3;
		return static_cast<int32>(FMath::Min<int64>(Cells, PocketFillCeiling));
	}
	/**
	 * How far the clear area at a mouth runs along the tunnel's heading, in world units (D249): the capsule of
	 * FVoxelCaveEntranceClearSegment reaches this far past the mouth, the settings' ClearRadius about it
	 */
	inline constexpr float ClearLength = 800.0f;
	/**
	 * How far a block world's tunnel is opened over its tube, in world units (D435): blocks round the tube's top down to
	 * whole steps, which leaves a standing player (176 uu tall) places too low to pass at the default width.
	 */
	inline constexpr float BlockHeadroomLift = 150.0f;
	/**
	 * The raise in whole voxels: the least number of them that covers BlockHeadroomLift, held to those ShallowCover holds.
	 * A raised ceiling comes out of the ground only over columns the rule tested for water and conditioning, which it did
	 * to ShallowCover of ground over a step's tube, and a world's voxel may be set up to 1000 uu.
	 *
	 * @param VoxelSize The voxel size, world units
	 * @return The voxels (3 at 50 uu, 2 at 75 and 100, 1 from 150 to 500, 0 over that); 0 where the voxel size is not over 0
	 */
	inline int32 BlockHeadroomVoxels(float VoxelSize)
	{
		return VoxelSize > 0.0f ? FMath::Min(FMath::CeilToInt32(BlockHeadroomLift / VoxelSize), FMath::FloorToInt32(ShallowCover / VoxelSize)) : 0;
	}
}

/**
 * The voxel grid the chunks hold (D245): the voxel of grid index G stands for the world position Origin + G x VoxelSize,
 * Origin being the world configuration's WorldOrigin (a chunk's voxel (x, y, z) is G = the chunk's coordinate x the chunk
 * size + (x, y, z), at FVoxelNoiseGenerationRequest::GetChunkWorldPosition() + (x, y, z) x VoxelSize, where the CPU
 * generator samples it; FVoxelSurfaceQuery::GenerateVoxelAt at that position gives the chunk's voxel). The cave entrance
 * rule, its checks and the survey read the field at these points, never between them.
 */
namespace VoxelCaveEntranceLattice
{
	/**
	 * @param Origin The grid's origin (WorldOrigin)
	 * @param VoxelSize The voxel size
	 * @param Position A world position
	 * @return The grid index of the voxel nearest the position (each axis rounded half up)
	 */
	inline FIntVector Nearest(const FVector& Origin, double VoxelSize, const FVector& Position)
	{
		const FVector Grid = (Position - Origin) / VoxelSize;
		return FIntVector(FMath::FloorToInt32(Grid.X + 0.5), FMath::FloorToInt32(Grid.Y + 0.5), FMath::FloorToInt32(Grid.Z + 0.5));
	}

	/**
	 * @param Origin The grid's origin (WorldOrigin)
	 * @param VoxelSize The voxel size
	 * @param Position A world position
	 * @return The grid index of the lower corner of the grid cell holding the position (each axis floored)
	 */
	inline FIntVector Lower(const FVector& Origin, double VoxelSize, const FVector& Position)
	{
		const FVector Grid = (Position - Origin) / VoxelSize;
		return FIntVector(FMath::FloorToInt32(Grid.X), FMath::FloorToInt32(Grid.Y), FMath::FloorToInt32(Grid.Z));
	}

	/**
	 * @param Origin The grid's origin (WorldOrigin)
	 * @param VoxelSize The voxel size
	 * @param Index A grid index
	 * @return The world position the index's voxel stands for
	 */
	inline FVector PositionOf(const FVector& Origin, double VoxelSize, const FIntVector& Index)
	{
		return Origin + FVector(Index) * VoxelSize;
	}
}

/**
 * Why the floor rule refused one heading of a candidate (FVoxelCaveEntrances::WalkCandidate): a diagnostic for surveys,
 * not stored in a cell.
 */
enum class EVoxelCaveEntranceFloorRefusal : uint8
{
	/** The heading was not refused by the floor (it arrived, or ended by another reject) */
	None,
	/** An opening in the tube's floor onto a cave (rock without the caves) over a drop greater than the settings' */
	CaveDrop,
	/** An opening in the tube's floor onto the open (air without the caves) over a drop greater than the settings' */
	OpenDrop,
	/** At a step in a cave, the cave's floor stands over the tube's floor by more than the settings' drop */
	CaveFloorHigh,
	/** At a step in a cave, no floor lies within the settings' drop under the tube's floor */
	NoCaveFloor,
	/** An opening onto a cave under the first half step, with no step before it for the tunnel to end at */
	FirstHalfStep,
};

/**
 * What FVoxelCaveEntrances::IsPocket's fill of cave air from a site's arrival found: the rule refuses an arrival that is a
 * Pocket (with the context's bRefusePockets, D247) and keeps the other three; tests and surveys read it too. R is the
 * tunnel's radius, V the voxel size.
 */
enum class EVoxelCaveEntrancePocket : uint8
{
	/**
	 * The fill reached cave air farther than R + 2V from the tube's axis: the tunnel opens into a cave that goes on. Also
	 * the answer for a site with no points, and for a context with no world mode (with a warning)
	 */
	Open,
	/** The fill ran out of cave air with every voxel within R + 2V of the axis: the tunnel ends in a pocket */
	Pocket,
	/**
	 * The fill held VoxelCaveEntranceRules::PocketFillCap voxels, every one within R + 2V of the axis, before it could
	 * tell: cave air that runs along the tube's footprint further than the cap reaches
	 */
	Capped,
	/** The fill's first voxel, the arrival's nearest, is not cave air (rock with the caves, or air without them) */
	NotCaveAir,
};

/**
 * @param State A pocket state
 * @return Its name for logs and survey files: "open", "pocket", "capped" or "not_cave"
 */
inline const TCHAR* LexToString(EVoxelCaveEntrancePocket State)
{
	switch (State)
	{
	case EVoxelCaveEntrancePocket::Pocket: return TEXT("pocket");
	case EVoxelCaveEntrancePocket::Capped: return TEXT("capped");
	case EVoxelCaveEntrancePocket::NotCaveAir: return TEXT("not_cave");
	default: return TEXT("open");
	}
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
	/**
	 * No heading of the candidate arrived and the floor refused at least one: an opening in the tube's floor onto a drop over
	 * the settings' (a cave's or the open's), or a cave reached with no floor within the drop of the tube's floor
	 */
	NoFloor,
	/**
	 * Every heading of the candidate that arrived ended in a pocket (FVoxelCaveEntrances::IsPocket's Pocket), with the
	 * context's bRefusePockets (D247, G418), whatever the other headings' rejects were
	 */
	Pocket,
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
	/** The tunnel's heading at the mouth before its wander (its turn included), in degrees in [0, 360) */
	float HeadingDegrees = 0.0f;
	/** Which of the candidate's headings the tunnel took (0 the first) */
	int32 Heading = 0;
	/** Whether the tunnel arrived through its own floor: Arrival is then the cave's point under the opening, and Points end at the step over it */
	bool bThroughFloor = false;
	/**
	 * Where the tunnel stood in a cave: the last step, whose nearest grid voxel is solid without the caves and air with
	 * them; or where the tunnel arrived through its floor, the grid voxel under the tube's floor where the cave opened (the
	 * first voxel the tube does not carve, at or under the one nearest the point half a voxel under the floor), read with
	 * the tube the tunnel ends with, and air up its column to the tube
	 */
	FVector Arrival = FVector::ZeroVector;
	/** The generated height at the arrival's column less the arrival's Z */
	float ArrivalDepth = 0.0f;
	/** The tunnel's length along its walk to its last point */
	float Length = 0.0f;
	/** The tube's axis: the mouth lifted by the tunnel's radius, then each step of the walk; the arrival last unless bThroughFloor */
	TArray<FVector> Points;
	/** Points' box grown by the tunnel's radius */
	FBox Bounds = FBox(ForceInit);
};

/**
 * The clear area at one cave entrance, in XY: a capsule, the points within the entrance settings' ClearRadius of the
 * segment from A to B (D249, G428). A is the mouth; B is A plus VoxelCaveEntranceRules::ClearLength along the XY of the
 * tube's first step (the site's Points[1] - Points[0]), so the area covers the opening on the tunnel's side. A site with
 * one point, or whose first step is vertical, has B = A: the capsule is then the disc about the mouth. Scatter places
 * nothing on the ground in it (FScatterExtractionContext::GatherEntranceMouths) and a block world's trees are not planted
 * in it (FVoxelTreeClearings, D435).
 */
struct VOXELGENERATION_API FVoxelCaveEntranceClearSegment
{
	/** The mouth's XY */
	FVector2D A = FVector2D::ZeroVector;
	/** The segment's far end: A, or A plus ClearLength along the tube's first step in XY */
	FVector2D B = FVector2D::ZeroVector;

	/**
	 * The segment of a site.
	 * @param Site A cave entrance site (its Mouth and Points)
	 * @return A at the mouth's XY, B as the type's comment says
	 */
	static FVoxelCaveEntranceClearSegment FromSite(const FVoxelCaveEntranceSite& Site);

	/**
	 * The squared XY distance from a point to the segment (to A when B = A).
	 * @param Point A position in XY, world units
	 * @return The squared distance, in uu^2
	 */
	double DistSquaredTo(const FVector2D& Point) const
	{
		const FVector2D AB = B - A;
		const double LengthSquared = AB.SizeSquared();
		const double T = LengthSquared > 0.0 ? FMath::Clamp(FVector2D::DotProduct(Point - A, AB) / LengthSquared, 0.0, 1.0) : 0.0;
		return FVector2D::DistSquared(Point, A + AB * T);
	}

	/**
	 * The squared XY distance from a box to the segment.
	 * @param Box A box in XY, world units
	 * @return The squared distance, in uu^2: 0 where they meet
	 */
	double DistSquaredToBox(const FBox2D& Box) const;

	/** Whether both ends are equal, exactly */
	bool operator==(const FVoxelCaveEntranceClearSegment& Other) const
	{
		return A == Other.A && B == Other.B;
	}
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
	/**
	 * The voxel grid's origin (the world configuration's WorldOrigin): the rule reads the field at the grid's points
	 * (VoxelCaveEntranceLattice), and the relief's top is walked on the grid's Zs
	 */
	FVector GridOrigin = FVector::ZeroVector;
	/** The world's floor (IVoxelWorldMode::GetWorldBounds().MinZ): a tunnel under it is dropped */
	double FloorZ = -1.0e9;
	/** Whether the walk probes the tube's floor to either side (VoxelCaveEntranceRules::bProbeTubeSides; a survey may set it) */
	bool bProbeTubeSides = VoxelCaveEntranceRules::bProbeTubeSides;
	/** Whether the rule refuses a heading that arrives in a pocket (VoxelCaveEntranceRules::bRefusePockets; a test or a survey may clear it) */
	bool bRefusePockets = VoxelCaveEntranceRules::bRefusePockets;
};

/**
 * What the floor probe (FVoxelCaveEntrances::ProbeFloor) found along one site's tube: a check for tests and surveys, not
 * part of the rule.
 */
struct FVoxelCaveEntranceFloorProbe
{
	/** The points of the tube's floor looked at */
	int32 Probes = 0;
	/**
	 * The greatest drop under an opening in the tube's floor, onto a cave or the open, in world units: from the floor to the
	 * top face of the first solid voxel (its grid point plus half a voxel)
	 */
	float DeepestDrop = 0.0f;
	/** At a centre arrival, how far the cave's floor stands over the tube's, in world units (0 where the tube's floor is air) */
	float ArrivalRise = 0.0f;
	/**
	 * One line for each opening with no solid voxel whose grid point lies within the bound and the tolerance under the
	 * tube's floor, with its point
	 */
	TArray<FString> Violations;
};

/**
 * The columns of a tube's floor one measure of FVoxelCaveEntrances::ProbeFloorWidth finds cut: a diagnostic for tests and
 * surveys, not part of the rule. Distances in world units.
 */
struct FVoxelCaveEntranceFloorCuts
{
	/** The columns cut by this measure */
	int32 Columns = 0;
	/**
	 * Of them, those whose station lies less than FVoxelCaveEntranceFloorWidth::JoinDistance back from the arrival (the
	 * boundary midway between two stations, a quarter step under JoinDistance: the stations stand every half step)
	 */
	int32 AtJoin = 0;
	/** Of them, those whose station lies JoinDistance or more back from the arrival */
	int32 BeforeJoin = 0;
	/** Of them, those whose opening is cave air: its voxel solid without the caves (classed only where the read had that test) */
	int32 Underground = 0;
	/** Of the underground ones, those at the join and those before it */
	int32 UndergroundAtJoin = 0;
	int32 UndergroundBeforeJoin = 0;
	/** Of them, those whose opening is open air: its voxel air without the caves too (the ground at the mouth, an overhang) */
	int32 AtSurface = 0;
	/**
	 * The deepest cut's drop: from this measure's floor to the top face of the first solid voxel under the opening (its grid
	 * point plus half a voxel), or to the scan's end (FVoxelCaveEntranceFloorWidth::ScanDepth under the round floor) where none
	 */
	float DeepestDrop = 0.0f;
	/** The deepest cut's station: its distance back from the arrival along the axis */
	float DeepestBack = 0.0f;
	/** The deepest cut's column: its horizontal offset from the axis, positive to the left (the rule's left, (-dir.Y, dir.X)) */
	float DeepestOffset = 0.0f;
};

/**
 * What FVoxelCaveEntrances::ProbeFloorWidth found across one site's tube (G433): a diagnostic for tests and surveys, not
 * part of the rule. A column is cut where its first voxel under the tube's floor is an opening and no solid voxel lies
 * within the drop and the tolerance under the floor, by two measures: from the round floor at the column (the tube's
 * circle, rising toward the wall) and from the centre floor (the axis less the radius).
 */
struct FVoxelCaveEntranceFloorWidth
{
	/** How far back from the arrival a cut is still at the join, world units */
	static constexpr float JoinDistance = 150.0f;
	/** How far under the round floor a cut column is read for its depth, world units (past it the drop is reported as this) */
	static constexpr float ScanDepth = 2000.0f;

	/** The stations read along the axis */
	int32 Stations = 0;
	/** The columns read (the grid columns the offsets fall in, each once a site) */
	int32 Columns = 0;
	/** The columns an offset fell in that lie beside the tube at the station (outside its radius there): not read as floor */
	int32 OutsideTube = 0;
	/** The arrival's own station, not read: the axis point's index (the step), INDEX_NONE where no station is the arrival's */
	int32 ExcludedStep = INDEX_NONE;
	/** Whether the excluded station is the middle of the segment before ExcludedStep (else the step itself) */
	bool bExcludedMiddle = false;
	/** Through the floor: whether the opening lies under the middle half a step past the last point (else under the last point) */
	bool bArrivalAtMiddle = false;
	/** Through the floor: whether the opening's column matched the rule's floor points at both axis points (the Z, then the last point, decided) */
	bool bArrivalAmbiguous = false;
	/** Through the floor: whether the opening's column matched none of the rule's floor points (the reach past the last point decided) */
	bool bArrivalUnmatched = false;
	/** The grid columns more than one station's offsets fell in (each read once, at the nearest station) */
	int32 SharedColumns = 0;
	/** The cuts measured from the round floor at each column */
	FVoxelCaveEntranceFloorCuts Round;
	/** The cuts measured from the centre floor */
	FVoxelCaveEntranceFloorCuts Centre;
	/**
	 * The columns cut on the rule's three lines (the centre and half the radius either side) read as the existing check
	 * reads them (bThreeLines: the rule's floor points, the drop from them): 0 on a correct rule
	 */
	int32 OnLines = 0;
	/** The columns cut from the round floor within half the radius of the axis and on none of the three lines (the rule reads none of them) */
	int32 BetweenLines = 0;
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
 * Cave entrances (D227, D241): seeded tunnels from the surface that end in a cave, on the heightmap worlds (the infinite
 * plane and the island, meshed smooth or as blocks, D435) whose caves are on with an enabled layer. The settings are on
 * the cave configuration (FVoxelCaveEntranceSettings); this is where the worlds they apply to are decided, the save
 * fingerprint's term, and the rule that gives a lattice cell its site (ComputeCell). A world that has not turned them
 * on generates what it did and has no term.
 *
 * An instance is a world's store of computed cells (Create): the cells are computed elsewhere (ComputeCell) and stored
 * here, the first stored kept; the generators build a chunk's tube rows from the stored cells
 * (FVoxelChunkEntranceSegments) and the single-voxel reader carves from them. Every member is thread-safe: the store is
 * read and written from the game thread, the generation workers and the render thread. Cells are never removed during
 * the world's life.
 *
 * On a block world the store also holds the headroom (GetHeadroomVoxels, D435): the rows open each tunnel that many voxels
 * over its tube, so that a standing player passes under the stepped ceiling. The rule and its checks (ComputeCell, the
 * floor, the pocket, VoxelCaveEntranceCarve::CarvesToAir) read the tube without the raise: the sites are the ones a smooth
 * world gets, and the floor does not move.
 */
class VOXELGENERATION_API FVoxelCaveEntrances : public TSharedFromThis<FVoxelCaveEntrances>
{
public:
	/**
	 * The version of the fingerprint's term: moves when what the settings mean changes. 2: the arrival at a floor and the
	 * headings (D245, D246). 3: a middle arrival's drop measured from the end cap's bottom (G425), the walk's test of a
	 * tube voxel at the world floor's fade (G426), and a heading that arrives in a pocket refused (D247, G418)
	 */
	static constexpr int32 Version = 3;

	/**
	 * The worlds cave entrances apply to: an infinite plane or an island, whatever its meshing (a block world included,
	 * D435), caves on in the world and in its cave configuration, with at least one enabled layer. A planet ignores them
	 * (the settings warning says so).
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
	 *         and the entrances are on, else empty; on a block world ":L%d" follows, the headroom in voxels (D435), so that
	 *         a save made with another raise is refused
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
	 * down; the first with a heading whose tunnel reaches a cave is the cell's site. A candidate is walked on each of the
	 * settings' headings (D246), and of those that arrive the one whose arrival lies deepest under the generated height is
	 * kept, the lower heading on a tie; with the context's bRefusePockets the arrivals are taken from the deepest down (ties
	 * by the lower heading) and the first whose IsPocket is not Pocket is kept, and a candidate whose every arrival is a
	 * pocket carries Pocket and gives way to the next (D247, G418). A walk descends at the settings' angle in steps, heading
	 * up the slope on steep ground, and is dropped where it comes into the open, goes under the floor, runs past the longest tunnel, or has a
	 * shallow step whose column fails a column rule. It arrives where a step stands in a cave with the cave's floor within
	 * the settings' drop of the tube's floor, under it or over it, or where the tube's floor, probed every half step under
	 * the centre line and (with the context's bProbeTubeSides) half the radius to either side, opens onto a cave whose
	 * floor lies within the drop; an opening onto a greater drop, a cave's or the open's, refuses the heading, as does a
	 * step in a cave whose floor lies farther from the tube's (D245). Every one of these solid-or-air reads is of a voxel
	 * of the grid the chunks hold (VoxelCaveEntranceLattice), never of a point between them. A candidate none of whose headings
	 * arrives carries NoFloor where the floor refused any of them, else its first heading's reject. A pure function of the
	 * context: safe on any thread, the same result each time and whichever cells were computed before.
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

	/**
	 * A check for tests and surveys: one heading of one candidate walked, as ComputeCell walks it. The candidate's column
	 * rules and slope are tested first, as ComputeCell tests them. The heading's arrival is not asked whether it is a
	 * pocket: the walk does not refuse pockets (ComputeCell does, over a candidate's arrived headings; IsPocket asks).
	 *
	 * @param Context What the cell's computation reads
	 * @param Cell The cell
	 * @param Candidate The candidate's index k (0 for the first), held to 0 .. the settings' Candidates - 1 as ComputeCell walks them
	 * @param Heading The heading's index (0 the first), held at 0 or over and not to the settings' Headings
	 * @param OutSite The site the walk gives, filled (with its cell) when it arrives
	 * @param OutRefusal Where not null, set to why the floor refused the heading (None where it did not): a diagnostic for
	 *        surveys
	 * @return None when the walk arrived, else why the candidate or this heading did not: a column, probability or slope
	 *         reject, a walk's reject, or NoFloor where the floor refused the heading (Probability, with a warning, when the
	 *         context has no world mode)
	 */
	static EVoxelCaveEntranceReject WalkCandidate(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell, int32 Candidate, int32 Heading,
		FVoxelCaveEntranceSite& OutSite, EVoxelCaveEntranceFloorRefusal* OutRefusal = nullptr);

	/**
	 * A check for tests and surveys, not part of the rule: the tube's floor of a site read again on the voxel grid
	 * (VoxelCaveEntranceLattice) by the single-voxel reader (with the caves, without the tunnels) and the tube's own carve
	 * (VoxelCaveEntranceCarve::CarvesToAir over the site's axis, at each voxel's floor fade), sharing none of the walk's code, as a chunk generated with
	 * the site's tunnel holds it. At the middle of each segment of the axis and at each point after the lifted mouth, under
	 * the centre line and half the radius to either side whatever the context's bProbeTubeSides, the voxel nearest the
	 * point half a voxel under the tube's floor and the voxels down its column are read: the first that the tube does not
	 * carve is the first voxel under the floor, and an opening where it is air; under an opening the column is read down a
	 * voxel at a time to the first solid voxel. At a centre arrival the rise of the cave's floor over the tube's is read on
	 * the arrival's column.
	 *
	 * @param Context The context the site's cell was computed from
	 * @param Site The site
	 * @param Tolerance Added to the settings' drop: an opening is a violation where no solid voxel's grid point lies within
	 *        the drop and the tolerance under the tube's floor (a voxel of tolerance is the chunk check's limit)
	 * @return The points looked at, the deepest drop under an opening, the rise at a centre arrival, and a line for each
	 *         opening over the limit (none on a correct rule)
	 */
	static FVoxelCaveEntranceFloorProbe ProbeFloor(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site, float Tolerance);

	/**
	 * A check for tests and surveys, not part of the rule (G433): the tube's floor read across its full width over any solid
	 * test. Stations: the middle of each segment of the axis and each point after the lifted mouth, every half step.
	 *
	 * The full width (the default): at each station the grid columns that the rule's three lines (the centre and half the
	 * radius either side) and every voxel across inside the radius (offsets of a voxel times k, both sides) fall in. Each
	 * column is read once a site, at the station nearest it along the axis of those whose offsets fall in it and whose radius
	 * reaches it (a tie to the station farther back): two stations lie under a voxel apart horizontally, so one hole is not
	 * counted both at the join and before it. Everything is taken at the column actually read: its offset from the axis, and the tube's floor in
	 * it, the lowest point of the vertical column that the carve removes (VoxelCaveEntranceCarve: a capsule of the radius
	 * about each segment), which on a descending axis lies R / cos(descent) under the axis at the centre, deeper than the
	 * circle across the axis; the floor a walker meets in that column, so a drop is right at any descent angle. A column
	 * outside the radius at the station is beside the tube, not under it: counted in OutsideTube, not read. The first voxel
	 * under the floor is the voxel nearest the point half a voxel under it, or the first down the column the site's own tube
	 * leaves (CarvesToAir), and an opening where it is air; under an opening the column is read down to the first solid voxel
	 * the tube does not carve. Cut from the round floor where that voxel's grid point lies more than the drop and the
	 * tolerance under the column's floor; cut from the centre floor where it lies that far under the tube's floor under the
	 * axis at the column's place along it (the lowest line of the tube, what a walker stands on).
	 *
	 * bThreeLines: the rule's three lines as the existing check reads them (CheckTubeFloor, ProbeFloor): the rule's floor
	 * points (under the axis by R, and R sqrt(3)/2 at the sides), the drop measured from them. The full width also runs this
	 * read for OnLines.
	 *
	 * The arrival, from which the distance back is measured along the axis, is placed where the tunnel opens: at a centre
	 * arrival the last point (the step standing in the cave); through the floor, the axis point over the opening (the opening
	 * is a voxel about R + V/2 under the axis), which is the last point where the rule arrived at the step and the middle of
	 * the segment it would have walked next, half a step past the last point, where it arrived at that middle. Which is read
	 * from the opening's voxel: its grid X and Y are those of the voxel nearest one of the rule's floor points
	 * (ProbeTubeFloor: the centre line and half the radius either side) at its axis point, compared at both (the next
	 * segment's direction carried on from the turn between the last two, at the settings' descent); where both match, the
	 * opening's Z (the first voxel down the column the end's tube leaves), then the last point; where neither matches, the
	 * opening's reach past the last point against a quarter step, and bArrivalUnmatched is set. The arrival's own station
	 * is not read, nor the opening's own column wherever it falls: through the floor it is the
	 * opening the rule arrived through (whose column the rule holds within the drop, joined to the tube by OpensIntoTube);
	 * at a centre arrival the step stands in the cave, whose floor the rule reads in the step's column alone
	 * (CaveFloorWithinDrop) and which may lie under the tube's about it. A through-floor arrival at the middle has no station
	 * of its own; its last point, half a step back, is read. Every station lies a whole number of half steps back from the
	 * arrival, and a cut is at the join where its station is under JoinDistance back (the boundary a quarter step under it).
	 *
	 * Reads only the context's grid origin, voxel size, width, drop, descent and bProbeTubeSides, and its world mode's floor
	 * where it has a world mode (the tube's carve at each voxel's floor fade, G426; none without a world mode).
	 *
	 * @param Context The context the site's cell was computed from
	 * @param Site A site of either kind
	 * @param IsSolid Whether a lattice voxel (VoxelCaveEntranceLattice) is solid with the caves and without the tunnels (a chunk
	 *        generated without the store, or the single-voxel reader); the site's own carve is applied here
	 * @param Tolerance Added to the settings' drop (a voxel of tolerance is the chunk check's limit, and ProbeFloor's with it)
	 * @param bThreeLines Read the rule's three lines alone, as the existing check reads them
	 * @param IsSolidWithoutCaves Where set, whether a lattice voxel is solid without the caves: each cut is classed by its
	 *        opening's voxel (the first under the floor), as the rule classes an opening (ProbeTubeFloor's cave or open):
	 *        underground where it is rock without the caves (a cave cuts the floor), at the surface where it is air without
	 *        them too. A cave that breaks the surface there reads underground where its first voxel is still rock without
	 *        the caves; open air under an overhang of the 3D relief reads at the surface. Unset: the cuts are not classed
	 * @return The stations and columns read, the cuts by each measure and class, those on and between the rule's lines, the
	 *         columns beside the tube, and the station not read
	 */
	static FVoxelCaveEntranceFloorWidth ProbeFloorWidth(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site,
		TFunctionRef<bool(const FIntVector&)> IsSolid, float Tolerance, bool bThreeLines = false,
		const TFunction<bool(const FIntVector&)>& IsSolidWithoutCaves = TFunction<bool(const FIntVector&)>());

	/**
	 * Whether a site opens into a pocket, whichever way it arrived (through its floor or at its centre): the one pocket
	 * definition (G419), which ComputeCell asks of a candidate's arrived headings with the context's bRefusePockets (D247),
	 * and tests and surveys ask of a site. A 6-connected fill of cave air (air with the caves over rock without them, read
	 * by the single-voxel reader without the tunnels; the reader sets no underground flag) on the voxel grid
	 * (VoxelCaveEntranceLattice) from the arrival's nearest voxel, which must itself be cave air, until it reaches a voxel
	 * farther than R + 2V from the tube's axis, runs out of cave air, or holds VoxelCaveEntranceRules::PocketFillCap
	 * voxels (FillPocket over that test). The drop's bound keeps a cave straight under an opening inside the tube's
	 * footprint, so only a cave that spreads sideways reaches past that line; a centre arrival can likewise end in a cave
	 * no wider than the tube. The floor rule asks for a floor, not for a cave that goes on; the pocket refusal asks that the
	 * cave reach past the tube.
	 *
	 * @param Context The context the site's cell was computed from
	 * @param Site A site of either kind
	 * @return Open where the fill reached cave air beyond R + 2V of the axis; Pocket where it ran out of cave air first;
	 *         Capped where it held the cap's voxels first; NotCaveAir where the arrival's nearest voxel is not cave air.
	 *         Open for a site with no points, and (with a warning) for a context with no world mode
	 */
	static EVoxelCaveEntrancePocket IsPocket(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site);

	/**
	 * The pocket fill from a site's arrival over any cave-air test (the one pocket definition, G419; IsPocket is it over the
	 * single-voxel reader): a 6-connected fill on the voxel grid (VoxelCaveEntranceLattice) from the arrival's nearest voxel.
	 * Open when a cave voxel lies past R + 2V of the tube's axis, Pocket when the fill ends first, Capped at Cap voxels
	 * held, NotCaveAir when the start is not cave air. Reads only the context's grid origin, voxel size and width.
	 *
	 * @param Context The context the site's cell was computed from
	 * @param Site A site of either kind
	 * @param IsCaveAir Whether a lattice voxel (VoxelCaveEntranceLattice) is cave air
	 * @param Cap The fill's limit, voxels
	 * @param OutVisited Voxels the fill looked at (each asked of IsCaveAir once; for the cost line)
	 * @return The fill's verdict (Open, with no voxel looked at, for a site with no points)
	 */
	static EVoxelCaveEntrancePocket FillPocket(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site,
		TFunctionRef<bool(const FIntVector&)> IsCaveAir, int32 Cap, int32& OutVisited);

	/**
	 * A cell's site's rank among its valid candidates (those the walk read: no column, probability or slope reject; a
	 * candidate refused as Pocket was walked and arrived, so it is valid), steepest first, ties by the lower k (0: the
	 * steepest), as ComputeCell walks them. A diagnostic for surveys.
	 *
	 * @param Cell A computed cell
	 * @param OutSteepestValidSlope The steepest valid candidate's slope, degrees (-1 for a cell with no site)
	 * @return The rank; INDEX_NONE without a site
	 */
	static int32 GetKeptRank(const FVoxelCaveEntranceCell& Cell, float& OutSteepestValidSlope);

	/**
	 * The world floor's fade on the tube's carve at a height (D228, G426), the one definition the walk, the floor checks
	 * and the surveys read: where the world mode has an underground depth, FVoxelCPUNoiseGenerator::GetCaveFloorFade of
	 * the height over its floor in voxels (single precision, as the single-voxel reader forms it) under
	 * VOXELGEN_CAVE_FLOOR_FADE_VOXELS; 1 above that, and in a world without a floor. Pass it to
	 * VoxelCaveEntranceCarve::CarvesToAir for the voxel asked about.
	 *
	 * @param WorldMode The world mode, or null (no floor)
	 * @param VoxelSize The voxel size
	 * @param Z The voxel's world Z
	 * @return The fade, 0 .. 1
	 */
	static float GetFloorFadeAt(const IVoxelWorldMode* WorldMode, float VoxelSize, double Z);

	/**
	 * A world's store, empty.
	 *
	 * @param Config The world's configuration
	 * @return The store, or null unless AppliesToWorld and the cave configuration's entrances are on (every other world
	 *         has none, so its requests carry none and it generates what it did)
	 */
	static TSharedPtr<FVoxelCaveEntrances> Create(const UVoxelWorldConfiguration& Config);

	/**
	 * A world's store with a given headroom in place of the world's own: for a test that compares a block world's tunnels
	 * with and without the raise.
	 *
	 * @param Config The world's configuration
	 * @param HeadroomVoxels The voxels each tunnel is opened over its tube (held to 0 or more); 0 for the tube alone
	 * @return The store, or null as Create above
	 */
	static TSharedPtr<FVoxelCaveEntrances> Create(const UVoxelWorldConfiguration& Config, int32 HeadroomVoxels);

	/**
	 * @return The world's entrance settings, sanitised
	 */
	const FVoxelCaveEntranceSettings& GetSettings() const { return Settings; }

	/**
	 * @return The world's voxel size
	 */
	float GetVoxelSize() const { return VoxelSize; }

	/**
	 * @return How many voxels each tunnel is opened over its tube (D435): VoxelCaveEntranceRules::BlockHeadroomVoxels of the
	 *         voxel size on a block world, 0 on a smooth one (or the value the store was made with)
	 */
	int32 GetHeadroomVoxels() const { return HeadroomVoxels; }

	/**
	 * The cells whose tunnels can reach a box: those whose square grown by the longest tunnel, the radius and two voxels
	 * meets the box in XY.
	 *
	 * @param Box The box, in world units (its Z is not read)
	 * @param Out Set to the cells, by Y then X
	 */
	void GetCellsInReach(const FBox& Box, TArray<FIntPoint>& Out) const;

	/**
	 * A stored cell.
	 *
	 * @param Cell The cell
	 * @return Its result, or null when it is not stored
	 */
	TSharedPtr<const FVoxelCaveEntranceCell> FindCell(const FIntPoint& Cell) const;

	/**
	 * Stores a cell's result. A cell already stored keeps its first result: a cell computed twice gives the same result,
	 * so either may be kept, and the first is.
	 *
	 * @param Cell The cell's result (ComputeCell)
	 * @return The result stored for the cell: this one, or the one stored before it
	 */
	TSharedRef<const FVoxelCaveEntranceCell> StoreCell(const TSharedRef<const FVoxelCaveEntranceCell>& Cell) const;

	/**
	 * @param Box A box, in world units
	 * @return Whether every cell in the box's reach (GetCellsInReach) is stored
	 */
	bool AreCellsReady(const FBox& Box) const;

	/**
	 * The stored cells' sites whose mouth lies in some bounds.
	 *
	 * @param Bounds The bounds in world XY (inclusive)
	 * @param Out Set to copies of the sites, by cell Y then X
	 */
	void ListSites(const FBox2D& Bounds, TArray<FVoxelCaveEntranceSite>& Out) const;

	/**
	 * The clear segments of the stored cells' sites that lie within the settings' ClearRadius of a region: the ones whose
	 * capsule holds a point of it. Only the stored cells are read (a cell not computed yet has no site here), so a caller
	 * that needs every one stores the cells within ClearRadius plus ClearLength of the region first.
	 *
	 * @param Region The region in world XY
	 * @param Out Set to the segments, by cell Y then X; empty where ClearRadius is 0
	 */
	void GatherClearSegments(const FBox2D& Region, TArray<FVoxelCaveEntranceClearSegment>& Out) const;

	/**
	 * @return How many cells are stored
	 */
	int32 NumCells() const;

	/**
	 * @return The memory the store holds: its map and each stored cell with its arrays
	 */
	SIZE_T GetAllocatedSize() const;

private:
	friend struct FVoxelChunkEntranceSegments;

	FVoxelCaveEntrances(const FVoxelCaveEntranceSettings& InSettings, float InVoxelSize, int32 InHeadroomVoxels);

	/** The world's entrance settings, sanitised */
	FVoxelCaveEntranceSettings Settings;
	/** The world's voxel size */
	float VoxelSize = 100.0f;
	/** The voxels each tunnel is opened over its tube: 0 on a smooth world */
	int32 HeadroomVoxels = 0;
	/** Guards Cells: read by every reader, written by StoreCell (the valley network's tile cache's rule) */
	mutable FRWLock Lock;
	/** The stored cells */
	mutable TMap<FIntPoint, TSharedRef<const FVoxelCaveEntranceCell>> Cells;
	/** Whether a chunk's rows found a cell in reach not stored (logged once a store) */
	mutable std::atomic<bool> bReportedUnstored{false};
};

/** What a list of tube rows does with a cell in its reach that the store does not hold */
enum class EVoxelCaveEntranceUnstored : uint8
{
	/** Leave its tunnel out without a word: a reader outside the loaded chunks sees a tunnel only where its cell is computed */
	Skip,
	/** Leave its tunnel out and log an error, once a store: a chunk generated before its cells is a bug */
	Error,
};

/**
 * The tube's carve (D241): one formula for the CPU generator, the density shader and the single-voxel reader. A row pair
 * is a segment of a tunnel's axis, [A - Origin, R] and [B - Origin, 0], in single precision relative to an origin (a
 * chunk's GetChunkWorldPosition, or a reader's point); the voxel's P is relative to the same origin. The operations are
 * written in the order the shader repeats them. A block world's headroom is more rows, not another formula (D435).
 * The wall: after the carve, a voxel still solid (density at the surface threshold or over) within 1.5 voxels of the
 * tube takes the cave configuration's wall material when the request has caves on (bEnableCaves) and its cave
 * configuration overrides the wall material (bOverrideCaveWallMaterial), with no minimum depth, except a voxel an ore vein
 * gave its material, which keeps its ore (an ore is never replaced by a cave wall material). The chunk generators
 * apply it (the shader's CaveWallOverrideEnabled is the same condition); the single-voxel reader gives no material.
 */
namespace VoxelCaveEntranceCarve
{
	/**
	 * A voxel's distance to one segment's tube: AB = B - A; T = saturate(dot(P - A, AB) / max(dot(AB, AB), 1e-6));
	 * length(P - (A + AB * T)) - R.
	 *
	 * @param P The voxel, relative to the rows' origin
	 * @param RowA The segment's first row: A and the radius
	 * @param RowB The segment's second row: B and 0
	 * @return The distance from the tube's wall, negative inside
	 */
	inline float SegmentDistance(const FVector3f& P, const FVector4f& RowA, const FVector4f& RowB)
	{
		const FVector3f A(RowA.X, RowA.Y, RowA.Z);
		const FVector3f B(RowB.X, RowB.Y, RowB.Z);
		const FVector3f AB = B - A;
		const float T = FMath::Clamp(FVector3f::DotProduct(P - A, AB) / FMath::Max(FVector3f::DotProduct(AB, AB), 1.0e-6f), 0.0f, 1.0f);
		return (P - (A + AB * T)).Size() - RowA.W;
	}

	/**
	 * The carve at a voxel: where the distance is under two voxels, the density becomes the lesser of itself and the
	 * tube's (FInfinitePlaneWorldMode::SignedDistanceToDensity of the distance, the terrain's own conversion). Over a
	 * world's floor the tube's density is raised toward solid by the floor's fade F (D228): 255 - (255 - tube) * F,
	 * truncated, as the shader forms it; at F 0 (at and under the floor) the tube carves nothing and is not there.
	 *
	 * @param Distance The voxel's least distance over the rows (FVoxelChunkEntranceSegments::DistanceAt)
	 * @param VoxelSize The voxel size the terrain's density is converted with
	 * @param InOutDensity The voxel's density after the caves; lowered where the tube carves
	 * @param FloorFade The floor's fade at the voxel (FVoxelCPUNoiseGenerator::GetCaveFloorFade); 1 without a floor
	 * @return Whether the tube is within two voxels and over the floor (the density was compared)
	 */
	VOXELGENERATION_API bool Apply(float Distance, float VoxelSize, uint8& InOutDensity, float FloorFade = 1.0f);

	/**
	 * Whether one tunnel's tube carves a solid voxel to air: the voxel's least SegmentDistance over the segments of the
	 * axis, in single precision relative to the axis's first point, then Apply to a full density at the floor's fade given
	 * (LeavesAir; G426). A check for tests and surveys of a tunnel's own carve, not the carve itself (the generators' rows
	 * are relative to a chunk's origin, so a voxel within a rounding of the wall may differ). It reads the tube alone, as
	 * the rule does: a voxel only a block world's headroom opens is not carved here.
	 *
	 * @param Points The tube's axis (FVoxelCaveEntranceSite::Points)
	 * @param Radius The tube's radius
	 * @param VoxelSize The voxel size the density is converted with
	 * @param Position The voxel's world position
	 * @param FloorFade The world floor's fade at the voxel (FVoxelCPUNoiseGenerator::GetCaveFloorFade); 1 without a floor.
	 *        No default: every caller passes the fade of the voxel it asks about
	 * @return True where the carve leaves the voxel under the surface threshold; false for an axis of fewer than two points
	 */
	VOXELGENERATION_API bool CarvesToAir(const TArray<FVector>& Points, float Radius, float VoxelSize, const FVector& Position, float FloorFade);

	/**
	 * Whether the carve leaves a solid voxel air at a distance from a tube's wall: Apply to a full density at the floor's
	 * fade given, under the surface threshold, what a chunk keeps there (G426). The walk's test of a voxel inside the tube
	 * and CarvesToAir both read it, with the fade of the voxel they ask about.
	 *
	 * @param Distance The voxel's distance from the tube's wall (SegmentDistance: negative inside)
	 * @param VoxelSize The voxel size the density is converted with
	 * @param FloorFade The world floor's fade at the voxel (FVoxelCPUNoiseGenerator::GetCaveFloorFade); 1 without a floor.
	 *        No default: every caller passes the fade of the voxel it asks about
	 * @return True where the carve leaves the voxel under the surface threshold
	 */
	VOXELGENERATION_API bool LeavesAir(float Distance, float VoxelSize, float FloorFade);
}

/**
 * A chunk's tube rows (D241): the segments of the stored tunnels that can reach the chunk, two FVector4f a segment
 * relative to the chunk's origin, as the conditioning lines' FVoxelChunkLineSegments are a chunk's line rows. Built by
 * each generator from the request's store (Build); empty without a store, and the voxel loop then does what it did.
 * With a store that has headroom (a block world's, D435) each segment is followed by its copies raised one voxel at a
 * time: the tube swept upward, so every column it opens gains that many voxels over its top and the floor stays.
 */
struct VOXELGENERATION_API FVoxelChunkEntranceSegments
{
	/** The FVector4f rows a segment */
	static constexpr int32 SegmentStride = 2;

	/**
	 * The rows: [A - Origin, R], [B - Origin, 0] a segment, by cell (Y, then X) and then along the tunnel, each segment's
	 * raised copies straight after it
	 */
	TArray<FVector4f> Data;

	/**
	 * One box a segment, relative to the rows' origin: the segment's box grown by its radius, two of the store's voxels and
	 * BoxMargin (FillBoxes). A voxel outside a segment's box is farther than two voxels from its tube, where the carve uses
	 * no value, so DistanceAt skips that segment (G393). Filled by Build, a chunk's rows; empty for the rows of BuildForBox
	 * alone (a reader's point, scatter's columns) and for rows built by hand, which DistanceAt then measures against every
	 * row. FillBoxes must follow any change to Data, or the boxes no longer match the rows.
	 */
	TArray<FBox3f> Boxes;

	/** The margin in world units each box is grown by past two voxels, for the rounding of the single-precision distance */
	static constexpr float BoxMargin = 1.0f;

	/**
	 * @return How many segments, raised copies counted
	 */
	int32 Num() const { return Data.Num() / SegmentStride; }

	/**
	 * Sets Boxes from the rows: each segment's box from its two rows, grown by its radius, two voxels and BoxMargin.
	 *
	 * @param VoxelSize The store's voxel size (the carve's two voxels)
	 */
	void FillBoxes(float VoxelSize);

	/**
	 * A chunk's rows from its request's store: the segments whose box grown by the radius and two voxels meets the
	 * chunk's box, relative to the chunk's origin. Empty when the request has no store. A cell in the chunk's reach that
	 * is not stored is left out with an error, logged once a store (the chunk manager stores a chunk's cells before it
	 * generates the chunk). The rows' boxes are filled (FillBoxes), one a segment.
	 *
	 * @param Request The chunk's request (its CaveEntrances)
	 * @param Out Set to the rows
	 */
	static void Build(const FVoxelNoiseGenerationRequest& Request, FVoxelChunkEntranceSegments& Out);

	/**
	 * The rows of the stored tunnels whose segment box grown by the radius and two of the store's voxels meets a box,
	 * relative to an origin. Boxes is left empty: a caller that reads many voxels fills it (FillBoxes), as Build does.
	 * Where the store has headroom (D435) the segment's box reaches that many voxels higher, and a kept segment's rows are
	 * followed by those of its copies raised by 1, 2, ... voxels.
	 *
	 * @param Entrances The store
	 * @param Origin The rows' origin (a chunk's, or a reader's point)
	 * @param Box The box the rows must reach, in world units
	 * @param Out Set to the rows
	 * @param Unstored What a cell in the box's reach that is not stored does: Skip (a reader) or Error (a chunk)
	 */
	static void BuildForBox(const FVoxelCaveEntrances& Entrances, const FVector& Origin, const FBox& Box, FVoxelChunkEntranceSegments& Out,
		EVoxelCaveEntranceUnstored Unstored = EVoxelCaveEntranceUnstored::Skip);

	/**
	 * A voxel's least distance from the tubes' walls over the rows (VoxelCaveEntranceCarve::SegmentDistance). With one box
	 * a segment, the segments whose box does not hold the voxel are skipped (G393): every value under two voxels, the
	 * only ones the carve uses, is DistanceAtAllRows' exactly; a value at or over two voxels may be greater than it.
	 *
	 * @param P The voxel, relative to the rows' origin
	 * @return The distance, negative inside a tube; MAX_flt with no row reaching the voxel
	 */
	float DistanceAt(const FVector3f& P) const;

	/**
	 * A voxel's least distance from the tubes' walls over every row, with no box skipped: the reference DistanceAt is
	 * tested against.
	 *
	 * @param P The voxel, relative to the rows' origin
	 * @return The distance, negative inside a tube; MAX_flt with no row
	 */
	float DistanceAtAllRows(const FVector3f& P) const;
};
