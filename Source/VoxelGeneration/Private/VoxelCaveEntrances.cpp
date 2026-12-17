// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveEntrances.h"
#include "IVoxelWorldMode.h"
#include "InfinitePlaneWorldMode.h"
#include "Misc/Crc.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelGeneration.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWorldConfiguration.h"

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

	/** What one cell's computation holds while it runs: the context's parts read on every column */
	struct FCellRun
	{
		const FVoxelCaveEntranceContext& Context;
		const IVoxelWorldMode& Mode;
		const FVoxelConditioning* Conditioning;
		const FVoxelRelief3DParams* Relief;
		/** The tunnel's radius */
		double Radius;

		explicit FCellRun(const FVoxelCaveEntranceContext& InContext)
			: Context(InContext)
			, Mode(*InContext.WorldMode)
			, Conditioning(InContext.Conditioning.IsEmpty() ? nullptr : &InContext.Conditioning)
			, Relief(InContext.WorldMode->GetRelief3D())
			, Radius(0.5 * InContext.Settings.Width)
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
				return FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, Context.VoxelSize, Context.Noise, Conditioning, Context.Water, Context.GridOriginZ).Z;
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
				Context.GridOriginZ).Z;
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

		/**
		 * Whether a solid voxel with the caves lies within the settings' drop under a point: read every half voxel down from
		 * a number of half voxels under it, to the drop (D245). Past the drop the answer is no, so the scan stops there.
		 * @param Top The point the drop is measured from (the tube's floor)
		 * @param FirstHalf The half voxels under Top the scan starts at
		 * @param Surface Top's column's surface
		 */
		bool FloorWithinDrop(const FVector& Top, int32 FirstHalf, const FVoxelTerrainSurfacePoint& Surface) const
		{
			const double Half = 0.5 * Context.VoxelSize;
			for (int32 Index = FirstHalf; Index * Half <= static_cast<double>(Context.Settings.ArrivalDrop); ++Index)
			{
				if (IsSolid(FVector(Top.X, Top.Y, Top.Z - Index * Half), true, Surface))
				{
					return true;
				}
			}
			return false;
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
		 * axis). At each, the point half a voxel under the floor is an opening where it is air with the caves: onto a cave
		 * where it is rock without them, onto the open where it is air without them. An opening over a drop greater than the
		 * settings' refuses the heading, whatever its kind and wherever across the tube; else an opening onto a cave arrives.
		 * @param Axis The point of the axis
		 * @param Along The axis's direction there (its horizontal part gives the sides)
		 * @param CentreSurface The surface of the axis's column, where known (the step's)
		 * @param OutArrival Set to the cave's point under the opening, and OutArrivalHeight to its column's generated height,
		 *        where the verdict is Arrive (the first opening onto a cave: the centre, then the side to the left, then the right)
		 */
		EFloorVerdict ProbeTubeFloor(const FVector& Axis, const FVector& Along, const FVoxelTerrainSurfacePoint* CentreSurface, FVector& OutArrival,
			double& OutArrivalHeight) const
		{
			const double Half = 0.5 * Context.VoxelSize;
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
				const FVector Under(Floor.X, Floor.Y, Floor.Z - Half);
				const FVoxelTerrainSurfacePoint Surface = Column == 0 && CentreSurface
					? *CentreSurface
					: FVoxelSurfaceQuery::GetGeneratedSurface(Mode, Under, Context.Noise, Conditioning);
				if (IsSolid(Under, true, Surface))
				{
					continue;
				}
				// An opening: the drop from the floor to the first solid voxel, past the opening's own point
				if (!FloorWithinDrop(Floor, 2, Surface))
				{
					return EFloorVerdict::Refuse;
				}
				if (!bArrive && IsSolid(Under, false, Surface))
				{
					bArrive = true;
					OutArrival = Under;
					OutArrivalHeight = Surface.Position.Z;
				}
			}
			return bArrive ? EFloorVerdict::Arrive : EFloorVerdict::Pass;
		}

		/**
		 * At a step whose point stands in a cave: whether the cave's floor lies within the settings' drop of the tube's floor,
		 * under it (the first solid voxel with the caves under an air floor) or over it (the first air over a solid floor).
		 */
		bool CaveFloorWithinDrop(const FVector& Position, const FVoxelTerrainSurfacePoint& Surface) const
		{
			const FVector Floor(Position.X, Position.Y, Position.Z - Radius);
			if (!IsSolid(Floor, true, Surface))
			{
				return FloorWithinDrop(Floor, 1, Surface);
			}
			const double Half = 0.5 * Context.VoxelSize;
			for (int32 Index = 1; Index * Half <= static_cast<double>(Context.Settings.ArrivalDrop); ++Index)
			{
				if (!IsSolid(FVector(Floor.X, Floor.Y, Floor.Z + Index * Half), true, Surface))
				{
					return true;
				}
			}
			return false;
		}

		/**
		 * One heading of a candidate walked from its mouth.
		 * @param Candidate The candidate
		 * @param HeadingIndex The heading (0 the candidate's own; i turned by VoxelCaveEntranceRules::HeadingTurnDegrees times
		 *        ceil(i / 2), negative for odd i, its wander's phase moved by HeadingPhaseStep times i)
		 * @param OutSite Its site, filled when the walk arrives
		 * @return None when it arrived, else why it did not (NoFloor where the tube's floor refused it)
		 */
		EVoxelCaveEntranceReject Walk(const FCandidate& Candidate, int32 HeadingIndex, FVoxelCaveEntranceSite& OutSite) const
		{
			using namespace VoxelCaveEntranceRules;
			const FVoxelCaveEntranceSettings& S = Context.Settings;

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

				// The tube's floor half a step back, at the middle of the axis's segment. A cave there ends the tunnel at the
				// step before it (the tube stops over the opening); under the first half step, with no step before it to end
				// at, it refuses the heading
				if (bProbeFloor)
				{
					FVector Opening;
					double OpeningHeight = 0.0;
					const EFloorVerdict Middle = ProbeTubeFloor((Previous + Position) * 0.5, Along, nullptr, Opening, OpeningHeight);
					if (Middle == EFloorVerdict::Refuse || (Middle == EFloorVerdict::Arrive && Points.Num() < 2))
					{
						return EVoxelCaveEntranceReject::NoFloor;
					}
					if (Middle == EFloorVerdict::Arrive)
					{
						Arrive(T - StepLength, Opening, OpeningHeight, true);
						return EVoxelCaveEntranceReject::None;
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
				const EFloorVerdict AtStep = ProbeTubeFloor(Position, Along, &Surface, Opening, OpeningHeight);
				if (AtStep == EFloorVerdict::Refuse)
				{
					return EVoxelCaveEntranceReject::NoFloor;
				}

				// The step in a cave (rock without the caves, air with them): it arrives where the cave's floor lies within
				// the drop of the tube's floor (D245)
				if (bBaseSolid && !IsSolid(Position, true, Surface))
				{
					if (!CaveFloorWithinDrop(Position, Surface))
					{
						return EVoxelCaveEntranceReject::NoFloor;
					}
					Arrive(T, Position, Surface.Position.Z, false);
					return EVoxelCaveEntranceReject::None;
				}
				if (AtStep == EFloorVerdict::Arrive)
				{
					Arrive(T, Opening, OpeningHeight, true);
					return EVoxelCaveEntranceReject::None;
				}
			}
			return EVoxelCaveEntranceReject::TooLong;
		}
	};
}

bool FVoxelCaveEntrances::AppliesToWorld(const UVoxelWorldConfiguration& Config)
{
	// The same test as CollectSettingsWarnings makes from the configuration's own fields (VoxelCore cannot call this)
	return (Config.WorldMode == EWorldMode::InfinitePlane || Config.WorldMode == EWorldMode::IslandBowl)
		&& Config.MeshingMode != EMeshingMode::Cubic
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
	return FString::Printf(TEXT("CaveEntrances=%d:%08X"), Version, FCrc::StrCrc32(*Described));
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
	// heading on a tie (D246)
	Valid.Sort([](const FCellRun::FCandidate& A, const FCellRun::FCandidate& B)
	{
		return A.Slope > B.Slope || (A.Slope == B.Slope && A.K < B.K);
	});
	const int32 Headings = FMath::Max(S.Headings, 1);
	for (const FCellRun::FCandidate& Candidate : Valid)
	{
		bool bArrived = false;
		bool bFloorRefused = false;
		EVoxelCaveEntranceReject FirstReject = EVoxelCaveEntranceReject::None;
		for (int32 Heading = 0; Heading < Headings; ++Heading)
		{
			FVoxelCaveEntranceSite Tried;
			const EVoxelCaveEntranceReject Walked = Run.Walk(Candidate, Heading, Tried);
			if (Walked == EVoxelCaveEntranceReject::None)
			{
				if (!bArrived || Tried.ArrivalDepth > Out->Site.ArrivalDepth)
				{
					Out->Site = MoveTemp(Tried);
					bArrived = true;
				}
				continue;
			}
			bFloorRefused |= Walked == EVoxelCaveEntranceReject::NoFloor;
			if (Heading == 0)
			{
				FirstReject = Walked;
			}
		}
		// A candidate none of whose headings arrived: the floor's reject where it refused any, else the first heading's
		Out->CandidateRejects[Candidate.K] = bArrived ? EVoxelCaveEntranceReject::None
			: (bFloorRefused ? EVoxelCaveEntranceReject::NoFloor : FirstReject);
		if (bArrived)
		{
			Out->bHasSite = true;
			Out->Site.Cell = Cell;
			break;
		}
	}
	return Out;
}

EVoxelCaveEntranceReject FVoxelCaveEntrances::WalkCandidate(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell, int32 Candidate, int32 Heading,
	FVoxelCaveEntranceSite& OutSite)
{
	using namespace VoxelCaveEntrancesPrivate;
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
	const EVoxelCaveEntranceReject Result = Run.Walk(Walked, FMath::Max(Heading, 0), OutSite);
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
			? FVoxelSurfaceQuery::GetReliefTop(Mode, Step.X, Step.Y, Context.VoxelSize, Context.Noise, Conditioning, Context.Water, Context.GridOriginZ).Z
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

bool FVoxelCaveEntrances::IsPocket(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site)
{
	if (!Site.bThroughFloor || Site.Points.Num() == 0)
	{
		return false;
	}
	if (!Context.WorldMode.IsValid())
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("Cave entrances: a pocket check of cell (%d, %d) with no world mode in its context: no pocket"), Site.Cell.X, Site.Cell.Y);
		return false;
	}
	const IVoxelWorldMode& Mode = *Context.WorldMode;
	const double V = Context.VoxelSize;
	const double Tube = 0.5 * Context.Settings.Width + 2.0 * V;
	const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
	static const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
	TArray<FIntVector> Queue = { FIntVector::ZeroValue };
	TSet<FIntVector> Seen = { FIntVector::ZeroValue };
	for (int32 Head = 0; Head < Queue.Num() && Queue.Num() < VoxelCaveEntranceRules::PocketFillCap; ++Head)
	{
		for (const FIntVector& Step : Steps)
		{
			const FIntVector Next = Queue[Head] + Step;
			if (Seen.Contains(Next))
			{
				continue;
			}
			Seen.Add(Next);
			const FVector P = Site.Arrival + FVector(Next) * V;
			// Cave air: air with the caves over rock without them (open air is not a cave)
			if (FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, V, Context.Noise, Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid()
				|| !FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, V, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid())
			{
				continue;
			}
			double FromAxis = FVector::Dist(P, Site.Points[0]);
			for (int32 Point = 1; Point < Site.Points.Num(); ++Point)
			{
				FromAxis = FMath::Min(FromAxis, static_cast<double>(FMath::PointDistToSegment(P, Site.Points[Point - 1], Site.Points[Point])));
			}
			if (FromAxis > Tube)
			{
				return false;
			}
			Queue.Add(Next);
		}
	}
	return true;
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
	const double Half = 0.5 * Context.VoxelSize;
	const double Limit = static_cast<double>(Context.Settings.ArrivalDrop) + FMath::Max(Tolerance, 0.0f);
	// Every read asks the single-voxel reader alone, its column's surface computed by the reader itself
	const auto Solid = [&](const FVector& P)
	{
		return FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves, Context.Water,
			Context.bEnableBiomes).IsSolid();
	};

	// One point of the tube's floor: an opening where half a voxel under it is air with the caves; the drop under it read
	// in half voxels to a half voxel past the limit
	const auto Look = [&](const FVector& Floor, int32 Step, const TCHAR* Where)
	{
		++Out.Probes;
		if (Solid(FVector(Floor.X, Floor.Y, Floor.Z - Half)))
		{
			return;
		}
		double Drop = -1.0;
		int32 Index = 2;
		for (; Index * Half <= Limit + Half; ++Index)
		{
			if (Solid(FVector(Floor.X, Floor.Y, Floor.Z - Index * Half)))
			{
				Drop = Index * Half;
				break;
			}
		}
		const bool bFound = Drop >= 0.0;
		if (!bFound)
		{
			Drop = Index * Half;
		}
		Out.DeepestDrop = FMath::Max(Out.DeepestDrop, static_cast<float>(Drop));
		if (Drop > Limit)
		{
			Out.Violations.Add(FString::Printf(TEXT("step %d, %s: an opening at (%.0f, %.0f, %.0f) over a drop of %s%.0f"), Step, Where, Floor.X, Floor.Y, Floor.Z,
				bFound ? TEXT("") : TEXT("more than "), bFound ? Drop : Limit + Half));
		}
	};

	const TArray<FVector>& Points = Site.Points;
	const double SideDepth = Radius * FMath::Sqrt(0.75);
	for (int32 Index = 1; Index < Points.Num(); ++Index)
	{
		const FVector& A = Points[Index - 1];
		const FVector& B = Points[Index];
		const FVector Left = FVector(-(B - A).Y, (B - A).X, 0.0).GetSafeNormal();
		for (int32 Place = 0; Place < 2; ++Place)
		{
			const FVector Axis = Place == 0 ? (A + B) * 0.5 : B;
			const TCHAR* Where = Place == 0 ? TEXT("the middle before it") : TEXT("the step");
			Look(FVector(Axis.X, Axis.Y, Axis.Z - Radius), Index, Where);
			if (Context.bProbeTubeSides)
			{
				Look(Axis + Left * (0.5 * Radius) - FVector(0.0, 0.0, SideDepth), Index, Place == 0 ? TEXT("the middle before it, left") : TEXT("the step, left"));
				Look(Axis - Left * (0.5 * Radius) - FVector(0.0, 0.0, SideDepth), Index, Place == 0 ? TEXT("the middle before it, right") : TEXT("the step, right"));
			}
		}
	}

	// At a centre arrival, how far the cave's floor stands over the tube's: the first air over a solid floor
	if (!Site.bThroughFloor && Points.Num() >= 2)
	{
		const FVector Floor(Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z - Radius);
		if (Solid(Floor))
		{
			int32 Index = 1;
			for (; Index * Half <= Radius + Limit + Half; ++Index)
			{
				if (!Solid(FVector(Floor.X, Floor.Y, Floor.Z + Index * Half)))
				{
					break;
				}
			}
			Out.ArrivalRise = static_cast<float>(Index * Half);
		}
	}
	return Out;
}

FVoxelCaveEntrances::FVoxelCaveEntrances(const FVoxelCaveEntranceSettings& InSettings, float InVoxelSize)
	: Settings(InSettings)
	, VoxelSize(InVoxelSize)
{
}

TSharedPtr<FVoxelCaveEntrances> FVoxelCaveEntrances::Create(const UVoxelWorldConfiguration& Config)
{
	if (!AppliesToWorld(Config) || !Config.CaveConfiguration->Entrances.bEnableEntrances)
	{
		return nullptr;
	}
	return MakeShareable(new FVoxelCaveEntrances(Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize), Config.VoxelSize));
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
		// The site's bounds hold its points grown by the radius: a tunnel whose bounds miss the box by two voxels has no row
		const FVoxelCaveEntranceSite& Site = Cell->Site;
		if (!Site.Bounds.ExpandBy(Keep - Radius).Intersect(Box))
		{
			continue;
		}
		const float RowRadius = static_cast<float>(Radius);
		for (int32 Index = 0; Index + 1 < Site.Points.Num(); ++Index)
		{
			const FVector& A = Site.Points[Index];
			const FVector& B = Site.Points[Index + 1];
			const FBox Segment = FBox(A.ComponentMin(B), A.ComponentMax(B)).ExpandBy(Keep);
			if (!Segment.Intersect(Box))
			{
				continue;
			}
			Out.Data.Add(FVector4f(FVector3f(A - Origin), RowRadius));
			Out.Data.Add(FVector4f(FVector3f(B - Origin), 0.0f));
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
