// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelConditioningLineShape.h"
#include "VoxelWaterLevels.h"

/**
 * What a river reads along its course before its profile is made (FVoxelConditioningLineShape::MakeRiverProfile;
 * Documentation/HYDROLOGY_PLAN.md, section 5.3): the level of the body a place lies in, and the lowest ground of the
 * two banks at each vertex. The hand-placed river (UVoxelRiverComponent) and the hydrology generator (FVoxelHydrology)
 * read the same way, so a generated river keeps the rules a drawn one keeps. Pure and thread-safe: the ground is a
 * function the caller gives.
 *
 * A place is a column: world (X, Y) on a heightmap world (Z is not read), the unit direction from the planet's centre
 * on a planet. A height is a line's: a world Z, or an altitude over the datum on a planet.
 */
struct VOXELGENERATION_API FVoxelRiverCourse
{
	/**
	 * Which rules a reach on a ravine reads its banks by (G390), in the order the generator tries them. Mended reads a
	 * wall's banks over the water there and the rim's on the ravine; WallsOnly mends the walls and reads the rim as
	 * version 2 did; Version2 is the read the ravine network's version 2 made. The generator falls back a tier where a
	 * tier would cut a bed past the cap or fail its system (FVoxelHydrology), so no system kept before G390 is refused
	 * after it.
	 */
	enum class ERavineBankRules : uint8
	{
		/** A Wall vertex's bank is the lowest ground over its core (the water's footprint there); the Open vertex next to a Wall vertex reads the samples on the ravine; every other Open vertex leaves them out */
		Mended,
		/** A Wall vertex's bank as Mended; every Open vertex, the rim's too, leaves the samples on a ravine out */
		WallsOnly,
		/** A Wall vertex's bank is its own ground; every Open vertex leaves the samples on a ravine out */
		Version2
	};

	/**
	 * The level of the body a place lies in, in a line's terms: the sea or a lake where the ground lies under its
	 * level, a river reach wherever its footprint covers the place (its bed will be there); the highest, where several
	 * do. Every body is asked, not the one the world's sample answers with: under a river that has come down to the
	 * sea's level the sample is the sea's.
	 * @param Water The water levels gathered over the river
	 * @param Place The column
	 * @param GroundHeight The natural ground's height there
	 * @return The level, or NaN where the place lies in no body
	 */
	static double GetBodyLevelAt(const FVoxelWaterLevels& Water, const FVector& Place, double GroundHeight);

	/**
	 * The lowest natural ground of each vertex's two banks: from the floor's edge out to the footprint's, a voxel
	 * apart, on both sides of the line. Where a bank lies in another body (the shore of the sea beside a mouth, a
	 * lake's, a river's) that body's surface, and the margin over it, is the bank: the river may stand as high as the
	 * water beside it.
	 * @param Points The line's vertices where distances are measured: world X and Y, or the points on the datum sphere
	 * @param Ups A planet: the unit direction at each vertex (the vertex's own position). Empty on a heightmap world
	 * @param Floors Half the floor's width at each vertex (the bed's half width times the taper there)
	 * @param BankWidth The bank's width, past the floor's edge
	 * @param VoxelSize The world's voxel size (the banks are read a voxel apart)
	 * @param BankMargin How far over another body's level its bank counts as standing
	 * @param Ground The natural ground's height at a place
	 * @param BodyLevel The level of the body a place lies in given its ground, or NaN (GetBodyLevelAt)
	 * @param OutBankGround Receives the lowest bank ground per vertex (emptied first)
	 */
	static void ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
		double BankMargin, TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
		TArray<double>& OutBankGround);

	/**
	 * ReadBanks for a reach that runs on a ravine, by the zone of each vertex (D238): at an Open vertex (off the ravine) a
	 * bank sample that lies on a ravine is left out, so a ravine beside the reach is not its low bank (and where every
	 * sample is left out the bank is the vertex's own ground); at a Floor vertex the banks are read as the first overload
	 * reads them. At a Wall vertex, by Rules: Mended reads the ground across the core alone (from the line out to the
	 * floor's edge, a voxel apart, both sides), so a line across a wall's face takes the lower side's ground for its bank
	 * and the water there is the core's width (G390); and the Open vertex directly next to a Wall vertex (one vertex along
	 * the line) reads its samples on the ravine, as the rim where the line goes over the edge. WallsOnly reads a Wall
	 * vertex as Mended and the rim as every other Open vertex. Version2 takes a Wall vertex's own ground for its bank.
	 * With every zone Open and nothing on a ravine the result is the first overload's,
	 * element for element, under any of the rules.
	 * @param Points The line's vertices where distances are measured: world X and Y, or the points on the datum sphere
	 * @param Ups A planet: the unit direction at each vertex (the vertex's own position). Empty on a heightmap world
	 * @param Floors Half the floor's width at each vertex (the bed's half width times the taper there)
	 * @param BankWidth The bank's width, past the floor's edge
	 * @param VoxelSize The world's voxel size (the banks are read a voxel apart)
	 * @param BankMargin How far over another body's level its bank counts as standing
	 * @param Zones What each vertex lies on (FVoxelConditioningLineShape::FRiverProfileParams::Zones); a vertex past its end is Open
	 * @param OnRavine Whether a place lies on a ravine (within a ravine's outer half width of its centre line)
	 * @param Rules Which rules the wall and the rim are read by
	 * @param Ground The natural ground's height at a place
	 * @param BodyLevel The level of the body a place lies in given its ground, or NaN (GetBodyLevelAt)
	 * @param OutBankGround Receives the lowest bank ground per vertex (emptied first)
	 */
	static void ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
		double BankMargin, TConstArrayView<FVoxelConditioningLineShape::ERiverProfileZone> Zones, TFunctionRef<bool(const FVector& Place)> OnRavine,
		ERavineBankRules Rules, TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
		TArray<double>& OutBankGround);
};
