// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveEntrances.h"
#include "IVoxelWorldMode.h"
#include "InfinitePlaneWorldMode.h"
#include "Misc/Crc.h"
#include "VoxelBlockSurface.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelGeneration.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelGenerationShared.ush"

namespace VoxelCaveEntrancesPrivate
{
	/** The rule's integer mix (a 32-bit finaliser) */
	uint32 Mix(uint32 H)
	{
		H ^= H >> 16;
		H *= 0x7feb352du;
		H ^= H >> 15;
		H *= 0x846ca68bu;
		H ^= H >> 16;
		return H;
	}

	/** A cell's hash for a salt: the seed, the cell's X and its Y mixed in turn */
	uint32 CellHash(int32 Seed, int32 CX, int32 CY, uint32 Salt)
	{
		return Mix(Mix(Mix(static_cast<uint32>(Seed) ^ (Salt * 0x9E3779B9u)) ^ (static_cast<uint32>(CX) * 0x85EBCA6Bu)) ^ (static_cast<uint32>(CY) * 0xC2B2AE35u));
	}

	/** A hash's top 24 bits as a number in [0, 1) */
	float U01(uint32 H)
	{
		return static_cast<float>(H >> 8) * (1.0f / 16777216.0f);
	}

	/** A candidate's hash: the cell's for the candidate's salt */
	uint32 CandidateHash(int32 Seed, const FIntPoint& Cell, int32 K)
	{
		return CellHash(Seed, Cell.X, Cell.Y, 11u + 101u * static_cast<uint32>(K));
	}

	/** A candidate's X and Y from its hash: the cell's inner 80 % */
	FVector2D CandidateXY(uint32 Hash, const FIntPoint& Cell, double CellSize)
	{
		return FVector2D((Cell.X + 0.1 + 0.8 * U01(Mix(Hash ^ 0x3C6EF372u))) * CellSize, (Cell.Y + 0.1 + 0.8 * U01(Mix(Hash ^ 0xA54FF53Au))) * CellSize);
	}

	/**
	 * A world's floor as the tube's carve fades over it (D228): the voxel's height over the world mode's floor in voxels,
	 * in single precision, as the single-voxel reader forms it, where the mode's underground depth is over 0. The walk and
	 * the floor checks read the tube at the fade of the voxel they ask about, as a chunk carves it (G426).
	 */
	struct FFloorFade
	{
		/** Whether the world has a floor */
		bool bFloor = false;
		/** The floor's Z (IVoxelWorldMode::GetFloorZ) */
		double FloorZ = 0.0;

		FFloorFade() = default;

		/** @param Mode The world mode, or null (no floor) */
		explicit FFloorFade(const IVoxelWorldMode* Mode)
			: bFloor(Mode && Mode->GetUndergroundDepth() > 0.0)
			, FloorZ(bFloor ? Mode->GetFloorZ() : 0.0)
		{
		}

		/**
		 * @param Z A voxel's world Z
		 * @param VoxelSize The voxel size
		 * @return The floor's fade there (FVoxelCPUNoiseGenerator::GetCaveFloorFade), 1 from VOXELGEN_CAVE_FLOOR_FADE_VOXELS
		 *         over the floor up and in a world without a floor
		 */
		float At(double Z, float VoxelSize) const
		{
			if (!bFloor)
			{
				return 1.0f;
			}
			const float VoxelsAboveFloor = static_cast<float>((Z - FloorZ) / VoxelSize);
			return VoxelsAboveFloor < VOXELGEN_CAVE_FLOOR_FADE_VOXELS ? FVoxelCPUNoiseGenerator::GetCaveFloorFade(VoxelsAboveFloor) : 1.0f;
		}
	};

	/** What one cell's computation holds while it runs: the context's parts read on every column */
	struct FCellRun
	{
		const FVoxelCaveEntranceContext& Context;
		const IVoxelWorldMode& Mode;
		const FVoxelConditioning* Conditioning;
		const FVoxelRelief3DParams* Relief;
		/** The tunnel's radius */
		double Radius;
		/** The world's floor, for the tube's fade over it */
		FFloorFade Fade;

		explicit FCellRun(const FVoxelCaveEntranceContext& InContext)
			: Context(InContext)
			, Mode(*InContext.WorldMode)
			, Conditioning(InContext.Conditioning.IsEmpty() ? nullptr : &InContext.Conditioning)
			, Relief(InContext.WorldMode->GetRelief3D())
			, Radius(0.5 * InContext.Settings.Width)
			, Fade(InContext.WorldMode.Get())
		{
		}

		/** A column's generated height */
		double HeightAt(double X, double Y) const
		{
			return FVoxelSurfaceQuery::GetGeneratedSurface(Mode, FVector(X, Y, 0.0), Context.Noise, Conditioning).Position.Z;
		}

		/** A column's ground: the relief's top where the world has the relief, the generated height elsewhere (under water the bed) */
		double GroundAt(double X, double Y) const
		{
			if (Relief)
			{
				return FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, Context.VoxelSize, Context.Noise, Conditioning, Context.Water, Context.GridOrigin.Z).Z;
			}
			return HeightAt(X, Y);
		}

		/**
		 * Whether any conditioning lies within a distance of a column: a heightmap line whose reach comes that near (its
		 * profile or its clear width at some point of the disc), or a heightmap zone whose weight does. A line's reach is
		 * its widest half width plus its falloff, or its clear width where wider, so the test is exact for a line of one
		 * width and errs toward rejecting elsewhere: near a line that narrows it rejects columns the written rule would
		 * pass, never the reverse.
		 */
		bool ConditioningWithin(double X, double Y, double Distance) const
		{
			if (!Conditioning)
			{
				return false;
			}
			for (const FVoxelConditioningZone& Zone : Conditioning->Zones)
			{
				// A zone's weight is over 0 nearer its centre than its inner radius plus its falloff (at least 1), at a strength over 0
				if (!Zone.IsRadial() && Zone.Strength > 0.0f
					&& FVector2D::Distance(FVector2D(X, Y), Zone.Center) < Distance + Zone.InnerRadius + FMath::Max(1.0, static_cast<double>(Zone.FalloffWidth)))
				{
					return true;
				}
			}
			const double LeastHalfWidth = FMath::Max(0.0, static_cast<double>(Conditioning->LeastHalfWidth));
			FVoxelConditioningLineSample Sample;
			for (const FVoxelConditioningLineRef& Line : Conditioning->Lines)
			{
				if (Line->IsRadial())
				{
					continue;
				}
				// The search reaches the line's reach plus the distance and the least half width: a nearest segment found
				// within that is within the disc's reach
				const double Reach = Line->GetReach() + LeastHalfWidth;
				if (Line->Sample(X, Y, Distance + LeastHalfWidth, Sample) && Sample.Distance < Distance + Reach)
				{
					return true;
				}
			}
			return false;
		}

		/**
		 * The column rules at a column whose ground is known: over the water by the margin, clear of the water bodies, clear of
		 * the conditioning by the radius and the clearance.
		 * @return None when the column passes, else the first rule it fails
		 */
		EVoxelCaveEntranceReject ColumnRules(double X, double Y, double Ground) const
		{
			using namespace VoxelCaveEntranceRules;
			const FVector Column(X, Y, Ground);
			FVoxelWaterSample Water;
			if (Context.Water.Sample(Column, Water) && Water.bWater && Ground < Water.SurfaceLevel + WaterMargin)
			{
				return EVoxelCaveEntranceReject::UnderWater;
			}
			if (Context.Water.GetDistanceToBodies(Column, WaterBodyClearance) < WaterBodyClearance)
			{
				return EVoxelCaveEntranceReject::WaterBody;
			}
			if (ConditioningWithin(X, Y, Radius + ConditioningClearance))
			{
				return EVoxelCaveEntranceReject::Conditioning;
			}
			return EVoxelCaveEntranceReject::None;
		}

		/**
		 * The ground over a step's tube when it is under the shallow cover, else a value at or over it. The relief's top is
		 * asked only where the generated height less the most the relief can lower it there leaves less than the cover.
		 * @param Position The step
		 * @param Height The step's column's generated height
		 * @param OutGround The column's ground, set where the cover is under ShallowCover
		 * @return Whether the step is shallow
		 */
		bool IsShallow(const FVector& Position, double Height, double& OutGround) const
		{
			using namespace VoxelCaveEntranceRules;
			const double Roof = Position.Z + Radius;
			if (!Relief)
			{
				OutGround = Height;
				return Height - Roof < ShallowCover;
			}
			// The relief's top lies no lower than its reach (and a voxel, the grid's rounding) under the height: the setting's
			// amplitude bounds every column's, then the column's own is asked
			const double Voxel = Context.VoxelSize;
			if (Height - (FVoxelRelief3D::Reach(*Relief, Relief->Amplitude) + Voxel) - Roof >= ShallowCover)
			{
				return false;
			}
			const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(Mode, Position.X, Position.Y, Context.VoxelSize, Context.Noise,
				Conditioning, Context.Water);
			if (Amplitude <= 0.0f)
			{
				OutGround = Height;
				return Height - Roof < ShallowCover;
			}
			if (Height - (FVoxelRelief3D::Reach(*Relief, Amplitude) + Voxel) - Roof >= ShallowCover)
			{
				return false;
			}
			OutGround = FVoxelSurfaceQuery::GetReliefTop(Mode, Position.X, Position.Y, Context.VoxelSize, Context.Noise, Conditioning, Context.Water,
				Context.GridOrigin.Z).Z;
			return OutGround - Roof < ShallowCover;
		}

		/** A valid candidate, waiting for its walk */
		struct FCandidate
		{
			int32 K = 0;
			uint32 Hash = 0;
			FVector Mouth = FVector::ZeroVector;
			FVector2D Gradient = FVector2D::ZeroVector;
			float Slope = 0.0f;
		};

		/**
		 * A candidate's column: its place in the cell's inner 80 %, its ground, the column rules, then its slope.
		 * @param Cell The cell
		 * @param K The candidate's index
		 * @param OutCandidate Filled; its slope stays 0 where a column rule rejects it
		 * @return None for a valid candidate, else the column rule or the slope range that rejects it
		 */
		EVoxelCaveEntranceReject MakeCandidate(const FIntPoint& Cell, int32 K, FCandidate& OutCandidate) const
		{
			const FVoxelCaveEntranceSettings& S = Context.Settings;
			const uint32 Hash = CandidateHash(Context.Noise.Seed, Cell, K);
			const FVector2D XY = CandidateXY(Hash, Cell, S.CellSize);
			const double X = XY.X;
			const double Y = XY.Y;
			const double Ground = GroundAt(X, Y);
			OutCandidate = FCandidate();
			OutCandidate.K = K;
			OutCandidate.Hash = Hash;
			OutCandidate.Mouth = FVector(X, Y, Ground);
			const EVoxelCaveEntranceReject Column = ColumnRules(X, Y, Ground);
			if (Column != EVoxelCaveEntranceReject::None)
			{
				return Column;
			}
			const double D = 2.0 * Context.VoxelSize;
			OutCandidate.Gradient = FVector2D((GroundAt(X + D, Y) - GroundAt(X - D, Y)) / (2.0 * D), (GroundAt(X, Y + D) - GroundAt(X, Y - D)) / (2.0 * D));
			OutCandidate.Slope = FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(OutCandidate.Gradient.Size())));
			if (OutCandidate.Slope < S.SlopeMin || OutCandidate.Slope > S.SlopeMax)
			{
				return EVoxelCaveEntranceReject::Slope;
			}
			return EVoxelCaveEntranceReject::None;
		}

		/** Whether a point is solid without the tunnels, with the caves or without them, its column's surface given */
		bool IsSolid(const FVector& Position, bool bCaves, const FVoxelTerrainSurfacePoint& Surface) const
		{
			return FVoxelSurfaceQuery::GenerateVoxelAt(Mode, Position, Context.VoxelSize, Context.Noise, Conditioning, bCaves ? Context.Caves : nullptr,
				Context.Water, Context.bEnableBiomes, -1, &Surface).IsSolid();
		}

		/** The world position a grid voxel stands for (VoxelCaveEntranceLattice) */
		FVector GridPoint(const FIntVector& Index) const
		{
			return VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize, Index);
		}

		/** The grid voxel nearest a position */
		FIntVector NearestVoxel(const FVector& Position) const
		{
			return VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, Context.VoxelSize, Position);
		}

		/** A grid column's generated surface: every voxel of the column reads it */
		FVoxelTerrainSurfacePoint ColumnSurface(const FIntVector& Index) const
		{
			return FVoxelSurfaceQuery::GetGeneratedSurface(Mode, GridPoint(Index), Context.Noise, Conditioning);
		}

		/**
		 * The tube about the step the walk is on, for the first voxel under its floor: the segments of the axis that carve
		 * there (the one to the step and the one before it) and the next, not yet walked, as a ray on from the step along
		 * the step's direction, where the tunnel goes on past the step. A voxel is in the tube where the carve leaves it air
		 * at its distance from the nearest of them and the floor's fade at it (VoxelCaveEntranceCarve::LeavesAir; G426). The next segment turns from the ray
		 * by the wander (about 1.5 degrees a step), so a voxel within a few world units of its wall can differ; a probe that
		 * decides an arrival reads the tube the tunnel ends with, which has no ray (MakeTubeEnd).
		 */
		struct FTubeNear
		{
			FVector SegmentA[2];
			FVector SegmentB[2];
			int32 Segments = 0;
			/** Whether the tunnel goes on past the step (the ray counts) */
			bool bRay = false;
			FVector RayOrigin = FVector::ZeroVector;
			FVector RayDirection = FVector::ZeroVector;
			double Radius = 0.0;
			/** The voxel size LeavesAir converts the distance from the tube's wall to a density with */
			float VoxelSize = 1.0f;
			/** The world's floor: a voxel's fade over it scales the carve */
			FFloorFade Fade;

			/** @return Whether the carve leaves a position air at its distance from the nearest segment or the ray */
			bool Contains(const FVector& Position) const
			{
				double Nearest = TNumericLimits<double>::Max();
				for (int32 Index = 0; Index < Segments; ++Index)
				{
					Nearest = FMath::Min(Nearest, FMath::PointDistToSegmentSquared(Position, SegmentA[Index], SegmentB[Index]));
				}
				if (bRay)
				{
					const FVector Offset = Position - RayOrigin;
					const double Along = FMath::Max(FVector::DotProduct(Offset, RayDirection), 0.0);
					Nearest = FMath::Min(Nearest, (Offset - RayDirection * Along).SizeSquared());
				}
				return VoxelCaveEntranceCarve::LeavesAir(static_cast<float>(FMath::Sqrt(Nearest) - Radius), VoxelSize, Fade.At(Position.Z, VoxelSize));
			}

			/**
			 * The lowest point of a vertical column that the carve about the segments removes (the ray not counted): the
			 * column meets each segment's capsule of the radius in one interval of Z, found by bisection from the column's
			 * nearest approach down; the lowest over the segments. Past a tunnel's end (MakeTubeEnd) it is the end cap's bottom.
			 * @param X The column's world X
			 * @param Y The column's world Y
			 * @param OutZ Set to the lowest point where the column meets the tube
			 * @return Whether the column meets the tube
			 */
			bool LowestIn(double X, double Y, double& OutZ) const
			{
				const FVector2D Column(X, Y);
				bool bFound = false;
				for (int32 Index = 0; Index < Segments; ++Index)
				{
					const FVector& A = SegmentA[Index];
					const FVector& B = SegmentB[Index];
					const FVector2D AB(B.X - A.X, B.Y - A.Y);
					const double Length2 = AB.SizeSquared();
					const double T = Length2 > 1.0e-6 ? FMath::Clamp(FVector2D::DotProduct(Column - FVector2D(A.X, A.Y), AB) / Length2, 0.0, 1.0) : 0.0;
					const FVector Nearest = A + (B - A) * T;
					if (FVector2D::Distance(Column, FVector2D(Nearest.X, Nearest.Y)) > Radius)
					{
						continue;
					}
					// Inside at the nearest approach's height, outside a radius under the segment's lower end
					double Inside = Nearest.Z;
					double Outside = FMath::Min(A.Z, B.Z) - Radius - 1.0;
					for (int32 Step = 0; Step < 40; ++Step)
					{
						const double Mid = 0.5 * (Inside + Outside);
						(FMath::PointDistToSegment(FVector(X, Y, Mid), A, B) <= Radius ? Inside : Outside) = Mid;
					}
					OutZ = bFound ? FMath::Min(OutZ, Inside) : Inside;
					bFound = true;
				}
				return bFound;
			}
		};

		/**
		 * The tube about a step
		 * @param Points The axis's points before the step
		 * @param Position The step
		 * @param Direction The step's direction (a unit vector)
		 */
		FTubeNear MakeTubeNear(const TArray<FVector>& Points, const FVector& Position, const FVector& Direction) const
		{
			FTubeNear Tube;
			Tube.SegmentA[Tube.Segments] = Points.Last();
			Tube.SegmentB[Tube.Segments++] = Position;
			if (Points.Num() >= 2)
			{
				Tube.SegmentA[Tube.Segments] = Points[Points.Num() - 2];
				Tube.SegmentB[Tube.Segments++] = Points.Last();
			}
			Tube.bRay = true;
			Tube.RayOrigin = Position;
			Tube.RayDirection = Direction;
			Tube.Radius = Radius;
			Tube.VoxelSize = Context.VoxelSize;
			Tube.Fade = Fade;
			return Tube;
		}

		/**
		 * The tube about the end of a tunnel's axis: its last two segments, nothing past its last point
		 * @param Points The axis, of two points or more
		 */
		FTubeNear MakeTubeEnd(const TArray<FVector>& Points) const
		{
			FTubeNear Tube;
			const int32 Last = Points.Num() - 1;
			for (int32 Index = Last; Index >= 1 && Tube.Segments < 2; --Index)
			{
				Tube.SegmentA[Tube.Segments] = Points[Index - 1];
				Tube.SegmentB[Tube.Segments++] = Points[Index];
			}
			Tube.Radius = Radius;
			Tube.VoxelSize = Context.VoxelSize;
			Tube.Fade = Fade;
			return Tube;
		}

		/** What the walk does after a probe of the tube's floor */
		enum class EFloorVerdict : uint8
		{
			/** No opening, or an opening onto the open within the drop: the walk goes on */
			Pass,
			/** An opening onto a cave whose floor lies within the drop: the tunnel arrives through its floor */
			Arrive,
			/** An opening, onto a cave or the open, over a greater drop: the heading is refused */
			Refuse,
		};

		/**
		 * The tube's floor probed at a point of the axis (D245): under the centre line, and half the radius to either side
		 * where the context's bProbeTubeSides is on (the round tube's floor there, the radius times the root of 3/4 under the
		 * axis). At each, the first voxel under the floor (FirstUnderFloor) is an opening where it is air with the caves:
		 * onto a cave where it is rock without them, onto the open where it is air without them. An opening over a drop
		 * greater than the settings' refuses the heading, whatever its kind and wherever across the tube; else an opening
		 * onto a cave arrives.
		 * @param Axis The point of the axis
		 * @param Along The axis's direction there (its horizontal part gives the sides)
		 * @param Tube The tube about the axis there
		 * @param OutArrival Set to the opening's voxel, and OutArrivalHeight to its column's generated height, where the
		 *        verdict is Arrive (the first opening onto a cave: the centre, then the side to the left, then the right)
		 * @param OutRefusal Set to the refusal's kind where the verdict is Refuse
		 * @param bDropFromCap Where set (the arrival half a step past a tunnel's end, its tube MakeTubeEnd's), each opening's
		 *        drop is measured from the lowest point the tube's carve removes in the opening's grid column, the end cap's
		 *        bottom (FTubeNear::LowestIn; G425), not from the floor point, which lies under it (by about 50 on the
		 *        centre line at the default descent, more in a grid column off the line). The floor point still picks the opening's voxel. Where the tube's lowest point misses the opening's grid column
		 *        (LowestIn false), the drop falls back to the floor point's height, the older reference: lenient (the floor
		 *        point lies under the cap's bottom), and not reached at the default width. Elsewhere the drop is measured
		 *        from the floor point
		 * @return Arrive, Refuse or Pass
		 */
		EFloorVerdict ProbeTubeFloor(const FVector& Axis, const FVector& Along, const FTubeNear& Tube, FVector& OutArrival, double& OutArrivalHeight,
			EVoxelCaveEntranceFloorRefusal& OutRefusal, bool bDropFromCap = false) const
		{
			const FVector Across = FVector(-Along.Y, Along.X, 0.0).GetSafeNormal();
			const int32 Columns = Context.bProbeTubeSides ? 3 : 1;
			bool bArrive = false;
			for (int32 Column = 0; Column < Columns; ++Column)
			{
				// 0 the centre line, 1 the left side, 2 the right
				const double Side = Column == 0 ? 0.0 : (Column == 1 ? 1.0 : -1.0);
				const FVector Floor = Column == 0
					? FVector(Axis.X, Axis.Y, Axis.Z - Radius)
					: Axis + Across * (Side * 0.5 * Radius) - FVector(0.0, 0.0, Radius * FMath::Sqrt(0.75));
				const FIntVector Under = FirstUnderFloor(Floor, Tube);
				const FVector UnderPoint = GridPoint(Under);
				const FVoxelTerrainSurfacePoint Surface = ColumnSurface(Under);
				if (IsSolid(UnderPoint, true, Surface))
				{
					continue;
				}
				// An opening: its kind, then the drop from the floor to the first solid voxel under the opening's own
				const bool bCave = IsSolid(UnderPoint, false, Surface);
				double DropFrom = Floor.Z;
				double CapBottom = 0.0;
				if (bDropFromCap && Tube.LowestIn(UnderPoint.X, UnderPoint.Y, CapBottom))
				{
					DropFrom = CapBottom;
				}
				if (!FloorWithinDrop(DropFrom, Under - FIntVector(0, 0, 1), Surface))
				{
					OutRefusal = bCave ? EVoxelCaveEntranceFloorRefusal::CaveDrop : EVoxelCaveEntranceFloorRefusal::OpenDrop;
					return EFloorVerdict::Refuse;
				}
				if (!bArrive && bCave)
				{
					bArrive = true;
					OutArrival = UnderPoint;
					OutArrivalHeight = Surface.Position.Z;
				}
			}
			return bArrive ? EFloorVerdict::Arrive : EFloorVerdict::Pass;
		}

		/**
		 * The floor at the end of a tunnel read again as the tunnel ends there: the walk probed the last segment's middle and
		 * its last point with the next segment counted as carving, and no next segment comes. The middle of the last segment
		 * and the last point are probed with the end's tube alone (MakeTubeEnd).
		 * @param Points The axis the tunnel ends with, of two points or more
		 * @param OutRefusal Set to the refusal's kind where it refuses
		 * @return Whether the floor at the end refuses the heading
		 */
		bool EndRefuses(const TArray<FVector>& Points, EVoxelCaveEntranceFloorRefusal& OutRefusal) const
		{
			const FTubeNear Tube = MakeTubeEnd(Points);
			const FVector& A = Points[Points.Num() - 2];
			const FVector& B = Points.Last();
			FVector Opening;
			double OpeningHeight = 0.0;
			return ProbeTubeFloor((A + B) * 0.5, B - A, Tube, Opening, OpeningHeight, OutRefusal) == EFloorVerdict::Refuse
				|| ProbeTubeFloor(B, B - A, Tube, Opening, OpeningHeight, OutRefusal) == EFloorVerdict::Refuse;
		}

		/**
		 * The first voxel under the tube's floor at a point of the floor: the grid voxel nearest the point half a voxel under
		 * it, or where the tube carves that voxel (the tube's floor lies lower than the point on a descending axis), the first
		 * voxel down its column the tube leaves. A floor the tube's own carve removes is no floor.
		 * @param Floor The point of the tube's floor
		 * @param Tube The tube about the axis there
		 * @return The voxel's grid index
		 */
		FIntVector FirstUnderFloor(const FVector& Floor, const FTubeNear& Tube) const
		{
			FIntVector Index = NearestVoxel(FVector(Floor.X, Floor.Y, Floor.Z - 0.5 * Context.VoxelSize));
			// The tube reaches at most its diameter under the axis
			const int32 MostSkipped = FMath::CeilToInt32(2.0 * Radius / Context.VoxelSize) + 2;
			for (int32 Skipped = 0; Skipped < MostSkipped && Tube.Contains(GridPoint(Index)); ++Skipped)
			{
				--Index.Z;
			}
			return Index;
		}

		/**
		 * Whether a solid voxel with the caves lies within the settings' drop under the tube's floor (D245): the column read
		 * down a voxel at a time from a voxel, the drop measured from the floor to a voxel's top face (its grid point plus
		 * half a voxel). Past the drop the answer is no, so the scan stops there.
		 * @param FloorZ The tube's floor the drop is measured from
		 * @param Start The first voxel read
		 * @param Surface The column's surface
		 */
		bool FloorWithinDrop(double FloorZ, FIntVector Start, const FVoxelTerrainSurfacePoint& Surface) const
		{
			const double Half = 0.5 * Context.VoxelSize;
			for (FIntVector Index = Start;; --Index.Z)
			{
				const FVector Point = GridPoint(Index);
				if (FloorZ - (Point.Z + Half) > static_cast<double>(Context.Settings.ArrivalDrop))
				{
					return false;
				}
				if (IsSolid(Point, true, Surface))
				{
					return true;
				}
			}
		}

		/**
		 * Whether an opening's voxel opens into the tunnel: up its column from it, every voxel is air with the caves until
		 * one the tube carves. A voxel of rock between them would leave the tunnel shut over its cave.
		 * @param Opening The opening's voxel
		 * @param Tube The tube the tunnel ends with
		 */
		bool OpensIntoTube(const FVector& Opening, const FTubeNear& Tube) const
		{
			FIntVector Index = NearestVoxel(Opening);
			const FVoxelTerrainSurfacePoint Surface = ColumnSurface(Index);
			const int32 MostRead = FMath::CeilToInt32(2.0 * Radius / Context.VoxelSize) + 2;
			for (int32 Read = 0; Read < MostRead; ++Read, ++Index.Z)
			{
				const FVector Point = GridPoint(Index);
				if (Tube.Contains(Point))
				{
					return true;
				}
				if (IsSolid(Point, true, Surface))
				{
					return false;
				}
			}
			return false;
		}

		/**
		 * An arrival through the floor read with the tube the tunnel ends with (MakeTubeEnd: its last two segments, nothing
		 * past its last point), not the tube the walk assumed going on: the middle of the last segment and the last point
		 * must not refuse, and the probe at the opening's axis point must arrive, onto a cave voxel that opens into the tube
		 * (OpensIntoTube). A probe that does not arrive leaves the walk going on, as at any step.
		 * @param Points The axis the tunnel ends with, of two points or more
		 * @param Axis The point of the axis over the opening (the last point, or the middle half a step past it)
		 * @param Along The axis's direction there
		 * @param OutArrival Set to the opening's voxel where the verdict is Arrive, and OutArrivalHeight to its column's height
		 * @param OutRefusal Set to the refusal's kind where the verdict is Refuse
		 * @param bAtMiddle Whether the axis point is the middle half a step past the last point: there the tube is the end
		 *        cap's, and the probe there measures each opening's drop from the cap's bottom in its column (G425)
		 * @return Arrive, Refuse, or Pass where the tunnel does not arrive there
		 */
		EFloorVerdict ArriveAtEnd(const TArray<FVector>& Points, const FVector& Axis, const FVector& Along, FVector& OutArrival, double& OutArrivalHeight,
			EVoxelCaveEntranceFloorRefusal& OutRefusal, bool bAtMiddle) const
		{
			if (EndRefuses(Points, OutRefusal))
			{
				return EFloorVerdict::Refuse;
			}
			const FTubeNear Tube = MakeTubeEnd(Points);
			FVector Opening;
			double OpeningHeight = 0.0;
			const EFloorVerdict Verdict = ProbeTubeFloor(Axis, Along, Tube, Opening, OpeningHeight, OutRefusal, bAtMiddle);
			if (Verdict != EFloorVerdict::Arrive)
			{
				return Verdict;
			}
			if (!OpensIntoTube(Opening, Tube))
			{
				return EFloorVerdict::Pass;
			}
			OutArrival = Opening;
			OutArrivalHeight = OpeningHeight;
			return EFloorVerdict::Arrive;
		}

		/**
		 * At a step whose voxel stands in a cave: whether the cave's floor lies within the settings' drop of the tube's floor
		 * in the step's column, under it (the first solid voxel with the caves under an air first voxel under the floor) or
		 * over it (the first air voxel over a solid one, the floor at its bottom face).
		 * @param Position The step
		 * @param Tube The tube about the axis there
		 * @param Surface The step's grid column's surface
		 * @param OutRefusal Set to the refusal's kind where the answer is no
		 */
		bool CaveFloorWithinDrop(const FVector& Position, const FTubeNear& Tube, const FVoxelTerrainSurfacePoint& Surface, EVoxelCaveEntranceFloorRefusal& OutRefusal) const
		{
			const FVector Floor(Position.X, Position.Y, Position.Z - Radius);
			const FIntVector Under = FirstUnderFloor(Floor, Tube);
			if (!IsSolid(GridPoint(Under), true, Surface))
			{
				if (FloorWithinDrop(Floor.Z, Under - FIntVector(0, 0, 1), Surface))
				{
					return true;
				}
				OutRefusal = EVoxelCaveEntranceFloorRefusal::NoCaveFloor;
				return false;
			}
			const double Half = 0.5 * Context.VoxelSize;
			for (FIntVector Index = Under + FIntVector(0, 0, 1);; ++Index.Z)
			{
				const FVector Point = GridPoint(Index);
				if ((Point.Z - Half) - Floor.Z > static_cast<double>(Context.Settings.ArrivalDrop))
				{
					OutRefusal = EVoxelCaveEntranceFloorRefusal::CaveFloorHigh;
					return false;
				}
				if (!IsSolid(Point, true, Surface))
				{
					return true;
				}
			}
		}

		/**
		 * One heading of a candidate walked from its mouth.
		 * @param Candidate The candidate
		 * @param HeadingIndex The heading (0 the candidate's own; i turned by VoxelCaveEntranceRules::HeadingTurnDegrees times
		 *        ceil(i / 2), negative for odd i, its wander's phase moved by HeadingPhaseStep times i)
		 * @param OutSite Its site, filled when the walk arrives
		 * @param OutRefusal Where not null, set to why the floor refused the heading (None where it did not)
		 * @return None when it arrived, else why it did not (NoFloor where the tube's floor refused it)
		 */
		EVoxelCaveEntranceReject Walk(const FCandidate& Candidate, int32 HeadingIndex, FVoxelCaveEntranceSite& OutSite,
			EVoxelCaveEntranceFloorRefusal* OutRefusal = nullptr) const
		{
			using namespace VoxelCaveEntranceRules;
			const FVoxelCaveEntranceSettings& S = Context.Settings;
			EVoxelCaveEntranceFloorRefusal Refusal = EVoxelCaveEntranceFloorRefusal::None;
			const auto Refuse = [&Refusal, OutRefusal]()
			{
				if (OutRefusal)
				{
					*OutRefusal = Refusal;
				}
				return EVoxelCaveEntranceReject::NoFloor;
			};
			if (OutRefusal)
			{
				*OutRefusal = EVoxelCaveEntranceFloorRefusal::None;
			}

			// The heading: seeded, or up the slope (into the rising ground) with a seeded jitter where the ground is steep;
			// then the heading's turn
			float Heading = 360.0f * U01(Mix(Candidate.Hash ^ 0x2545F491u));
			if (Candidate.Slope >= S.IntoSlopeMinAngle && Candidate.Gradient.SizeSquared() > 0.0)
			{
				Heading = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(Candidate.Gradient.Y), static_cast<float>(Candidate.Gradient.X)))
					+ HeadingJitterDegrees * (U01(Mix(Candidate.Hash ^ 0x68E31DA4u)) - 0.5f);
			}
			const int32 Turns = (HeadingIndex + 1) / 2;
			Heading += HeadingTurnDegrees * static_cast<float>(Turns) * ((HeadingIndex & 1) ? -1.0f : 1.0f);
			const float Phase = 1000.0f * U01(Mix(Candidate.Hash ^ 0x1B56C4E9u)) + HeadingPhaseStep * static_cast<float>(HeadingIndex);
			const float Pitch = FMath::DegreesToRadians(S.DescentAngle);
			// Without caves no step can arrive, and the floor is not probed
			const bool bProbeFloor = Context.Caves != nullptr;

			TArray<FVector> Points;
			Points.Add(Candidate.Mouth + FVector(0.0, 0.0, Radius));
			FVector Position = Candidate.Mouth;
			int32 Open = 0;
			const auto Arrive = [&](double T, const FVector& At, double Height, bool bThroughFloor)
			{
				OutSite.Candidate = Candidate.K;
				OutSite.Mouth = Candidate.Mouth;
				OutSite.SlopeDegrees = Candidate.Slope;
				OutSite.HeadingDegrees = FMath::Fmod(Heading + 720.0f, 360.0f);
				OutSite.Heading = HeadingIndex;
				OutSite.bThroughFloor = bThroughFloor;
				OutSite.Arrival = At;
				OutSite.ArrivalDepth = static_cast<float>(Height - At.Z);
				OutSite.Length = static_cast<float>(T);
				OutSite.Bounds = FBox(Points).ExpandBy(Radius);
				OutSite.Points = MoveTemp(Points);
			};
			for (double T = StepLength; T <= static_cast<double>(S.MaxLength) + 1.0; T += StepLength)
			{
				const float StepHeading = FMath::DegreesToRadians(Heading + WanderDegrees * FMath::PerlinNoise1D(Phase + static_cast<float>(T / WanderPeriod)));
				const FVector Direction(FMath::Cos(Pitch) * FMath::Cos(StepHeading), FMath::Cos(Pitch) * FMath::Sin(StepHeading), -FMath::Sin(Pitch));
				Position += Direction * StepLength;
				const FVector Previous = Points.Last();
				const FVector Along = Position - Previous;
				const FTubeNear Tube = MakeTubeNear(Points, Position, Direction);

				// The tube's floor half a step back, at the middle of the axis's segment. A cave there ends the tunnel at the
				// step before it (the tube stops over the opening); under the first half step, with no step before it to end
				// at, it refuses the heading
				if (bProbeFloor)
				{
					FVector Opening;
					double OpeningHeight = 0.0;
					const EFloorVerdict Middle = ProbeTubeFloor((Previous + Position) * 0.5, Along, Tube, Opening, OpeningHeight, Refusal);
					if (Middle == EFloorVerdict::Refuse)
					{
						return Refuse();
					}
					if (Middle == EFloorVerdict::Arrive && Points.Num() < 2)
					{
						Refusal = EVoxelCaveEntranceFloorRefusal::FirstHalfStep;
						return Refuse();
					}
					if (Middle == EFloorVerdict::Arrive)
					{
						// The tunnel would end at the step before: the opening read again with the tube it ends with
						const EFloorVerdict AtEnd = ArriveAtEnd(Points, (Previous + Position) * 0.5, Along, Opening, OpeningHeight, Refusal, true);
						if (AtEnd == EFloorVerdict::Refuse)
						{
							return Refuse();
						}
						if (AtEnd == EFloorVerdict::Arrive)
						{
							Arrive(T - StepLength, Opening, OpeningHeight, true);
							return EVoxelCaveEntranceReject::None;
						}
					}
				}

				Points.Add(Position);
				if (Position.Z < Context.FloorZ)
				{
					return EVoxelCaveEntranceReject::Floor;
				}

				// The column's height once a step: both voxels below take it
				const FVoxelTerrainSurfacePoint Surface = FVoxelSurfaceQuery::GetGeneratedSurface(Mode, Position, Context.Noise, Conditioning);
				const bool bBaseSolid = IsSolid(Position, false, Surface);
				if (!bBaseSolid)
				{
					// In the open: counted from the third step on
					if (T > 2.0 * StepLength && ++Open >= OpenStepsToSurface)
					{
						return EVoxelCaveEntranceReject::Surfaced;
					}
				}
				else
				{
					Open = 0;
				}

				// A shallow step stands on a column that passes the mouth's rules
				double Ground = 0.0;
				if (IsShallow(Position, Surface.Position.Z, Ground) && ColumnRules(Position.X, Position.Y, Ground) != EVoxelCaveEntranceReject::None)
				{
					return EVoxelCaveEntranceReject::ShallowStep;
				}
				if (!bProbeFloor)
				{
					continue;
				}

				// The tube's floor at the step
				FVector Opening;
				double OpeningHeight = 0.0;
				const EFloorVerdict AtStep = ProbeTubeFloor(Position, Along, Tube, Opening, OpeningHeight, Refusal);
				if (AtStep == EFloorVerdict::Refuse)
				{
					return Refuse();
				}

				// The step in a cave: its grid voxel rock without the caves and air with them. It arrives where the cave's
				// floor lies within the drop of the tube's floor (D245). The open-air count above keeps the step's own point
				const FIntVector StepVoxel = NearestVoxel(Position);
				const FVector StepPoint = GridPoint(StepVoxel);
				const FVoxelTerrainSurfacePoint StepColumn = ColumnSurface(StepVoxel);
				if (IsSolid(StepPoint, false, StepColumn) && !IsSolid(StepPoint, true, StepColumn))
				{
					// The tunnel ends at the step: its cave's floor and its own floor read as an end
					if (!CaveFloorWithinDrop(Position, MakeTubeEnd(Points), StepColumn, Refusal) || EndRefuses(Points, Refusal))
					{
						return Refuse();
					}
					Arrive(T, Position, Surface.Position.Z, false);
					return EVoxelCaveEntranceReject::None;
				}
				if (AtStep == EFloorVerdict::Arrive)
				{
					// The tunnel would end at the step: the opening read again with the tube it ends with
					const EFloorVerdict AtEnd = ArriveAtEnd(Points, Position, Along, Opening, OpeningHeight, Refusal, false);
					if (AtEnd == EFloorVerdict::Refuse)
					{
						return Refuse();
					}
					if (AtEnd == EFloorVerdict::Arrive)
					{
						Arrive(T, Opening, OpeningHeight, true);
						return EVoxelCaveEntranceReject::None;
					}
				}
			}
			return EVoxelCaveEntranceReject::TooLong;
		}
	};

	/** The voxels a world's tunnels are opened over their tubes (D435): a block world's headroom, none on a smooth world */
	int32 WorldHeadroomVoxels(const UVoxelWorldConfiguration& Config)
	{
		return FVoxelBlockSurface::UsesBlockSurface(Config) ? VoxelCaveEntranceRules::BlockHeadroomVoxels(Config.VoxelSize) : 0;
	}
}

FVoxelCaveEntranceClearSegment FVoxelCaveEntranceClearSegment::FromSite(const FVoxelCaveEntranceSite& Site)
{
	FVoxelCaveEntranceClearSegment Segment;
	Segment.A = FVector2D(Site.Mouth.X, Site.Mouth.Y);
	Segment.B = Segment.A;
	// Along the XY of the tube's first step: the opening lies on the tunnel's side of the mouth (D249). One point, or a
	// first step with no XY to speak of (a vertical one), leaves the disc about the mouth.
	if (Site.Points.Num() >= 2)
	{
		const FVector Step = Site.Points[1] - Site.Points[0];
		const FVector2D Heading(Step.X, Step.Y);
		if (Heading.SizeSquared() > UE_KINDA_SMALL_NUMBER)
		{
			Segment.B = Segment.A + Heading.GetSafeNormal() * static_cast<double>(VoxelCaveEntranceRules::ClearLength);
		}
	}
	return Segment;
}

namespace VoxelCaveEntrancesPrivate
{
	/** Whether a segment crosses an XY box (an end inside it included): the slab test along the segment */
	static bool SegmentMeetsBox(const FVector2D& A, const FVector2D& B, const FBox2D& Box)
	{
		double TMin = 0.0;
		double TMax = 1.0;
		const FVector2D D = B - A;
		for (int32 Axis = 0; Axis < 2; ++Axis)
		{
			const double Start = Axis == 0 ? A.X : A.Y;
			const double Delta = Axis == 0 ? D.X : D.Y;
			const double Low = Axis == 0 ? Box.Min.X : Box.Min.Y;
			const double High = Axis == 0 ? Box.Max.X : Box.Max.Y;
			if (FMath::IsNearlyZero(Delta))
			{
				if (Start < Low || Start > High)
				{
					return false;
				}
				continue;
			}
			double T0 = (Low - Start) / Delta;
			double T1 = (High - Start) / Delta;
			if (T0 > T1)
			{
				Swap(T0, T1);
			}
			TMin = FMath::Max(TMin, T0);
			TMax = FMath::Min(TMax, T1);
			if (TMin > TMax)
			{
				return false;
			}
		}
		return true;
	}
}

double FVoxelCaveEntranceClearSegment::DistSquaredToBox(const FBox2D& Box) const
{
	if (VoxelCaveEntrancesPrivate::SegmentMeetsBox(A, B, Box))
	{
		return 0.0;
	}
	// The least of the ends' distances to the box and the box's corners' distances to the segment: both are convex, so the
	// nearest pair has an end or a corner in it
	double Best = FMath::Min(Box.ComputeSquaredDistanceToPoint(A), Box.ComputeSquaredDistanceToPoint(B));
	const FVector2D Corners[4] = { Box.Min, FVector2D(Box.Max.X, Box.Min.Y), Box.Max, FVector2D(Box.Min.X, Box.Max.Y) };
	for (const FVector2D& Corner : Corners)
	{
		Best = FMath::Min(Best, DistSquaredTo(Corner));
	}
	return Best;
}

bool FVoxelCaveEntrances::AppliesToWorld(const UVoxelWorldConfiguration& Config)
{
	// The same test as CollectSettingsWarnings makes from the configuration's own fields (VoxelCore cannot call this)
	return (Config.WorldMode == EWorldMode::InfinitePlane || Config.WorldMode == EWorldMode::IslandBowl)
		&& Config.bEnableCaves
		&& Config.CaveConfiguration != nullptr
		&& Config.CaveConfiguration->bEnableCaves
		&& Config.CaveConfiguration->HasEnabledLayers();
}

FString FVoxelCaveEntrances::GetFingerprintTerm(const UVoxelWorldConfiguration& Config)
{
	if (!AppliesToWorld(Config))
	{
		return FString();
	}
	const FString Described = Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize).Describe();
	if (Described.IsEmpty())
	{
		return FString();
	}
	FString Term = FString::Printf(TEXT("CaveEntrances=%d:%08X"), Version, FCrc::StrCrc32(*Described));
	// A block world's headroom shapes its voxels and no setting gives it: a save made with another raise is refused (D435)
	if (const int32 Headroom = VoxelCaveEntrancesPrivate::WorldHeadroomVoxels(Config); Headroom > 0)
	{
		Term += FString::Printf(TEXT(":L%d"), Headroom);
	}
	return Term;
}

FIntPoint FVoxelCaveEntrances::CellAt(const FVoxelCaveEntranceSettings& Settings, double X, double Y)
{
	const double CellSize = Settings.CellSize;
	return FIntPoint(FMath::FloorToInt32(X / CellSize), FMath::FloorToInt32(Y / CellSize));
}

FBox2D FVoxelCaveEntrances::GetCellGatherBounds(const FVoxelCaveEntranceSettings& Settings, float VoxelSize, const FIntPoint& Cell)
{
	const double CellSize = Settings.CellSize;
	const double Grow = static_cast<double>(Settings.MaxLength) + VoxelCaveEntranceRules::WaterBodyClearance + 0.5 * Settings.Width + 2.0 * VoxelSize;
	const FVector2D Min(Cell.X * CellSize, Cell.Y * CellSize);
	return FBox2D(Min - FVector2D(Grow), Min + FVector2D(CellSize + Grow));
}

TSharedRef<const FVoxelCaveEntranceCell> FVoxelCaveEntrances::ComputeCell(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell)
{
	using namespace VoxelCaveEntrancesPrivate;
	TSharedRef<FVoxelCaveEntranceCell> Out = MakeShared<FVoxelCaveEntranceCell>();
	Out->Cell = Cell;
	const FVoxelCaveEntranceSettings& S = Context.Settings;
	const int32 Count = FMath::Max(S.Candidates, 0);
	Out->CandidateRejects.Init(EVoxelCaveEntranceReject::None, Count);
	Out->CandidateSlopes.Init(0.0f, Count);
	if (!Context.WorldMode.IsValid())
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("Cave entrances: cell (%d, %d) asked for with no world mode in its context: no site"), Cell.X, Cell.Y);
		return Out;
	}

	// The probability thins the cells: one number a cell, from candidate 0's hash
	const int32 Seed = Context.Noise.Seed;
	if (Count == 0 || U01(Mix(CellHash(Seed, Cell.X, Cell.Y, 11u) ^ 0x51ED270Bu)) >= S.Probability)
	{
		Out->CandidateRejects.Init(EVoxelCaveEntranceReject::Probability, Count);
		return Out;
	}

	// Each candidate's column: its place in the cell's inner 80 %, its ground, the column rules, then its slope
	const FCellRun Run(Context);
	TArray<FCellRun::FCandidate, TInlineAllocator<32>> Valid;
	for (int32 K = 0; K < Count; ++K)
	{
		FCellRun::FCandidate Candidate;
		const EVoxelCaveEntranceReject Column = Run.MakeCandidate(Cell, K, Candidate);
		Out->CandidateSlopes[K] = Candidate.Slope;
		if (Column != EVoxelCaveEntranceReject::None)
		{
			Out->CandidateRejects[K] = Column;
			continue;
		}
		Valid.Add(Candidate);
	}

	// The valid ones walked from the steepest down, ties by the lower k: the first with a heading that arrives is the site.
	// Each is walked on every heading in index order, and the arrival deepest under the generated height kept, the lower
	// heading on a tie (D246). With the pocket refusal the arrivals are taken in that order and the first that is not a
	// pocket is kept: one pocket check where the deepest is not one (D247, G418)
	Valid.Sort([](const FCellRun::FCandidate& A, const FCellRun::FCandidate& B)
	{
		return A.Slope > B.Slope || (A.Slope == B.Slope && A.K < B.K);
	});
	const int32 Headings = FMath::Max(S.Headings, 1);
	TArray<FVoxelCaveEntranceSite, TInlineAllocator<8>> Arrived;
	TArray<int32, TInlineAllocator<8>> Order;
	for (const FCellRun::FCandidate& Candidate : Valid)
	{
		Arrived.Reset();
		bool bFloorRefused = false;
		EVoxelCaveEntranceReject FirstReject = EVoxelCaveEntranceReject::None;
		for (int32 Heading = 0; Heading < Headings; ++Heading)
		{
			FVoxelCaveEntranceSite Tried;
			const EVoxelCaveEntranceReject Walked = Run.Walk(Candidate, Heading, Tried);
			if (Walked == EVoxelCaveEntranceReject::None)
			{
				// Complete as IsPocket reads it (its cell too), in heading order
				Tried.Cell = Cell;
				Arrived.Add(MoveTemp(Tried));
				continue;
			}
			bFloorRefused |= Walked == EVoxelCaveEntranceReject::NoFloor;
			if (Heading == 0)
			{
				FirstReject = Walked;
			}
		}

		// The arrivals from the deepest down, ties by the lower heading (Arrived is in heading order)
		Order.Reset();
		for (int32 Index = 0; Index < Arrived.Num(); ++Index)
		{
			Order.Add(Index);
		}
		Order.Sort([&Arrived](int32 A, int32 B)
		{
			return Arrived[A].ArrivalDepth > Arrived[B].ArrivalDepth || (Arrived[A].ArrivalDepth == Arrived[B].ArrivalDepth && A < B);
		});
		int32 Kept = INDEX_NONE;
		for (const int32 Index : Order)
		{
			if (!Context.bRefusePockets || IsPocket(Context, Arrived[Index]) != EVoxelCaveEntrancePocket::Pocket)
			{
				Kept = Index;
				break;
			}
		}

		// A candidate with no kept arrival: Pocket where headings arrived (every one a pocket), else the floor's reject where
		// it refused any, else the first heading's
		Out->CandidateRejects[Candidate.K] = Kept != INDEX_NONE ? EVoxelCaveEntranceReject::None
			: Arrived.Num() > 0 ? EVoxelCaveEntranceReject::Pocket
			: (bFloorRefused ? EVoxelCaveEntranceReject::NoFloor : FirstReject);
		if (Kept != INDEX_NONE)
		{
			Out->bHasSite = true;
			Out->Site = MoveTemp(Arrived[Kept]);
			break;
		}
	}
	return Out;
}

EVoxelCaveEntranceReject FVoxelCaveEntrances::WalkCandidate(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell, int32 Candidate, int32 Heading,
	FVoxelCaveEntranceSite& OutSite, EVoxelCaveEntranceFloorRefusal* OutRefusal)
{
	using namespace VoxelCaveEntrancesPrivate;
	if (OutRefusal)
	{
		*OutRefusal = EVoxelCaveEntranceFloorRefusal::None;
	}
	if (!Context.WorldMode.IsValid())
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("Cave entrances: a walk of cell (%d, %d) asked for with no world mode in its context: no walk"), Cell.X, Cell.Y);
		return EVoxelCaveEntranceReject::Probability;
	}
	const FVoxelCaveEntranceSettings& S = Context.Settings;
	if (S.Candidates <= 0 || U01(Mix(CellHash(Context.Noise.Seed, Cell.X, Cell.Y, 11u) ^ 0x51ED270Bu)) >= S.Probability)
	{
		return EVoxelCaveEntranceReject::Probability;
	}
	const FCellRun Run(Context);
	FCellRun::FCandidate Walked;
	// Held to the candidates ComputeCell walks, as the heading is held at 0 or over
	const EVoxelCaveEntranceReject Column = Run.MakeCandidate(Cell, FMath::Clamp(Candidate, 0, S.Candidates - 1), Walked);
	if (Column != EVoxelCaveEntranceReject::None)
	{
		return Column;
	}
	const EVoxelCaveEntranceReject Result = Run.Walk(Walked, FMath::Max(Heading, 0), OutSite, OutRefusal);
	if (Result == EVoxelCaveEntranceReject::None)
	{
		OutSite.Cell = Cell;
	}
	return Result;
}

FVector2D FVoxelCaveEntrances::CandidatePoint(const FVoxelCaveEntranceSettings& Settings, int32 Seed, const FIntPoint& Cell, int32 Candidate)
{
	using namespace VoxelCaveEntrancesPrivate;
	return CandidateXY(CandidateHash(Seed, Cell, Candidate), Cell, Settings.CellSize);
}

FString FVoxelCaveEntrances::ProbeColumn(const FVoxelCaveEntranceContext& Context, double X, double Y, double Ground)
{
	using namespace VoxelCaveEntranceRules;
	const FVector Column(X, Y, Ground);
	FVoxelWaterSample Sample;
	if (Context.Water.Sample(Column, Sample) && Sample.bWater && Ground < Sample.SurfaceLevel + WaterMargin)
	{
		return FString::Printf(TEXT("(a) the ground %.1f is under the water %.1f plus the margin"), Ground, Sample.SurfaceLevel);
	}
	const float BodyDistance = Context.Water.GetDistanceToBodies(Column, WaterBodyClearance);
	if (BodyDistance < WaterBodyClearance)
	{
		return FString::Printf(TEXT("(b) a water body %.1f away"), BodyDistance);
	}

	// The disc on a 100 uu grid: every grid point within the radius plus the clearance
	const FVoxelConditioning& Conditioning = Context.Conditioning;
	if (Conditioning.IsEmpty())
	{
		return FString();
	}
	const double Radius = 0.5 * Context.Settings.Width + ConditioningClearance;
	const int32 N = FMath::FloorToInt32(Radius / 100.0);
	for (int32 J = -N; J <= N; ++J)
	{
		for (int32 I = -N; I <= N; ++I)
		{
			if (static_cast<double>(I * I + J * J) * 10000.0 > Radius * Radius)
			{
				continue;
			}
			const double QX = X + 100.0 * I;
			const double QY = Y + 100.0 * J;
			if (Conditioning.Lines.Num() > 0)
			{
				if (Conditioning.GetLineProfileAt(QX, QY) > 0.0f)
				{
					return FString::Printf(TEXT("(c) a line's profile at (%.0f, %.0f)"), QX, QY);
				}
				if (Conditioning.IsClearedAt(QX, QY))
				{
					return FString::Printf(TEXT("(c) a cleared point at (%.0f, %.0f)"), QX, QY);
				}
			}
			for (const FVoxelConditioningZone& Zone : Conditioning.Zones)
			{
				if (!Zone.IsRadial() && Zone.GetWeightAt(QX, QY) > 0.0f)
				{
					return FString::Printf(TEXT("(c) a zone's weight at (%.0f, %.0f)"), QX, QY);
				}
			}
		}
	}
	return FString();
}

FVoxelCaveEntranceShallowProbe FVoxelCaveEntrances::ProbeShallowSteps(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site)
{
	FVoxelCaveEntranceShallowProbe Out;
	if (!Context.WorldMode.IsValid())
	{
		return Out;
	}
	const IVoxelWorldMode& Mode = *Context.WorldMode;
	const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
	const double Radius = 0.5 * Context.Settings.Width;
	const TArray<FVector>& Points = Site.Points;
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		++Out.Steps;
		const FVector& Step = Points[Index];
		// The ground asked directly at every step: the relief's top where the world has the relief, else the generated height
		const double Ground = Mode.GetRelief3D()
			? FVoxelSurfaceQuery::GetReliefTop(Mode, Step.X, Step.Y, Context.VoxelSize, Context.Noise, Conditioning, Context.Water, Context.GridOrigin.Z).Z
			: FVoxelSurfaceQuery::GetGeneratedSurface(Mode, FVector(Step.X, Step.Y, 0.0), Context.Noise, Conditioning).Position.Z;
		const double Cover = Ground - (Step.Z + Radius);
		if (Cover >= VoxelCaveEntranceRules::ShallowCover)
		{
			continue;
		}
		++Out.Shallow;
		const FString Failure = ProbeColumn(Context, Step.X, Step.Y, Ground);
		if (!Failure.IsEmpty())
		{
			Out.Violations.Add(FString::Printf(TEXT("step %d (cover %.0f): %s"), Index, Cover, *Failure));
		}
	}
	return Out;
}

EVoxelCaveEntrancePocket FVoxelCaveEntrances::IsPocket(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site)
{
	if (Site.Points.Num() == 0)
	{
		return EVoxelCaveEntrancePocket::Open;
	}
	if (!Context.WorldMode.IsValid())
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("Cave entrances: a pocket check of cell (%d, %d) with no world mode in its context: no pocket"), Site.Cell.X, Site.Cell.Y);
		return EVoxelCaveEntrancePocket::Open;
	}
	const IVoxelWorldMode& Mode = *Context.WorldMode;
	const double V = Context.VoxelSize;
	const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
	// Cave air: air with the caves over rock without them (open air is not a cave), read by the single-voxel reader with no tunnels
	const auto IsCaveAir = [&](const FIntVector& Index)
	{
		const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, Index);
		return !FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, V, Context.Noise, Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid()
			&& FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, V, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
	};
	int32 Visited = 0;
	return FillPocket(Context, Site, IsCaveAir, VoxelCaveEntranceRules::PocketFillCap(Context.Settings.Width, V), Visited);
}

EVoxelCaveEntrancePocket FVoxelCaveEntrances::FillPocket(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site,
	TFunctionRef<bool(const FIntVector&)> IsCaveAir, int32 Cap, int32& OutVisited)
{
	OutVisited = 0;
	if (Site.Points.Num() == 0)
	{
		return EVoxelCaveEntrancePocket::Open;
	}
	const double V = Context.VoxelSize;
	const double Tube = 0.5 * Context.Settings.Width + 2.0 * V;
	static const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
	// On the voxel grid, from the arrival's nearest voxel (a through-floor arrival is a grid voxel itself; a centre arrival
	// is the step the walk read as cave air, its nearest voxel the one the fill starts from)
	const FIntVector Start = VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Site.Arrival);
	OutVisited = 1;
	if (!IsCaveAir(Start))
	{
		return EVoxelCaveEntrancePocket::NotCaveAir;
	}
	TArray<FIntVector> Queue = { Start };
	TSet<FIntVector> Seen = { Start };
	if (Queue.Num() >= Cap)
	{
		return EVoxelCaveEntrancePocket::Capped;
	}
	for (int32 Head = 0; Head < Queue.Num(); ++Head)
	{
		for (const FIntVector& Step : Steps)
		{
			const FIntVector Next = Queue[Head] + Step;
			if (Seen.Contains(Next))
			{
				continue;
			}
			Seen.Add(Next);
			OutVisited = Seen.Num();
			if (!IsCaveAir(Next))
			{
				continue;
			}
			const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, Next);
			double FromAxis = FVector::Dist(P, Site.Points[0]);
			for (int32 Point = 1; Point < Site.Points.Num(); ++Point)
			{
				FromAxis = FMath::Min(FromAxis, static_cast<double>(FMath::PointDistToSegment(P, Site.Points[Point - 1], Site.Points[Point])));
			}
			if (FromAxis > Tube)
			{
				return EVoxelCaveEntrancePocket::Open;
			}
			Queue.Add(Next);
			// The cap counts the voxels held, and stops the fill as it reaches them (G430's ceiling bounds it)
			if (Queue.Num() >= Cap)
			{
				return EVoxelCaveEntrancePocket::Capped;
			}
		}
	}
	return EVoxelCaveEntrancePocket::Pocket;
}

int32 FVoxelCaveEntrances::GetKeptRank(const FVoxelCaveEntranceCell& Cell, float& OutSteepestValidSlope)
{
	OutSteepestValidSlope = -1.0f;
	if (!Cell.bHasSite)
	{
		return INDEX_NONE;
	}
	const FVoxelCaveEntranceSite& Site = Cell.Site;
	int32 Rank = 0;
	for (int32 K = 0; K < Cell.CandidateRejects.Num() && K < Cell.CandidateSlopes.Num(); ++K)
	{
		// Valid: the walk read it (the site, a candidate after it, or one whose walk was rejected, a pocket's included: it was
		// walked and arrived), not a column, probability or slope reject
		const EVoxelCaveEntranceReject Reject = Cell.CandidateRejects[K];
		const bool bValid = Reject == EVoxelCaveEntranceReject::None || Reject == EVoxelCaveEntranceReject::Surfaced || Reject == EVoxelCaveEntranceReject::TooLong
			|| Reject == EVoxelCaveEntranceReject::Floor || Reject == EVoxelCaveEntranceReject::ShallowStep || Reject == EVoxelCaveEntranceReject::NoFloor
			|| Reject == EVoxelCaveEntranceReject::Pocket;
		if (!bValid)
		{
			continue;
		}
		const float Slope = Cell.CandidateSlopes[K];
		OutSteepestValidSlope = FMath::Max(OutSteepestValidSlope, Slope);
		if (K != Site.Candidate && (Slope > Site.SlopeDegrees || (Slope == Site.SlopeDegrees && K < Site.Candidate)))
		{
			++Rank;
		}
	}
	return Rank;
}

FVoxelCaveEntranceFloorProbe FVoxelCaveEntrances::ProbeFloor(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site, float Tolerance)
{
	FVoxelCaveEntranceFloorProbe Out;
	if (!Context.WorldMode.IsValid())
	{
		return Out;
	}
	const IVoxelWorldMode& Mode = *Context.WorldMode;
	const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
	const double Radius = 0.5 * Context.Settings.Width;
	const double V = Context.VoxelSize;
	const double Half = 0.5 * V;
	const double Limit = static_cast<double>(Context.Settings.ArrivalDrop) + FMath::Max(Tolerance, 0.0f);
	const TArray<FVector>& Points = Site.Points;
	const VoxelCaveEntrancesPrivate::FFloorFade Fade(&Mode);
	// Every read is of a grid voxel, by the single-voxel reader alone (its column's surface computed by the reader itself)
	const auto GridPoint = [&](const FIntVector& Index)
	{
		return VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, Index);
	};
	const auto Solid = [&](const FVector& P)
	{
		return FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves, Context.Water,
			Context.bEnableBiomes).IsSolid();
	};
	// A voxel the site's own tube carves is air in a chunk generated with the tunnel, whatever the ground there; over a
	// world's floor at the voxel's fade (G426)
	const auto Carved = [&](const FVector& P)
	{
		return VoxelCaveEntranceCarve::CarvesToAir(Points, static_cast<float>(Radius), Context.VoxelSize, P, Fade.At(P.Z, Context.VoxelSize));
	};
	// The first voxel under the floor at a point of it: the voxel nearest the point half a voxel under it, or the first
	// voxel down that column the tube leaves
	const int32 MostSkipped = FMath::CeilToInt32(2.0 * Radius / V) + 2;
	const auto FirstUnder = [&](const FVector& Floor)
	{
		FIntVector Index = VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, FVector(Floor.X, Floor.Y, Floor.Z - Half));
		for (int32 Skipped = 0; Skipped < MostSkipped && Carved(GridPoint(Index)); ++Skipped)
		{
			--Index.Z;
		}
		return Index;
	};

	// One point of the tube's floor: an opening where its first voxel under the floor is air; under an opening the column
	// read down a voxel at a time to the first solid voxel the tube does not carve, whose grid point must lie within the
	// limit under the floor
	const auto Look = [&](const FVector& Floor, int32 Step, const TCHAR* Where)
	{
		++Out.Probes;
		const FIntVector Under = FirstUnder(Floor);
		if (Solid(GridPoint(Under)))
		{
			return;
		}
		for (FIntVector Index = Under - FIntVector(0, 0, 1);; --Index.Z)
		{
			const FVector P = GridPoint(Index);
			if (Floor.Z - P.Z > Limit)
			{
				Out.DeepestDrop = FMath::Max(Out.DeepestDrop, static_cast<float>(Floor.Z - (P.Z + Half)));
				Out.Violations.Add(FString::Printf(TEXT("step %d, %s: an opening at (%.0f, %.0f, %.0f) with no solid voxel within %.0f under it"), Step, Where,
					Floor.X, Floor.Y, Floor.Z, Limit));
				return;
			}
			if (Solid(P) && !Carved(P))
			{
				Out.DeepestDrop = FMath::Max(Out.DeepestDrop, static_cast<float>(Floor.Z - (P.Z + Half)));
				return;
			}
		}
	};

	const double SideDepth = Radius * FMath::Sqrt(0.75);
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		const FVector& A = Points[Index - 1];
		const FVector& B = Points[Index];
		const FVector Left = FVector(-(B - A).Y, (B - A).X, 0.0).GetSafeNormal();
		for (int32 Place = 0; Place < 2; ++Place)
		{
			const FVector Axis = Place == 0 ? (A + B) * 0.5 : B;
			Look(FVector(Axis.X, Axis.Y, Axis.Z - Radius), Index, Place == 0 ? TEXT("the middle before it") : TEXT("the step"));
			Look(Axis + Left * (0.5 * Radius) - FVector(0.0, 0.0, SideDepth), Index, Place == 0 ? TEXT("the middle before it, left") : TEXT("the step, left"));
			Look(Axis - Left * (0.5 * Radius) - FVector(0.0, 0.0, SideDepth), Index, Place == 0 ? TEXT("the middle before it, right") : TEXT("the step, right"));
		}
	}

	// At a centre arrival, how far the cave's floor stands over the tube's in the arrival's column: from a solid first voxel
	// under the floor up to the first air voxel, the floor at its bottom face
	if (!Site.bThroughFloor && Points.Num() >= 2)
	{
		const FVector Floor(Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z - Radius);
		const FIntVector Under = FirstUnder(Floor);
		if (Solid(GridPoint(Under)))
		{
			for (FIntVector Index = Under + FIntVector(0, 0, 1);; ++Index.Z)
			{
				const double Rise = (GridPoint(Index).Z - Half) - Floor.Z;
				if (Rise > Radius + Limit || !Solid(GridPoint(Index)))
				{
					Out.ArrivalRise = static_cast<float>(FMath::Max(Rise, 0.0));
					break;
				}
			}
		}
	}
	return Out;
}

FVoxelCaveEntranceFloorWidth FVoxelCaveEntrances::ProbeFloorWidth(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site,
	TFunctionRef<bool(const FIntVector&)> IsSolid, float Tolerance, bool bThreeLines, const TFunction<bool(const FIntVector&)>& IsSolidWithoutCaves)
{
	FVoxelCaveEntranceFloorWidth Out;
	const TArray<FVector>& Points = Site.Points;
	if (Points.Num() < 2 || !(Context.VoxelSize > 0.0f))
	{
		return Out;
	}
	const double Radius = 0.5 * Context.Settings.Width;
	const double V = Context.VoxelSize;
	const double Half = 0.5 * V;
	const double Limit = static_cast<double>(Context.Settings.ArrivalDrop) + FMath::Max(Tolerance, 0.0f);
	const double Scan = FMath::Max(Limit, static_cast<double>(FVoxelCaveEntranceFloorWidth::ScanDepth));
	const double BandEdge = 0.5 * Radius + 1.0;
	const double StepLength = VoxelCaveEntranceRules::StepLength;
	const double HalfStep = 0.5 * StepLength;
	// The stations stand every half step from the arrival (below); the join's boundary lies midway between the station at
	// JoinDistance and the one before it, so a station's rounding never decides its side: at the join under 1.5 m, before it
	// from 1.5 m on
	const double JoinBoundary = FVoxelCaveEntranceFloorWidth::JoinDistance - 0.5 * HalfStep;
	const auto GridPoint = [&](const FIntVector& Index)
	{
		return VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, Index);
	};
	const auto NearestIndex = [&](const FVector& Position)
	{
		return VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Position);
	};
	// Air in a chunk generated with the site's tunnel: air in the field, or a voxel the site's own tube carves (over a
	// world's floor at the voxel's fade, G426; no floor without a world mode)
	const VoxelCaveEntrancesPrivate::FFloorFade Fade(Context.WorldMode.Get());
	const auto Carved = [&](const FIntVector& Index)
	{
		const FVector P = GridPoint(Index);
		return VoxelCaveEntranceCarve::CarvesToAir(Points, static_cast<float>(Radius), Context.VoxelSize, P, Fade.At(P.Z, Context.VoxelSize));
	};
	const int32 MostSkipped = FMath::CeilToInt32(2.0 * Radius / V) + 2;

	TArray<double, TInlineAllocator<64>> Along;
	Along.Add(0.0);
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		Along.Add(Along.Last() + FVector::Dist(Points[Index - 1], Points[Index]));
	}

	// The distance back from the arrival is measured where the tunnel opens, on the axis:
	// - at a centre arrival the arrival is the last point itself (the step in the cave);
	// - through the floor the axis point over the opening is the last point (the walk arrived at the step) or the middle of
	//   the segment it would have walked next, half a step past it (it arrived at that middle, ProbeTubeFloor's probe before
	//   the step). Which one is read from the opening's voxel itself: the rule's opening is the first voxel under one of
	//   ProbeTubeFloor's floor points (the centre line, and with bProbeTubeSides half the radius to either side, under the
	//   axis by R and by R sqrt(3/4)), the voxel nearest the point half a voxel under it and then down its column
	//   (FirstUnderFloor), so its grid X and Y are exactly those of Nearest of one of the floor points at its axis point.
	//   The arrival's grid X and Y are compared with them at the last point (its axis and the last segment's direction, as
	//   the walk probed the step) and at the middle past it. The next segment is not in the site: its direction is the
	//   last's with the heading turned on by the turn between the last two segments (the wander is smooth, about 1.5
	//   degrees a step) at the settings' descent, as the walk steps. Where both match (the two axis points lie 0.65 m apart
	//   horizontally at 30 degrees, less than a voxel, so they can share a column), the opening's Z picks (the first voxel
	//   down the column the end's two segments leave, MakeTubeEnd), and then the last point (the probe the walk made
	//   first). Where neither matches (not expected), the old placement holds (the opening's reach past the last point
	//   along the heading, in axis length, against a quarter step) and the site is counted in ArrivalUnmatched.
	// Every station then lies a whole number of half steps back from the arrival.
	double ArrivalAlong = Along.Last();
	FIntPoint ArrivalColumn(TNumericLimits<int32>::Max(), TNumericLimits<int32>::Max());
	if (Site.bThroughFloor)
	{
		const FIntVector ArrivalIndex = NearestIndex(Site.Arrival);
		ArrivalColumn = FIntPoint(ArrivalIndex.X, ArrivalIndex.Y);
		const FVector& Last = Points.Last();
		const FVector LastAlong = Last - Points[Points.Num() - 2];
		const double LastHeading = FMath::Atan2(LastAlong.Y, LastAlong.X);
		double Turn = 0.0;
		if (Points.Num() >= 3)
		{
			const FVector Before = Points[Points.Num() - 2] - Points[Points.Num() - 3];
			Turn = FMath::UnwindRadians(LastHeading - FMath::Atan2(Before.Y, Before.X));
		}
		const double Pitch = FMath::DegreesToRadians(static_cast<double>(Context.Settings.DescentAngle));
		const double NextHeading = LastHeading + Turn;
		const FVector Next = Last + FVector(FMath::Cos(Pitch) * FMath::Cos(NextHeading), FMath::Cos(Pitch) * FMath::Sin(NextHeading), -FMath::Sin(Pitch)) * StepLength;
		// The end's tube (MakeTubeEnd): the last two segments, the carve's air test
		const auto EndCarves = [&](const FIntVector& Index)
		{
			const FVector P = GridPoint(Index);
			double Nearest = TNumericLimits<double>::Max();
			for (int32 Index2 = Points.Num() - 1, Segments = 0; Index2 >= 1 && Segments < 2; --Index2, ++Segments)
			{
				Nearest = FMath::Min(Nearest, FMath::PointDistToSegment(P, Points[Index2 - 1], Points[Index2]));
			}
			return VoxelCaveEntranceCarve::LeavesAir(static_cast<float>(Nearest - Radius), Context.VoxelSize, Fade.At(P.Z, Context.VoxelSize));
		};
		// 0 no floor point matches the arrival's column, 1 one matches it, 2 one matches its voxel too
		const auto Match = [&](const FVector& Axis, const FVector& AxisAlong)
		{
			const FVector Across = FVector(-AxisAlong.Y, AxisAlong.X, 0.0).GetSafeNormal();
			const int32 Columns = Context.bProbeTubeSides ? 3 : 1;
			int32 Best = 0;
			for (int32 Column = 0; Column < Columns; ++Column)
			{
				const double Side = Column == 0 ? 0.0 : (Column == 1 ? 1.0 : -1.0);
				const FVector Floor = Column == 0
					? FVector(Axis.X, Axis.Y, Axis.Z - Radius)
					: Axis + Across * (Side * 0.5 * Radius) - FVector(0.0, 0.0, Radius * FMath::Sqrt(0.75));
				FIntVector Under = NearestIndex(FVector(Floor.X, Floor.Y, Floor.Z - Half));
				if (Under.X != ArrivalIndex.X || Under.Y != ArrivalIndex.Y)
				{
					continue;
				}
				for (int32 Skipped = 0; Skipped < MostSkipped && EndCarves(Under); ++Skipped)
				{
					--Under.Z;
				}
				Best = FMath::Max(Best, Under.Z == ArrivalIndex.Z ? 2 : 1);
			}
			return Best;
		};
		const int32 AtLast = Match(Last, LastAlong);
		const int32 AtMiddle = Match((Last + Next) * 0.5, Next - Last);
		Out.bArrivalAmbiguous = AtLast > 0 && AtMiddle > 0;
		if (AtLast == 0 && AtMiddle == 0)
		{
			Out.bArrivalUnmatched = true;
			const FVector2D Heading(LastAlong.X, LastAlong.Y);
			const double HorizontalShare = LastAlong.Size() > 0.0 ? Heading.Size() / LastAlong.Size() : 1.0;
			const double Reach = Heading.Size() > 0.0 ? FVector2D::DotProduct(FVector2D(Site.Arrival - Last), Heading.GetSafeNormal()) : 0.0;
			const double ReachAlong = HorizontalShare > 1.0e-3 ? Reach / HorizontalShare : 0.0;
			Out.bArrivalAtMiddle = ReachAlong >= 0.5 * HalfStep;
		}
		else
		{
			Out.bArrivalAtMiddle = AtMiddle > AtLast;
		}
		ArrivalAlong += Out.bArrivalAtMiddle ? HalfStep : 0.0;
	}
	// The arrival's own station (the opening by design, the function's comment) is the one within a quarter step of it
	const double ArrivalStation = 0.5 * HalfStep;

	// The tube's floor in a vertical grid column: the lowest point of the column the carve removes. The carve is a capsule of
	// the radius about each segment (VoxelCaveEntranceCarve::SegmentDistance), so the column meets each segment's capsule in
	// one interval of Z, found by bisection from the column's nearest approach down; the lowest over the segments. On a
	// descending axis this lies R / cos(descent) under the axis at the column, deeper than the circle across the axis
	// (Axis.Z - R), and on the column, not at a nominal offset
	const auto TubeFloorAt = [&](const FVector2D& Column, double& OutFloor)
	{
		bool bFound = false;
		OutFloor = TNumericLimits<double>::Max();
		for (int32 Index = 1; Index < Points.Num(); ++Index)
		{
			const FVector& A = Points[Index - 1];
			const FVector& B = Points[Index];
			const FVector2D A2(A.X, A.Y);
			const FVector2D AB(B.X - A.X, B.Y - A.Y);
			const double Length2 = AB.SizeSquared();
			const double T = Length2 > 1.0e-6 ? FMath::Clamp(FVector2D::DotProduct(Column - A2, AB) / Length2, 0.0, 1.0) : 0.0;
			const FVector Nearest = A + (B - A) * T;
			if (FVector2D::Distance(Column, FVector2D(Nearest.X, Nearest.Y)) > Radius)
			{
				continue;
			}
			// Inside at the nearest approach's height, outside a radius under the segment's lower end
			double Inside = Nearest.Z;
			double Outside = FMath::Min(A.Z, B.Z) - Radius - 1.0;
			for (int32 Step = 0; Step < 40; ++Step)
			{
				const double Mid = 0.5 * (Inside + Outside);
				(FMath::PointDistToSegment(FVector(Column.X, Column.Y, Mid), A, B) <= Radius ? Inside : Outside) = Mid;
			}
			OutFloor = FMath::Min(OutFloor, Inside);
			bFound = true;
		}
		return bFound;
	};

	// Class: 1 underground, 0 at the surface, -1 not classed
	const auto Tally = [JoinBoundary](FVoxelCaveEntranceFloorCuts& Cuts, double Drop, double Back, double Offset, int32 Class)
	{
		++Cuts.Columns;
		const bool bAtJoin = Back < JoinBoundary;
		(bAtJoin ? Cuts.AtJoin : Cuts.BeforeJoin) += 1;
		if (Class == 1)
		{
			++Cuts.Underground;
			(bAtJoin ? Cuts.UndergroundAtJoin : Cuts.UndergroundBeforeJoin) += 1;
		}
		Cuts.AtSurface += Class == 0 ? 1 : 0;
		if (Drop > Cuts.DeepestDrop || Cuts.Columns == 1)
		{
			Cuts.DeepestDrop = static_cast<float>(Drop);
			Cuts.DeepestBack = static_cast<float>(Back);
			Cuts.DeepestOffset = static_cast<float>(Offset);
		}
	};

	// One opening's column read down from its first voxel under the floor: the first solid voxel the tube does not carve, as
	// far as the scan reads below the round floor; tallied by both measures
	const auto ReadOpening = [&](const FIntVector& Under, double RoundZ, double CentreZ, double Back, double Offset, bool& bOutRoundCut)
	{
		double Solid = RoundZ - Scan;
		bool bFound = false;
		for (FIntVector Below = Under - FIntVector(0, 0, 1); RoundZ - GridPoint(Below).Z <= Scan; --Below.Z)
		{
			if (IsSolid(Below) && !Carved(Below))
			{
				Solid = GridPoint(Below).Z;
				bFound = true;
				break;
			}
		}
		const double Top = bFound ? Solid + Half : Solid;
		bOutRoundCut = RoundZ - Solid > Limit;
		const bool bCentreCut = CentreZ - Solid > Limit;
		// The opening's class, as the rule classes one: its voxel rock without the caves is a cave's
		const int32 Class = (bOutRoundCut || bCentreCut) && IsSolidWithoutCaves ? (IsSolidWithoutCaves(Under) ? 1 : 0) : -1;
		if (bOutRoundCut)
		{
			Tally(Out.Round, RoundZ - Top, Back, Offset, Class);
		}
		if (bCentreCut)
		{
			Tally(Out.Centre, CentreZ - Top, Back, Offset, Class);
		}
	};

	TArray<double, TInlineAllocator<16>> Offsets = { 0.0, 0.5 * Radius, -0.5 * Radius };
	if (!bThreeLines)
	{
		for (int32 K = 1; K * V < Radius; ++K)
		{
			Offsets.Add(K * V);
			Offsets.Add(-K * V);
		}
	}

	// The stations: the middle of each segment and each point after the first, with their distance back from the arrival
	struct FStation
	{
		FVector Axis;
		FVector2D Heading;
		FVector Left;
		double Back;
		bool bExcluded;
	};
	TArray<FStation, TInlineAllocator<64>> Stations;
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		const FVector& A = Points[Index - 1];
		const FVector& B = Points[Index];
		for (int32 Place = 0; Place < 2; ++Place)
		{
			FStation& Station = Stations.AddDefaulted_GetRef();
			Station.Axis = Place == 0 ? (A + B) * 0.5 : B;
			Station.Heading = FVector2D(B.X - A.X, B.Y - A.Y).GetSafeNormal();
			Station.Left = FVector(-(B - A).Y, (B - A).X, 0.0).GetSafeNormal();
			Station.Back = ArrivalAlong - (Place == 0 ? 0.5 * (Along[Index - 1] + Along[Index]) : Along[Index]);
			Station.bExcluded = FMath::Abs(Station.Back) < ArrivalStation;
			if (Station.bExcluded)
			{
				Out.ExcludedStep = Index;
				Out.bExcludedMiddle = Place == 0;
			}
			else
			{
				++Out.Stations;
			}
		}
	}

	if (bThreeLines)
	{
		// The rule's floor point on each line (the existing check's: the circle under the axis), its drop from there, each
		// station's own columns
		for (const FStation& Station : Stations)
		{
			if (Station.bExcluded)
			{
				continue;
			}
			for (const double Offset : Offsets)
			{
				++Out.Columns;
				const FVector Floor = Station.Axis + Station.Left * Offset
					- FVector(0.0, 0.0, FMath::Sqrt(FMath::Max(Radius * Radius - Offset * Offset, 0.0)));
				FIntVector Under = NearestIndex(FVector(Floor.X, Floor.Y, Floor.Z - Half));
				for (int32 Skipped = 0; Skipped < MostSkipped && Carved(Under); ++Skipped)
				{
					--Under.Z;
				}
				if (IsSolid(Under))
				{
					continue;
				}
				bool bRoundCut = false;
				ReadOpening(Under, Floor.Z, Station.Axis.Z - Radius, Station.Back, FVector::DotProduct(GridPoint(Under) - Station.Axis, Station.Left), bRoundCut);
				Out.OnLines += bRoundCut ? 1 : 0;
			}
		}
		return Out;
	}

	// Each grid column an offset falls in is read once a site, at one station: of the stations whose offsets fall in it and
	// whose radius reaches it, the nearest along the axis (the column's horizontal distance along the station's heading);
	// a tie goes to the station read first, the one farther back. Two stations lie 0.65 m apart horizontally at 30 degrees,
	// less than a voxel, so a column can fall under both. A column the excluded station claims is not read; nor is the
	// opening's own column wherever it falls (its drop is the rule's own).
	struct FClaim
	{
		int32 Station;
		double Distance;
		/** Whether one of the rule's three lines fell in the column at the claiming station */
		bool bOnLine;
	};
	TMap<FIntPoint, FClaim> Claims;
	TMap<FIntPoint, int32> StationsOver;
	TSet<FIntPoint> Beside;
	for (int32 StationIndex = 0; StationIndex < Stations.Num(); ++StationIndex)
	{
		const FStation& Station = Stations[StationIndex];
		TArray<FIntPoint, TInlineAllocator<16>> Seen;
		for (int32 OffsetIndex = 0; OffsetIndex < Offsets.Num(); ++OffsetIndex)
		{
			const FIntVector Snapped = NearestIndex(Station.Axis + Station.Left * Offsets[OffsetIndex]);
			const FIntPoint Key(Snapped.X, Snapped.Y);
			const FVector ColumnPoint = GridPoint(Snapped);
			const FVector2D FromAxis = FVector2D(ColumnPoint.X, ColumnPoint.Y) - FVector2D(Station.Axis.X, Station.Axis.Y);
			if (FMath::Abs(FVector2D::DotProduct(FromAxis, FVector2D(Station.Left.X, Station.Left.Y))) > Radius)
			{
				// Beside the tube at this station: rock the tube does not reach, not its floor
				Beside.Add(Key);
				continue;
			}
			const bool bOnLine = OffsetIndex < 3;
			if (Seen.Contains(Key))
			{
				FClaim* Claim = Claims.Find(Key);
				if (Claim && Claim->Station == StationIndex)
				{
					Claim->bOnLine |= bOnLine;
				}
				continue;
			}
			Seen.Add(Key);
			StationsOver.FindOrAdd(Key) += 1;
			const double Distance = FMath::Abs(FVector2D::DotProduct(FromAxis, Station.Heading));
			FClaim* Claim = Claims.Find(Key);
			if (!Claim)
			{
				Claims.Add(Key, FClaim{ StationIndex, Distance, bOnLine });
			}
			else if (Distance < Claim->Distance)
			{
				*Claim = FClaim{ StationIndex, Distance, bOnLine };
			}
		}
	}
	for (const TPair<FIntPoint, int32>& Over : StationsOver)
	{
		Out.SharedColumns += Over.Value > 1 ? 1 : 0;
	}
	for (const FIntPoint& Key : Beside)
	{
		Out.OutsideTube += Claims.Contains(Key) ? 0 : 1;
	}

	for (const TPair<FIntPoint, FClaim>& Pair : Claims)
	{
		const FStation& Station = Stations[Pair.Value.Station];
		if (Station.bExcluded || Pair.Key == ArrivalColumn)
		{
			continue;
		}
		const FVector ColumnPoint = GridPoint(FIntVector(Pair.Key.X, Pair.Key.Y, 0));
		const FVector2D Column(ColumnPoint.X, ColumnPoint.Y);
		const FVector2D FromAxis = Column - FVector2D(Station.Axis.X, Station.Axis.Y);
		const double Across = FVector2D::DotProduct(FromAxis, FVector2D(Station.Left.X, Station.Left.Y));
		double RoundZ = 0.0;
		if (!TubeFloorAt(Column, RoundZ))
		{
			++Out.OutsideTube;
			continue;
		}
		// The centre floor: the tube's floor under the axis at the column's place along it
		double CentreZ = RoundZ;
		TubeFloorAt(FVector2D(Station.Axis.X, Station.Axis.Y) + Station.Heading * FVector2D::DotProduct(FromAxis, Station.Heading), CentreZ);
		CentreZ = FMath::Min(CentreZ, RoundZ);
		++Out.Columns;
		FIntVector Under = NearestIndex(FVector(Column.X, Column.Y, RoundZ - Half));
		for (int32 Skipped = 0; Skipped < MostSkipped && Carved(Under); ++Skipped)
		{
			--Under.Z;
		}
		if (IsSolid(Under))
		{
			continue;
		}
		bool bRoundCut = false;
		ReadOpening(Under, RoundZ, CentreZ, Station.Back, Across, bRoundCut);
		Out.BetweenLines += bRoundCut && !Pair.Value.bOnLine && FMath::Abs(Across) <= BandEdge ? 1 : 0;
	}
	// The rule's three lines as the existing check reads them
	Out.OnLines = ProbeFloorWidth(Context, Site, IsSolid, Tolerance, true).OnLines;
	return Out;
}

FVoxelCaveEntrances::FVoxelCaveEntrances(const FVoxelCaveEntranceSettings& InSettings, float InVoxelSize, int32 InHeadroomVoxels)
	: Settings(InSettings)
	, VoxelSize(InVoxelSize)
	, HeadroomVoxels(FMath::Max(InHeadroomVoxels, 0))
{
}

float FVoxelCaveEntrances::GetFloorFadeAt(const IVoxelWorldMode* WorldMode, float VoxelSize, double Z)
{
	return VoxelCaveEntrancesPrivate::FFloorFade(WorldMode).At(Z, VoxelSize);
}

TSharedPtr<FVoxelCaveEntrances> FVoxelCaveEntrances::Create(const UVoxelWorldConfiguration& Config)
{
	return Create(Config, VoxelCaveEntrancesPrivate::WorldHeadroomVoxels(Config));
}

TSharedPtr<FVoxelCaveEntrances> FVoxelCaveEntrances::Create(const UVoxelWorldConfiguration& Config, int32 HeadroomVoxels)
{
	if (!AppliesToWorld(Config) || !Config.CaveConfiguration->Entrances.bEnableEntrances)
	{
		return nullptr;
	}
	return MakeShareable(new FVoxelCaveEntrances(Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize), Config.VoxelSize, HeadroomVoxels));
}

void FVoxelCaveEntrances::GetCellsInReach(const FBox& Box, TArray<FIntPoint>& Out) const
{
	Out.Reset();
	if (!Box.IsValid)
	{
		return;
	}
	// A cell's square grown by the reach meets the box when Min - Reach <= Box.Max and Max + Reach >= Box.Min on X and Y
	const double CellSize = Settings.CellSize;
	const double Reach = static_cast<double>(Settings.MaxLength) + 0.5 * Settings.Width + 2.0 * VoxelSize;
	const int32 MinX = FMath::FloorToInt32((Box.Min.X - Reach) / CellSize) - 1;
	const int32 MaxX = FMath::FloorToInt32((Box.Max.X + Reach) / CellSize);
	const int32 MinY = FMath::FloorToInt32((Box.Min.Y - Reach) / CellSize) - 1;
	const int32 MaxY = FMath::FloorToInt32((Box.Max.Y + Reach) / CellSize);
	for (int32 Y = MinY; Y <= MaxY; ++Y)
	{
		if (Y * CellSize - Reach > Box.Max.Y || (Y + 1) * CellSize + Reach < Box.Min.Y)
		{
			continue;
		}
		for (int32 X = MinX; X <= MaxX; ++X)
		{
			if (X * CellSize - Reach > Box.Max.X || (X + 1) * CellSize + Reach < Box.Min.X)
			{
				continue;
			}
			Out.Add(FIntPoint(X, Y));
		}
	}
}

TSharedPtr<const FVoxelCaveEntranceCell> FVoxelCaveEntrances::FindCell(const FIntPoint& Cell) const
{
	FReadScopeLock ReadLock(Lock);
	const TSharedRef<const FVoxelCaveEntranceCell>* Found = Cells.Find(Cell);
	return Found ? TSharedPtr<const FVoxelCaveEntranceCell>(*Found) : nullptr;
}

TSharedRef<const FVoxelCaveEntranceCell> FVoxelCaveEntrances::StoreCell(const TSharedRef<const FVoxelCaveEntranceCell>& Cell) const
{
	// A cell computed twice at once is stored by both: the same result, and the first kept
	FWriteScopeLock WriteLock(Lock);
	return Cells.FindOrAdd(Cell->Cell, Cell);
}

bool FVoxelCaveEntrances::AreCellsReady(const FBox& Box) const
{
	TArray<FIntPoint> InReach;
	GetCellsInReach(Box, InReach);
	FReadScopeLock ReadLock(Lock);
	for (const FIntPoint& Cell : InReach)
	{
		if (!Cells.Contains(Cell))
		{
			return false;
		}
	}
	return true;
}

void FVoxelCaveEntrances::ListSites(const FBox2D& Bounds, TArray<FVoxelCaveEntranceSite>& Out) const
{
	Out.Reset();
	TArray<TSharedRef<const FVoxelCaveEntranceCell>> Found;
	{
		FReadScopeLock ReadLock(Lock);
		for (const TPair<FIntPoint, TSharedRef<const FVoxelCaveEntranceCell>>& Pair : Cells)
		{
			const FVoxelCaveEntranceCell& Cell = Pair.Value.Get();
			if (Cell.bHasSite && Bounds.IsInsideOrOn(FVector2D(Cell.Site.Mouth.X, Cell.Site.Mouth.Y)))
			{
				Found.Add(Pair.Value);
			}
		}
	}
	Found.Sort([](const TSharedRef<const FVoxelCaveEntranceCell>& A, const TSharedRef<const FVoxelCaveEntranceCell>& B)
	{
		return A->Cell.Y < B->Cell.Y || (A->Cell.Y == B->Cell.Y && A->Cell.X < B->Cell.X);
	});
	Out.Reserve(Found.Num());
	for (const TSharedRef<const FVoxelCaveEntranceCell>& Cell : Found)
	{
		Out.Add(Cell->Site);
	}
}

void FVoxelCaveEntrances::GatherClearSegments(const FBox2D& Region, TArray<FVoxelCaveEntranceClearSegment>& Out) const
{
	Out.Reset();
	const double Radius = Settings.ClearRadius;
	if (Radius <= 0.0 || !Region.bIsValid)
	{
		return;
	}
	// A mouth lies in its own cell (CellAt) and a segment's far end at most ClearLength from it
	const FBox2D Reach = Region.ExpandBy(Radius + VoxelCaveEntranceRules::ClearLength);
	const FIntPoint Low = CellAt(Settings, Reach.Min.X, Reach.Min.Y);
	const FIntPoint High = CellAt(Settings, Reach.Max.X, Reach.Max.Y);
	for (int32 Y = Low.Y; Y <= High.Y; ++Y)
	{
		for (int32 X = Low.X; X <= High.X; ++X)
		{
			const TSharedPtr<const FVoxelCaveEntranceCell> Cell = FindCell(FIntPoint(X, Y));
			if (!Cell.IsValid() || !Cell->bHasSite)
			{
				continue;
			}
			const FVoxelCaveEntranceClearSegment Segment = FVoxelCaveEntranceClearSegment::FromSite(Cell->Site);
			if (Segment.DistSquaredToBox(Region) <= Radius * Radius)
			{
				Out.Add(Segment);
			}
		}
	}
}

int32 FVoxelCaveEntrances::NumCells() const
{
	FReadScopeLock ReadLock(Lock);
	return Cells.Num();
}

SIZE_T FVoxelCaveEntrances::GetAllocatedSize() const
{
	FReadScopeLock ReadLock(Lock);
	SIZE_T Size = Cells.GetAllocatedSize();
	for (const TPair<FIntPoint, TSharedRef<const FVoxelCaveEntranceCell>>& Pair : Cells)
	{
		const FVoxelCaveEntranceCell& Cell = Pair.Value.Get();
		Size += sizeof(FVoxelCaveEntranceCell) + Cell.Site.Points.GetAllocatedSize() + Cell.CandidateRejects.GetAllocatedSize()
			+ Cell.CandidateSlopes.GetAllocatedSize();
	}
	return Size;
}

bool VoxelCaveEntranceCarve::Apply(float Distance, float VoxelSize, uint8& InOutDensity, float FloorFade)
{
	if (!(Distance < 2.0f * VoxelSize) || !(FloorFade > 0.0f))
	{
		return false;
	}
	uint8 Tube = FInfinitePlaneWorldMode::SignedDistanceToDensity(Distance, VoxelSize);
	// Over a world's floor the tube fades toward solid as the caves do (D228); exactly the tube from the fade's top up
	if (FloorFade < 1.0f)
	{
		Tube = static_cast<uint8>(255.0f - (255.0f - static_cast<float>(Tube)) * FloorFade);
	}
	InOutDensity = FMath::Min(InOutDensity, Tube);
	return true;
}

bool VoxelCaveEntranceCarve::CarvesToAir(const TArray<FVector>& Points, float Radius, float VoxelSize, const FVector& Position, float FloorFade)
{
	if (Points.Num() < 2)
	{
		return false;
	}
	// The rows' form, relative to the axis's first point
	const FVector Origin = Points[0];
	const FVector3f P(Position - Origin);
	float Distance = MAX_flt;
	for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
	{
		Distance = FMath::Min(Distance, SegmentDistance(P, FVector4f(FVector3f(Points[Index] - Origin), Radius), FVector4f(FVector3f(Points[Index + 1] - Origin), 0.0f)));
	}
	return LeavesAir(Distance, VoxelSize, FloorFade);
}

bool VoxelCaveEntranceCarve::LeavesAir(float Distance, float VoxelSize, float FloorFade)
{
	uint8 Density = 255;
	return Apply(Distance, VoxelSize, Density, FloorFade) && Density < VOXEL_SURFACE_THRESHOLD;
}

void FVoxelChunkEntranceSegments::Build(const FVoxelNoiseGenerationRequest& Request, FVoxelChunkEntranceSegments& Out)
{
	Out.Data.Reset();
	Out.Boxes.Reset();
	if (!Request.CaveEntrances.IsValid())
	{
		return;
	}
	const FVector Origin = Request.GetChunkWorldPosition();
	const double ChunkWorldSize = static_cast<double>(Request.ChunkSize) * Request.VoxelSize;
	BuildForBox(*Request.CaveEntrances, Origin, FBox(Origin, Origin + FVector(ChunkWorldSize)), Out, EVoxelCaveEntranceUnstored::Error);
	// One box a segment, so a chunk's voxels are measured against the segments that can reach them alone (G393); the
	// other builds read few points and leave the boxes empty
	Out.FillBoxes(Request.CaveEntrances->GetVoxelSize());
}

void FVoxelChunkEntranceSegments::BuildForBox(const FVoxelCaveEntrances& Entrances, const FVector& Origin, const FBox& Box, FVoxelChunkEntranceSegments& Out,
	EVoxelCaveEntranceUnstored Unstored)
{
	Out.Data.Reset();
	Out.Boxes.Reset();
	TArray<FIntPoint> InReach;
	Entrances.GetCellsInReach(Box, InReach);
	const double Radius = 0.5 * Entrances.GetSettings().Width;
	const double Keep = Radius + 2.0 * Entrances.GetVoxelSize();
	// A block world's headroom (D435): blocks round the tube's top down to whole steps, so each segment is added again raised
	// a voxel at a time and a standing player passes along the centre line. The copies stay over the tube's floor, and the
	// rule and its checks read the tube without them. The keep tests grow the site's and the segment's box upward by the
	// headroom, not the queried box: a raised copy belongs to every box the raised segment reaches, those over the tunnel
	const int32 HeadroomVoxels = Entrances.GetHeadroomVoxels();
	const double Headroom = static_cast<double>(HeadroomVoxels) * Entrances.GetVoxelSize();
	for (const FIntPoint& CellCoord : InReach)
	{
		const TSharedPtr<const FVoxelCaveEntranceCell> Cell = Entrances.FindCell(CellCoord);
		if (!Cell.IsValid())
		{
			if (Unstored == EVoxelCaveEntranceUnstored::Error && !Entrances.bReportedUnstored.exchange(true))
			{
				UE_LOG(LogVoxelGeneration, Error, TEXT("Cave entrances: cell (%d, %d) in the reach of the box %s is not stored; its tunnel is left out of the chunk (logged once a store)"),
					CellCoord.X, CellCoord.Y, *Box.ToString());
			}
			continue;
		}
		if (!Cell->bHasSite)
		{
			continue;
		}
		// The site's bounds hold its points grown by the radius: a tunnel whose bounds, with the headroom
		// over them, miss the box by two voxels has no row
		const FVoxelCaveEntranceSite& Site = Cell->Site;
		FBox Reach = Site.Bounds.ExpandBy(Keep - Radius);
		Reach.Max.Z += Headroom;
		if (!Reach.Intersect(Box))
		{
			continue;
		}
		const float RowRadius = static_cast<float>(Radius);
		for (int32 Index = 0; Index + 1 < Site.Points.Num(); ++Index)
		{
			const FVector& A = Site.Points[Index];
			const FVector& B = Site.Points[Index + 1];
			FBox Segment = FBox(A.ComponentMin(B), A.ComponentMax(B)).ExpandBy(Keep);
			Segment.Max.Z += Headroom;
			if (!Segment.Intersect(Box))
			{
				continue;
			}
			Out.Data.Add(FVector4f(FVector3f(A - Origin), RowRadius));
			Out.Data.Add(FVector4f(FVector3f(B - Origin), 0.0f));
			for (int32 Raise = 1; Raise <= HeadroomVoxels; ++Raise)
			{
				// Raised in double precision, as the segment itself is placed, then cast
				const FVector Up(0.0, 0.0, static_cast<double>(Raise) * Entrances.GetVoxelSize());
				Out.Data.Add(FVector4f(FVector3f(A + Up - Origin), RowRadius));
				Out.Data.Add(FVector4f(FVector3f(B + Up - Origin), 0.0f));
			}
		}
	}
}

void FVoxelChunkEntranceSegments::FillBoxes(float VoxelSize)
{
	Boxes.Reset(Num());
	for (int32 Row = 0; Row + 1 < Data.Num(); Row += SegmentStride)
	{
		// From the single-precision rows SegmentDistance reads, so a box and the distance it bounds see the same points
		const FVector3f A(Data[Row].X, Data[Row].Y, Data[Row].Z);
		const FVector3f B(Data[Row + 1].X, Data[Row + 1].Y, Data[Row + 1].Z);
		Boxes.Add(FBox3f(A.ComponentMin(B), A.ComponentMax(B)).ExpandBy(Data[Row].W + 2.0f * VoxelSize + BoxMargin));
	}
}

float FVoxelChunkEntranceSegments::DistanceAt(const FVector3f& P) const
{
	if (Boxes.Num() != Num())
	{
		return DistanceAtAllRows(P);
	}
	// A voxel outside a segment's box is more than two voxels from its tube: its distance there is never one the carve
	// uses, so the segment is not measured (G393)
	float Distance = MAX_flt;
	for (int32 Segment = 0; Segment < Boxes.Num(); ++Segment)
	{
		if (!Boxes[Segment].IsInsideOrOn(P))
		{
			continue;
		}
		const int32 Row = Segment * SegmentStride;
		Distance = FMath::Min(Distance, VoxelCaveEntranceCarve::SegmentDistance(P, Data[Row], Data[Row + 1]));
	}
	return Distance;
}

float FVoxelChunkEntranceSegments::DistanceAtAllRows(const FVector3f& P) const
{
	float Distance = MAX_flt;
	for (int32 Row = 0; Row + 1 < Data.Num(); Row += SegmentStride)
	{
		Distance = FMath::Min(Distance, VoxelCaveEntranceCarve::SegmentDistance(P, Data[Row], Data[Row + 1]));
	}
	return Distance;
}
