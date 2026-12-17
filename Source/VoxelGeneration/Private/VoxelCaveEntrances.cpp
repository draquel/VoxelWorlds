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
		 * A candidate's walk from its mouth.
		 * @param Candidate The candidate
		 * @param OutSite Its site, filled when the walk reaches a cave
		 * @return None when it reached, else why it did not
		 */
		EVoxelCaveEntranceReject Walk(const FCandidate& Candidate, FVoxelCaveEntranceSite& OutSite) const
		{
			using namespace VoxelCaveEntranceRules;
			const FVoxelCaveEntranceSettings& S = Context.Settings;

			// The heading: seeded, or up the slope (into the rising ground) with a seeded jitter where the ground is steep
			float Heading = 360.0f * U01(Mix(Candidate.Hash ^ 0x2545F491u));
			if (Candidate.Slope >= S.IntoSlopeMinAngle && Candidate.Gradient.SizeSquared() > 0.0)
			{
				Heading = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(Candidate.Gradient.Y), static_cast<float>(Candidate.Gradient.X)))
					+ HeadingJitterDegrees * (U01(Mix(Candidate.Hash ^ 0x68E31DA4u)) - 0.5f);
			}
			const float Phase = 1000.0f * U01(Mix(Candidate.Hash ^ 0x1B56C4E9u));
			const float Pitch = FMath::DegreesToRadians(S.DescentAngle);

			TArray<FVector> Points;
			Points.Add(Candidate.Mouth + FVector(0.0, 0.0, Radius));
			FVector Position = Candidate.Mouth;
			int32 Open = 0;
			for (double T = StepLength; T <= static_cast<double>(S.MaxLength) + 1.0; T += StepLength)
			{
				const float StepHeading = FMath::DegreesToRadians(Heading + WanderDegrees * FMath::PerlinNoise1D(Phase + static_cast<float>(T / WanderPeriod)));
				const FVector Direction(FMath::Cos(Pitch) * FMath::Cos(StepHeading), FMath::Cos(Pitch) * FMath::Sin(StepHeading), -FMath::Sin(Pitch));
				Position += Direction * StepLength;
				Points.Add(Position);
				if (Position.Z < Context.FloorZ)
				{
					return EVoxelCaveEntranceReject::Floor;
				}

				// The column's height once a step: both voxels below take it
				const FVoxelTerrainSurfacePoint Surface = FVoxelSurfaceQuery::GetGeneratedSurface(Mode, Position, Context.Noise, Conditioning);
				const bool bBaseSolid = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, Position, Context.VoxelSize, Context.Noise, Conditioning, nullptr,
					Context.Water, Context.bEnableBiomes, -1, &Surface).IsSolid();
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

				if (bBaseSolid && Context.Caves
					&& !FVoxelSurfaceQuery::GenerateVoxelAt(Mode, Position, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves,
						Context.Water, Context.bEnableBiomes, -1, &Surface).IsSolid())
				{
					OutSite.Candidate = Candidate.K;
					OutSite.Mouth = Candidate.Mouth;
					OutSite.SlopeDegrees = Candidate.Slope;
					OutSite.HeadingDegrees = FMath::Fmod(Heading + 720.0f, 360.0f);
					OutSite.Arrival = Position;
					OutSite.ArrivalDepth = static_cast<float>(Surface.Position.Z - Position.Z);
					OutSite.Length = static_cast<float>(T);
					OutSite.Bounds = FBox(Points).ExpandBy(Radius);
					OutSite.Points = MoveTemp(Points);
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
	const double CellSize = S.CellSize;
	const double D = 2.0 * Context.VoxelSize;
	TArray<FCellRun::FCandidate, TInlineAllocator<32>> Valid;
	for (int32 K = 0; K < Count; ++K)
	{
		const uint32 Hash = CandidateHash(Seed, Cell, K);
		const FVector2D XY = CandidateXY(Hash, Cell, CellSize);
		const double X = XY.X;
		const double Y = XY.Y;
		const double Ground = Run.GroundAt(X, Y);
		const EVoxelCaveEntranceReject Column = Run.ColumnRules(X, Y, Ground);
		if (Column != EVoxelCaveEntranceReject::None)
		{
			Out->CandidateRejects[K] = Column;
			continue;
		}
		FCellRun::FCandidate Candidate;
		Candidate.K = K;
		Candidate.Hash = Hash;
		Candidate.Mouth = FVector(X, Y, Ground);
		Candidate.Gradient = FVector2D((Run.GroundAt(X + D, Y) - Run.GroundAt(X - D, Y)) / (2.0 * D), (Run.GroundAt(X, Y + D) - Run.GroundAt(X, Y - D)) / (2.0 * D));
		Candidate.Slope = FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(Candidate.Gradient.Size())));
		Out->CandidateSlopes[K] = Candidate.Slope;
		if (Candidate.Slope < S.SlopeMin || Candidate.Slope > S.SlopeMax)
		{
			Out->CandidateRejects[K] = EVoxelCaveEntranceReject::Slope;
			continue;
		}
		Valid.Add(Candidate);
	}

	// The valid ones walked from the steepest down, ties by the lower k: the first to reach a cave is the site
	Valid.Sort([](const FCellRun::FCandidate& A, const FCellRun::FCandidate& B)
	{
		return A.Slope > B.Slope || (A.Slope == B.Slope && A.K < B.K);
	});
	for (const FCellRun::FCandidate& Candidate : Valid)
	{
		const EVoxelCaveEntranceReject Walked = Run.Walk(Candidate, Out->Site);
		Out->CandidateRejects[Candidate.K] = Walked;
		if (Walked == EVoxelCaveEntranceReject::None)
		{
			Out->bHasSite = true;
			Out->Site.Cell = Cell;
			break;
		}
	}
	return Out;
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
