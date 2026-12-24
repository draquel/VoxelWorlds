// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelHydrology.h"
#include "VoxelGeneration.h"
#include "IVoxelWorldMode.h"
#include "VoxelBlockSurface.h"
#include "VoxelHash.h"
#include "VoxelRiverCourse.h"
#include "VoxelHydrologyRavines.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelPolyline.h"
#include "VoxelValleyNetwork.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include <limits>

// The lakes' cost counters (G318, FVoxelHydrologyLakeCost): outside shipping builds only.
#define VOXEL_HYDROLOGY_LAKE_COST !UE_BUILD_SHIPPING

static TAutoConsoleVariable<int32> CVarHydrologyLakeFineGrid(
	TEXT("voxel.Water.Hydrology.LakeFineGrid"), 1,
	TEXT("1: a lake's second flood on the fine grid (MakeLakeBody) keeps its cells in arrays over the hollow's surroundings and reads the ground once a place ")
	TEXT("(the shore's ground at the flood's cells and the edge's points taken from them) on a heightmap world (G318). 0: hash maps and sets, every place read, ")
	TEXT("as until G318. The same bodies either way. Read at each lake. A/B."),
	ECVF_Default);

namespace VoxelHydrologyPrivate
{
	/** The eight neighbours of a cell, the four sides first. The order decides every tie, so it is part of what a world generates. */
	static const int32 DX[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
	static const int32 DY[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };

	bool CellLess(const FIntPoint& A, const FIntPoint& B)
	{
		return A.X != B.X ? A.X < B.X : A.Y < B.Y;
	}

	/** A cell of a flood: its ground and itself. The lowest first; of two at one height, the lesser cell. */
	struct FFloodEntry
	{
		double Height = 0.0;
		FIntPoint Cell = FIntPoint::ZeroValue;

		bool operator<(const FFloodEntry& Other) const
		{
			return Height != Other.Height ? Height < Other.Height : CellLess(Cell, Other.Cell);
		}
	};

	/** The distance from a place to a region of its world's kind (0 inside it): to a box, or along the datum sphere to a cap. */
	double DistanceToRegion(const FVoxelConditioningRegion& Region, const FVoxelHydrologyGround& Ground, const FVector& Place)
	{
		if (Region.bCap)
		{
			return Ground.PlanetRadius * FMath::Max(0.0, FVoxelPolylineBounds::AngleBetween(Region.Direction, Place) - Region.AngularRadius);
		}
		return FMath::Sqrt(Region.Box.ComputeSquaredDistanceToPoint(FVector2D(Place.X, Place.Y)));
	}

	/** Whether a cell's ground lies under the water of a kept lake: under its level, inside its footprint. */
	bool IsUnderLake(const FVoxelHydrologyLake& Lake, FVoxelHydrologyHeights& Heights, const FIntPoint& Cell)
	{
		if (!Lake.bKept || !Lake.Body.Lake.IsValid())
		{
			return false;
		}
		// A block world's column is dry when its topmost block's top is at the water's.
		const FVoxelHydrologyGround& Ground = Heights.GetGround();
		if ((Ground.bBlocks ? Ground.BlockTopFor(Heights.At(Cell)) : Heights.At(Cell)) >= Lake.WaterLevel)
		{
			return false;
		}
		const FVector Place = Heights.PlaceOf(Cell);
		return Ground.bRadial ? Lake.Body.Lake->CoversDirection(Place) : Lake.Body.Lake->Covers(Place.X, Place.Y);
	}
}

// ==================== The ground ====================

FVoxelHydrologyGround FVoxelHydrologyGround::FromConfig(const UVoxelWorldConfiguration& Config, const TSharedRef<const IVoxelWorldMode>& WorldMode)
{
	FVoxelHydrologyGround Ground;
	const FVoxelNoiseParams Noise = Config.GetNoiseParams();
	// The hydrology reads the world mode's height, not the 3D relief's top: a river or a lake is placed on the terrain the
	// relief is suppressed under (a water body's footprint has amplitude 0), and a trace must not move with a knoll (D233).
	Ground.Height = [WorldMode, Noise](double X, double Y)
	{
		return WorldMode->GetSurfaceOnUpLine(FVector(X, Y, 0.0), Noise).Position.Z;
	};
	const FVoxelSeaSurface Sea = FVoxelWaterLevels::FromConfig(Config).GetSea();
	Ground.VoxelSize = Config.VoxelSize;
	Ground.ChunkWorldSize = Config.GetChunkWorldSize();
	Ground.Seed = Noise.Seed;
	if (Config.WorldMode == EWorldMode::SphericalPlanet)
	{
		// The ground along the radial: the planet's own altitude function over its datum sphere.
		const FSphericalPlanetParams Planet = FVoxelWorldModeFactory::MakePlanetParams(Config);
		Ground.bRadial = true;
		Ground.PlanetCenter = Planet.PlanetCenter;
		Ground.PlanetRadius = FMath::Max(static_cast<double>(Planet.PlanetRadius), 1.0);
		Ground.Height = nullptr;
		Ground.Altitude = [WorldMode, Noise](const FVector& Direction)
		{
			return static_cast<double>(static_cast<const FSphericalPlanetWorldMode&>(WorldMode.Get()).GetTerrainAltitude(Direction, Noise));
		};
		Ground.bSea = Sea.bEnabled && Sea.bRadial;
		Ground.SeaLevel = Sea.Radius - Ground.PlanetRadius;
		// The valleys are in the planet's altitude already (GetTerrainAltitude); the network gives their rivers (V5)
		Ground.Valleys = WorldMode->GetValleyNetwork();
		return Ground;
	}
	Ground.bSea = Sea.bEnabled && !Sea.bRadial;
	Ground.SeaLevel = Sea.PlaneZ;
	Ground.bBlocks = FVoxelBlockSurface::UsesBlockSurface(Config);
	// The valleys are in the world mode's height already; the network gives their rivers (the valleys plan's V3)
	Ground.Valleys = WorldMode->GetValleyNetwork();
	Ground.BlockOrigin = Config.WorldOrigin;
	return Ground;
}

double FVoxelHydrologyGround::BlockTopFor(double InHeight) const
{
	return bBlocks ? FVoxelBlockSurface::BlockTopForHeight(static_cast<float>(InHeight), BlockOrigin.Z, static_cast<float>(VoxelSize)) : InHeight;
}

double FVoxelHydrologyGround::StandingHeightAt(const FVector& Place) const
{
	if (!bBlocks)
	{
		return HeightAt(Place);
	}
	// A block column's height is read at its lower corner, as the generators read it.
	const float Voxel = static_cast<float>(VoxelSize);
	return BlockTopFor(Height(FVoxelBlockSurface::ColumnCorner(Place.X, BlockOrigin.X, Voxel), FVoxelBlockSurface::ColumnCorner(Place.Y, BlockOrigin.Y, Voxel)));
}

FVoxelWaterFrame FVoxelHydrologyGround::GetFrame() const
{
	FVoxelWaterFrame Frame;
	Frame.bRadial = bRadial;
	Frame.Center = PlanetCenter;
	Frame.DatumRadius = PlanetRadius;
	return Frame;
}

FVoxelSeaSurface FVoxelHydrologyGround::GetSea() const
{
	if (!bSea)
	{
		return FVoxelSeaSurface();
	}
	return bRadial ? FVoxelSeaSurface::MakeSphere(PlanetCenter, PlanetRadius + SeaLevel) : FVoxelSeaSurface::MakePlane(SeaLevel);
}

// ==================== The grid ====================

FVoxelHydrologyGrid::FVoxelHydrologyGrid(const FVoxelHydrologyGround& Ground, const FVoxelHydrologySettings& Settings)
	: bRadial(Ground.bRadial)
	, CellSize(FMath::Max(Settings.CellVoxels, 1) * FMath::Max(Ground.VoxelSize, 1.0))
	, PlanetRadius(Ground.PlanetRadius)
	, Spacing(FMath::Max(Settings.SpringSpacingCells, 1))
{
	if (bRadial)
	{
		// As many lattice squares along a face's edge as bring a cell nearest the width asked for, along the face's
		// middle lines (a quarter of the equator), and at least one. The cells are then whole squares on every face.
		const double Quarter = UE_DOUBLE_HALF_PI * FMath::Max(PlanetRadius, 1.0);
		const int32 SquaresPerEdge = FMath::Max(1, FMath::RoundToInt32(Quarter / (CellSize * Spacing)));
		Squares = FVoxelCubeSphereGrid(SquaresPerEdge);
		Cells = FVoxelCubeSphereGrid(SquaresPerEdge * Spacing);
		CellSize = Quarter / (SquaresPerEdge * Spacing);
	}
}

FVector FVoxelHydrologyGrid::PlaceOf(const FIntPoint& Cell) const
{
	return bRadial ? Cells.CellCentreDirection(Cell) : FVector(Cell.X * CellSize, Cell.Y * CellSize, 0.0);
}

FIntPoint FVoxelHydrologyGrid::CellAt(const FVector& Place) const
{
	return bRadial ? Cells.CellOfDirection(Place) : FIntPoint(FMath::RoundToInt32(Place.X / CellSize), FMath::RoundToInt32(Place.Y / CellSize));
}

bool FVoxelHydrologyGrid::GetNeighbour(const FIntPoint& Cell, int32 Index, FIntPoint& OutNeighbour) const
{
	using namespace VoxelHydrologyPrivate;
	if (bRadial)
	{
		return Cells.GetAdjacentCell(Cell, DX[Index], DY[Index], OutNeighbour);
	}
	OutNeighbour = FIntPoint(Cell.X + DX[Index], Cell.Y + DY[Index]);
	return true;
}

double FVoxelHydrologyGrid::GetStepLength(const FIntPoint& A, const FIntPoint& B) const
{
	if (bRadial)
	{
		return PlanetRadius * FVoxelPolylineBounds::AngleBetween(Cells.CellCentreDirection(A), Cells.CellCentreDirection(B));
	}
	return CellSize * FMath::Sqrt(static_cast<double>(FMath::Square(A.X - B.X) + FMath::Square(A.Y - B.Y)));
}

FIntPoint FVoxelHydrologyGrid::GetSquareOrigin(const FIntPoint& Square) const
{
	if (bRadial)
	{
		int32 Face = 0, IU = 0, IV = 0;
		Squares.FromAtlas(Square, Face, IU, IV);
		return Cells.ToAtlas(Face, IU * Spacing, IV * Spacing);
	}
	return FIntPoint(Square.X * Spacing, Square.Y * Spacing);
}

double FVoxelHydrologyGrid::GetDistance(const FVector& A, const FVector& B) const
{
	return bRadial ? PlanetRadius * FVoxelPolylineBounds::AngleBetween(A, B) : FVector2D::Distance(FVector2D(A.X, A.Y), FVector2D(B.X, B.Y));
}

FVoxelHydrologyHeights::FVoxelHydrologyHeights(const FVoxelHydrologyGround& InGround, const FVoxelHydrologySettings& InSettings)
	: Ground(InGround)
	, Grid(InGround, InSettings)
{
}

double FVoxelHydrologyHeights::At(const FIntPoint& Cell)
{
	if (const double* Found = Kept.Find(Cell))
	{
		return *Found;
	}
	++NumSamples;
	const double CellSize = Grid.GetCellSize();
	const double Height = Ground.bRadial ? Ground.Altitude(Grid.PlaceOf(Cell)) : Ground.Height(Cell.X * CellSize, Cell.Y * CellSize);
	Kept.Add(Cell, Height);
	return Height;
}

bool FVoxelHydrologyHeights::GetDownhill(const FIntPoint& Cell, FIntPoint& OutNext)
{
	const double Here = At(Cell);
	double BestFall = 0.0;
	bool bFound = false;
	for (int32 D = 0; D < 8; ++D)
	{
		FIntPoint Neighbour;
		if (!Grid.GetNeighbour(Cell, D, Neighbour))
		{
			continue;
		}
		// The fall a unit of length: a cell's width on a heightmap world (a corner step root two of them), the arc
		// between the two cells on a planet, whose cells are not all one size.
		const double Fall = Ground.bRadial
			? (Here - At(Neighbour)) / FMath::Max(Grid.GetStepLength(Cell, Neighbour), 1.0)
			: (Here - At(Neighbour)) / (D < 4 ? 1.0 : UE_DOUBLE_SQRT_2);
		if (Fall > BestFall)
		{
			BestFall = Fall;
			OutNext = Neighbour;
			bFound = true;
		}
	}
	return bFound;
}

void FVoxelHydrologyLakeCost::Add(const FVoxelHydrologyLakeCost& Other)
{
	CellsOutOfBox += Other.CellsOutOfBox;
	BoxCells += Other.BoxCells;
	LargestBox = FMath::Max(LargestBox, Other.LargestBox);
	Lakes += Other.Lakes;
	Floods += Other.Floods;
	FineFloods += Other.FineFloods;
	KeptLakes += Other.KeptLakes;
	FineTaken += Other.FineTaken;
	FineCells += Other.FineCells;
	FineLookups += Other.FineLookups;
	FineReads += Other.FineReads;
	EdgeReads += Other.EdgeReads;
	ShoreReads += Other.ShoreReads;
	ReadsShared += Other.ReadsShared;
	FloodSeconds += Other.FloodSeconds;
	BodySeconds += Other.BodySeconds;
	DroppedBodySeconds += Other.DroppedBodySeconds;
	FineReadSeconds += Other.FineReadSeconds;
	EdgeReadSeconds += Other.EdgeReadSeconds;
	ShoreReadSeconds += Other.ShoreReadSeconds;
	SlowestBodySeconds = FMath::Max(SlowestBodySeconds, Other.SlowestBodySeconds);
	DomainSeconds += Other.DomainSeconds;
	FineFloodSeconds += Other.FineFloodSeconds;
	FootprintSeconds += Other.FootprintSeconds;
	EdgeSeconds += Other.EdgeSeconds;
	ShapeSeconds += Other.ShapeSeconds;
	HollowBodies += Other.HollowBodies;
	HollowLakes += Other.HollowLakes;
}

FString FVoxelHydrologyLakeCost::ToString() const
{
	const int64 Reads = FineReads + EdgeReads + ShoreReads;
	const double ReadSeconds = FineReadSeconds + EdgeReadSeconds + ShoreReadSeconds;
	return FString::Printf(TEXT("%lld lake(s), %lld flood(s) %.0f ms; %lld fine flood(s) (%lld kept) %.0f ms, of which the dropped %.0f ms, the slowest %.1f ms; ")
		TEXT("fine cells %lld taken, %lld looked at %lld time(s); ground reads %lld fine %.0f ms, %lld edge %.0f ms, %lld shore %.0f ms, %lld shared, %.2f us a read; the rest %.0f ms; ")
		TEXT("phases (reads in them): domain %.0f ms, flood %.0f, footprint %.0f, edge %.0f, shape %.0f; %lld cell(s) out of a box; boxes %lld cell(s), the largest %lld; ")
		TEXT("%lld took a hollow's body made before (%lld the whole lake)"),
		Lakes, Floods, FloodSeconds * 1000.0, FineFloods, KeptLakes, BodySeconds * 1000.0, DroppedBodySeconds * 1000.0, SlowestBodySeconds * 1000.0,
		FineTaken, FineCells, FineLookups, FineReads, FineReadSeconds * 1000.0, EdgeReads, EdgeReadSeconds * 1000.0, ShoreReads, ShoreReadSeconds * 1000.0, ReadsShared,
		Reads > 0 ? ReadSeconds * 1.0e6 / Reads : 0.0, (BodySeconds - ReadSeconds) * 1000.0,
		DomainSeconds * 1000.0, FineFloodSeconds * 1000.0, FootprintSeconds * 1000.0, EdgeSeconds * 1000.0, ShapeSeconds * 1000.0, CellsOutOfBox, BoxCells, LargestBox,
		HollowBodies, HollowLakes);
}

// ==================== The setting ====================

bool FVoxelHydrology::IsEnabled(const UVoxelWorldConfiguration& Config)
{
	return Config.HydrologyConfiguration != nullptr;
}

FString FVoxelHydrology::GetFingerprintTerm(const UVoxelWorldConfiguration& Config)
{
	if (!IsEnabled(Config))
	{
		return FString();
	}
	return FString::Printf(TEXT("Hydrology=%d:%08X"), Version, Config.HydrologyConfiguration->Settings.GetGenerationHash());
}

FVoxelHydrologySettings FVoxelHydrology::Sanitize(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground)
{
	FVoxelHydrologySettings Out = Settings;
	Out.CellVoxels = FMath::Clamp(Out.CellVoxels, 2, 64);
	Out.SpringSpacingCells = FMath::Clamp(Out.SpringSpacingCells, 2, 512);
	Out.MaxRiverLength = FMath::Max(Out.MaxRiverLength, 1000.0f);
	Out.MinRiverLength = FMath::Clamp(Out.MinRiverLength, 0.0f, Out.MaxRiverLength);
	Out.MaxHalfWidthVoxels = FMath::Max(Out.MaxHalfWidthVoxels, Out.HalfWidthVoxels);
	// The LOD window's slab allows a level a chunk and a half over the ground of its column.
	Out.MaxLakeDepth = FMath::Clamp(Out.MaxLakeDepth, 100.0f, static_cast<float>(1.25 * Ground.ChunkWorldSize));
	// A lake no longer than half the longest river's length, corner to corner: a gather over a region then finds
	// every lake that reaches it from the springs within twice that length.
	const double CellSize = Out.CellVoxels * FMath::Max(Ground.VoxelSize, 1.0);
	Out.MaxLakeSpanCells = FMath::Clamp(Out.MaxLakeSpanCells, 8, FMath::Max(8, FMath::FloorToInt32(Out.MaxRiverLength / (2.0 * UE_DOUBLE_SQRT_2 * CellSize))));
	Out.MaxLakeCells = FMath::Clamp(Out.MaxLakeCells, 16, 65536);
	Out.TileCells = FMath::Clamp(Out.TileCells, 16, 512);
	return Out;
}

double FVoxelHydrology::GetDependencyDistance(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground)
{
	const double CellSize = Settings.CellVoxels * FMath::Max(Ground.VoxelSize, 1.0);
	return 2.0 * Settings.MaxRiverLength + 2.0 * CellSize;
}

void FVoxelHydrology::GetSquaresFor(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FVoxelConditioningRegion& Region,
	TArray<FIntPoint>& OutSquares)
{
	OutSquares.Reset();
	const double Distance = GetDependencyDistance(Settings, Ground);
	if (Ground.bRadial)
	{
		if (!Region.bCap)
		{
			return;
		}
		// A square's spring lies anywhere in it: every square whose centre is within the distance and the square's own
		// half width, corner to corner (a cube sphere's cell is no wider than its width at a face's middle).
		const FVoxelHydrologyGrid Grid(Ground, Settings);
		const double Radius = FMath::Max(Ground.PlanetRadius, 1.0);
		const double HalfSquare = UE_DOUBLE_INV_SQRT_2 * Settings.SpringSpacingCells * Grid.GetCellSize();
		Grid.GetSquares().GatherCentresWithinAngle(Region.Direction, Region.AngularRadius + (Distance + 1.1 * HalfSquare) / Radius, OutSquares);
		return;
	}
	if (Region.bCap || Region.bEverywhere || !Region.Box.bIsValid)
	{
		return;
	}
	const double CellSize = Settings.CellVoxels * FMath::Max(Ground.VoxelSize, 1.0);
	const double Square = Settings.SpringSpacingCells * CellSize;
	// A square's spring lies anywhere in it: every square that comes within the distance.
	const FIntRect Rect(
		FMath::FloorToInt32((Region.Box.Min.X - Distance) / Square), FMath::FloorToInt32((Region.Box.Min.Y - Distance) / Square),
		FMath::FloorToInt32((Region.Box.Max.X + Distance) / Square) + 1, FMath::FloorToInt32((Region.Box.Max.Y + Distance) / Square) + 1);
	OutSquares.Reserve(Rect.Width() * Rect.Height());
	for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
	{
		for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
		{
			OutSquares.Add(FIntPoint(X, Y));
		}
	}
}

bool FVoxelHydrology::MeetsRegion(const FVoxelWaterBody& Body, const FVoxelConditioningRegion& Region, const FVoxelHydrologyGround& Ground)
{
	return Region.bCap ? Body.MeetsCap(Region.Direction, Region.AngularRadius, Ground.PlanetRadius) : Body.MeetsRegion(Region.Box);
}

bool FVoxelHydrology::MeetsRegion(const FVoxelConditioningLine& Bed, const FVoxelConditioningRegion& Region, const FVoxelHydrologyGround& Ground)
{
	return Region.bCap ? Bed.MeetsCap(Region.Direction, Region.AngularRadius, Ground.PlanetRadius) : Bed.MeetsRegion(Region.Box);
}

double FVoxelHydrology::GetBlockBedGrade()
{
	// Adjacent columns, diagonals included, are up to a voxel times root two apart along a line: a grade under one over
	// root two keeps the block tops to a block a column (the engine's limit, FVoxelConditioningLine::GetWarnings).
	return FVoxelConditioningLineShape::BoundMargin * UE_DOUBLE_INV_SQRT_2;
}

double FVoxelHydrology::EdgeOverGround(double SurfaceLevel, double GroundAtEdge, double OtherWaterLevelAtEdge)
{
	// What holds the water at the edge is the bank or other water standing there, whichever is higher.
	return FMath::Max(0.0, SurfaceLevel - FMath::Max(GroundAtEdge, OtherWaterLevelAtEdge));
}

uint32 FVoxelHydrology::MakeReachId(int32 Seed, const FIntPoint& StartCell)
{
	const uint32 Id = VoxelHash::Lattice(static_cast<uint32>(StartCell.X), static_cast<uint32>(StartCell.Y), 0x52495645u, Seed);
	return Id != FVoxelWaterBody::SeaId ? Id : 1u;
}

uint32 FVoxelHydrology::MakeLakeId(int32 Seed, const FIntPoint& LowestCell, int32 NumCells)
{
	const uint32 Id = VoxelHash::Lattice(static_cast<uint32>(LowestCell.X), static_cast<uint32>(LowestCell.Y), 0x4C414B45u + static_cast<uint32>(NumCells) * 0x9E3779B9u, Seed);
	return Id != FVoxelWaterBody::SeaId ? Id : 1u;
}

int64 FVoxelHydrology::MakeBedLineId(const FIntPoint& StartCell, bool bAtlas)
{
	// 21 bits a coordinate (cells to a million either way of the origin; a planet's atlas coordinate counts up from 0,
	// to two million: six faces of a 1,000 km planet's cells), counted up from -2^60: over every road's and trail's
	// (under -2^61) and under every hand-placed line's of order -2^27 or more.
	const int32 Offset = bAtlas ? 0 : (1 << 20);
	const auto Bits = [Offset](int32 Coordinate) { return static_cast<int64>((Coordinate + Offset) & 0x1FFFFF); };
	return -(static_cast<int64>(1) << 60) + ((Bits(StartCell.X) << 21) | Bits(StartCell.Y));
}

// ==================== Springs ====================

bool FVoxelHydrology::GetSpring(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Square, FIntPoint& OutCell)
{
	const FVoxelHydrologyGround& Ground = Heights.GetGround();
	const int32 Spacing = FMath::Max(Settings.SpringSpacingCells, 1);
	const uint32 X = static_cast<uint32>(Square.X);
	const uint32 Y = static_cast<uint32>(Square.Y);
	const int32 OffsetX = FMath::Min(Spacing - 1, FMath::FloorToInt32(VoxelHash::Unit(VoxelHash::Lattice(X, Y, 0x53505258u, Ground.Seed)) * Spacing));
	const int32 OffsetY = FMath::Min(Spacing - 1, FMath::FloorToInt32(VoxelHash::Unit(VoxelHash::Lattice(X, Y, 0x53505259u, Ground.Seed)) * Spacing));
	// A square's cells lie on one face of a planet, so the offset stays on it.
	const FIntPoint Origin = Heights.GetGrid().GetSquareOrigin(Square);
	OutCell = FIntPoint(Origin.X + OffsetX, Origin.Y + OffsetY);
	if (!Ground.bSea)
	{
		return true;
	}
	return Heights.At(OutCell) >= Ground.SeaLevel + Settings.MinSpringHeight;
}

namespace VoxelHydrologyPrivate
{
	/**
	 * The grid a lake's water is worked out on: finer than the generator's, in world XY on a heightmap world (a block
	 * world: its block columns) and on a planet in the plane tangent to the datum sphere at the lake's lowest cell,
	 * the plane a planet lake's footprint lies in (FVoxelWaterLake::MakeOnSphere).
	 */
	struct FLakeFineGrid
	{
		bool bRadial = false;

		/** A fine cell's width */
		double Fine = 200.0;

		/** A heightmap world: where the fine cell (0, 0) is (a block world's columns are counted from the world's origin) */
		FVector2D Offset = FVector2D::ZeroVector;

		/** A planet: the lake's centre, the tangent plane's two axes and the datum radius */
		FVector Centre = FVector::UpVector;
		FVector AxisX = FVector::ForwardVector;
		FVector AxisY = FVector::RightVector;
		double Radius = 1.0;

		/** @return A fine cell's point on the grid's plane (world units): its middle, or on a block world its column's lower corner */
		FVector2D PointOf(const FIntPoint& FineCell) const
		{
			return FVector2D(Offset.X + FineCell.X * Fine, Offset.Y + FineCell.Y * Fine);
		}

		/** @return The place a point of the grid's plane stands for: the column, or the direction whose datum point lies over it */
		FVector PlaceOf(const FVector2D& Point) const
		{
			if (!bRadial)
			{
				return FVector(Point.X, Point.Y, 0.0);
			}
			const double U = FMath::Clamp(Point.X / Radius, -1.0, 1.0);
			const double V = FMath::Clamp(Point.Y / Radius, -1.0, 1.0);
			return AxisX * U + AxisY * V + Centre * FMath::Sqrt(FMath::Max(0.0, 1.0 - U * U - V * V));
		}
	};

#if VOXEL_HYDROLOGY_LAKE_COST
	/** The time from one mark to the next, added to a phase's counter (FVoxelHydrologyLakeCost) */
	struct FLakePhaseClock
	{
		uint64 Mark = FPlatformTime::Cycles64();

		void Lap(double& Into)
		{
			const uint64 Now = FPlatformTime::Cycles64();
			Into += FPlatformTime::ToSeconds64(Now - Mark);
			Mark = Now;
		}
	};
#define VOXEL_LAKE_PHASE(Field) PhaseClock.Lap(Cost.Field)
#else
#define VOXEL_LAKE_PHASE(Field)
#endif

	/** @return Whether a lake's fine flood runs on the dense grid with its reads shared (a heightmap world's; G318) */
	bool UsesFineGrid(const FVoxelHydrologyHeights& Heights)
	{
		const int32 Value = Heights.GetLakeFineGrid() >= 0 ? Heights.GetLakeFineGrid() : CVarHydrologyLakeFineGrid.GetValueOnAnyThread();
		return Value != 0 && !Heights.GetGround().bRadial;
	}

	/**
	 * MakeLakeBody's fine flood on a heightmap world, smooth or in blocks (G318; voxel.Water.Hydrology.LakeFineGrid): the
	 * same descent, flood, footprint, edge and shape, read in the same order, so the same body field for field. What
	 * differs is where the cells are kept and how often the ground is read:
	 *  - The lake's fine cells (their heights, whether the flood has seen them, whether they are the footprint's) are kept
	 *    in arrays over the box of the hollow's surroundings, two cells more each way (every cell the flood and the edge
	 *    read lies in it: the flood takes cells of the surroundings and looks one cell further, the footprint is a cell
	 *    round the cells it took, the edge one more), not in hash maps and sets: on VoxelDemo's start the hashing was 1.3 s
	 *    of the floods' 2.6 s and the footprint's set 0.6 s more, over 2.3 million cells. The surroundings are a bit array
	 *    of the generator's cells over the hollow's box and a cell round it. A cell out of the box (none is expected) is
	 *    kept in a map, as before.
	 *  - A place the lake has read the ground at is not read again. The shore's ground (FVoxelWaterLake::WithGround) is
	 *    read at the footprint's cells' centres, which are the flood's cells, and at their corners, of which the edge's are
	 *    the edge's reads: on VoxelDemo's start 2.9 million shore reads, half of them places read before. A height is
	 *    taken again only for a place whose coordinates are the same bits as the place read (the flood's cell's point, or
	 *    the edge's point itself), so it is the same value the ground gives there; any other place is read.
	 * Memory: a box cell holds 9 bytes (its height and its flags) for the lake's while; the box is the hollow's box in
	 * the generator's cells and two more each way, times the fine cells across a generator's cell, plus five, squared
	 * (VoxelDemo's start: 12,900 cells a lake on average, 116 KB; the largest of a played world's 3,138 lakes 249,000,
	 * 2.2 MB, where the hash maps held about 45 bytes for each cell looked at). Nothing is kept after the lake.
	 */
	void MakeFineBody(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, FVoxelHydrologyLake& Lake, double Margin, double MinDepth)
	{
		const FVoxelHydrologyGround& Ground = Heights.GetGround();
		const double Voxel = FMath::Max(Ground.VoxelSize, 1.0);
		const bool bBlocks = Ground.bBlocks;
		check(!Ground.bRadial);
		const auto LayerTopUnder = [&Ground, Voxel](double Height)
		{
			return Ground.BlockOrigin.Z + FMath::FloorToDouble((Height - Ground.BlockOrigin.Z) / Voxel) * Voxel;
		};
		FVoxelHydrologyLakeCost& Cost = Heights.GetLakeCost();
#if VOXEL_HYDROLOGY_LAKE_COST
		FLakePhaseClock PhaseClock;
#endif

		const int32 FineVoxels = (!bBlocks && Settings.CellVoxels >= 4 && Settings.CellVoxels % 2 == 0) ? 2 : 1;
		const int32 PerCell = Settings.CellVoxels / FineVoxels;
		FLakeFineGrid FineGrid;
		FineGrid.bRadial = false;
		FineGrid.Fine = FineVoxels * Voxel;
		const double Fine = FineGrid.Fine;
		if (bBlocks)
		{
			FineGrid.Offset = FVector2D(FMath::Fmod(Ground.BlockOrigin.X, Voxel), FMath::Fmod(Ground.BlockOrigin.Y, Voxel));
		}

		// The surroundings: the hollow's cells and their neighbours, on the generator's grid, as bits over their box.
		FIntPoint CellMin(TNumericLimits<int32>::Max(), TNumericLimits<int32>::Max());
		FIntPoint CellMax(TNumericLimits<int32>::Lowest(), TNumericLimits<int32>::Lowest());
		for (const FIntPoint& Cell : Lake.Cells)
		{
			CellMin = FIntPoint(FMath::Min(CellMin.X, Cell.X), FMath::Min(CellMin.Y, Cell.Y));
			CellMax = FIntPoint(FMath::Max(CellMax.X, Cell.X), FMath::Max(CellMax.Y, Cell.Y));
		}
		const FIntPoint DomainMin = CellMin - FIntPoint(1, 1);
		const FIntPoint DomainSize = CellMax - CellMin + FIntPoint(3, 3);
		TBitArray<> Domain(false, DomainSize.X * DomainSize.Y);
		for (const FIntPoint& Cell : Lake.Cells)
		{
			for (int32 Y = -1; Y <= 1; ++Y)
			{
				for (int32 X = -1; X <= 1; ++X)
				{
					Domain[(Cell.Y + Y - DomainMin.Y) * DomainSize.X + (Cell.X + X - DomainMin.X)] = true;
				}
			}
		}
		const auto InDomain = [&Domain, DomainMin, DomainSize, PerCell](const FIntPoint& FineCell)
		{
			const int32 X = FMath::RoundToInt32(static_cast<double>(FineCell.X) / PerCell) - DomainMin.X;
			const int32 Y = FMath::RoundToInt32(static_cast<double>(FineCell.Y) / PerCell) - DomainMin.Y;
			return X >= 0 && Y >= 0 && X < DomainSize.X && Y < DomainSize.Y && Domain[Y * DomainSize.X + X];
		};

		// The box of fine cells: the surroundings' fine cells (a generator's cell holds those within half its width of its
		// place) and two more each way.
		constexpr uint8 Read = 1, Seen = 2, Foot = 4;
		const FIntPoint BoxMin(DomainMin.X * PerCell - PerCell - 2, DomainMin.Y * PerCell - PerCell - 2);
		const FIntPoint BoxSize((DomainSize.X + 1) * PerCell + 5, (DomainSize.Y + 1) * PerCell + 5);
#if VOXEL_HYDROLOGY_LAKE_COST
		Cost.BoxCells += static_cast<int64>(BoxSize.X) * BoxSize.Y;
		Cost.LargestBox = FMath::Max(Cost.LargestBox, static_cast<int64>(BoxSize.X) * BoxSize.Y);
#endif
		TArray<double> BoxHeights;
		BoxHeights.SetNumUninitialized(BoxSize.X * BoxSize.Y);
		TArray<uint8> BoxFlags;
		BoxFlags.SetNumZeroed(BoxSize.X * BoxSize.Y);
		TMap<FIntPoint, double> OutHeights;
		TMap<FIntPoint, uint8> OutFlags;
		const auto BoxIndex = [BoxMin, BoxSize](const FIntPoint& FineCell)
		{
			const int32 X = FineCell.X - BoxMin.X;
			const int32 Y = FineCell.Y - BoxMin.Y;
			return (X >= 0 && Y >= 0 && X < BoxSize.X && Y < BoxSize.Y) ? Y * BoxSize.X + X : INDEX_NONE;
		};
		const auto FlagsOf = [&](const FIntPoint& FineCell) -> uint8&
		{
			const int32 Index = BoxIndex(FineCell);
			return Index != INDEX_NONE ? BoxFlags[Index] : OutFlags.FindOrAdd(FineCell);
		};
		int64 NumCells = 0;
		const auto HeightAt = [&](const FIntPoint& FineCell)
		{
#if VOXEL_HYDROLOGY_LAKE_COST
			++Cost.FineLookups;
#endif
			const int32 Index = BoxIndex(FineCell);
			uint8& Flags = Index != INDEX_NONE ? BoxFlags[Index] : OutFlags.FindOrAdd(FineCell);
			if (Flags & Read)
			{
				return Index != INDEX_NONE ? BoxHeights[Index] : OutHeights.FindChecked(FineCell);
			}
#if VOXEL_HYDROLOGY_LAKE_COST
			const uint64 ReadStart = FPlatformTime::Cycles64();
#endif
			const double Height = Ground.StandingHeightAt(FineGrid.PlaceOf(FineGrid.PointOf(FineCell)));
#if VOXEL_HYDROLOGY_LAKE_COST
			Cost.FineReadSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - ReadStart);
			++Cost.FineReads;
			if (Cost.FineCellsOut)
			{
				Cost.FineCellsOut->Add(FineCell);
			}
#endif
			Flags |= Read;
			++NumCells;
			if (Index != INDEX_NONE)
			{
				BoxHeights[Index] = Height;
			}
			else
			{
				OutHeights.Add(FineCell, Height);
			}
			return Height;
		};
#if VOXEL_HYDROLOGY_LAKE_COST
		ON_SCOPE_EXIT
		{
			Cost.FineCells += NumCells;
			Cost.CellsOutOfBox += OutFlags.Num();
		};
#endif
		VOXEL_LAKE_PHASE(DomainSeconds);

		// Down from the hollow's lowest cell to the pit under it.
		FIntPoint Start(Lake.LowestCell.X * PerCell, Lake.LowestCell.Y * PerCell);
		for (int32 Guard = 4 * PerCell * (Lake.Cells.Num() + 8); Guard > 0; --Guard)
		{
			const double Here = HeightAt(Start);
			double BestFall = 0.0;
			FIntPoint Best = Start;
			for (int32 D = 0; D < 8; ++D)
			{
				const FIntPoint Neighbour(Start.X + DX[D], Start.Y + DY[D]);
				const double Fall = (Here - HeightAt(Neighbour)) / (D < 4 ? 1.0 : UE_DOUBLE_SQRT_2);
				if (Fall > BestFall && InDomain(Neighbour))
				{
					BestFall = Fall;
					Best = Neighbour;
				}
			}
			if (Best == Start)
			{
				break;
			}
			Start = Best;
		}

		TArray<FFloodEntry> Heap;
		TArray<FFloodEntry> Taken;
		Heap.HeapPush(FFloodEntry{ HeightAt(Start), Start });
		FlagsOf(Start) |= Seen;
		double Level = HeightAt(Start);
		double Lowest = Level;
		double LowestBeyond = Level;
		int32 BeyondStart = INDEX_NONE;
		int32 NumHollow = 0;
		double Rim = Level;
		bool bDepthCapped = false;
		bool bDone = false;
		while (Heap.Num() > 0)
		{
			FFloodEntry Entry;
			Heap.HeapPop(Entry, EAllowShrinking::No);
			if (!InDomain(Entry.Cell))
			{
				Rim = FMath::Max(Level, Entry.Height);
				NumHollow = (Entry.Height < Level && BeyondStart != INDEX_NONE) ? BeyondStart : Taken.Num();
				bDone = true;
				break;
			}
			if (Entry.Height > Level)
			{
				if (BeyondStart != INDEX_NONE)
				{
					Lowest = FMath::Min(Lowest, LowestBeyond);
					BeyondStart = INDEX_NONE;
				}
				if (Entry.Height - Lowest > Settings.MaxLakeDepth)
				{
					Rim = Lowest + Settings.MaxLakeDepth;
					NumHollow = Taken.Num();
					bDepthCapped = true;
					bDone = true;
					break;
				}
				Level = Entry.Height;
			}
			else if (Entry.Height < Level)
			{
				if (BeyondStart == INDEX_NONE)
				{
					BeyondStart = Taken.Num();
					LowestBeyond = Entry.Height;
				}
				LowestBeyond = FMath::Min(LowestBeyond, Entry.Height);
			}
			Taken.Add(Entry);
			for (int32 D = 0; D < 8; ++D)
			{
				const FIntPoint Neighbour(Entry.Cell.X + DX[D], Entry.Cell.Y + DY[D]);
				uint8& Flags = FlagsOf(Neighbour);
				if (!(Flags & Seen))
				{
					Flags |= Seen;
					Heap.HeapPush(FFloodEntry{ HeightAt(Neighbour), Neighbour });
				}
			}
		}
#if VOXEL_HYDROLOGY_LAKE_COST
		Cost.FineTaken += Taken.Num();
#endif
		VOXEL_LAKE_PHASE(FineFloodSeconds);
		if (!bDone)
		{
			return;
		}
		const double RimCap = bBlocks ? LayerTopUnder(Lake.RimLevel) + Voxel : Lake.RimLevel;
		if (Rim > RimCap)
		{
			Rim = RimCap;
			bDepthCapped = Lake.Closed == 1;
			for (int32 Index = 0; Index < NumHollow; ++Index)
			{
				if (Taken[Index].Height > Rim)
				{
					NumHollow = Index;
					break;
				}
			}
		}

		// The water: the cells taken under the level, and a cell round each (the footprint, a flag of the box's cells).
		const double FirstLevel = bBlocks ? LayerTopUnder(Rim) : (bDepthCapped ? Rim : Rim - Margin);
		int32 NumFoot = 0;
		FIntPoint FootMin(TNumericLimits<int32>::Max(), TNumericLimits<int32>::Max());
		FIntPoint FootMax(TNumericLimits<int32>::Lowest(), TNumericLimits<int32>::Lowest());
		const auto AddFoot = [&](const FIntPoint& Cell)
		{
			uint8& Flags = FlagsOf(Cell);
			NumFoot += (Flags & Foot) ? 0 : 1;
			Flags |= Foot;
			FootMin = FIntPoint(FMath::Min(FootMin.X, Cell.X), FMath::Min(FootMin.Y, Cell.Y));
			FootMax = FIntPoint(FMath::Max(FootMax.X, Cell.X), FMath::Max(FootMax.Y, Cell.Y));
		};
		const auto IsFoot = [&](const FIntPoint& Cell)
		{
			const int32 Index = BoxIndex(Cell);
			if (Index != INDEX_NONE)
			{
				return (BoxFlags[Index] & Foot) != 0;
			}
			const uint8* Flags = OutFlags.Find(Cell);
			return Flags && (*Flags & Foot) != 0;
		};
		double LowestWet = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index < NumHollow; ++Index)
		{
			const FFloodEntry& Entry = Taken[Index];
			if (Entry.Height >= FirstLevel)
			{
				continue;
			}
			LowestWet = FMath::Min(LowestWet, Entry.Height);
			AddFoot(Entry.Cell);
			for (int32 D = 0; D < 8; ++D)
			{
				AddFoot(FIntPoint(Entry.Cell.X + DX[D], Entry.Cell.Y + DY[D]));
			}
		}
		if (NumFoot == 0)
		{
			Lake.Depth = 0.0;
			Lake.Area = 0.0;
			return;
		}
		VOXEL_LAKE_PHASE(FootprintSeconds);

		// The ground at a place of the edge or of the shore, read once: a flood's cell's point gives the flood's height
		// (off a block world the flood's height is the ground's there), any other place is kept by its coordinates' bits.
		TMap<TPair<uint64, uint64>, double> PlaceHeights;
		const auto GroundAt = [&](const FVector2D& Point, double& OutReadSeconds, int64& OutReads)
		{
			check(!bBlocks);
#if !VOXEL_HYDROLOGY_LAKE_COST
			(void)OutReadSeconds;
			(void)OutReads;
#endif
			const FIntPoint Cell(FMath::RoundToInt32((Point.X - FineGrid.Offset.X) / Fine), FMath::RoundToInt32((Point.Y - FineGrid.Offset.Y) / Fine));
			const FVector2D CellPoint = FineGrid.PointOf(Cell);
			if (FMemory::Memcmp(&CellPoint, &Point, sizeof(FVector2D)) == 0)
			{
				const int32 Index = BoxIndex(Cell);
				if (Index != INDEX_NONE && (BoxFlags[Index] & Read))
				{
#if VOXEL_HYDROLOGY_LAKE_COST
					++Cost.ReadsShared;
#endif
					return BoxHeights[Index];
				}
			}
			TPair<uint64, uint64> Key;
			FMemory::Memcpy(&Key.Key, &Point.X, sizeof(uint64));
			FMemory::Memcpy(&Key.Value, &Point.Y, sizeof(uint64));
			if (const double* Found = PlaceHeights.Find(Key))
			{
#if VOXEL_HYDROLOGY_LAKE_COST
				++Cost.ReadsShared;
#endif
				return *Found;
			}
#if VOXEL_HYDROLOGY_LAKE_COST
			const uint64 ReadStart = FPlatformTime::Cycles64();
#endif
			const double Height = Ground.HeightAt(FineGrid.PlaceOf(Point));
#if VOXEL_HYDROLOGY_LAKE_COST
			OutReadSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - ReadStart);
			++OutReads;
#endif
			PlaceHeights.Add(Key, Height);
			return Height;
		};

		// The edge, as MakeLakeBody reads it; its cells taken row by row (the lowest is the same in any order).
		double LowestEdge = TNumericLimits<double>::Max();
		const auto EdgeOf = [&](const FIntPoint& Cell)
		{
			for (int32 D = 0; D < 4; ++D)
			{
				const FIntPoint Beside(Cell.X + DX[D], Cell.Y + DY[D]);
				if (IsFoot(Beside))
				{
					continue;
				}
				if (bBlocks)
				{
					LowestEdge = FMath::Min(LowestEdge, HeightAt(Beside));
					continue;
				}
				const FVector2D Centre = FineGrid.PointOf(Cell);
				const FVector2D Out(DX[D], DY[D]);
				const FVector2D Along(-Out.Y, Out.X);
				const FVector2D From = Centre + Out * (0.5 * Fine) - Along * (0.5 * Fine);
				for (int32 Step = 0; Step <= FineVoxels; ++Step)
				{
					const FVector2D Point = From + Along * (Fine * Step / FineVoxels);
					LowestEdge = FMath::Min(LowestEdge, GroundAt(Point, Cost.EdgeReadSeconds, Cost.EdgeReads));
				}
			}
		};
		for (int32 Y = FootMin.Y; Y <= FootMax.Y; ++Y)
		{
			for (int32 X = FootMin.X; X <= FootMax.X; ++X)
			{
				const FIntPoint Cell(X, Y);
				const int32 Index = BoxIndex(Cell);
				if (Index != INDEX_NONE && (BoxFlags[Index] & Foot))
				{
					EdgeOf(Cell);
				}
			}
		}
		for (const TPair<FIntPoint, uint8>& Entry : OutFlags)
		{
			if (Entry.Value & Foot)
			{
				EdgeOf(Entry.Key);
			}
		}
		VOXEL_LAKE_PHASE(EdgeSeconds);
		Lake.WaterLevel = FMath::Min(FirstLevel, bBlocks ? LowestEdge : LowestEdge - Margin);
		Lake.LoweredForEdge = FirstLevel - Lake.WaterLevel;
		Lake.NumWetCells = 0;
		for (int32 Index = 0; Index < NumHollow; ++Index)
		{
			Lake.NumWetCells += Taken[Index].Height < Lake.WaterLevel ? 1 : 0;
		}
		Lake.Area = Lake.NumWetCells * Fine * Fine;
		Lake.Depth = FMath::Max(Lake.WaterLevel - LowestWet, 0.0);
		if (Lake.Depth < MinDepth || Lake.Area < Settings.MinLakeArea)
		{
			return;
		}

		const double BodyLevel = (bBlocks ? Lake.WaterLevel - 0.1 * Voxel : Lake.WaterLevel) + Ground.GetLevelBase();
		const uint32 BodyId = FVoxelHydrology::MakeLakeId(Ground.Seed, Lake.LowestCell, Lake.Cells.Num());
		const FIntPoint Size(FootMax.X - FootMin.X + 1, FootMax.Y - FootMin.Y + 1);
		TBitArray<> Bits(false, Size.X * Size.Y);
		for (int32 Y = FootMin.Y; Y <= FootMax.Y; ++Y)
		{
			for (int32 X = FootMin.X; X <= FootMax.X; ++X)
			{
				if (IsFoot(FIntPoint(X, Y)))
				{
					Bits[(Y - FootMin.Y) * Size.X + (X - FootMin.X)] = true;
				}
			}
		}
		const double Lead = bBlocks ? 0.0 : 0.5;
		const FVector2D Origin(FineGrid.Offset.X + (FootMin.X - Lead) * Fine, FineGrid.Offset.Y + (FootMin.Y - Lead) * Fine);
		TSharedPtr<const FVoxelWaterLake> Shape = FVoxelWaterLake::Make(Origin, Fine, Size, MoveTemp(Bits));
		if (!bBlocks)
		{
			// The shore's ground, as MakeLakeBody reads it (the ground's height there, the level's base more), from the
			// places already read where the place is the same.
			const double LevelBase = Ground.GetLevelBase();
			Shape = FVoxelWaterLake::WithGround(*Shape, [&](const FVector& Place)
			{
				return GroundAt(FVector2D(Place.X, Place.Y), Cost.ShoreReadSeconds, Cost.ShoreReads) + LevelBase;
			});
		}
		Lake.Body = FVoxelWaterBody::MakeLake(BodyId, BodyLevel, Shape.ToSharedRef(), Ground.GetFrame(), Lake.Depth + Ground.ChunkWorldSize, Settings.LakeMinCaveDepth);
		Lake.bKept = true;
		VOXEL_LAKE_PHASE(ShapeSeconds);
	}


	/**
	 * The water of a lake whose hollow the flood on the generator's grid found: its level, its footprint and its
	 * record, from a second flood on a finer grid (two voxels a cell) inside the hollow and one cell around it.
	 *
	 * The generator's cell is too coarse for a rim: the lowest ground of a pass lies between its cells, and a
	 * footprint of such cells reaches over a narrow rim onto the low ground beyond, where water would stand at the
	 * lake's level. The fine flood starts at the pit under the hollow's lowest cell and takes the lowest cell first
	 * until it leaves the hollow's surroundings: the level it had climbed to then is the lowest ground every way out
	 * crosses, the rim, and the cells it took under that level are the water. The footprint is those cells and one
	 * fine cell around them; the level is a margin under the rim, and under every ground on the footprint's edge, read
	 * a voxel apart.
	 *
	 * On a planet the fine grid lies in the plane tangent at the hollow's lowest cell, and a fine cell belongs to the
	 * generator's cell its place lies in. On a block world a fine cell is a block column and its ground the top of the
	 * column's topmost block: the rim holds at its own height, the water's top is a block layer's (the lowest block top
	 * on the way out, and no higher than the lowest column beside the footprint), and the body's level lies a tenth of
	 * a voxel under it, inside the layer whose blocks are the water's top ones.
	 */
	void MakeLakeBody(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, FVoxelHydrologyLake& Lake)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_MakeLakeBody);
		const FVoxelHydrologyGround& Ground = Heights.GetGround();
		const FVoxelHydrologyGrid& Grid = Heights.GetGrid();
		const double CellSize = Heights.GetCellSize();
		const double Voxel = FMath::Max(Ground.VoxelSize, 1.0);
		const bool bBlocks = Ground.bBlocks;
		const bool bRadial = Ground.bRadial;
		const double Margin = Settings.LakeLevelMarginVoxels * Voxel;
		const double MinDepth = Settings.MinLakeDepthVoxels * Voxel;
		// The top of the block layer a height lies in or on, from below: a block world's levels are layer tops.
		const auto LayerTopUnder = [&Ground, Voxel](double Height)
		{
			return Ground.BlockOrigin.Z + FMath::FloorToDouble((Height - Ground.BlockOrigin.Z) / Voxel) * Voxel;
		};
		FVoxelHydrologyLakeCost& Cost = Heights.GetLakeCost();
#if VOXEL_HYDROLOGY_LAKE_COST
		const uint64 BodyStart = FPlatformTime::Cycles64();
		bool bFineRan = false;
		ON_SCOPE_EXIT
		{
			const double Seconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - BodyStart);
			Cost.BodySeconds += Seconds;
			Cost.SlowestBodySeconds = FMath::Max(Cost.SlowestBodySeconds, Seconds);
			Cost.KeptLakes += Lake.bKept ? 1 : 0;
			Cost.DroppedBodySeconds += (bFineRan && !Lake.bKept) ? Seconds : 0.0;
		};
#endif

		// What the hollow could hold at most, on the generator's grid: too little, and the fine flood is not run.
		Lake.WaterLevel = Lake.Closed == 1 ? Lake.RimLevel : Lake.RimLevel - Margin;
		Lake.Depth = FMath::Max(Lake.RimLevel - Lake.LowestGround, 0.0);
		Lake.Area = Lake.Cells.Num() * CellSize * CellSize;
		if (Lake.Depth < 0.5 * MinDepth || Lake.Area < 0.5 * Settings.MinLakeArea)
		{
			return;
		}
#if VOXEL_HYDROLOGY_LAKE_COST
		bFineRan = true;
		++Cost.FineFloods;
#endif
		// On a heightmap world the fine flood keeps its cells in arrays and reads each place once (G318): the same body.
		if (UsesFineGrid(Heights))
		{
			MakeFineBody(Settings, Heights, Lake, Margin, MinDepth);
			return;
		}
#if VOXEL_HYDROLOGY_LAKE_COST
		FLakePhaseClock PhaseClock;
#endif

		// The fine grid: two voxels a cell where the generator's cell is a whole number of them; a block world's columns.
		const int32 FineVoxels = (!bBlocks && Settings.CellVoxels >= 4 && Settings.CellVoxels % 2 == 0) ? 2 : 1;
		const int32 PerCell = Settings.CellVoxels / FineVoxels;
		FLakeFineGrid FineGrid;
		FineGrid.bRadial = bRadial;
		FineGrid.Fine = FineVoxels * Voxel;
		const double Fine = FineGrid.Fine;
		if (bRadial)
		{
			// The plane and the axes a planet lake's footprint is read in: an empty footprint at the centre gives them.
			FineGrid.Radius = FMath::Max(Ground.PlanetRadius, 1.0);
			FVoxelWaterLake::MakeOnSphere(Heights.PlaceOf(Lake.LowestCell), FineGrid.Radius, Fine, FIntPoint::ZeroValue, TBitArray<>())
				->GetTangentFrame(FineGrid.AxisX, FineGrid.AxisY, FineGrid.Centre);
		}
		else if (bBlocks)
		{
			// The columns are counted from the world's origin: the fine cell (0, 0) is the column at or after world 0.
			FineGrid.Offset = FVector2D(FMath::Fmod(Ground.BlockOrigin.X, Voxel), FMath::Fmod(Ground.BlockOrigin.Y, Voxel));
		}
		TSet<FIntPoint> Domain;
		Domain.Reserve(Lake.Cells.Num() * 2);
		for (const FIntPoint& Cell : Lake.Cells)
		{
			Domain.Add(Cell);
			for (int32 D = 0; D < 8; ++D)
			{
				FIntPoint Neighbour;
				if (Grid.GetNeighbour(Cell, D, Neighbour))
				{
					Domain.Add(Neighbour);
				}
			}
		}
		const auto InDomain = [&Domain, &Grid, &FineGrid, PerCell, bRadial](const FIntPoint& FineCell)
		{
			if (bRadial)
			{
				return Domain.Contains(Grid.CellAt(FineGrid.PlaceOf(FineGrid.PointOf(FineCell))));
			}
			return Domain.Contains(FIntPoint(FMath::RoundToInt32(static_cast<double>(FineCell.X) / PerCell), FMath::RoundToInt32(static_cast<double>(FineCell.Y) / PerCell)));
		};
		TMap<FIntPoint, double> FineHeights;
		const auto HeightAt = [&FineHeights, &Ground, &FineGrid, &Cost](const FIntPoint& FineCell)
		{
#if VOXEL_HYDROLOGY_LAKE_COST
			++Cost.FineLookups;
#endif
			if (const double* Found = FineHeights.Find(FineCell))
			{
				return *Found;
			}
#if VOXEL_HYDROLOGY_LAKE_COST
			const uint64 ReadStart = FPlatformTime::Cycles64();
#endif
			const double Height = Ground.StandingHeightAt(FineGrid.PlaceOf(FineGrid.PointOf(FineCell)));
#if VOXEL_HYDROLOGY_LAKE_COST
			Cost.FineReadSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - ReadStart);
			++Cost.FineReads;
			if (Cost.FineCellsOut)
			{
				Cost.FineCellsOut->Add(FineCell);
			}
#endif
			FineHeights.Add(FineCell, Height);
			return Height;
		};
#if VOXEL_HYDROLOGY_LAKE_COST
		ON_SCOPE_EXIT { Cost.FineCells += FineHeights.Num(); };
#endif

		VOXEL_LAKE_PHASE(DomainSeconds);

		// Down from the hollow's lowest cell to the pit under it. A planet's fine grid is centred on that cell.
		FIntPoint Start = bRadial ? FIntPoint::ZeroValue : FIntPoint(Lake.LowestCell.X * PerCell, Lake.LowestCell.Y * PerCell);
		for (int32 Guard = 4 * PerCell * (Lake.Cells.Num() + 8); Guard > 0; --Guard)
		{
			const double Here = HeightAt(Start);
			double BestFall = 0.0;
			FIntPoint Best = Start;
			for (int32 D = 0; D < 8; ++D)
			{
				const FIntPoint Neighbour(Start.X + DX[D], Start.Y + DY[D]);
				const double Fall = (Here - HeightAt(Neighbour)) / (D < 4 ? 1.0 : UE_DOUBLE_SQRT_2);
				if (Fall > BestFall && InDomain(Neighbour))
				{
					BestFall = Fall;
					Best = Neighbour;
				}
			}
			if (Best == Start)
			{
				break;
			}
			Start = Best;
		}

		TArray<FFloodEntry> Heap;
		TArray<FFloodEntry> Taken;
		TSet<FIntPoint> Seen;
		Heap.HeapPush(FFloodEntry{ HeightAt(Start), Start });
		Seen.Add(Start);
		double Level = HeightAt(Start);
		double Lowest = Level;
		double LowestBeyond = Level;
		int32 BeyondStart = INDEX_NONE;
		int32 NumHollow = 0;
		double Rim = Level;
		bool bDepthCapped = false;
		bool bDone = false;
		while (Heap.Num() > 0)
		{
			FFloodEntry Entry;
			Heap.HeapPop(Entry, EAllowShrinking::No);
			if (!InDomain(Entry.Cell))
			{
				// Out of the hollow's surroundings: the level so far is the lowest ground every way out crosses, or this
				// cell's own when the flood had nowhere lower left to go.
				Rim = FMath::Max(Level, Entry.Height);
				NumHollow = (Entry.Height < Level && BeyondStart != INDEX_NONE) ? BeyondStart : Taken.Num();
				bDone = true;
				break;
			}
			if (Entry.Height > Level)
			{
				if (BeyondStart != INDEX_NONE)
				{
					Lowest = FMath::Min(Lowest, LowestBeyond);
					BeyondStart = INDEX_NONE;
				}
				if (Entry.Height - Lowest > Settings.MaxLakeDepth)
				{
					Rim = Lowest + Settings.MaxLakeDepth;
					NumHollow = Taken.Num();
					bDepthCapped = true;
					bDone = true;
					break;
				}
				Level = Entry.Height;
			}
			else if (Entry.Height < Level)
			{
				if (BeyondStart == INDEX_NONE)
				{
					BeyondStart = Taken.Num();
					LowestBeyond = Entry.Height;
				}
				LowestBeyond = FMath::Min(LowestBeyond, Entry.Height);
			}
			Taken.Add(Entry);
			for (int32 D = 0; D < 8; ++D)
			{
				const FIntPoint Neighbour(Entry.Cell.X + DX[D], Entry.Cell.Y + DY[D]);
				bool bAlready = false;
				Seen.Add(Neighbour, &bAlready);
				if (!bAlready)
				{
					Heap.HeapPush(FFloodEntry{ HeightAt(Neighbour), Neighbour });
				}
			}
		}
#if VOXEL_HYDROLOGY_LAKE_COST
		Cost.FineTaken += Taken.Num();
#endif
		VOXEL_LAKE_PHASE(FineFloodSeconds);
		if (!bDone)
		{
			return;
		}
		// Never over the rim the hollow was found with (on a block world, the top of the layer that rim lies in): the
		// cells the river's ways are laid over lie under that one. The water is then what the flood had taken when it
		// first climbed past it.
		const double RimCap = bBlocks ? LayerTopUnder(Lake.RimLevel) + Voxel : Lake.RimLevel;
		if (Rim > RimCap)
		{
			Rim = RimCap;
			bDepthCapped = Lake.Closed == 1;
			for (int32 Index = 0; Index < NumHollow; ++Index)
			{
				if (Taken[Index].Height > Rim)
				{
					NumHollow = Index;
					break;
				}
			}
		}

		// The water: the cells taken under the level. A cell beyond a saddle the flood did not climb back over is not
		// the lake's.
		const double FirstLevel = bBlocks ? LayerTopUnder(Rim) : (bDepthCapped ? Rim : Rim - Margin);
		TSet<FIntPoint> Footprint;
		FIntPoint FootMin(TNumericLimits<int32>::Max(), TNumericLimits<int32>::Max());
		FIntPoint FootMax(TNumericLimits<int32>::Lowest(), TNumericLimits<int32>::Lowest());
		const auto AddFoot = [&](const FIntPoint& Cell)
		{
			Footprint.Add(Cell);
			FootMin = FIntPoint(FMath::Min(FootMin.X, Cell.X), FMath::Min(FootMin.Y, Cell.Y));
			FootMax = FIntPoint(FMath::Max(FootMax.X, Cell.X), FMath::Max(FootMax.Y, Cell.Y));
		};
		double LowestWet = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index < NumHollow; ++Index)
		{
			const FFloodEntry& Entry = Taken[Index];
			if (Entry.Height >= FirstLevel)
			{
				continue;
			}
			LowestWet = FMath::Min(LowestWet, Entry.Height);
			AddFoot(Entry.Cell);
			for (int32 D = 0; D < 8; ++D)
			{
				AddFoot(FIntPoint(Entry.Cell.X + DX[D], Entry.Cell.Y + DY[D]));
			}
		}
		if (Footprint.Num() == 0)
		{
			Lake.Depth = 0.0;
			Lake.Area = 0.0;
			return;
		}
		VOXEL_LAKE_PHASE(FootprintSeconds);
		// The edge: each side of a footprint cell's square that no other footprint cell shares, read a voxel apart. A
		// cell's square is centred on its place. On a block world a cell is a column, and the edge the columns beside
		// the footprint: their block tops.
		double LowestEdge = TNumericLimits<double>::Max();
		for (const FIntPoint& Cell : Footprint)
		{
			for (int32 D = 0; D < 4; ++D)
			{
				const FIntPoint Beside(Cell.X + DX[D], Cell.Y + DY[D]);
				if (Footprint.Contains(Beside))
				{
					continue;
				}
				if (bBlocks)
				{
					LowestEdge = FMath::Min(LowestEdge, HeightAt(Beside));
					continue;
				}
				const FVector2D Centre = FineGrid.PointOf(Cell);
				const FVector2D Out(DX[D], DY[D]);
				const FVector2D Along(-Out.Y, Out.X);
				const FVector2D From = Centre + Out * (0.5 * Fine) - Along * (0.5 * Fine);
				for (int32 Step = 0; Step <= FineVoxels; ++Step)
				{
					const FVector2D Point = From + Along * (Fine * Step / FineVoxels);
#if VOXEL_HYDROLOGY_LAKE_COST
					const uint64 ReadStart = FPlatformTime::Cycles64();
#endif
					LowestEdge = FMath::Min(LowestEdge, Ground.HeightAt(FineGrid.PlaceOf(Point)));
#if VOXEL_HYDROLOGY_LAKE_COST
					Cost.EdgeReadSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - ReadStart);
					++Cost.EdgeReads;
#endif
				}
			}
		}
		VOXEL_LAKE_PHASE(EdgeSeconds);
		Lake.WaterLevel = FMath::Min(FirstLevel, bBlocks ? LowestEdge : LowestEdge - Margin);
		Lake.LoweredForEdge = FirstLevel - Lake.WaterLevel;
		Lake.NumWetCells = 0;
		for (int32 Index = 0; Index < NumHollow; ++Index)
		{
			Lake.NumWetCells += Taken[Index].Height < Lake.WaterLevel ? 1 : 0;
		}
		Lake.Area = Lake.NumWetCells * Fine * Fine;
		Lake.Depth = FMath::Max(Lake.WaterLevel - LowestWet, 0.0);
		if (Lake.Depth < MinDepth || Lake.Area < Settings.MinLakeArea)
		{
			return;
		}

		// The body's level: the water's height as a water level. A block world's lies inside the water's top layer.
		const double BodyLevel = (bBlocks ? Lake.WaterLevel - 0.1 * Voxel : Lake.WaterLevel) + Ground.GetLevelBase();
		const uint32 BodyId = FVoxelHydrology::MakeLakeId(Ground.Seed, Lake.LowestCell, Lake.Cells.Num());
		TSharedPtr<const FVoxelWaterLake> Shape;
		if (bRadial)
		{
			// A planet lake's grid is centred on its centre: as many cells each way as the footprint reaches furthest.
			const int32 Half = FMath::Max(FMath::Max(FMath::Abs(FootMin.X), FMath::Abs(FootMax.X)), FMath::Max(FMath::Abs(FootMin.Y), FMath::Abs(FootMax.Y)));
			const FIntPoint Size(2 * Half + 1, 2 * Half + 1);
			TBitArray<> Bits(false, Size.X * Size.Y);
			for (const FIntPoint& Cell : Footprint)
			{
				Bits[(Cell.Y + Half) * Size.X + (Cell.X + Half)] = true;
			}
			Shape = FVoxelWaterLake::MakeOnSphere(FineGrid.Centre, FineGrid.Radius, Fine, Size, MoveTemp(Bits));
		}
		else
		{
			const FIntPoint Size(FootMax.X - FootMin.X + 1, FootMax.Y - FootMin.Y + 1);
			TBitArray<> Bits(false, Size.X * Size.Y);
			for (const FIntPoint& Cell : Footprint)
			{
				Bits[(Cell.Y - FootMin.Y) * Size.X + (Cell.X - FootMin.X)] = true;
			}
			// A cell's square is centred on its place; a block world's cell is the column from its place on.
			const double Lead = bBlocks ? 0.0 : 0.5;
			const FVector2D Origin(FineGrid.Offset.X + (FootMin.X - Lead) * Fine, FineGrid.Offset.Y + (FootMin.Y - Lead) * Fine);
			Shape = FVoxelWaterLake::Make(Origin, Fine, Size, MoveTemp(Bits));
		}
		// The ground at the footprint's cells' corners and centres, for the drawn sheet to follow the shore and not the
		// cells' steps (G229). A block world's cells are its columns, whose squares are the shore already.
		if (!bBlocks)
		{
			const double LevelBase = Ground.GetLevelBase();
			Shape = FVoxelWaterLake::WithGround(*Shape, [&Ground, LevelBase, &Cost](const FVector& Place)
			{
#if VOXEL_HYDROLOGY_LAKE_COST
				const uint64 ReadStart = FPlatformTime::Cycles64();
				const double Height = Ground.HeightAt(Place) + LevelBase;
				Cost.ShoreReadSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - ReadStart);
				++Cost.ShoreReads;
				return Height;
#else
				return Ground.HeightAt(Place) + LevelBase;
#endif
			});
		}
		Lake.Body = FVoxelWaterBody::MakeLake(BodyId, BodyLevel, Shape.ToSharedRef(), Ground.GetFrame(), Lake.Depth + Ground.ChunkWorldSize, Settings.LakeMinCaveDepth);
		Lake.bKept = true;
		VOXEL_LAKE_PHASE(ShapeSeconds);
	}
#undef VOXEL_LAKE_PHASE
}

// ==================== A pit's lake ====================

/** One flood from a cell, as MakeLake describes; the lake's body is not made here. */
static TSharedRef<FVoxelHydrologyLake> FloodFromPit(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Pit)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_FloodFromPit);
	using namespace VoxelHydrologyPrivate;
#if VOXEL_HYDROLOGY_LAKE_COST
	FVoxelHydrologyLakeCost& Cost = Heights.GetLakeCost();
	const uint64 FloodStart = FPlatformTime::Cycles64();
	ON_SCOPE_EXIT
	{
		const double Seconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - FloodStart);
		Cost.FloodSeconds += Seconds;
		++Cost.Floods;
		Cost.LastFloodFrom = Pit;
		Cost.LastFloodSeconds = Seconds;
	};
#endif
	const FVoxelHydrologyGrid& Grid = Heights.GetGrid();
	const double DepthCap = Settings.MaxLakeDepth;
	const int32 MaxCells = Settings.MaxLakeCells;
	const int32 MaxSpan = Settings.MaxLakeSpanCells;

	TSharedRef<FVoxelHydrologyLake> Lake = MakeShared<FVoxelHydrologyLake>();
	Lake->Pit = Pit;

	TArray<FFloodEntry> Heap;
	TArray<FFloodEntry> Taken;          // in the order the flood took them
	TSet<FIntPoint> Seen;
	TMap<FIntPoint, FIntPoint> Pusher;  // the cell from which each cell was first reached
	Heap.HeapPush(FFloodEntry{ Heights.At(Pit), Pit });
	Seen.Add(Pit);

	double Level = Heights.At(Pit);     // the level the flood has climbed to
	int32 CountAtRise = 0;              // how many cells were taken when it last climbed: the hollow under that rim
	double LowestOfLake = Level;        // the lowest ground of the hollow so far (the cells that are surely in it)
	int32 BeyondStart = INDEX_NONE;     // the first cell taken beyond a saddle the flood has not climbed back over yet
	double LowestBeyond = 0.0;
	// How wide the flood has grown, in cells along the grid's two axes. A planet's cells have no common axes across its
	// faces: there the width is measured east and north of the pit on the plane tangent at it, in cells' widths.
	FIntPoint MinCell = Pit, MaxCell = Pit;
	FVector PitUp = FVector::UpVector, PitEast = FVector::ForwardVector, PitNorth = FVector::RightVector;
	FVector2D MinPlace = FVector2D::ZeroVector, MaxPlace = FVector2D::ZeroVector;
	if (Grid.IsRadial())
	{
		PitUp = Heights.PlaceOf(Pit);
		FVoxelCubeSphere::GetTangentFrame(PitUp, PitEast, PitNorth);
	}
	const double CellsAcross = Heights.GetGround().PlanetRadius / FMath::Max(Grid.GetCellSize(), 1.0);
	const auto Grow = [&](const FIntPoint& Cell)
	{
		if (Grid.IsRadial())
		{
			const FVector Place = Heights.PlaceOf(Cell);
			const FVector2D At(CellsAcross * FVector::DotProduct(Place, PitEast), CellsAcross * FVector::DotProduct(Place, PitNorth));
			MinPlace = FVector2D(FMath::Min(MinPlace.X, At.X), FMath::Min(MinPlace.Y, At.Y));
			MaxPlace = FVector2D(FMath::Max(MaxPlace.X, At.X), FMath::Max(MaxPlace.Y, At.Y));
			return;
		}
		MinCell = FIntPoint(FMath::Min(MinCell.X, Cell.X), FMath::Min(MinCell.Y, Cell.Y));
		MaxCell = FIntPoint(FMath::Max(MaxCell.X, Cell.X), FMath::Max(MaxCell.Y, Cell.Y));
	};
	const auto IsTooWide = [&]()
	{
		return Grid.IsRadial()
			? (MaxPlace.X - MinPlace.X >= MaxSpan || MaxPlace.Y - MinPlace.Y >= MaxSpan)
			: (MaxCell.X - MinCell.X >= MaxSpan || MaxCell.Y - MinCell.Y >= MaxSpan);
	};
	// The end: how many of Taken are the hollow, its rim, and why it is closed if it is.
	int32 NumHollow = 0;
	bool bDone = false;
	const int32 Budget = 3 * MaxCells + 64;

	while (Heap.Num() > 0)
	{
		FFloodEntry Entry;
		Heap.HeapPop(Entry, EAllowShrinking::No);
		if (Entry.Height > Level)
		{
			// The flood climbs: every cell taken so far lies under this cell, the hollow under this rim. Any ground
			// taken beyond a saddle was one more hollow of the same lake.
			if (BeyondStart != INDEX_NONE)
			{
				LowestOfLake = FMath::Min(LowestOfLake, LowestBeyond);
				BeyondStart = INDEX_NONE;
			}
			if (Taken.Num() > MaxCells || IsTooWide())
			{
				// Wider than a lake may be: the lake is the hollow as it stood under the rim before, with no outlet.
				Lake->Closed = 2;
				NumHollow = CountAtRise;
				Lake->RimLevel = Level;
				bDone = true;
				break;
			}
			if (Entry.Height - LowestOfLake > DepthCap)
			{
				// Deeper than a lake may be: it stands at the cap, with no outlet.
				Lake->Closed = 1;
				NumHollow = Taken.Num();
				Lake->RimLevel = LowestOfLake + DepthCap;
				bDone = true;
				break;
			}
			CountAtRise = Taken.Num();
			Level = Entry.Height;
		}
		else if (Entry.Height < Level)
		{
			// Past a saddle, on lower ground beyond it.
			if (BeyondStart == INDEX_NONE)
			{
				BeyondStart = Taken.Num();
				LowestBeyond = Entry.Height;
				Lake->Outlet = Entry.Cell;
			}
			LowestBeyond = FMath::Min(LowestBeyond, Entry.Height);
			// It runs away when it reaches the sea, falls further than any lake there could stand deep, or is wider than
			// any lake there could be: whatever lake that ground holds stands under this one's rim.
			if (Heights.IsSea(Entry.Cell) || Entry.Height < Level - DepthCap || Taken.Num() - BeyondStart >= MaxCells)
			{
				NumHollow = BeyondStart;
				Lake->RimLevel = Level;
				bDone = true;
				break;
			}
		}
		Taken.Add(Entry);
		Grow(Entry.Cell);
		if (Taken.Num() > Budget)
		{
			break;
		}
		for (int32 D = 0; D < 8; ++D)
		{
			FIntPoint Neighbour;
			if (!Grid.GetNeighbour(Entry.Cell, D, Neighbour))
			{
				continue;
			}
			bool bAlready = false;
			Seen.Add(Neighbour, &bAlready);
			if (!bAlready)
			{
				Pusher.Add(Neighbour, Entry.Cell);
				Heap.HeapPush(FFloodEntry{ Heights.At(Neighbour), Neighbour });
			}
		}
	}
	Lake->NumFlooded = Taken.Num();
	if (!bDone)
	{
		// No end within the budget (or a ground with an edge, in a test): the hollow as far as it is sure, closed.
		Lake->Closed = 3;
		NumHollow = BeyondStart != INDEX_NONE ? BeyondStart : Taken.Num();
		Lake->RimLevel = Level;
	}

	// An open lake's way out: the rim's cell the outlet was reached from, and the lake's lowest cell beside it.
	if (Lake->Closed == 0)
	{
		const FIntPoint* From = Pusher.Find(Lake->Outlet);
		Lake->Saddle = From ? *From : Pit;
	}
	Lake->Cells.Reserve(NumHollow);
	Lake->LowestCell = Pit;
	Lake->LowestGround = Heights.At(Pit);
	for (int32 Index = 0; Index < NumHollow; ++Index)
	{
		const FFloodEntry& Entry = Taken[Index];
		if (Lake->Closed == 0 && Entry.Cell == Lake->Saddle)
		{
			continue;
		}
		Lake->Cells.Add(Entry.Cell);
		if (Entry.Height < Lake->LowestGround || (Entry.Height == Lake->LowestGround && CellLess(Entry.Cell, Lake->LowestCell)))
		{
			Lake->LowestGround = Entry.Height;
			Lake->LowestCell = Entry.Cell;
		}
	}
	Lake->Cells.Add(Pit);
	if (Lake->Closed == 0)
	{
		bool bFound = false;
		double Lowest = 0.0;
		for (int32 D = 0; D < 8; ++D)
		{
			FIntPoint Neighbour;
			if (!Grid.GetNeighbour(Lake->Saddle, D, Neighbour))
			{
				continue;
			}
			if (Lake->Cells.Contains(Neighbour) && (!bFound || Heights.At(Neighbour) < Lowest))
			{
				bFound = true;
				Lowest = Heights.At(Neighbour);
				Lake->PreSaddle = Neighbour;
			}
		}
		if (!bFound)
		{
			Lake->Closed = 3;
		}
		// The way on from the saddle. A descent that comes to the saddle's cell from elsewhere goes on by the steepest
		// fall; where that leads out of the hollow it is the lake's way out too, so the way on from the cell is one,
		// whoever comes to it. (Where it leads into the hollow, a descent comes back to the saddle and leaves by the
		// cell the flood found.)
		FIntPoint Down;
		if (Lake->Closed == 0 && Heights.GetDownhill(Lake->Saddle, Down) && !Lake->Cells.Contains(Down))
		{
			Lake->Outlet = Down;
		}
	}
	if (Lake->Closed == 0)
	{
		// From every cell of the hollow the way to the saddle: breadth first from the cell before it.
		Lake->ToSaddle.Reserve(Lake->Cells.Num());
		TArray<FIntPoint> Queue;
		Queue.Reserve(Lake->Cells.Num());
		Queue.Add(Lake->PreSaddle);
		Lake->ToSaddle.Add(Lake->PreSaddle, Lake->PreSaddle);
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const FIntPoint Cell = Queue[Head];
			for (int32 D = 0; D < 8; ++D)
			{
				FIntPoint Neighbour;
				if (!Grid.GetNeighbour(Cell, D, Neighbour))
				{
					continue;
				}
				if (Lake->Cells.Contains(Neighbour) && !Lake->ToSaddle.Contains(Neighbour))
				{
					Lake->ToSaddle.Add(Neighbour, Cell);
					Queue.Add(Neighbour);
				}
			}
		}
	}

	return Lake;
}

TSharedRef<const FVoxelHydrologyLake> FVoxelHydrology::MakeLake(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Pit,
	IVoxelHydrologyCache* Cache)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_MakeLake);
	// A closed lake is the one the flood from its own lowest cell finds (G233). A hollow wider than a lake may be is
	// closed where the flood found it too wide, and that depends on the pit it started from: two pits of one wide hollow
	// gave two lakes with their own levels, which overlapped. The flood from the lowest cell of what the first flood found
	// finds a lake whose lowest cell is that cell (or a lower one, and the flood goes again from there), so every pit whose
	// flood comes to the same lowest cell gets the same lake. An open lake is one from any of its pits already: it is
	// left as its flood found it.
	constexpr int32 MaxFloods = 4;
#if VOXEL_HYDROLOGY_LAKE_COST
	FVoxelHydrologyLakeCost& Cost = Heights.GetLakeCost();
	++Cost.Lakes;
#endif
	// The lake a flood from a cell makes, when one was made from there before (G326): a hollow's lake whose last flood
	// started at its own lowest cell. The floods are a function of the cell and the ground alone, and that flood ends
	// the floods whatever came before it (open, or closed at its own lowest cell), so this pit's lake is that one.
	const auto MadeFrom = [Cache, &Pit](const FIntPoint& Cell) -> TSharedPtr<FVoxelHydrologyLake>
	{
		const TSharedPtr<const FVoxelHydrologyHollow> Hollow = Cache ? Cache->FindHollow(Cell, false) : nullptr;
		if (!Hollow.IsValid() || !Hollow->IsFloodFrom(Cell))
		{
			return nullptr;
		}
		// Its own record, by its own pit; the body's shape is shared, not copied (FVoxelWaterBody::Lake).
		TSharedRef<FVoxelHydrologyLake> Copy = MakeShared<FVoxelHydrologyLake>(*Hollow->Lake);
		Copy->Pit = Pit;
		return Copy;
	};
	FIntPoint From = Pit;
	TSharedPtr<FVoxelHydrologyLake> Taken = MadeFrom(From);
	TSharedPtr<FVoxelHydrologyLake> Flooded = Taken.IsValid() ? nullptr : FloodFromPit(Settings, Heights, From).ToSharedPtr();
	for (int32 Flood = 1; !Taken.IsValid() && Flood < MaxFloods && !Flooded->IsOpen() && Flooded->LowestCell != From; ++Flood)
	{
		From = Flooded->LowestCell;
		Taken = MadeFrom(From);
		Flooded = Taken.IsValid() ? Flooded : FloodFromPit(Settings, Heights, From).ToSharedPtr();
	}
	if (Taken.IsValid())
	{
#if VOXEL_HYDROLOGY_LAKE_COST
		++Cost.HollowBodies;
		++Cost.HollowLakes;
#endif
		return Taken.ToSharedRef();
	}
	const TSharedRef<FVoxelHydrologyLake> Lake = Flooded.ToSharedRef();
	// Kept by the pit asked for: the cache finds it from there.
	Lake->Pit = Pit;

	// The body of a lake made before for the same hollow, from another pit of it (G326): the same body, made from the
	// hollow alone. On a thread of a build that works each out once, the hollow is claimed here, or another thread's
	// claim on it waited for; no lock is held while a body is made.
	const TSharedPtr<const FVoxelHydrologyHollow> Hollow = Cache ? Cache->FindHollow(Lake->LowestCell, true) : nullptr;
	if (Hollow.IsValid() && Hollow->Lake.IsValid() && IsSameHollow(*Hollow->Lake, Lake.Get()))
	{
		const FVoxelHydrologyLake& Made = *Hollow->Lake;
		Lake->WaterLevel = Made.WaterLevel;
		Lake->Depth = Made.Depth;
		Lake->Area = Made.Area;
		Lake->NumWetCells = Made.NumWetCells;
		Lake->LoweredForEdge = Made.LoweredForEdge;
		Lake->bKept = Made.bKept;
		Lake->Body = Made.Body;
#if VOXEL_HYDROLOGY_LAKE_COST
		++Cost.HollowBodies;
#endif
		return Lake;
	}
	VoxelHydrologyPrivate::MakeLakeBody(Settings, Heights, Lake.Get());
	if (Cache && !Hollow.IsValid())
	{
		// Ours to keep (and a claim on it to release): a hollow another lake kept with a different hollow stays as it is.
		const TSharedRef<FVoxelHydrologyHollow> Made = MakeShared<FVoxelHydrologyHollow>();
		Made->From = From;
		Made->Lake = Lake;
		Cache->StoreHollow(Made);
	}
	return Lake;
}

bool FVoxelHydrology::IsSameHollow(const FVoxelHydrologyLake& A, const FVoxelHydrologyLake& B)
{
	const auto Same = [](const auto& X, const auto& Y) { return FMemory::Memcmp(&X, &Y, sizeof(X)) == 0; };
	if (!Same(A.LowestCell, B.LowestCell) || !Same(A.LowestGround, B.LowestGround) || !Same(A.RimLevel, B.RimLevel) || A.Closed != B.Closed
		|| A.Cells.Num() != B.Cells.Num())
	{
		return false;
	}
	for (const FIntPoint& Cell : A.Cells)
	{
		if (!B.Cells.Contains(Cell))
		{
			return false;
		}
	}
	return true;
}

FString FVoxelHydrology::FindLakeDifference(const FVoxelHydrologyLake& A, const FVoxelHydrologyLake& B)
{
	const auto Same = [](const auto& X, const auto& Y) { return FMemory::Memcmp(&X, &Y, sizeof(X)) == 0; };
	const auto SameBox = [&Same](const FBox& X, const FBox& Y) { return Same(X.Min, Y.Min) && Same(X.Max, Y.Max) && X.IsValid == Y.IsValid; };
#define VOXEL_LAKE_FIELD(Field) if (!Same(A.Field, B.Field)) { return TEXT(#Field); }
	VOXEL_LAKE_FIELD(Pit) VOXEL_LAKE_FIELD(LowestCell) VOXEL_LAKE_FIELD(LowestGround) VOXEL_LAKE_FIELD(RimLevel) VOXEL_LAKE_FIELD(WaterLevel)
	VOXEL_LAKE_FIELD(Closed) VOXEL_LAKE_FIELD(Saddle) VOXEL_LAKE_FIELD(Outlet) VOXEL_LAKE_FIELD(PreSaddle) VOXEL_LAKE_FIELD(bKept)
	VOXEL_LAKE_FIELD(NumWetCells) VOXEL_LAKE_FIELD(Area) VOXEL_LAKE_FIELD(Depth) VOXEL_LAKE_FIELD(LoweredForEdge) VOXEL_LAKE_FIELD(NumFlooded)
#undef VOXEL_LAKE_FIELD
	if (A.Cells.Num() != B.Cells.Num() || A.Cells.Difference(B.Cells).Num() > 0)
	{
		return TEXT("Cells");
	}
	if (A.ToSaddle.Num() != B.ToSaddle.Num())
	{
		return TEXT("ToSaddle");
	}
	for (const TPair<FIntPoint, FIntPoint>& Entry : A.ToSaddle)
	{
		const FIntPoint* Other = B.ToSaddle.Find(Entry.Key);
		if (!Other || *Other != Entry.Value)
		{
			return TEXT("ToSaddle");
		}
	}
	const FVoxelWaterBody& BodyA = A.Body;
	const FVoxelWaterBody& BodyB = B.Body;
	if (BodyA.Id != BodyB.Id || BodyA.Kind != BodyB.Kind || !Same(BodyA.Level, BodyB.Level) || !Same(BodyA.DrawDistance, BodyB.DrawDistance)
		|| !SameBox(BodyA.Bounds, BodyB.Bounds) || !Same(BodyA.MinCaveDepth, BodyB.MinCaveDepth) || BodyA.Reach.IsValid() != BodyB.Reach.IsValid()
		|| BodyA.Lake.IsValid() != BodyB.Lake.IsValid())
	{
		return TEXT("Body");
	}
	if (!BodyA.Lake.IsValid())
	{
		return FString();
	}
	const FVoxelWaterLake& ShapeA = *BodyA.Lake;
	const FVoxelWaterLake& ShapeB = *BodyB.Lake;
	FVector AxisXA, AxisYA, CentreA, AxisXB, AxisYB, CentreB;
	ShapeA.GetTangentFrame(AxisXA, AxisYA, CentreA);
	ShapeB.GetTangentFrame(AxisXB, AxisYB, CentreB);
	const FBox2D BoundsA = ShapeA.GetBounds2D();
	const FBox2D BoundsB = ShapeB.GetBounds2D();
	if (ShapeA.IsRadial() != ShapeB.IsRadial() || !Same(ShapeA.GetCellSize(), ShapeB.GetCellSize()) || ShapeA.GetSize() != ShapeB.GetSize()
		|| ShapeA.NumCells() != ShapeB.NumCells() || !Same(BoundsA.Min, BoundsB.Min) || !Same(BoundsA.Max, BoundsB.Max)
		|| !Same(ShapeA.GetGridPlace(0.0, 0.0), ShapeB.GetGridPlace(0.0, 0.0)) || !Same(AxisXA, AxisXB) || !Same(AxisYA, AxisYB) || !Same(CentreA, CentreB)
		|| ShapeA.HasGround() != ShapeB.HasGround())
	{
		return TEXT("Body.Lake");
	}
	const FIntPoint Size = ShapeA.GetSize();
	for (int32 Y = 0; Y <= Size.Y; ++Y)
	{
		for (int32 X = 0; X <= Size.X; ++X)
		{
			if (X < Size.X && Y < Size.Y)
			{
				if (ShapeA.HasCell(X, Y) != ShapeB.HasCell(X, Y))
				{
					return FString::Printf(TEXT("Body.Lake cell %d,%d"), X, Y);
				}
				if (ShapeA.HasGround() && !Same(ShapeA.GetCentreGround(X, Y), ShapeB.GetCentreGround(X, Y)))
				{
					return FString::Printf(TEXT("Body.Lake centre ground %d,%d"), X, Y);
				}
			}
			if (ShapeA.HasGround() && !Same(ShapeA.GetCornerGround(X, Y), ShapeB.GetCornerGround(X, Y)))
			{
				return FString::Printf(TEXT("Body.Lake corner ground %d,%d"), X, Y);
			}
		}
	}
	return FString();
}

// ==================== A spring's descent ====================

TSharedRef<const FVoxelHydrologyTrace> FVoxelHydrology::TraceSpring(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Square,
	IVoxelHydrologyCache* Cache)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_TraceSpring);
	using namespace VoxelHydrologyPrivate;
	const FVoxelHydrologyGrid& Grid = Heights.GetGrid();
	TSharedRef<FVoxelHydrologyTrace> Trace = MakeShared<FVoxelHydrologyTrace>();
	Trace->Square = Square;
	if (!GetSpring(Settings, Heights, Square, Trace->Spring))
	{
		return Trace;
	}

	TArray<FIntPoint>& Cells = Trace->Cells;
	TArray<int32>& LakeOf = Trace->LakeOf;
	// Once a descent follows a ravine (D238), each cell's ravine and arc, and the length of the step that came to it (a
	// step along a ravine's line is the line's length, not the cells'). Empty until then: a descent that meets no
	// ravine is made as it always was. The next cell pushed takes the pending ravine, arc and step, if any.
	TArray<int32>& RavineOf = Trace->RavineOf;
	TArray<double>& RavineArc = Trace->RavineArc;
	TArray<double> StepIn;
	int32 PendingRavine = INDEX_NONE;
	double PendingArc = 0.0;
	double PendingStep = -1.0;
	// Whether the descent has followed a ravine: from then on each cell carries its ravine, its arc and its step (a
	// descent that follows one from its spring has none before)
	bool bFollowed = false;
	const auto Push = [&](const FIntPoint& Cell, int32 Lake)
	{
		if (bFollowed)
		{
			StepIn.Add(PendingStep >= 0.0 ? PendingStep : (Cells.Num() > 0 ? Grid.GetStepLength(Cells.Last(), Cell) : 0.0));
			RavineOf.Add(PendingRavine);
			RavineArc.Add(PendingArc);
			PendingRavine = INDEX_NONE;
			PendingArc = 0.0;
			PendingStep = -1.0;
		}
		Cells.Add(Cell);
		LakeOf.Add(Lake);
	};
	// The descent cut back to its first Num cells
	const auto Trim = [&](int32 Num)
	{
		Cells.SetNum(Num, EAllowShrinking::No);
		LakeOf.SetNum(Num, EAllowShrinking::No);
		if (bFollowed)
		{
			RavineOf.SetNum(Num, EAllowShrinking::No);
			RavineArc.SetNum(Num, EAllowShrinking::No);
			StepIn.SetNum(Num, EAllowShrinking::No);
		}
	};
	// The length of the step that came to a cell of the descent
	const auto StepTo = [&](int32 Index) { return bFollowed ? StepIn[Index] : Grid.GetStepLength(Cells[Index - 1], Cells[Index]); };
	// The valley rivers a descent from this spring may reach (the valleys plan, D179): it ends in the first one whose
	// water it enters, a river like one that ends in the sea
	TArray<TSharedRef<const FVoxelHydrologySystem>> ValleyRivers;
	const FVoxelHydrologyGround& TraceGround = Heights.GetGround();
	if (TraceGround.Valleys.IsValid())
	{
		const double Reach = Settings.MaxRiverLength + Heights.GetCellSize();
		const FVector SpringAt = Heights.PlaceOf(Trace->Spring);
		const FVoxelConditioningRegion Near = TraceGround.bRadial
			? FVoxelConditioningRegion::OfCap(SpringAt, Reach / FMath::Max(TraceGround.PlanetRadius, 1.0))
			: FVoxelConditioningRegion::OfBox(FBox2D(FVector2D(SpringAt) - FVector2D(Reach), FVector2D(SpringAt) + FVector2D(Reach)));
		GatherValleyRivers(Settings, TraceGround, Near, Cache, ValleyRivers);
	}
	const auto InValleyRiver = [&ValleyRivers, &Heights, &TraceGround](const FIntPoint& At) -> bool
	{
		const FVector Place = Heights.PlaceOf(At);
		for (const TSharedRef<const FVoxelHydrologySystem>& River : ValleyRivers)
		{
			for (const FVoxelHydrologyReach& Reach : River->Reaches)
			{
				FVoxelWaterReachSample Sample;
				if (!Reach.Body.Reach.IsValid())
				{
					continue;
				}
				if (TraceGround.bRadial ? Reach.Body.Reach->SampleOnSphere(Place, TraceGround.PlanetRadius, Sample)
					: (Reach.Body.Bounds.IsInsideOrOnXY(Place) && Reach.Body.Reach->SampleAt(Place.X, Place.Y, Sample)))
				{
					return true;
				}
			}
		}
		return false;
	};

	// A descent that comes onto a valley's floor ends at its valley river, led straight across the floor to the river's
	// water (G267, G268): on a floor level across, the steepest way on runs down the valley beside the river, and where
	// floors are dead flat (every node a few metres over the sea has the same floor, MinFloorHeight over it) a descent
	// wanders and turns back on itself. The way on from a floor cell is the cell's alone: toward the nearest vertex of
	// the piece of the floor it lies on (FVoxelValleyNetwork::FindFloorAt), so two descents never disagree there.
	const auto ValleyPieceOf = [&](const FIntPoint& Link) -> TSharedRef<const FVoxelHydrologySystem>
	{
		TSharedPtr<const FVoxelHydrologySystem> River = Cache ? Cache->FindValleyRiver(Link) : nullptr;
		if (!River.IsValid())
		{
			const TSharedRef<const FVoxelHydrologySystem> Made = BuildValleyRiver(Settings, TraceGround, Link);
			River = Cache ? Cache->StoreValleyRiver(Made).ToSharedPtr() : Made.ToSharedPtr();
		}
		return River.ToSharedRef();
	};
	const auto InPiece = [&Heights, &TraceGround](const FVoxelHydrologySystem& Piece, const FIntPoint& At) -> bool
	{
		const FVector Place = Heights.PlaceOf(At);
		const FVoxelHydrologyReach& Reach = Piece.Reaches[0];
		FVoxelWaterReachSample Sample;
		return Reach.Body.Reach.IsValid() && (TraceGround.bRadial ? Reach.Body.Reach->SampleOnSphere(Place, TraceGround.PlanetRadius, Sample)
			: (Reach.Body.Bounds.IsInsideOrOnXY(Place) && Reach.Body.Reach->SampleAt(Place.X, Place.Y, Sample)));
	};
	// The piece of the floor a cell lies on, and the point the way on heads for: its nearest vertex
	const auto FloorTarget = [&](const FIntPoint& At, TSharedPtr<const FVoxelHydrologySystem>& OutPiece, FVector& OutTarget) -> bool
	{
		FVoxelValleySegment Floor;
		if (!TraceGround.Valleys.IsValid() || !TraceGround.Valleys->FindFloorAt(Grid.PointOf(Heights.PlaceOf(At)), Floor))
		{
			return false;
		}
		const TSharedRef<const FVoxelHydrologySystem> Piece = ValleyPieceOf(Floor.Link);
		if (Piece->Reaches.Num() != 1 || !Piece->Reaches[0].Body.Reach.IsValid())
		{
			return false;
		}
		const FVector From = Grid.PointOf(Heights.PlaceOf(At));
		double Best = MAX_dbl;
		for (const FVoxelWaterReachVertex& Vertex : Piece->Reaches[0].Body.Reach->GetVertices())
		{
			const FVector Point = Grid.PointOf(Vertex.Position);
			const double Distance = FVector::DistSquared(From, Point);
			if (Distance < Best)
			{
				Best = Distance;
				OutTarget = Point;
			}
		}
		OutPiece = Piece.ToSharedPtr();
		return true;
	};
	// The walk across a floor from a cell on it to the river's water: false when it makes no way (the cells then left to the descent)
	const auto CrossFloor = [&](const FIntPoint& From, TArray<FIntPoint>& OutPath, double& OutLength, FIntPoint& OutEnd) -> bool
	{
		TSharedPtr<const FVoxelHydrologySystem> Piece;
		FVector Target;
		if (!FloorTarget(From, Piece, Target))
		{
			return false;
		}
		FIntPoint At = From;
		for (int32 Guard = 0; Guard < 512; ++Guard)
		{
			if (InPiece(*Piece, At) || (ValleyRivers.Num() > 0 && InValleyRiver(At)))
			{
				OutEnd = At;
				return true;
			}
			TSharedPtr<const FVoxelHydrologySystem> Here;
			FVector HereTarget;
			if (FloorTarget(At, Here, HereTarget))
			{
				Piece = Here;
				Target = HereTarget;
			}
			const double Now = FVector::DistSquared(Grid.PointOf(Heights.PlaceOf(At)), Target);
			FIntPoint Next = At;
			double Best = Now;
			for (int32 Index = 0; Index < 8; ++Index)
			{
				FIntPoint Neighbour;
				if (Grid.GetNeighbour(At, Index, Neighbour))
				{
					const double Distance = FVector::DistSquared(Grid.PointOf(Heights.PlaceOf(Neighbour)), Target);
					if (Distance < Best)
					{
						Best = Distance;
						Next = Neighbour;
					}
				}
			}
			if (Next == At)
			{
				return false;
			}
			OutPath.Add(At);
			OutLength += Grid.GetStepLength(At, Next);
			At = Next;
		}
		return false;
	};

	FIntPoint Cell = Trace->Spring;
	int32 DescentStart = 0;   // where the descent in hand began: the spring, the cell past the last lake's saddle, or a ravine's last cell
	double Length = 0.0;
	bool bEndsUnderLake = false;
	Trace->End = EVoxelHydrologyEnd::TooLong;

	// A descent that comes onto a ravine follows the ravine's line to its lower end (D238): from the cell it came to, to
	// the ravine's cell at or past that cell's arc, then cell by cell down the line (VoxelHydrologyRavines::FRavineCells),
	// its length the line's. It ends on the way where a descent ends (the sea, a valley river, the longest river, a cell
	// it has been on); else it goes on from the ravine's last cell by the usual rules. Where a lower ravine lies across the
	// line (the read at a cell's place on the line answers another ravine, not followed yet), the run ends at the cell
	// before and the descent comes onto that ravine at the cell, as onto any; a ravine followed before never takes it
	// again. Smooth heightmap worlds alone: a block world's or a planet's descents never follow one.
	const FVoxelValleyNetwork* RavineNetwork = TraceGround.Valleys.IsValid() && !TraceGround.bBlocks && !TraceGround.bRadial && TraceGround.Valleys->HasRavines()
		? TraceGround.Valleys.Get() : nullptr;
	// A lower ravine the line of the one followed comes onto, to follow next from the cell in hand
	bool bOntoNext = false;
	FVoxelRavineAt NextRavine;
	const auto FollowRavine = [&](const FVoxelRavineAt& At, bool& bOutEnded) -> bool
	{
		bOutEnded = false;
		VoxelHydrologyRavines::FRavineCells Line;
		if (!VoxelHydrologyRavines::MakeRavineCells(*RavineNetwork, At.Seed, Heights.GetCellSize(), [&Grid](const FVector& Place) { return Grid.CellAt(Place); }, Line))
		{
			return false;
		}
		// The ravine is recorded as followed only once its cells are made
		const int32 RavineIndex = Trace->Ravines.Add(At.Seed);
		const int32 Start = VoxelHydrologyRavines::FindRavineEntry(Line, Cell, At.Arc);
		if (!bFollowed)
		{
			bFollowed = true;
			RavineOf.Init(INDEX_NONE, Cells.Num());
			RavineArc.Init(0.0, Cells.Num());
			StepIn.SetNum(Cells.Num());
			for (int32 Index = 0; Index < Cells.Num(); ++Index)
			{
				StepIn[Index] = Index > 0 ? Grid.GetStepLength(Cells[Index - 1], Cells[Index]) : 0.0;
			}
		}
		// The step that came to the cell in hand, not yet pushed
		double CellStep = PendingStep >= 0.0 ? PendingStep : (Cells.Num() > 0 ? Grid.GetStepLength(Cells.Last(), Cell) : 0.0);
		FIntPoint From = Cell;
		if (Line.Cells[Start] != Cell)
		{
			// The cell the descent came to (on the wall, off the line), then the step onto the line's cell
			Push(Cell, INDEX_NONE);
			CellStep = -1.0;
		}
		for (int32 K = Start; K < Line.Cells.Num(); ++K)
		{
			const FIntPoint& On = Line.Cells[K];
			double Step;
			if (K == Start && On == Cell)
			{
				Step = CellStep;
			}
			else
			{
				Step = K == Start ? Grid.GetStepLength(From, On) : Line.Along[K] - Line.Along[K - 1];
				Length += Step;
			}
			const auto PushOn = [&]()
			{
				PendingRavine = RavineIndex;
				PendingArc = Line.Arcs[K];
				PendingStep = Step;
				Push(On, INDEX_NONE);
			};
			if (Cells.Contains(On))
			{
				Trace->End = EVoxelHydrologyEnd::TooLong;
				bOutEnded = true;
				return true;
			}
			if (Heights.IsSea(On) || (ValleyRivers.Num() > 0 && InValleyRiver(On)))
			{
				PushOn();
				Trace->End = Heights.IsSea(On) ? EVoxelHydrologyEnd::Sea : EVoxelHydrologyEnd::ValleyRiver;
				Trace->Mouth = On;
				bOutEnded = true;
				return true;
			}
			if (Length > Settings.MaxRiverLength)
			{
				PushOn();
				Trace->End = EVoxelHydrologyEnd::TooLong;
				bOutEnded = true;
				return true;
			}
			FVoxelRavineAt Under;
			if (K > Start && RavineNetwork->FindRavineAt(Line.Places[K], Under) && Under.Seed != At.Seed && !Trace->Ravines.Contains(Under.Seed))
			{
				// A lower ravine across the line: the run ends at the cell before, and the descent comes onto it here
				PendingStep = Step;
				Cell = On;
				DescentStart = Cells.Num();
				NextRavine = Under;
				bOntoNext = true;
				return true;
			}
			if (K + 1 == Line.Cells.Num())
			{
				// The ravine's last cell: the descent goes on from it by the usual rules, and no lake takes it back
				PendingRavine = RavineIndex;
				PendingArc = Line.Arcs[K];
				PendingStep = Step;
				Cell = On;
				DescentStart = Cells.Num();
				return true;
			}
			PushOn();
		}
		return true;
	};

	for (;;)
	{
		if (bOntoNext)
		{
			// Onto a lower ravine across the line of the one followed, at once: within a run the line is the way on, and
			// the sea and the valley rivers are met cell by cell along it
			bOntoNext = false;
			bool bEnded = false;
			if (FollowRavine(NextRavine, bEnded))
			{
				if (bEnded)
				{
					break;
				}
				continue;
			}
		}
		if (Heights.IsSea(Cell))
		{
			Push(Cell, INDEX_NONE);
			Trace->End = EVoxelHydrologyEnd::Sea;
			Trace->Mouth = Cell;
			break;
		}
		if (ValleyRivers.Num() > 0 && InValleyRiver(Cell))
		{
			Push(Cell, INDEX_NONE);
			Trace->End = EVoxelHydrologyEnd::ValleyRiver;
			Trace->Mouth = Cell;
			break;
		}
		if (TraceGround.Valleys.IsValid())
		{
			TArray<FIntPoint> Across;
			double AcrossLength = 0.0;
			FIntPoint End;
			if (CrossFloor(Cell, Across, AcrossLength, End))
			{
				// A walk that comes back to a cell the descent has been on (a river's water reaches a little past its
				// floor where its course runs straight into a node, or a hollow's saddle on a flat floor lies in it) ends
				// the descent at that cell's first visit: a way on is never two ways
				const int32 Seen = Cells.Find(End);
				if (Seen != INDEX_NONE)
				{
					Trim(Seen + 1);
					Length = 0.0;
					for (int32 Index = 1; Index < Cells.Num(); ++Index)
					{
						Length += StepTo(Index);
					}
				}
				else
				{
					for (const FIntPoint& Step : Across)
					{
						Push(Step, INDEX_NONE);
					}
					Length += AcrossLength;
					Push(End, INDEX_NONE);
				}
				Trace->End = EVoxelHydrologyEnd::ValleyRiver;
				Trace->Mouth = End;
				break;
			}
		}
		if (RavineNetwork)
		{
			// A descent that comes onto a ravine it has not followed yet follows its line (D238)
			FVoxelRavineAt OnRavine;
			if (RavineNetwork->FindRavineAt(Heights.PlaceOf(Cell), OnRavine) && !Trace->Ravines.Contains(OnRavine.Seed))
			{
				bool bEnded = false;
				if (FollowRavine(OnRavine, bEnded))
				{
					if (bEnded)
					{
						break;
					}
					continue;
				}
			}
		}
		if (Length > Settings.MaxRiverLength)
		{
			Push(Cell, INDEX_NONE);
			Trace->End = EVoxelHydrologyEnd::TooLong;
			break;
		}
		FIntPoint Next;
		if (Heights.GetDownhill(Cell, Next))
		{
			if (bFollowed && Cells.Contains(Next))
			{
				// After a ravine's line the ground may lead back to a cell the descent has been on: a way on is never two ways
				Push(Cell, INDEX_NONE);
				Trace->End = EVoxelHydrologyEnd::TooLong;
				break;
			}
			Push(Cell, INDEX_NONE);
			Length += Grid.GetStepLength(Cell, Next);
			Cell = Next;
			continue;
		}

		// A pit: its lake. The descent entered the hollow at the first of its cells that lies in it.
		Push(Cell, INDEX_NONE);
		TSharedPtr<const FVoxelHydrologyLake> Lake = Cache ? Cache->FindLake(Cell) : nullptr;
		if (!Lake.IsValid())
		{
			const TSharedRef<const FVoxelHydrologyLake> Made = MakeLake(Settings, Heights, Cell, Cache);
			Lake = Cache ? Cache->StoreLake(Made).ToSharedPtr() : Made.ToSharedPtr();
		}
		const int32 LakeIndex = Trace->Lakes.Add(Lake);
		int32 Entry = Cells.Num() - 1;
		while (Entry > DescentStart && Lake->Cells.Contains(Cells[Entry - 1]))
		{
			--Entry;
		}
		// The cell before the descent in hand is the saddle of the lake it left: Entry may be the descent's first cell
		// (the last lake's outlet) and still come over this hollow's saddle (G231).
		if (Lake->IsOpen() && Entry > 0 && Entry >= DescentStart && Cells[Entry - 1] == Lake->Saddle)
		{
			// The descent came to the hollow over its own saddle (the steepest way down from a saddle may lead in, while
			// the lowest ground beside it lies out): water that stands on the saddle leaves by the outlet, as the lake's
			// own water does, so the way on from the saddle is the same whichever descent comes to it. So does a descent
			// that left another lake over the same saddle cell, two hollows meeting in one saddle at one level, the
			// first's outlet the second's cell: from the saddle it goes on by the second's outlet, not through it (G231).
			for (int32 Index = Entry - 1; Index + 1 < Cells.Num(); ++Index)
			{
				Length -= StepTo(Index + 1);
			}
			Trim(Entry);
			if (Trace->Lakes.Num() > Settings.MaxLakesPerRiver)
			{
				Trace->End = EVoxelHydrologyEnd::TooManyLakes;
				break;
			}
			Length += Grid.GetStepLength(Lake->Saddle, Lake->Outlet);
			Cell = Lake->Outlet;
			DescentStart = Cells.Num();
			continue;
		}
		if (!Lake->IsOpen())
		{
			// No way out: the river ends where it enters. The cells on toward the pit are kept as far as the second
			// that lies under the lake's water, for the reach's last vertices; a descent that comes to none (the
			// water stands elsewhere in the hollow) does not end in the lake, and is no river.
			int32 LastKept = Entry;
			for (int32 Index = Entry, Wet = 0; Index < Cells.Num() && Wet < 2; ++Index)
			{
				if (IsUnderLake(*Lake, Heights, Cells[Index]))
				{
					LastKept = Index;
					bEndsUnderLake = true;
					++Wet;
				}
			}
			for (int32 Index = Entry; Index + 1 < Cells.Num(); ++Index)
			{
				Length -= StepTo(Index + 1);
			}
			Trim(LastKept + 1);
			for (int32 Index = Entry; Index < Cells.Num(); ++Index)
			{
				LakeOf[Index] = LakeIndex;
			}
			Trace->End = EVoxelHydrologyEnd::ClosedLake;
			Trace->Mouth = Cells[Entry];
			break;
		}
		if (Trace->Lakes.Num() > Settings.MaxLakesPerRiver)
		{
			Trace->End = EVoxelHydrologyEnd::TooManyLakes;
			break;
		}
		// Through the hollow: from the entry the way on is the hollow's own, to its saddle and the cell beyond. A
		// cell's way on is then the cell's alone, whichever descent comes to it.
		for (int32 Index = Entry; Index + 1 < Cells.Num(); ++Index)
		{
			Length -= StepTo(Index + 1);
		}
		Trim(Entry + 1);
		LakeOf[Entry] = LakeIndex;
		FIntPoint At = Cells[Entry];
		for (int32 Guard = Lake->Cells.Num() + 1; At != Lake->PreSaddle && Guard > 0; --Guard)
		{
			const FIntPoint* Way = Lake->ToSaddle.Find(At);
			if (!Way)
			{
				break;
			}
			Length += Grid.GetStepLength(At, *Way);
			At = *Way;
			Push(At, LakeIndex);
		}
		Length += Grid.GetStepLength(At, Lake->Saddle);
		Push(Lake->Saddle, INDEX_NONE);
		Length += Grid.GetStepLength(Lake->Saddle, Lake->Outlet);
		Cell = Lake->Outlet;
		DescentStart = Cells.Num();
	}

	Trace->Length = Length;
	Trace->Fall = Cells.Num() > 0 ? Heights.At(Trace->Spring) - Heights.At(Cells.Last()) : 0.0;
	const bool bEndsInWater = Trace->End == EVoxelHydrologyEnd::Sea || Trace->End == EVoxelHydrologyEnd::ValleyRiver
		|| (Trace->End == EVoxelHydrologyEnd::ClosedLake && bEndsUnderLake);
	Trace->bKept = bEndsInWater && Length >= Settings.MinRiverLength && Length <= Settings.MaxRiverLength && Length > 0.0
		&& Trace->Fall / Length <= Settings.MaxMeanGrade;
	return Trace;
}

// ==================== A river system ====================

namespace VoxelHydrologyPrivate
{
	/** One chain of a system's tree, as it is worked on. */
	struct FChain
	{
		TArray<FIntPoint> Cells;
		int32 Flow = 1;
		bool bEndsAtJoin = false;
		/** The chains that end at this chain's first cell */
		TArray<int32> Incoming;
		/** The chain that starts at this chain's last cell, when it ends at a join */
		int32 Downstream = INDEX_NONE;

		// The shaped line and what was read along it
		TArray<FVector> Points;
		TArray<double> Ground;
		TArray<double> BodyLevels;
		/** A planet: the unit direction at each point (empty on a heightmap world) */
		TArray<FVector> Ups;
		bool bRounded = true;
		double HalfWidth = 0.0;
		/** Each point's zone where the chain follows a ravine (D238); empty for a chain that follows none */
		TArray<FVoxelConditioningLineShape::ERiverProfileZone> Zones;
		/** Why the chain's line onto a ravine could not be made on this attempt; empty when made */
		FString RavineFault;
		/** The runs on ravines of the chain's line, and those laid as rounded cells */
		int32 NumRavineRuns = 0;
		int32 NumRavineRunsUnlined = 0;
		/** Those runs, each with its ravine and how it was laid, in order down the line */
		TArray<FVoxelHydrologyRavineRun> RavineRuns;

		// The first profile: the surface it arrives with at its end. NaN until made
		double Arrival = std::numeric_limits<double>::quiet_NaN();
		/** The first profile, kept: it is the chain's own when the chain does not end at a join */
		FVoxelConditioningLineShape::FRiverProfile FirstProfile;
		/** The level this chain starts at when other chains end at its first cell: the lowest they arrive with */
		double StartLevel = std::numeric_limits<double>::quiet_NaN();
		/** The rules its banks on a ravine are read by (G390's tiers, Mended first) */
		FVoxelRiverCourse::ERavineBankRules BankRules = FVoxelRiverCourse::ERavineBankRules::Mended;
	};
}

namespace VoxelHydrologyPrivate
{
	/** The worst turn of a line, the turn at its start from the heading it must leave on included (radians) */
	static double GetWorstTurnFrom(TConstArrayView<FVector> Points, const FVector2D& StartHeading)
	{
		double Worst = FVoxelConditioningLineShape::GetWorstTurn(Points);
		if (Points.Num() >= 2)
		{
			const FVector2D First = (FVector2D(Points[1]) - FVector2D(Points[0])).GetSafeNormal();
			Worst = FMath::Max(Worst, FMath::Acos(FMath::Clamp(FVector2D::DotProduct(First, StartHeading), -1.0, 1.0)));
		}
		return Worst;
	}

	/**
	 * RoundChain's corners spread on a heightmap world when the line must leave its start on a given heading. The line
	 * before the start is its own image mirrored across the start's normal to the heading (where RoundChain mirrors it
	 * through the start point, which leaves the start on the chord of the window ahead): an average of a line so mirrored
	 * leaves the start on the heading itself, set beside it by a distance square to the heading. That offset is taken
	 * back out over twice the spread's distance, eased (no turn at the start), and the start stays where it was.
	 * @param Dense The line sampled evenly, a spacing apart
	 * @param Spacing The vertices' spacing
	 * @param MaxTurn The bound on a vertex's turn
	 * @param Distance The distance the first try spreads over
	 * @param Heading The unit heading at the start
	 * @param Out Receives the vertices
	 * @return Whether the line, the turn from the heading at its start included, is within the bound (with the shape's margin)
	 */
	static bool RoundChainHolding(TConstArrayView<FVector> Dense, double Spacing, double MaxTurn, double Distance, const FVector2D& Heading, TArray<FVector>& Out)
	{
		using FShape = FVoxelConditioningLineShape;
		const double Bound = FShape::BoundMargin * MaxTurn;
		const int32 Num = Dense.Num();
		Out = TArray<FVector>(Dense);
		if (Num < 2 || GetWorstTurnFrom(Out, Heading) <= Bound)
		{
			return Num >= 2;
		}
		const FVector2D Start(Dense[0]);
		const auto Mirror = [&](const FVector& Point)
		{
			const FVector2D Flat(Point);
			return FVector(Flat - 2.0 * FVector2D::DotProduct(Flat - Start, Heading) * Heading, Point.Z);
		};
		double Total = 0.0;
		for (int32 Index = 1; Index < Num; ++Index)
		{
			Total += FVector2D::Distance(FVector2D(Dense[Index - 1]), FVector2D(Dense[Index]));
		}
		TArray<FVector> Padded;
		TArray<FVector> Spread;
		TArray<FVector> Cut;
		for (int32 Try = 0; Try < 5; ++Try, Distance *= 1.5)
		{
			const int32 Pad = FMath::Min(Num - 1, 2 * FMath::RoundToInt32(Distance / FMath::Max(Spacing, 1.0)) + 1);
			Padded.Reset(Num + 2 * Pad);
			for (int32 Index = Pad; Index >= 1; --Index)
			{
				Padded.Add(Mirror(Dense[Index]));
			}
			Padded.Append(Dense.GetData(), Num);
			for (int32 Index = 1; Index <= Pad; ++Index)
			{
				Padded.Add(2.0 * Dense[Num - 1] - Dense[Num - 1 - Index]);
			}
			FShape::SpreadCorners(Padded, Spacing, Distance, Spread);
			// The spread start's offset from the start, square to the heading by the mirror's symmetry, eased out
			const FVector2D Offset = Start - FVector2D(Spread[Pad]);
			const double EaseLength = FMath::Min(2.0 * Distance, 0.5 * Total);
			Cut.Reset(Num);
			double Along = 0.0;
			for (int32 Index = 0; Index < Num; ++Index)
			{
				Along += Index > 0 ? FVector2D::Distance(FVector2D(Dense[Index - 1]), FVector2D(Dense[Index])) : 0.0;
				const double Share = FMath::Clamp(Along / FMath::Max(EaseLength, UE_DOUBLE_SMALL_NUMBER), 0.0, 1.0);
				const double Keep = 1.0 - Share * Share * (3.0 - 2.0 * Share);
				Cut.Add(Spread[Pad + Index] + FVector(Offset * Keep, 0.0));
			}
			Cut[0] = Dense[0];
			Cut[Num - 1] = Dense[Num - 1];
			FShape::ResampleEvenly(Cut, Spacing, Out);
			if (GetWorstTurnFrom(Out, Heading) <= Bound)
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * A chain's cells as a line: sampled evenly, its corners spread along it until no vertex turns by more than the
	 * bound, its two ends where they were. FVoxelConditioningLineShape::RoundCorners narrows its window toward the
	 * ends, so a corner a cell from an end (a chain of a few cells, the cell before a join) stays sharp; here the line
	 * is carried on past each end by its own mirror image through the end, so a corner near an end is spread across it
	 * and the end stays in place.
	 * @param Raw The cells' places, where distances are measured (a planet: their points on the datum sphere)
	 * @param Spacing The vertices' spacing
	 * @param MaxTurn The bound on a vertex's turn
	 * @param Distance The distance the first try spreads over
	 * @param SphereRadius A planet: the datum radius, to whose sphere every sampled and spread point is brought back (a
	 *                     mean of points on a sphere lies under it); 0 on a heightmap world
	 * @param StartHeading A heightmap world: the unit heading the line must leave its start on (the line before it goes on
	 *                     so, as where a reach leaves a ravine's line), with the turn from it bound as every vertex's;
	 *                     zero when the start's direction is free
	 * @param Out Receives the vertices
	 * @return Whether the line is within the bound (with the shape's margin)
	 */
	bool RoundChain(TConstArrayView<FVector> Raw, double Spacing, double MaxTurn, double Distance, double SphereRadius, const FVector2D& StartHeading,
		TArray<FVector>& Out)
	{
		using FShape = FVoxelConditioningLineShape;
		const auto OntoSphere = [SphereRadius](TArray<FVector>& Points)
		{
			if (SphereRadius > 0.0)
			{
				for (FVector& Point : Points)
				{
					Point = Point.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, FVector::UpVector) * SphereRadius;
				}
			}
		};
		TArray<FVector> Dense;
		FShape::ResampleEvenly(Raw, Spacing, Dense);
		OntoSphere(Dense);
		Out = Dense;
		const int32 Num = Dense.Num();
		if (!StartHeading.IsNearlyZero())
		{
			return RoundChainHolding(Dense, Spacing, MaxTurn, Distance, StartHeading.GetSafeNormal(), Out);
		}
		if (Num < 3 || FShape::GetWorstTurn(Out) <= FShape::BoundMargin * MaxTurn)
		{
			return Num >= 2;
		}
		TArray<FVector> Padded;
		TArray<FVector> Spread;
		TArray<FVector> Cut;
		for (int32 Try = 0; Try < 5; ++Try, Distance *= 1.5)
		{
			// Two passes of the average each reach a window's width: the mirror image is as long.
			const int32 Pad = FMath::Min(Num - 1, 2 * FMath::RoundToInt32(Distance / FMath::Max(Spacing, 1.0)) + 1);
			Padded.Reset(Num + 2 * Pad);
			for (int32 Index = Pad; Index >= 1; --Index)
			{
				Padded.Add(2.0 * Dense[0] - Dense[Index]);
			}
			Padded.Append(Dense);
			for (int32 Index = 1; Index <= Pad; ++Index)
			{
				Padded.Add(2.0 * Dense[Num - 1] - Dense[Num - 1 - Index]);
			}
			FShape::SpreadCorners(Padded, Spacing, Distance, Spread);
			Cut.Reset(Num);
			for (int32 Index = 0; Index < Num; ++Index)
			{
				Cut.Add(Spread[Pad + Index]);
			}
			Cut[0] = Dense[0];
			Cut[Num - 1] = Dense[Num - 1];
			OntoSphere(Cut);
			FShape::ResampleEvenly(Cut, Spacing, Out);
			OntoSphere(Out);
			if (FShape::GetWorstTurn(Out) <= FShape::BoundMargin * MaxTurn)
			{
				return true;
			}
		}
		return false;
	}
}

TSharedRef<const FVoxelHydrologySystem> FVoxelHydrology::BuildSystem(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Mouth,
	TConstArrayView<TSharedRef<const FVoxelHydrologyTrace>> Rivers)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_BuildSystem);
	using namespace VoxelHydrologyPrivate;
	using FShape = FVoxelConditioningLineShape;
	const FVoxelHydrologyGround& Ground = Heights.GetGround();
	const FVoxelHydrologyGrid& Grid = Heights.GetGrid();
	const bool bRadial = Ground.bRadial;
	const double CellSize = Heights.GetCellSize();
	const double Voxel = FMath::Max(Ground.VoxelSize, 1.0);
	const double Spacing = 2.0 * Voxel;
	const double BankWidth = Settings.BankWidthVoxels * Voxel;
	const double BankMargin = Settings.BankMarginVoxels * Voxel;
	// A water level from a line's height, and a place from a point where distances are measured.
	const double LevelBase = Ground.GetLevelBase();
	const FVoxelWaterFrame Frame = Ground.GetFrame();
	const auto PlaceOfPoint = [bRadial](const FVector& Point) { return bRadial ? Point.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, FVector::UpVector) : Point; };

	TSharedRef<FVoxelHydrologySystem> System = MakeShared<FVoxelHydrologySystem>();
	System->Mouth = Mouth;
	System->NumSprings = Rivers.Num();

	// The tree: every river's cells outside the kept lakes, each cell's way on, and how many springs drain through it.
	TMap<FIntPoint, FIntPoint> Next;
	TMap<FIntPoint, int32> Flow;
	TMap<FIntPoint, TArray<FIntPoint, TInlineAllocator<2>>> Before;
	TSet<FIntPoint> Starts;
	TMap<uint32, FVoxelWaterBody> LakeBodies;
	for (const TSharedRef<const FVoxelHydrologyTrace>& River : Rivers)
	{
		const FVoxelHydrologyTrace& Trace = River.Get();
		const int32 Num = Trace.Cells.Num();
		System->LongestRiver = FMath::Max(System->LongestRiver, Trace.Length);
		const auto KeptLake = [&Trace](int32 Index) -> const FVoxelHydrologyLake*
		{
			const int32 Lake = Trace.LakeOf[Index];
			return Lake != INDEX_NONE && Trace.Lakes[Lake]->bKept ? Trace.Lakes[Lake].Get() : nullptr;
		};
		const auto IsWet = [&](int32 Index)
		{
			const FVoxelHydrologyLake* Lake = KeptLake(Index);
			return Lake && IsUnderLake(*Lake, Heights, Trace.Cells[Index]);
		};
		for (const TSharedPtr<const FVoxelHydrologyLake>& Lake : Trace.Lakes)
		{
			if (Lake->bKept)
			{
				LakeBodies.Add(Lake->Body.Id, Lake->Body);
			}
		}

		// The pieces of the river between the kept lakes. A piece runs on into the lake it meets until two of its cells
		// lie under the water, and the piece after a lake starts a cell before the last of its cells under the water:
		// the reaches' ends lie in the lake.
		TArray<FIntPoint, TInlineAllocator<8>> Pieces;   // (first, last) indices
		int32 PieceStart = 0;
		for (int32 Index = 0; Index < Num;)
		{
			const FVoxelHydrologyLake* Lake = KeptLake(Index);
			if (!Lake)
			{
				++Index;
				continue;
			}
			int32 SpanEnd = Index;
			while (SpanEnd + 1 < Num && KeptLake(SpanEnd + 1) == Lake)
			{
				++SpanEnd;
			}
			int32 InEnd = SpanEnd;
			for (int32 At = Index, Wet = 0; At <= SpanEnd; ++At)
			{
				Wet += IsWet(At) ? 1 : 0;
				if (Wet >= 2)
				{
					InEnd = At;
					break;
				}
			}
			int32 OutStart = SpanEnd;
			for (int32 At = SpanEnd; At >= Index; --At)
			{
				if (IsWet(At))
				{
					OutStart = (At > Index && IsWet(At - 1)) ? At - 1 : At;
					break;
				}
			}
			const bool bGoesOn = SpanEnd + 1 < Num;
			if (!bGoesOn)
			{
				Pieces.Add(FIntPoint(PieceStart, InEnd));
				PieceStart = Num;
			}
			else if (InEnd + 1 < OutStart)
			{
				Pieces.Add(FIntPoint(PieceStart, InEnd));
				PieceStart = OutStart;
			}
			// else: a lake so small on this river's way that its two ends meet: the river runs through it.
			Index = SpanEnd + 1;
		}
		if (PieceStart < Num)
		{
			Pieces.Add(FIntPoint(PieceStart, Num - 1));
		}

		Starts.Add(Trace.Spring);
		bool bJoinedKnownWay = false;
		for (const FIntPoint& Piece : Pieces)
		{
			if (bJoinedKnownWay)
			{
				break;
			}
			// A piece wholly under a lake's water (a spring that stands in one) is no river.
			bool bDry = false;
			for (int32 Index = Piece.X; Index <= Piece.Y && !bDry; ++Index)
			{
				bDry = !IsWet(Index);
			}
			if (!bDry || Piece.Y <= Piece.X)
			{
				continue;
			}
			Starts.Add(Trace.Cells[Piece.X]);
			for (int32 Index = Piece.X; Index <= Piece.Y; ++Index)
			{
				const FIntPoint& Cell = Trace.Cells[Index];
				++Flow.FindOrAdd(Cell);
				if (Index == Piece.Y)
				{
					break;
				}
				const FIntPoint& Following = Trace.Cells[Index + 1];
				if (const FIntPoint* Known = Next.Find(Cell))
				{
					if (*Known != Following)
					{
						++System->NumConflicts;
						if (System->ConflictNote.IsEmpty())
						{
							const int32 LakeHere = Trace.LakeOf[Index];
							const int32 LakeNext = Trace.LakeOf[Index + 1];
							System->ConflictNote = FString::Printf(
								TEXT("from cell (%d, %d) one descent goes on to (%d, %d) and the descent of square (%d, %d) to (%d, %d) (its cell %d of %d; lake here %d%s, lake next %d; ground %.2f, %.2f, %.2f)"),
								Cell.X, Cell.Y, Known->X, Known->Y, Trace.Square.X, Trace.Square.Y, Following.X, Following.Y, Index, Num, LakeHere,
								LakeHere != INDEX_NONE ? *FString::Printf(TEXT(" (pit (%d, %d), rim %.2f, closed %d, %d cells, saddle (%d, %d), outlet (%d, %d))"),
									Trace.Lakes[LakeHere]->Pit.X, Trace.Lakes[LakeHere]->Pit.Y, Trace.Lakes[LakeHere]->RimLevel, Trace.Lakes[LakeHere]->Closed,
									Trace.Lakes[LakeHere]->Cells.Num(), Trace.Lakes[LakeHere]->Saddle.X, Trace.Lakes[LakeHere]->Saddle.Y,
									Trace.Lakes[LakeHere]->Outlet.X, Trace.Lakes[LakeHere]->Outlet.Y) : TEXT(""),
								LakeNext, Heights.At(Cell), Heights.At(*Known), Heights.At(Following));
						}
						// The way on from a cell is one: this river goes on by the way an earlier river (in the lattice's
						// order, so the same whichever region asks) gave the cell, and its spring drains down that way.
						FIntPoint On = *Known;
						for (int32 Guard = Next.Num() + 1; Guard > 0; --Guard)
						{
							++Flow.FindOrAdd(On);
							const FIntPoint* Way = Next.Find(On);
							if (!Way)
							{
								break;
							}
							On = *Way;
						}
						bJoinedKnownWay = true;
						break;
					}
					continue;
				}
				Next.Add(Cell, Following);
				Before.FindOrAdd(Following).AddUnique(Cell);
			}
		}
	}
	for (const TPair<FIntPoint, TArray<FIntPoint, TInlineAllocator<2>>>& Entry : Before)
	{
		if (Entry.Value.Num() >= 2)
		{
			Starts.Add(Entry.Key);
		}
	}

	// The chains, by their first cell.
	TArray<FIntPoint> StartCells = Starts.Array();
	StartCells.Sort([](const FIntPoint& A, const FIntPoint& B) { return CellLess(A, B); });
	TArray<FChain> Chains;
	TMap<FIntPoint, int32> ChainAt;
	for (const FIntPoint& Start : StartCells)
	{
		if (!Next.Contains(Start))
		{
			continue;
		}
		FChain& Chain = Chains.AddDefaulted_GetRef();
		Chain.Flow = FMath::Max(Flow.FindRef(Start), 1);
		Chain.Cells.Add(Start);
		FIntPoint At = Start;
		for (int32 Guard = Next.Num() + 1; Guard > 0; --Guard)
		{
			const FIntPoint* Way = Next.Find(At);
			if (!Way)
			{
				break;
			}
			At = *Way;
			Chain.Cells.Add(At);
			if (Starts.Contains(At) && Next.Contains(At))
			{
				Chain.bEndsAtJoin = true;
				break;
			}
		}
		ChainAt.Add(Start, Chains.Num() - 1);
	}
	for (int32 Index = 0; Index < Chains.Num(); ++Index)
	{
		if (Chains[Index].bEndsAtJoin)
		{
			if (const int32* Downstream = ChainAt.Find(Chains[Index].Cells.Last()))
			{
				Chains[Index].Downstream = *Downstream;
				Chains[*Downstream].Incoming.Add(Index);
			}
			else
			{
				Chains[Index].bEndsAtJoin = false;
			}
		}
	}
	if (Chains.Num() == 0)
	{
		System->Refused = TEXT("no river reach outside its lakes");
		return System;
	}

	// The water the reaches meet: the sea and the kept lakes on the rivers' ways, and the valley river a system ends in.
	TArray<FVoxelWaterBody> Bodies;
	LakeBodies.GenerateValueArray(Bodies);
	if (Ground.Valleys.IsValid() && Rivers.ContainsByPredicate([](const TSharedRef<const FVoxelHydrologyTrace>& River) { return River->End == EVoxelHydrologyEnd::ValleyRiver; }))
	{
		const FVector MouthAt = Heights.PlaceOf(Mouth);
		const double Near = 4.0 * Heights.GetCellSize();
		const FVoxelConditioningRegion Region = bRadial
			? FVoxelConditioningRegion::OfCap(MouthAt, Near / FMath::Max(Ground.PlanetRadius, 1.0))
			: FVoxelConditioningRegion::OfBox(FBox2D(FVector2D(MouthAt) - FVector2D(Near), FVector2D(MouthAt) + FVector2D(Near)));
		TArray<TSharedRef<const FVoxelHydrologySystem>> ValleyRivers;
		GatherValleyRivers(Settings, Ground, Region, nullptr, ValleyRivers);
		for (const TSharedRef<const FVoxelHydrologySystem>& River : ValleyRivers)
		{
			for (const FVoxelHydrologyReach& Reach : River->Reaches)
			{
				Bodies.Add(Reach.Body);
			}
		}
	}
	const FVoxelWaterLevels Water = FVoxelWaterLevels::Make(Ground.GetSea(), Frame, FVoxelWaterLevels::WholeWorld(), MoveTemp(Bodies));
	const auto GroundAt = [&Ground](const FVector& Place) { return Ground.HeightAt(Place); };
	const auto BodyLevelAt = [&Water](const FVector& Place, double GroundHeight) { return FVoxelRiverCourse::GetBodyLevelAt(Water, Place, GroundHeight); };

	FShape::FRiverProfileParams Params;
	Params.Depth = Settings.DepthVoxels * Voxel;
	Params.SurfaceUnderGround = Settings.SurfaceBelowGroundVoxels * Voxel;
	Params.BankMargin = BankMargin;
	Params.SmoothingDistance = Settings.SmoothingDistance;
	Params.HeadLength = Settings.HeadLength;
	Params.EndLength = Settings.HeadLength;
	Params.FalloffWidth = static_cast<float>(BankWidth);
	Params.VoxelSize = Voxel;
	if (Ground.bSea)
	{
		Params.MinSurface = Ground.SeaLevel - Params.BodyTuck;
	}
	if (Ground.bBlocks)
	{
		// A block world's bed steps a block a column at most, as a road's line does (D151).
		Params.MaxBedGrade = GetBlockBedGrade();
	}

	// The engine's own check of a bed's line: the bend bound above all (on a planet a segment's sag too, on a block
	// world a step of more than a block a column). The cut's cap is the profile's (MaxCutVoxels).
	FVoxelConditioningLineLimits Limits;
	Limits.VoxelSize = static_cast<float>(Voxel);
	Limits.bBlockWorld = Ground.bBlocks;
	Limits.PlanetRadius = bRadial ? Ground.PlanetRadius : 0.0;
	const double NoLevel = std::numeric_limits<double>::quiet_NaN();
	const double MaxCut = Settings.MaxCutVoxels * Voxel;

	// A river both steep and tightly curved breaks the bend bound however its bed is deepened: the system is then made
	// again with its corners spread wider, and refused when three widths do not do.
	constexpr int32 NumAttempts = 3;
	const double CornerCells[NumAttempts] = { 1.0, 2.0, 4.0 };
	const double BendDeepening[NumAttempts] = { 1.0, 1.5, 2.0 };

	// The cells the descents followed a ravine's line through (D238): each one's ravine and arc, the first river's
	// that has it. Empty on a world without ravines and wherever no descent followed one: those chains are made as ever.
	const FVoxelValleyNetwork* RavineNetwork = Ground.Valleys.IsValid() && !Ground.bBlocks && !bRadial && Ground.Valleys->HasRavines() ? Ground.Valleys.Get() : nullptr;
	TMap<FIntPoint, TPair<FIntPoint, double>> RavineCells;
	if (RavineNetwork)
	{
		for (const TSharedRef<const FVoxelHydrologyTrace>& River : Rivers)
		{
			for (int32 Index = 0; Index < River->RavineOf.Num() && Index < River->Cells.Num(); ++Index)
			{
				const int32 Ravine = River->RavineOf[Index];
				if (Ravine != INDEX_NONE && River->Ravines.IsValidIndex(Ravine) && !RavineCells.Contains(River->Cells[Index]))
				{
					RavineCells.Add(River->Cells[Index], TPair<FIntPoint, double>(River->Ravines[Ravine], River->RavineArc[Index]));
				}
			}
		}
	}
	const auto OnRavineAt = [RavineNetwork](const FVector& Place)
	{
		FVoxelRavineAt At;
		return RavineNetwork && RavineNetwork->FindRavineAt(Place, At);
	};

	for (int32 Attempt = 0; Attempt < NumAttempts; ++Attempt)
	{
	System->Reaches.Reset();
	System->Refused.Reset();
	System->DeepestCut = 0.0;
	System->NumRavineRuns = 0;
	System->NumRavineRunsUnlined = 0;
	FString BendFault;

	// Each chain's line: the cells' places with their corners rounded, a vertex every two voxels, and the ground and
	// the bodies read along it. A chain that joins another on a ravine is given the joined chain's line (JoinLine) when
	// its own, made without it, ends in no water there (below).
	const auto MakeLine = [&](FChain& Chain, TConstArrayView<FVector> JoinLine)
	{
		Chain.Points.Reset();
		Chain.Ground.Reset();
		Chain.BodyLevels.Reset();
		Chain.Arrival = NoLevel;
		Chain.StartLevel = NoLevel;
		Chain.HalfWidth = Voxel * FMath::Min(static_cast<double>(Settings.MaxHalfWidthVoxels),
			Settings.HalfWidthVoxels * (1.0 + Settings.HalfWidthGrowth * FMath::Log2(static_cast<double>(Chain.Flow))));
		Chain.Zones.Reset();
		Chain.RavineFault.Reset();
		Chain.NumRavineRuns = 0;
		Chain.NumRavineRunsUnlined = 0;
		Chain.RavineRuns.Reset();
		TArray<FVector> Raw;
		Raw.Reserve(Chain.Cells.Num());
		for (const FIntPoint& Cell : Chain.Cells)
		{
			Raw.Add(Grid.PointOf(Heights.PlaceOf(Cell)));
		}
		const double MaxTurn = FShape::GetMaxTurnForReach(Spacing, Chain.HalfWidth + BankWidth);
		const bool bOnRavine = RavineCells.Num() > 0 && Chain.Cells.ContainsByPredicate([&RavineCells](const FIntPoint& Cell) { return RavineCells.Contains(Cell); });
		if (bOnRavine)
		{
			// A chain whose descents followed a ravine: its runs on the ravines' lines, the rest rounded (D238)
			TArray<VoxelHydrologyRavines::FChainCell> RavineChain;
			RavineChain.Reserve(Chain.Cells.Num());
			for (int32 Index = 0; Index < Chain.Cells.Num(); ++Index)
			{
				VoxelHydrologyRavines::FChainCell& Cell = RavineChain.AddDefaulted_GetRef();
				Cell.Cell = Chain.Cells[Index];
				Cell.Place = Raw[Index];
				if (const TPair<FIntPoint, double>* On = RavineCells.Find(Chain.Cells[Index]))
				{
					Cell.bOnRavine = true;
					Cell.Seed = On->Key;
					Cell.Arc = On->Value;
				}
			}
			VoxelHydrologyRavines::FChainLine Line;
			// A chain that joins another on a ravine ends in the joined reach's water: within its half width of the line
			const double JoinWithin = Chain.bEndsAtJoin && Chains.IsValidIndex(Chain.Downstream) ? Voxel * FMath::Min(static_cast<double>(Settings.MaxHalfWidthVoxels),
				Settings.HalfWidthVoxels * (1.0 + Settings.HalfWidthGrowth * FMath::Log2(static_cast<double>(Chains[Chain.Downstream].Flow)))) : 0.0;
			VoxelHydrologyRavines::MakeChainLine(*RavineNetwork, RavineChain, Spacing, MaxTurn, Voxel, CellSize * CornerCells[Attempt], Attempt > 0, Attempt + 1 == NumAttempts, JoinWithin, JoinLine,
				[&Grid](const FVector& Place) { return Grid.CellAt(Place); },
				[&](TConstArrayView<FVector> Piece, const FVector2D& StartHeading, TArray<FVector>& OutRounded)
				{
					return RoundChain(Piece, Spacing, MaxTurn, CellSize * CornerCells[Attempt], 0.0, StartHeading, OutRounded);
				},
				Line);
			Chain.Points = MoveTemp(Line.Points);
			Chain.Zones = MoveTemp(Line.Zones);
			Chain.bRounded = Line.bWithinBound;
			Chain.RavineFault = MoveTemp(Line.Fault);
			Chain.NumRavineRuns = Line.NumRuns;
			Chain.NumRavineRunsUnlined = Line.NumUnlined;
			for (const VoxelHydrologyRavines::FChainLine::FRun& Run : Line.Runs)
			{
				Chain.RavineRuns.Add({ Run.Seed, Run.bLined, Run.bJoin, Run.FirstVertex, Run.LastVertex, Run.ArcVertex, Run.LineVertex });
			}
		}
		else
		{
			Chain.bRounded = RoundChain(Raw, Spacing, MaxTurn, CellSize * CornerCells[Attempt], bRadial ? Ground.PlanetRadius : 0.0, FVector2D::ZeroVector, Chain.Points);
		}
		Chain.Ground.Reserve(Chain.Points.Num());
		Chain.BodyLevels.Reserve(Chain.Points.Num());
		Chain.Ups.Reset();
		for (const FVector& Point : Chain.Points)
		{
			const FVector Place = PlaceOfPoint(Point);
			const double Height = GroundAt(Place);
			Chain.Ground.Add(Height);
			Chain.BodyLevels.Add(BodyLevelAt(Place, Height));
			if (bRadial)
			{
				Chain.Ups.Add(Place);
			}
		}
	};
	for (FChain& Chain : Chains)
	{
		MakeLine(Chain, TConstArrayView<FVector>());
	}
	if (RavineNetwork)
	{
		// A join on a ravine whose line came down the wall onto the line where no reach's water lies (upstream of the
		// joined reach's start with no other reach down the line there, or past where the joined reach leaves the
		// ravine) is made again ending in the joined reach's water.
		const auto NearLine = [](TConstArrayView<FVector> Line, const FVector2D& Point, double Within)
		{
			for (int32 Index = 1; Index < Line.Num(); ++Index)
			{
				const FVector2D A(Line[Index - 1]), B(Line[Index]);
				const FVector2D Closest = FMath::ClosestPointOnSegment2D(Point, A, B);
				if (FVector2D::Distance(Closest, Point) <= Within)
				{
					return true;
				}
			}
			return false;
		};
		for (int32 Index = 0; Index < Chains.Num(); ++Index)
		{
			FChain& Chain = Chains[Index];
			if (Chain.Zones.Num() == 0 || !Chain.bEndsAtJoin || !Chains.IsValidIndex(Chain.Downstream) || Chain.Points.Num() < 2 || !RavineCells.Contains(Chain.Cells.Last()))
			{
				continue;
			}
			const FChain& Down = Chains[Chain.Downstream];
			const FVector2D End(Chain.Points.Last());
			bool bInWater = NearLine(Down.Points, End, Down.HalfWidth + BankWidth);
			for (int32 Other = 0; Other < Chains.Num() && !bInWater; ++Other)
			{
				bInWater = Other != Index && Chains[Other].Downstream == Chain.Downstream && NearLine(Chains[Other].Points, End, Chains[Other].HalfWidth + BankWidth);
			}
			if (!bInWater)
			{
				MakeLine(Chain, Down.Points);
			}
		}
		for (const FChain& Chain : Chains)
		{
			System->NumRavineRuns += Chain.NumRavineRuns;
			System->NumRavineRunsUnlined += Chain.NumRavineRunsUnlined;
		}
	}

	// A chain's profile. A chain other chains end at starts at the lowest surface they arrive with (StartLevel); a chain
	// that ends at a join lies, over its last bank's width, in the reach it joins (EndLevel).
	const auto MakeProfile = [&](const FChain& Chain, double EndLevel)
	{
		const int32 Num = Chain.Points.Num();
		TArray<double> BodyLevels = Chain.BodyLevels;
		if (!FMath::IsNaN(Chain.StartLevel) && Num > 0)
		{
			// The profile holds a vertex in a body a tuck under that body's level: the level given is the tuck over the
			// surface the chain starts at.
			BodyLevels[0] = Chain.StartLevel + Params.BodyTuck;
		}
		if (!FMath::IsNaN(EndLevel))
		{
			double Along = 0.0;
			for (int32 Index = Num - 1; Index >= 1; --Index)
			{
				BodyLevels[Index] = FMath::IsNaN(BodyLevels[Index]) ? EndLevel : FMath::Max(BodyLevels[Index], EndLevel);
				Along += FVector::Dist(Chain.Points[Index], Chain.Points[Index - 1]);
				if (Along > BankWidth)
				{
					break;
				}
			}
		}
		FShape::FRiverProfileParams ChainParams = Params;
		ChainParams.HalfWidth = static_cast<float>(Chain.HalfWidth);
		ChainParams.MaxBendDeepening = BendDeepening[Attempt];
		ChainParams.Zones = Chain.Zones;
		if (Num > 0 && !FMath::IsNaN(BodyLevels[Num - 1]))
		{
			// The reach comes to the water it ends in at that water's level, as it comes to the sea's: ground a little
			// over a lake's level would else put the surface under the lake's just before it, and the lake's water
			// would stand over the river's where the footprints meet. Water whose level falls along the chain's tail in
			// it (a valley river the brook runs into downstream) is met at its highest there, where the reach enters
			// it: the reach is cut a few vertices in, and a bound from the tail's last point, further down the river,
			// left it under the river's water where it ends (G268)
			double EndBody = BodyLevels[Num - 1];
			for (int32 Index = Num - 2; Index >= 0 && !FMath::IsNaN(BodyLevels[Index]); --Index)
			{
				EndBody = FMath::Max(EndBody, BodyLevels[Index]);
			}
			ChainParams.MinSurface = FMath::Max(ChainParams.MinSurface, EndBody - ChainParams.BodyTuck);
		}
		// The banks where the river will have them: the floor narrows at a head, which the taper of a first profile over
		// level banks gives.
		const TArray<double> Taper = FShape::MakeRiverProfile(Chain.Points, Chain.Ground, Chain.Ground, TConstArrayView<double>(), BodyLevels, ChainParams).Taper;
		TArray<double> Floors;
		Floors.Reserve(Num);
		for (int32 Index = 0; Index < Num; ++Index)
		{
			Floors.Add(Chain.HalfWidth * (Taper.IsValidIndex(Index) ? Taper[Index] : 1.0));
		}
		TArray<double> BankGround;
		if (Chain.Zones.Num() > 0)
		{
			// On a ravine: off one no bank read inside one (D238); on a wall the banks across the water there, and the
			// rim's vertex reading the ravine (G390), by the tier of rules the chain is made with
			FVoxelRiverCourse::ReadBanks(Chain.Points, Chain.Ups, Floors, BankWidth, Voxel, BankMargin, Chain.Zones, OnRavineAt,
				Chain.BankRules, GroundAt, BodyLevelAt, BankGround);
		}
		else
		{
			FVoxelRiverCourse::ReadBanks(Chain.Points, Chain.Ups, Floors, BankWidth, Voxel, BankMargin, GroundAt, BodyLevelAt, BankGround);
		}
		return FShape::MakeRiverProfile(Chain.Points, Chain.Ground, BankGround, TConstArrayView<double>(), BodyLevels, ChainParams);
	};

	// The order the chains are made in: from the springs down.
	TArray<int32> Order;
	{
		TArray<int32> Pending;
		TArray<uint8> State;
		State.Init(0, Chains.Num());
		for (int32 Root = 0; Root < Chains.Num(); ++Root)
		{
			if (State[Root] != 0)
			{
				continue;
			}
			Pending.Add(Root);
			while (Pending.Num() > 0)
			{
				const int32 Index = Pending.Last();
				if (State[Index] == 0)
				{
					State[Index] = 1;
					for (const int32 Incoming : Chains[Index].Incoming)
					{
						if (State[Incoming] == 0)
						{
							Pending.Add(Incoming);
						}
					}
				}
				else
				{
					Pending.Pop(EAllowShrinking::No);
					if (State[Index] == 1)
					{
						State[Index] = 2;
						Order.Add(Index);
					}
				}
			}
		}
	}
	// The tiers of bank rules on a ravine, in the order they are tried (G390): mended, the walls alone mended, version 2's.
	using ERules = FVoxelRiverCourse::ERavineBankRules;
	const auto RulesName = [](ERules Rules) { return Rules == ERules::Mended ? TEXT("the mended") : Rules == ERules::WallsOnly ? TEXT("the walls-only") : TEXT("version 2's"); };
	const auto NextRules = [](ERules Rules) { return Rules == ERules::Mended ? ERules::WallsOnly : ERules::Version2; };
	// A chain's profile on a ravine is made with its tier of rules; one whose bed that tier would cut past the cap is
	// made again with each later tier, and kept with the first that passes (the chain falls back). The levels handed on
	// down the chains are the profile kept.
	const auto FallBack = [&](FChain& Chain, FShape::FRiverProfile& Profile, double EndLevel)
	{
		if (Chain.Zones.Num() == 0 || Profile.DeepestCut <= MaxCut)
		{
			return;
		}
		const ERules Made = Chain.BankRules;
		const double MadeCut = Profile.DeepestCut;
		while (Chain.BankRules != ERules::Version2)
		{
			Chain.BankRules = NextRules(Chain.BankRules);
			FShape::FRiverProfile Later = MakeProfile(Chain, EndLevel);
			if (Later.DeepestCut <= MaxCut)
			{
				Profile = MoveTemp(Later);
				UE_LOG(LogVoxelGeneration, Log, TEXT("Hydrology: the river reach from cell (%d, %d) of the system at mouth (%d, %d) is made with %s banks: %s read would cut its bed %.0f uu under the ground (the cap is %.0f) (G390)"),
					Chain.Cells[0].X, Chain.Cells[0].Y, System->Mouth.X, System->Mouth.Y, RulesName(Chain.BankRules), RulesName(Made), MadeCut, MaxCut);
				return;
			}
		}
		Chain.BankRules = Made;
	};
	// One pass over the chains: the profiles, then the reaches. Every chain on a ravine starts at the tier From.
	const auto MakeReaches = [&](ERules From)
	{
	System->Reaches.Reset();
	System->Refused.Reset();
	System->DeepestCut = 0.0;
	BendFault.Reset();
	for (FChain& Chain : Chains)
	{
		Chain.Arrival = NoLevel;
		Chain.StartLevel = NoLevel;
		Chain.BankRules = From;
	}
	// First the surfaces the chains arrive with, from the springs down: a chain's start is the lowest of the chains
	// that end at it, so the surface never rises from one reach to the next.
	for (const int32 Index : Order)
	{
		FChain& Chain = Chains[Index];
		for (const int32 Incoming : Chain.Incoming)
		{
			const double Arrival = Chains[Incoming].Arrival;
			if (!FMath::IsNaN(Arrival))
			{
				Chain.StartLevel = FMath::IsNaN(Chain.StartLevel) ? Arrival : FMath::Min(Chain.StartLevel, Arrival);
			}
		}
		if (Chain.Points.Num() >= 2)
		{
			Chain.FirstProfile = MakeProfile(Chain, NoLevel);
			FallBack(Chain, Chain.FirstProfile, NoLevel);
			if (Chain.FirstProfile.Surface.Num() > 0)
			{
				Chain.Arrival = Chain.FirstProfile.Surface.Last();
			}
		}
	}

	// Then each chain's river reach and bed.
	for (const int32 Index : Order)
	{
		FChain& Chain = Chains[Index];
		if (!Chain.RavineFault.IsEmpty())
		{
			BendFault = FString::Printf(TEXT("the river reach from cell (%d, %d) %s"), Chain.Cells[0].X, Chain.Cells[0].Y, *Chain.RavineFault);
			break;
		}
		if (Chain.Points.Num() < 2)
		{
			System->Refused = TEXT("a river reach of one place");
			break;
		}
		if (!Chain.bRounded)
		{
			BendFault = FString::Printf(TEXT("the river reach from cell (%d, %d) bends more sharply than a bed's line may"), Chain.Cells[0].X, Chain.Cells[0].Y);
			break;
		}
		const double EndLevel = Chain.Downstream != INDEX_NONE ? Chains[Chain.Downstream].StartLevel : NoLevel;
		FVoxelHydrologyReach Reach;
		Reach.StartCell = Chain.Cells[0];
		Reach.Flow = Chain.Flow;
		Reach.bEndsAtJoin = Chain.Downstream != INDEX_NONE;
		Reach.RavineRuns = Chain.RavineRuns;
		// A chain that ends in the sea or a lake was given its whole profile above; one that ends at a join is made
		// again with its last vertices in the reach it joins.
		Reach.Profile = FMath::IsNaN(EndLevel) ? Chain.FirstProfile : MakeProfile(Chain, EndLevel);
		if (!FMath::IsNaN(EndLevel))
		{
			// The arrival handed down was this chain's first profile's; the reach is made by the chain's rules too, and
			// falls back here when only its end in the reach it joins takes the bed past the cap.
			FallBack(Chain, Reach.Profile, EndLevel);
		}
		Reach.BankRules = Chain.BankRules;
		Reach.Zones = Chain.Zones;
		const FShape::FRiverProfile& Profile = Reach.Profile;
		if (Profile.Num < 2)
		{
			System->Refused = TEXT("a river reach with no vertex outside the water it meets");
			break;
		}
		if (Profile.DeepestCut > MaxCut)
		{
			System->Refused = FString::Printf(TEXT("the bed of the river reach from cell (%d, %d) would lie %.0f uu under the ground (the cap is %.0f)"),
				Chain.Cells[0].X, Chain.Cells[0].Y, Profile.DeepestCut, MaxCut);
			break;
		}
		System->DeepestCut = FMath::Max(System->DeepestCut, Profile.DeepestCut);

		// The bed, a lower-only line, and the river reach on the same vertices. A line's half width must be over
		// nothing, so the bed's is a unit where the river narrows to nothing (a head): the footprint there is the bank.
		FVoxelConditioningLineParams& Bed = Reach.BedParams;
		Bed.FalloffWidth = static_cast<float>(BankWidth);
		Bed.Strength = 1.0f;
		Bed.Blend = EVoxelConditioningLineBlend::LowerOnly;
		Bed.Id = MakeBedLineId(Reach.StartCell, bRadial);
		Bed.bRadial = bRadial;
		Bed.Surface.BandMaterialID = Settings.BedMaterialID;
		Bed.Surface.MinCaveDepth = Settings.BedMinCaveDepth;
		Bed.Surface.ClearHalfWidth = static_cast<float>(Chain.HalfWidth + 0.5 * BankWidth);
		Bed.Vertices.Reserve(Profile.Num);
		TArray<FVoxelWaterReachVertex> Vertices;
		Vertices.Reserve(Profile.Num);
		for (int32 Vertex = Profile.First; Vertex < Profile.First + Profile.Num; ++Vertex)
		{
			const double Half = Chain.HalfWidth * Profile.Taper[Vertex];
			// A vertex's position is its place: the column, or on a planet the direction. A bed's target is a line's
			// height, a river reach's levels are water levels.
			const FVector Place = PlaceOfPoint(Chain.Points[Vertex]);
			Bed.Vertices.Add(FVoxelConditioningLineVertex(Place, static_cast<float>(Profile.Bed[Vertex]), static_cast<float>(FMath::Max(Half, 1.0))));
			// On a wall the water is the core's width, where its banks were read (G390's mended rules); elsewhere, and
			// on a chain made with version 2's rules, the core and the bank.
			const bool bWallCore = Chain.BankRules != ERules::Version2 && Chain.Zones.IsValidIndex(Vertex) && Chain.Zones[Vertex] == FVoxelConditioningLineShape::ERiverProfileZone::Wall;
			Vertices.Add(FVoxelWaterReachVertex(Place, Profile.Bed[Vertex] + LevelBase, Profile.Surface[Vertex] + LevelBase, bWallCore ? Half : Half + BankWidth));
			if (Vertex > Profile.First)
			{
				Reach.Length += FVector::Dist(Chain.Points[Vertex], Chain.Points[Vertex - 1]);
			}
		}
		// A reach whose line comes down a ravine's wall marks its steep stretches: the water on the wall is no water to
		// the game layer (D238). Any other reach is never steep.
		bool bOnWall = false;
		for (int32 Vertex = Profile.First; Vertex < Profile.First + Profile.Num && !bOnWall; ++Vertex)
		{
			bOnWall = Chain.Zones.IsValidIndex(Vertex) && Chain.Zones[Vertex] == FVoxelConditioningLineShape::ERiverProfileZone::Wall;
		}
		const TSharedRef<const FVoxelWaterReach> Shape = FVoxelWaterReach::Make(MoveTemp(Vertices), bRadial, Settings.FlowSpeed, bOnWall);
		if (Shape->NumSegments() < 1)
		{
			System->Refused = TEXT("a river reach of one place");
			break;
		}
		Reach.Bed = FVoxelConditioningLine::Make(Bed);
		for (const FString& Warning : Reach.Bed->GetWarnings(Limits))
		{
			// A head narrows the floor to nothing on purpose.
			if (!Profile.bStartsInBody && Warning.Contains(TEXT("the levelled core is")))
			{
				continue;
			}
			BendFault = FString::Printf(TEXT("the bed of the river reach from cell (%d, %d): %s"), Chain.Cells[0].X, Chain.Cells[0].Y, *Warning);
			break;
		}
		if (!BendFault.IsEmpty())
		{
			break;
		}
		Reach.Body = FVoxelWaterBody::MakeReach(MakeReachId(Ground.Seed, Reach.StartCell), Shape, Frame);
		System->Reaches.Add(MoveTemp(Reach));
	}
	}; // MakeReaches
	// The tiers in order, each whole (G390): a tier that does not make the system on this attempt (a bed past the cap
	// with its chains' own fall-backs too, or any other fault) gives way to the next. The last, version 2's, makes it as
	// the ravine network's version 2 made it on this attempt, so no system that version kept is refused now.
	const bool bOnRavine = Chains.ContainsByPredicate([](const FChain& Chain) { return Chain.Zones.Num() > 0; });
	FString FirstFault;
	for (ERules From = ERules::Mended;; From = NextRules(From))
	{
		MakeReaches(From);
		System->BankRules = From;
		const bool bMade = System->Refused.IsEmpty() && BendFault.IsEmpty();
		if (bMade && From != ERules::Mended)
		{
			UE_LOG(LogVoxelGeneration, Log, TEXT("Hydrology: the system at mouth (%d, %d) is made with %s banks on attempt %d: with the mended ones %s (G390)"),
				System->Mouth.X, System->Mouth.Y, RulesName(From), Attempt + 1, *FirstFault);
		}
		if (bMade || !bOnRavine || From == ERules::Version2)
		{
			break;
		}
		if (FirstFault.IsEmpty())
		{
			FirstFault = !System->Refused.IsEmpty() ? System->Refused : BendFault;
		}
	}
	System->NumAttempts = Attempt + 1;
	if (BendFault.IsEmpty())
	{
		break;
	}
	if (Attempt + 1 == NumAttempts)
	{
		System->Refused = BendFault;
	}
	} // the attempts
	if (!System->Refused.IsEmpty())
	{
		// Whole or not at all: a reach left out would leave the ones above it ending on land.
		System->Reaches.Reset();
		System->DeepestCut = 0.0;
	}
	else
	{
		System->Reaches.Sort([](const FVoxelHydrologyReach& A, const FVoxelHydrologyReach& B) { return CellLess(A.StartCell, B.StartCell); });
	}
	return System;
}

// ==================== A region ====================

void FVoxelHydrology::BuildRegion(const FVoxelHydrologySettings& InSettings, const FVoxelHydrologyGround& Ground, const FVoxelConditioningRegion& Region,
	IVoxelHydrologyCache* Cache, FVoxelHydrologyRegion& Out)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_BuildRegion);
	using namespace VoxelHydrologyPrivate;
	Out = FVoxelHydrologyRegion();
	// A region of the world's own kind: a cap on a planet, a box on a heightmap world.
	if (!Ground.IsValid() || Region.bEverywhere || Region.bCap != Ground.bRadial || (!Region.bCap && !Region.Box.bIsValid))
	{
		return;
	}
	const FVoxelHydrologySettings Settings = Sanitize(InSettings, Ground);
	FVoxelHydrologyHeights Heights(Ground, Settings);
	const double CellSize = Heights.GetCellSize();
	const double MouthReach = Settings.MaxRiverLength + CellSize;

	// Every spring a body of the region may depend on: its descent, the kept lakes on its way, and, when it is a river
	// whose mouth is near enough for one of its reaches to come here, its system.
	TArray<FIntPoint> Squares;
	GetSquaresFor(Settings, Ground, Region, Squares);
	TMap<FIntPoint, TArray<TSharedRef<const FVoxelHydrologyTrace>>> ByMouth;
	TMap<uint32, TSharedRef<const FVoxelHydrologyLake>> Lakes;
	{
		for (const FIntPoint& Square : Squares)
		{
			++Out.NumSquares;
			TSharedPtr<const FVoxelHydrologyTrace> Trace = Cache ? Cache->FindTrace(Square) : nullptr;
			if (!Trace.IsValid())
			{
				const TSharedRef<const FVoxelHydrologyTrace> Made = TraceSpring(Settings, Heights, Square, Cache);
				Trace = Cache ? Cache->StoreTrace(Made).ToSharedPtr() : Made.ToSharedPtr();
				++Out.NumTraced;
			}
			if (Trace->End == EVoxelHydrologyEnd::NoSpring)
			{
				continue;
			}
			++Out.NumSprings;
			for (const TSharedPtr<const FVoxelHydrologyLake>& Lake : Trace->Lakes)
			{
				if (Lake->bKept && !Lakes.Contains(Lake->Body.Id) && MeetsRegion(Lake->Body, Region, Ground))
				{
					Lakes.Add(Lake->Body.Id, Lake.ToSharedRef());
				}
			}
			if (Trace->bKept)
			{
				++Out.NumRivers;
				if (DistanceToRegion(Region, Ground, Heights.PlaceOf(Trace->Mouth)) <= MouthReach)
				{
					ByMouth.FindOrAdd(Trace->Mouth).Add(Trace.ToSharedRef());
				}
			}
		}
	}

	Lakes.GenerateValueArray(Out.Lakes);
	Out.Lakes.Sort([](const TSharedRef<const FVoxelHydrologyLake>& A, const TSharedRef<const FVoxelHydrologyLake>& B) { return A->Body.Id < B->Body.Id; });

	TArray<FIntPoint> Mouths;
	ByMouth.GenerateKeyArray(Mouths);
	Mouths.Sort([](const FIntPoint& A, const FIntPoint& B) { return CellLess(A, B); });
	for (const FIntPoint& Mouth : Mouths)
	{
		TSharedPtr<const FVoxelHydrologySystem> System = Cache ? Cache->FindSystem(Mouth) : nullptr;
		if (!System.IsValid())
		{
			TArray<TSharedRef<const FVoxelHydrologyTrace>>& Rivers = ByMouth[Mouth];
			Rivers.Sort([](const TSharedRef<const FVoxelHydrologyTrace>& A, const TSharedRef<const FVoxelHydrologyTrace>& B) { return CellLess(A->Square, B->Square); });
			const TSharedRef<const FVoxelHydrologySystem> Made = BuildSystem(Settings, Heights, Mouth, Rivers);
			System = Cache ? Cache->StoreSystem(Made).ToSharedPtr() : Made.ToSharedPtr();
			++Out.NumSystemsBuilt;
		}
		if (!System->Refused.IsEmpty())
		{
			++Out.NumRefused;
			Out.Refused.Add(System.ToSharedRef());
		}
		for (const FVoxelHydrologyReach& Reach : System->Reaches)
		{
			if (MeetsRegion(Reach.Body, Region, Ground) || (Reach.Bed.IsValid() && MeetsRegion(*Reach.Bed, Region, Ground)))
			{
				Out.Systems.Add(System.ToSharedRef());
				break;
			}
		}
	}

	// The valley rivers that reach the region (the valleys plan, D179): a piece a valley link, after the brooks' systems
	if (Ground.Valleys.IsValid())
	{
		TArray<TSharedRef<const FVoxelHydrologySystem>> ValleyRivers;
		GatherValleyRivers(Settings, Ground, Region, Cache, ValleyRivers);
		for (const TSharedRef<const FVoxelHydrologySystem>& River : ValleyRivers)
		{
			for (const FVoxelHydrologyReach& Reach : River->Reaches)
			{
				if (MeetsRegion(Reach.Body, Region, Ground) || (Reach.Bed.IsValid() && MeetsRegion(*Reach.Bed, Region, Ground)))
				{
					Out.Systems.Add(River);
					break;
				}
			}
		}
	}
	Out.NumSamples = Heights.GetNumSamples();
}
