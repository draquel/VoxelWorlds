// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// What voxel.World.Caves.Route (VoxelCaveRouteConsole.cpp) and voxel.World.Caves.RouteCheck (VoxelCaveRouteCheckConsole.cpp)
// share: the options and their keys, the rule set made from them (the stencil, the support, stand, fall and gap, the
// hold rule set's edge columns, D254), the chunks the CPU generator makes for the wet test and the check, and the
// open rule's reader gathered over a box. Defined in VoxelCaveRouteConsole.cpp.

#include "CoreMinimal.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "VoxelCaveRoute.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelData.h"

#if !UE_BUILD_SHIPPING

class UVoxelChunkManager;
class UVoxelWorldConfiguration;
class IVoxelWorldMode;

namespace VoxelCaveRouteConsole
{
	/** The hold rule set's values (hold=1, D254), each where the line does not give it: the support, m (a climb of 1 m at most) */
	constexpr double HoldSupportM = 1.25;
	/** The hold rule set's stand, m: the pawn's step height */
	constexpr double HoldStandM = 0.5;
	/** The hold rule set's gap, m: what the capsule bridges */
	constexpr double HoldGapM = 0.5;
	/** The hold rule set's margin past the capsule's radius, m: the edge columns lie within the radius and this */
	constexpr double HoldMarginM = 0.34;
	/**
	 * The hold rule set's step height, m: the pawn's own (50 uu). The touched stencil leaves out the cells the touch adds
	 * whose cubes lie at or under it (FVoxelCaveRoute::CapsuleCellsTouched): the pawn steps over such a lip. The overhang
	 * survey in the generation module cannot include this private header (the generation module is under the streaming
	 * one), so it states the same value as FVoxelOverhangParams::HoldStepHeight, and voxel.World.Relief.Overhangs sets that
	 * from this constant
	 */
	constexpr double HoldStepM = 0.5;

	/**
	 * Which capsule stencil a run searches with and how its files and lines say it: the one place the route console,
	 * voxel.World.Caves.RouteCheck and the overhang console decide it (G456)
	 */
	struct FStencilChoice
	{
		/** Every cell the capsule touches (the hold rule set), else the cells whose centres it holds (CapsuleCells) */
		bool bTouched = false;
		/** With bTouched, the step height at or under which the touched cells are left out, m; 0: none (a hold file from before the step) */
		double StepM = 0.0;

		/**
		 * @param RadiusUU The capsule's radius
		 * @param HalfHeightUU Its half height
		 * @param GridUU The cell's side
		 * @return The stencil: CapsuleCellsTouched with the step, or CapsuleCells
		 */
		TArray<FIntVector> Build(double RadiusUU, double HalfHeightUU, double GridUU) const;

		/**
		 * @return The keys the files write after the stencil's text, each followed by a comma: none for the centres (a
		 *         reference file as before), "stencil_cells": "touched" for the touched stencil, and "stencil_step_m" after
		 *         it when the step is over 0
		 */
		FString JsonKeys() const;

		/** @return The line's words, each after a space: none for the centres, stencil_cells=touched, and stencil_step_m=<m> with a step */
		FString LineText() const;

		/** @return Whether two choices give the same stencil */
		bool operator==(const FStencilChoice& Other) const { return bTouched == Other.bTouched && (!bTouched || FMath::IsNearlyEqual(StepM, Other.StepM, 1.0e-4)); }
	};

	/**
	 * @param bHold The hold rule set
	 * @param StepM The step height, m; under 0: the hold rule set's own, HoldStepM
	 * @return The stencil a run searches with: with bHold every cell the capsule touches less those at or under the step,
	 *         else the cells whose centres it holds
	 */
	FStencilChoice ChooseStencil(bool bHold, double StepM = -1.0);

	/** A run's options, in the units the keys take (metres, cells, counts) */
	struct FOptions
	{
		/** The cell's side, m */
		double GridM = 0.25;
		/** The cube's clearance, cells each way: read only with clear= (bCube) */
		int32 Clear = 1;
		/** The pawn's capsule: its radius and its full height, m; the clearance unless clear= is given */
		double RadiusM = 0.34;
		double HeightM = 1.76;
		/** clear= was given: the cube of Clear cells each way about a cell in place of the capsule, and every key as before the capsule */
		bool bCube = false;
		/** radius= or height= was given */
		bool bCapsuleKeys = false;
		/** The box: half its side in X and Y, how far down and up from the start, m */
		double HalfM = 300.0;
		double DownM = 250.0;
		double UpM = 50.0;
		/** Cells popped before the search gives up */
		int32 Max = 4000000;
		/** The longest climb a path may hold, m (rounded down to cells, at least one when over 0); 0: no limit */
		double RiseM = 0.0;
		/** How far under a cell's clearance cube a floor must lie for the cell to be grounded, m; 0: no support rule; raised to 2 cells when on */
		double SupportM = 1.5;
		/**
		 * The longest fall a path may hold, m; 0: no limit. With the capsule the steps down since the last grounded cell (level
		 * steps over air between kept); with clear= a run of consecutive steps down
		 */
		double FallM = 0.0;
		/** With the support rule, the widest gap (level steps over cells that are not grounded) a path strides over, m; at least one cell */
		double GapM = 1.5;
		/**
		 * What the open rule does with the game's water (dry=0|1|2): 0 reads none, 1 closes a cell not shown dry (FReader::WetOf
		 * Wet or Unresolved), 2 closes a cell shown wet and opens one whose water is not shown, counted (G435)
		 */
		EWetRule WetRule = EWetRule::Closed;
		/** The depth under the ground that ends the search, m; 0: the deepest cell */
		double TargetM = 0.0;
		/** How many path cells the check compares with the generated chunks */
		int32 Check = 0;
		/** The output file's tag */
		FString Tag = TEXT("route");
		/** mouth=<x>,<y>: start in the tunnel of the site whose mouth is nearest this point */
		bool bMouth = false;
		FVector2D MouthPoint = FVector2D::ZeroVector;
		/** hold=1: the hold rule set (D254), its values (HoldSupportM, HoldStandM, HoldGapM, HoldMarginM) where the line gives none */
		bool bHold = false;
		/** How far under a cell a floor must lie for it to be stood on, m; 0: the support, as before */
		double StandM = 0.0;
		/** With bMargin, how far past the capsule's radius the edge columns reach, m */
		double MarginM = 0.0;
		/** margin= was given, or hold=1 set it: the edge rule is on (with a fall limit) */
		bool bMargin = false;
		/** Which of the keys hold=1 fills were given (or, for voxel.World.Caves.RouteCheck, read from the file) */
		bool bSupportGiven = false;
		bool bStandGiven = false;
		bool bGapGiven = false;
		bool bMarginGiven = false;
		/**
		 * The hold stencil's step height, m; under 0: HoldStepM. voxel.World.Caves.RouteCheck sets it from a hold file it
		 * checks by the file's own rules (0 for a file written before the step), so the stencil is the one the file used
		 */
		double StencilStepM = -1.0;
	};

	/**
	 * One key=value applied to the options: grid=<m>, clear=<cells>, radius=<m>, height=<m>, half=<m>, down=<m>, up=<m>,
	 * max=<cells>, rise=<m>, support=<m>, fall=<m>, gap=<m>, dry=0|1|2, target=<m>, check=<cells>, tag=<name>, mouth=<x>,<y>
	 * (uu), hold=0|1, stand=<m>, margin=<m>.
	 * @param Key The key, lower case
	 * @param Value Its value
	 * @param Options The options it is applied to
	 * @return False for a key it does not know, a dry= other than 0, 1 or 2, a hold= other than 0 or 1, or a mouth point it
	 *         cannot read
	 */
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options);

	/**
	 * The hold rule set's values set where the line gave none (bHold only): support, stand, gap and margin.
	 * @param Options The options, their keys applied
	 */
	void ApplyHold(FOptions& Options);

	/**
	 * @param Metres A length
	 * @param GridM The cell's side, m
	 * @return The length as whole cells: rounded down, but at least one cell when it is over 0; 0 stays 0
	 */
	int32 CellsOf(double Metres, double GridM);

	/** @return The JSON array of a vector's components */
	FString JsonVector(const FVector& V);

	/** The rule set a run's options make: the search's parameters (the box and the node cap aside) and what reports them */
	struct FRules
	{
		/** The clearance, the stencil, the rise, support, stand, fall, gap and edge rules; the box and MaxNodes are the caller's */
		FVoxelCaveRouteParams Params;
		/** The capsule (not clear=) */
		bool bCapsule = true;
		/** The farthest a stencil cell lies from the cell, cells (the cube's clearance for clear=) */
		int32 StencilReach = 0;
		/** How far under a path cell its stencil's lowest cells lie: the support rule looks under them */
		int32 GroundDepth = 0;
		/** "capsule r=<m> h=<m>" or "cube <k>" */
		FString StencilText;
		/**
		 * Which of the capsule's cells the stencil holds (ChooseStencil): the touched cells and the step (the hold rule set,
		 * G456), or the centres (and the cube's). Written beside the stencil as stencil_cells and stencil_step_m; the
		 * stencil's own text is as before, which the walker reads
		 */
		FStencilChoice Stencil;
		/** The cells under a cell a floor must lie within for it to be stood on: StandCells, else SupportCells */
		int32 StandUsedCells = 0;
		/** The edge columns' reach past a cell (the larger of their side and their depth), cells; 0 without the edge rule */
		int32 EdgeReachCells = 0;
	};

	/**
	 * The rule set of a run's options, as voxel.World.Caves.Route searches with it: logs a Warning for a key not read and
	 * refuses by name (a Warning ending "nothing run") a support of 0 with the capsule, hold=1 or margin= with clear=, and a
	 * stand over the support. A support of one cell is raised to two in Options (support_m then reads the value used).
	 * @param Options The run's options, ApplyHold applied
	 * @param Command The console's name, for the log lines
	 * @param WorldName The configuration's name, for the log lines
	 * @param OutRules The rule set, when the call returns true
	 * @return False when refused: nothing is to be run
	 */
	bool MakeRules(FOptions& Options, const TCHAR* Command, const FString& WorldName, FRules& OutRules);

	/** The voxels of the chunks the check and the wet test read, each generated once by the CPU generator from the streaming's own request */
	struct FCheckChunks
	{
		UVoxelChunkManager& Manager;
		const UVoxelWorldConfiguration& Config;
		FVoxelCPUNoiseGenerator Generator;
		TMap<FIntVector, TArray<FVoxelData>> Chunks;

		FCheckChunks(UVoxelChunkManager& InManager, const UVoxelWorldConfiguration& InConfig);
		~FCheckChunks();

		/**
		 * A chunk's voxels as the streaming generates them: its own request (GetGenerationRequestForChunk) on the CPU
		 * generator, the water fill included. Not kept: the caller keeps what it needs (the reader's wet test does).
		 * @param Chunk The chunk
		 * @param OutVoxels Its voxels
		 * @return False when it did not generate
		 */
		bool Generate(const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels);

		/**
		 * Whether the voxel nearest a world position is solid in its generated chunk (the tunnels' cells included).
		 * @param Position The world position
		 * @param bOutSolid Whether that voxel is solid, when the call returns true
		 * @return False when the chunk did not generate or holds no voxel there: the cell is not checked
		 */
		bool TryIsSolidNear(const FVector& Position, bool& bOutSolid);
	};

	/**
	 * The open rule's reader set up over a box as voxel.World.Caves.Route sets it: the cave entrances' cells ensured, the
	 * noise, the caves, the conditioning and the water gathered over the box, the lattice of GridUU from the world's origin,
	 * the world's floor, the wet rule, and the wet test generating its chunks through Chunks.
	 * @param Manager The world's chunk manager
	 * @param WorldMode Its world mode
	 * @param Box The box every cell the run reads lies in, world
	 * @param GridUU The lattice's cell side, uu
	 * @param WetRule The open rule's water rule
	 * @param Chunks The chunks the wet test generates; it must outlive the reader
	 * @param Reader The reader set up (constructed with WorldMode)
	 */
	void GatherReader(UVoxelChunkManager& Manager, const IVoxelWorldMode& WorldMode, const FBox& Box, double GridUU, EWetRule WetRule,
		FCheckChunks& Chunks, FReader& Reader);
}

#endif // !UE_BUILD_SHIPPING
