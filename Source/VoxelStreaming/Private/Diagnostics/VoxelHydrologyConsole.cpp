// Copyright Daniel Raquel. All Rights Reserved.

// The generated hydrology's survey (Documentation/HYDROLOGY_PLAN.md, H7): what the generator makes over a window of a
// play world, checked against the rules that keep a river watertight, with a digest two machines compare.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "Diagnostics/VoxelHydrologyMadeGround.h"
#include "Diagnostics/VoxelHydrologyRavineSurvey.h"
#include "VoxelHydrologyNetwork.h"
#include "VoxelHydrologyRavines.h"
#include "VoxelRiverCourse.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "Async/ParallelFor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "ImageUtils.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/UObjectIterator.h"

#if !UE_BUILD_SHIPPING

namespace VoxelHydrologyConsole
{
	const TCHAR* NetName(const UWorld* World)
	{
		switch (World->GetNetMode())
		{
		case NM_DedicatedServer: return TEXT("Server");
		case NM_ListenServer: return TEXT("Listen");
		case NM_Client: return TEXT("Client");
		default: return TEXT("Standalone");
		}
	}

	/**
	 * The survey's window: a square of the world round a place. On a heightmap world its coordinates are world X and Y;
	 * on a planet the square lies on the plane tangent at the place and its coordinates run east and north of it, a
	 * point of it standing for the direction whose datum point lies over it.
	 */
	struct FWindow
	{
		bool bRadial = false;
		FVector Up = FVector::UpVector;
		FVector East = FVector::ForwardVector;
		FVector North = FVector::RightVector;
		double Radius = 1.0;
		FBox2D Box = FBox2D(ForceInit);

		FVector2D ToWindow(const FVector& Place) const
		{
			return bRadial ? FVector2D(Radius * FVector::DotProduct(Place, East), Radius * FVector::DotProduct(Place, North)) : FVector2D(Place.X, Place.Y);
		}

		FVector FromWindow(const FVector2D& Point) const
		{
			if (!bRadial)
			{
				return FVector(Point.X, Point.Y, 0.0);
			}
			const double U = FMath::Clamp(Point.X / Radius, -1.0, 1.0);
			const double V = FMath::Clamp(Point.Y / Radius, -1.0, 1.0);
			return East * U + North * V + Up * FMath::Sqrt(FMath::Max(0.0, 1.0 - U * U - V * V));
		}

		bool IsInside(const FVector& Place) const
		{
			return (!bRadial || FVector::DotProduct(Place, Up) > 0.0) && Box.IsInside(ToWindow(Place));
		}
	};

	/** One point of a reach's footprint edge whose surface stands over the ground and any other water there (G390). */
	struct FEdgePoint
	{
		uint32 ReachId = 0;
		int32 Vertex = 0;
		/** Which edge, looking downstream: +1 the right (up crossed with the line's direction), -1 the left */
		int32 Side = 0;
		FVector2D At = FVector2D::ZeroVector;
		FVector World = FVector::ZeroVector;
		double Surface = 0.0;
		double GroundHeight = 0.0;
		double Other = 0.0;
		double Excess = 0.0;
		/** On a stretch the game layer takes for a sheet on a wall: a steep-marked reach whose segment beside the vertex falls more than FVoxelWaterReach::SteepSlope */
		bool bSteep = false;
		/** On a world with ravines, what the vertex lies on by its place: O off a ravine, W on a wall, F on a floor (G390); O elsewhere */
		TCHAR Zone = TEXT('O');
		/** What the vertex lies on by its chain's zones (FVoxelHydrologyReach::Zones): O, W or F; - off the ravines */
		TCHAR ChainZone = TEXT('-');
		/** An Open vertex of its chain directly next to a Wall vertex (the rim, G390) */
		bool bRim = false;
		/** The tier of bank rules the reach was made with (FVoxelHydrologyReach::BankRules): mended, walls, v2; none off the ravines */
		const TCHAR* Tier = TEXT("none");
		/** The made top at the point (GetGeneratedReliefTop), the other water there over it and the surface over the higher of the two: set for the made ground's list alone */
		double MadeGround = 0.0;
		double MadeOther = 0.0;
		double MadeExcess = 0.0;
		/** The relief's amplitude of the made top's column: at or under VoxelHydrologyMadeGround::NoReliefAmplitudeUU the relief moves nothing there */
		float MadeAmplitude = 0.0f;
	};

	/** The survey's name of a reach's tier of bank rules (G390): none off the ravines */
	static const TCHAR* TierName(const FVoxelHydrologyReach& Reach)
	{
		using ERules = FVoxelRiverCourse::ERavineBankRules;
		return Reach.Zones.Num() == 0 ? TEXT("none") : Reach.BankRules == ERules::Mended ? TEXT("mended") : Reach.BankRules == ERules::WallsOnly ? TEXT("walls") : TEXT("v2");
	}

	/**
	 * Surveys a window of one play world's generated hydrology, and writes its picture and its numbers to Saved/Hydro and
	 * its counts to the log.
	 *
	 * On a world whose readers answer with the 3D relief (UVoxelChunkManager::HasGeneratedRelief) the reaches' footprint
	 * edge points are counted a second time against the made ground (D435): the water's level over the made top at the
	 * point (GetGeneratedReliefTop: the relief's, and on a block world the top face of the column's highest block, the
	 * brook's bed and any other conditioning in it) and any other water there. The numbers then hold edges_over_made
	 * beside edge_over, edge_made_worst_uu and edge_made_list (every such point with its place, the worst first), and the
	 * log line holds the count. The made ground includes the brooks' beds and the height does not, so a point over the made
	 * ground alone need not be the relief's doing: each listed point carries its column's amplitude and its class (steep,
	 * zone, chain_zone, rim, tier, as edge_list's), and edges_over_made_no_relief, in the numbers and the log line, counts
	 * the points at an amplitude of none (at or under VoxelHydrologyMadeGround::NoReliefAmplitudeUU), which the relief did
	 * not lower. A larger amplitude does not by itself prove that the relief lowered the bank. On any other world neither the
	 * numbers nor the log line holds anything of it.
	 *
	 * @param Manager The play world's chunk manager
	 * @param Network Its hydrology network
	 * @param CentrePlace The window's middle: world X and Y, or on a planet the direction from the centre
	 * @param InHalf Half the window's side
	 * @param Tag The files' name
	 * @param EdgeThreshold How far the surface must stand over the ground at an edge point for the point to count
	 */
	void Survey(UVoxelChunkManager& Manager, FVoxelHydrologyNetwork& Network, const FVector& CentrePlace, double InHalf, const FString& Tag, double EdgeThreshold)
	{
		const UWorld* World = Manager.GetWorld();
		const UVoxelWorldConfiguration* Config = Manager.GetConfiguration();
		const FVoxelHydrologyGround& Ground = Network.GetGround();
		const FVoxelHydrologySettings& Settings = Network.GetSettings();
		const FVoxelHydrologyGrid Grid(Ground, Settings);
		const double Voxel = FMath::Max(Ground.VoxelSize, 1.0);
		const double BankWidth = Settings.BankWidthVoxels * Voxel;
		const double LevelBase = Ground.GetLevelBase();
		const FVoxelWaterFrame Frame = Ground.GetFrame();

		// The window, and the region that holds it: the box itself, or on a planet the cap round the square.
		FWindow Window;
		Window.bRadial = Ground.bRadial;
		double Half = InHalf;
		FVector2D Centre(CentrePlace.X, CentrePlace.Y);
		FVoxelConditioningRegion SurveyRegion;
		if (Ground.bRadial)
		{
			Window.Radius = FMath::Max(Ground.PlanetRadius, 1.0);
			Window.Up = CentrePlace.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, FVector::UpVector);
			FVoxelCubeSphere::GetTangentFrame(Window.Up, Window.East, Window.North);
			// A square on the tangent plane stands for less than half the planet.
			Half = FMath::Min(Half, 0.6 * Window.Radius);
			Centre = FVector2D::ZeroVector;
			SurveyRegion = FVoxelConditioningRegion::OfCap(Window.Up, FMath::Asin(FMath::Min(UE_DOUBLE_SQRT_2 * Half / Window.Radius, 1.0)));
		}
		Window.Box = FBox2D(Centre - FVector2D(Half, Half), Centre + FVector2D(Half, Half));
		const FBox2D Box = Window.Box;
		if (!Ground.bRadial)
		{
			SurveyRegion = FVoxelConditioningRegion::OfBox(Box);
		}
		// A place at a water level, as a world position.
		const auto WorldAt = [&Ground](const FVector& Place, double Level)
		{
			return Ground.bRadial ? Ground.PlanetCenter + Place * Level : FVector(Place.X, Place.Y, Level);
		};

		const double Start = FPlatformTime::Seconds();
		FVoxelHydrologyRegion Region;
		Network.Survey(SurveyRegion, Region);
		const double SurveyMs = (FPlatformTime::Seconds() - Start) * 1000.0;

		// Every body of the window, as one snapshot of the water: what a reach's end is tested against.
		TArray<FVoxelWaterBody> Bodies;
		for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
		{
			Bodies.Add(Lake->Body);
		}
		int32 NumReaches = 0;
		int32 NumValleyRivers = 0;
		double ValleyRiverLength = 0.0;
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				Bodies.Add(Reach.Body);
				++NumReaches;
				if (System->bValleyRiver)
				{
					// A valley river's pieces (the valleys plan's V3): one reach a valley link
					++NumValleyRivers;
					ValleyRiverLength += Reach.Length;
				}
			}
		}
		const FVoxelSeaSurface Sea = Ground.GetSea();

		// The rules (the plan's section 5.3), read back from the records.
		int32 Rises = 0, EndsOnLand = 0, EndsOverBody = 0, BadHeads = 0, LineWarnings = 0, Conflicts = 0;
		double ReachLength = 0.0, DeepestCut = 0.0, LongestRiver = 0.0, LongestReach = 0.0;
		int32 MostFlow = 0;
		FString FirstWarning;
		uint32 Digest = 0;
		const auto Mix = [&Digest](const void* Data, int32 Size) { Digest = FCrc::MemCrc32(Data, Size, Digest); };
		const double Tuck = 10.0;
		// The footprints' edges (G390), none of it in the violations or the digest: at every vertex of every reach the
		// two points HalfWidth across the line (on a planet in the tangent plane), the natural ground there (the world
		// mode's height: the valleys' and the ravines' carve in it, no conditioning line, no bed, no cave, no edit), the
		// other water there (the sea, another body whose footprint covers the point), and how far the surface stands over
		// the higher of the two. A point inside the window counts when that is over EdgeThreshold.
		int32 EdgeOver = 0, EdgeOverSteep = 0, EdgePoints = 0;
		double EdgeWorst = 0.0;
		TArray<FEdgePoint> EdgeList;
		const double NoWater = -1.0e30;
		// The same points against the made ground (D435), where the readers answer with the relief; every one of them kept.
		const bool bMadeGround = Manager.HasGeneratedRelief();
		double MadeWorst = 0.0;
		int32 MadeNoRelief = 0;
		TArray<FEdgePoint> MadeList;
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			DeepestCut = FMath::Max(DeepestCut, System->DeepestCut);
			LongestRiver = FMath::Max(LongestRiver, System->LongestRiver);
			Conflicts += System->NumConflicts;
			if (FirstWarning.IsEmpty() && !System->ConflictNote.IsEmpty())
			{
				FirstWarning = System->ConflictNote;
			}
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				const TArray<FVoxelWaterReachVertex>& Vertices = Reach.Body.Reach->GetVertices();
				ReachLength += Reach.Length;
				LongestReach = FMath::Max(LongestReach, Reach.Length);
				MostFlow = FMath::Max(MostFlow, Reach.Flow);
				for (int32 Index = 1; Index < Vertices.Num(); ++Index)
				{
					Rises += Vertices[Index].SurfaceLevel > Vertices[Index - 1].SurfaceLevel + 1.0e-6 ? 1 : 0;
				}
				// Rule 4: a head starts from nothing unless it lies in another body.
				if (!Reach.Profile.bStartsInBody && Vertices[0].HalfWidth > BankWidth + 1.0)
				{
					++BadHeads;
				}
				// Rule 3: the last vertex lies in a body (the sea, a lake, another reach) that stands no higher than a tuck
				// over the reach's last surface.
				TArray<FVoxelWaterBody> Others;
				Others.Reserve(Bodies.Num());
				for (const FVoxelWaterBody& Body : Bodies)
				{
					if (Body.Id != Reach.Body.Id)
					{
						Others.Add(Body);
					}
				}
				const FVoxelWaterLevels Water = FVoxelWaterLevels::Make(Sea, Frame, FVoxelWaterLevels::WholeWorld(), MoveTemp(Others));
				const FVoxelWaterReachVertex& Last = Vertices.Last();
				// The body's level comes back as a line's height (an altitude on a planet); the reach's are water levels.
				const double LastGround = Ground.HeightAt(Last.Position);
				const double LastSurface = Last.SurfaceLevel - LevelBase;
				const double Level = FVoxelRiverCourse::GetBodyLevelAt(Water, Last.Position, LastGround);
				if (!Window.IsInside(Last.Position))
				{
					// Its end lies outside the window, and so may the body it ends in.
				}
				else if (FMath::IsNaN(Level))
				{
					++EndsOnLand;
					if (FirstWarning.IsEmpty())
					{
						const FVector2D At = Window.ToWindow(Last.Position);
						FirstWarning = FString::Printf(TEXT("reach %u from cell (%d, %d) ends on land at (%.0f, %.0f): surface %.1f over ground %.1f, %s, %d vertices, flow %d"),
							Reach.Body.Id, Reach.StartCell.X, Reach.StartCell.Y, At.X, At.Y, LastSurface,
							LastGround, Reach.bEndsAtJoin ? TEXT("at a join") : TEXT("not at a join"), Vertices.Num(), Reach.Flow);
					}
				}
				else if (!Reach.bEndsAtJoin && (Level < LastSurface - 1.0e-3 || Level > LastSurface + Tuck + 1.0e-3))
				{
					++EndsOverBody;
					if (FirstWarning.IsEmpty())
					{
						const FVector2D At = Window.ToWindow(Last.Position);
						FVoxelWaterSample Sample;
						Water.Sample(WorldAt(Last.Position, LastGround + LevelBase), Sample);
						// The lake it lies in, when it is one: whether the system's own mouth is a cell of its hollow (else the
						// river came to it by a way its descents did not know: beside the hollow, over its footprint).
						FString LakeNote;
						FString Covering;
						for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
						{
							// Every kept lake whose footprint covers the end: two there are two lakes of one hollow.
							if (Ground.bRadial ? Lake->Body.Lake->CoversDirection(Last.Position) : Lake->Body.Lake->Covers(Last.Position.X, Last.Position.Y))
							{
								Covering += FString::Printf(TEXT(" %u at %.1f (pit (%d, %d), closed %d)"), Lake->Body.Id, Lake->WaterLevel, Lake->Pit.X, Lake->Pit.Y, Lake->Closed);
							}
							if (Lake->Body.Id == Sample.BodyId)
							{
								LakeNote = FString::Printf(TEXT("; that lake: closed %d, %d cells, pit (%d, %d), the mouth %s a cell of its hollow, the reach %s as ending in a body"),
									Lake->Closed, Lake->Cells.Num(), Lake->Pit.X, Lake->Pit.Y, Lake->Cells.Contains(System->Mouth) ? TEXT("is") : TEXT("is not"),
									Reach.Profile.bEndsInBody ? TEXT("was made") : TEXT("was not made"));
							}
						}
						FirstWarning = FString::Printf(TEXT("reach %u from cell (%d, %d) ends at (%.0f, %.0f) with its surface at %.1f where the water it lies in stands at %.1f (body %u, kind %d; ground %.1f, sea %.1f), %d vertices, flow %d, mouth (%d, %d)%s"),
							Reach.Body.Id, Reach.StartCell.X, Reach.StartCell.Y, At.X, At.Y, LastSurface, Level, Sample.BodyId, static_cast<int32>(Sample.Kind), LastGround,
							Ground.SeaLevel, Vertices.Num(), Reach.Flow, System->Mouth.X, System->Mouth.Y, *LakeNote);
						FirstWarning += FString::Printf(TEXT("; the lakes whose footprints cover the end:%s"), Covering.IsEmpty() ? TEXT(" none") : *Covering);
					}
				}
				{
					// The other water an edge may lie in: the sea and the bodies whose bounds meet the reach's (on a planet
					// the boxes are the water's in 3D: grown by a margin).
					TArray<FVoxelWaterBody> Near;
					const FBox Own = Reach.Body.Bounds.ExpandBy(Ground.bRadial ? 4.0 * Reach.Body.Reach->GetReach() + 10.0 * Voxel : 2.0 * Voxel);
					for (const FVoxelWaterBody& Body : Bodies)
					{
						const bool bMeets = Ground.bRadial ? Own.Intersect(Body.Bounds)
							: (Own.Min.X <= Body.Bounds.Max.X && Own.Max.X >= Body.Bounds.Min.X && Own.Min.Y <= Body.Bounds.Max.Y && Own.Max.Y >= Body.Bounds.Min.Y);
						if (Body.Id != Reach.Body.Id && bMeets)
						{
							Near.Add(Body);
						}
					}
					const FVoxelWaterLevels EdgeWater = FVoxelWaterLevels::Make(Sea, Frame, FVoxelWaterLevels::WholeWorld(), MoveTemp(Near));
					for (int32 Index = 0; Index < Vertices.Num(); ++Index)
					{
						const FVoxelWaterReachVertex& Vertex = Vertices[Index];
						const FVector Up = Ground.bRadial ? Vertex.Position : FVector::UpVector;
						FVector Along = Vertices[FMath::Min(Index + 1, Vertices.Num() - 1)].Position - Vertices[FMath::Max(Index - 1, 0)].Position;
						Along -= Up * FVector::DotProduct(Along, Up);
						const FVector Right = FVector::CrossProduct(Up, Along).GetSafeNormal();
						if (Right.IsNearlyZero())
						{
							continue;
						}
						const double Surface = Vertex.SurfaceLevel - LevelBase;
						// The steepest segment beside the vertex, as the steep mark reads a segment (a fall over its length).
						bool bSteep = false;
						for (int32 Segment = FMath::Max(Index - 1, 0); Reach.Body.Reach->IsSteepMarked() && Segment < FMath::Min(Index + 1, Vertices.Num() - 1); ++Segment)
						{
							const FVector& A = Vertices[Segment].Position;
							const FVector& B = Vertices[Segment + 1].Position;
							const double Length = Ground.bRadial ? Ground.PlanetRadius * FMath::Acos(FMath::Clamp(FVector::DotProduct(A, B), -1.0, 1.0)) : FVector2D::Distance(FVector2D(A), FVector2D(B));
							bSteep |= Length > UE_DOUBLE_KINDA_SMALL_NUMBER && FMath::Abs(Vertices[Segment].SurfaceLevel - Vertices[Segment + 1].SurfaceLevel) > FVoxelWaterReach::SteepSlope * Length;
						}
						for (const int32 Side : { 1, -1 })
						{
							const FVector Place = Ground.bRadial ? (Vertex.Position + Right * (Side * Vertex.HalfWidth / FMath::Max(Ground.PlanetRadius, 1.0))).GetSafeNormal()
								: Vertex.Position + Right * (Side * Vertex.HalfWidth);
							if (!Window.IsInside(Place))
							{
								continue;
							}
							const double EdgeGround = Ground.StandingHeightAt(Place);
							const double Other = FVoxelRiverCourse::GetBodyLevelAt(EdgeWater, Place, EdgeGround);
							const double OtherLevel = FMath::IsNaN(Other) ? NoWater : Other;
							const double Excess = FVoxelHydrology::EdgeOverGround(Surface, EdgeGround, OtherLevel);
							++EdgePoints;
							EdgeWorst = FMath::Max(EdgeWorst, Excess);
							// A relief world is a heightmap world: the place is world X and Y, and the made top a world Z.
							double MadeGround = 0.0, MadeOther = NoWater, MadeExcess = 0.0;
							float MadeAmplitude = 0.0f;
							if (bMadeGround)
							{
								const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(Place.X, Place.Y);
								MadeGround = Top.Z;
								MadeAmplitude = Top.Amplitude;
								const double OverMade = FVoxelRiverCourse::GetBodyLevelAt(EdgeWater, Place, MadeGround);
								MadeOther = FMath::IsNaN(OverMade) ? NoWater : OverMade;
								MadeExcess = FVoxelHydrology::EdgeOverGround(Surface, MadeGround, MadeOther);
								MadeWorst = FMath::Max(MadeWorst, MadeExcess);
							}
							const bool bOver = Excess > EdgeThreshold;
							const bool bOverMade = bMadeGround && MadeExcess > EdgeThreshold;
							if (bOver || bOverMade)
							{
								FEdgePoint Point;
								Point.ReachId = Reach.Body.Id;
								Point.Vertex = Index;
								Point.Side = Side;
								Point.At = Window.ToWindow(Place);
								Point.World = WorldAt(Place, Vertex.SurfaceLevel);
								Point.Surface = Surface;
								Point.GroundHeight = EdgeGround;
								Point.Other = OtherLevel;
								Point.Excess = Excess;
								Point.bSteep = bSteep;
								Point.Tier = TierName(Reach);
								const int32 ChainVertex = Reach.Profile.First + Index;
								if (Reach.Zones.IsValidIndex(ChainVertex))
								{
									using EZone = FVoxelConditioningLineShape::ERiverProfileZone;
									const auto ZoneLetter = [](EZone Zone) { return Zone == EZone::Wall ? TEXT('W') : Zone == EZone::Floor ? TEXT('F') : TEXT('O'); };
									const auto IsWall = [&Reach](int32 At) { return Reach.Zones.IsValidIndex(At) && Reach.Zones[At] == EZone::Wall; };
									Point.ChainZone = ZoneLetter(Reach.Zones[ChainVertex]);
									Point.bRim = Reach.Zones[ChainVertex] == EZone::Open && (IsWall(ChainVertex - 1) || IsWall(ChainVertex + 1));
								}
								if (!Ground.bRadial && Ground.Valleys.IsValid() && Ground.Valleys->HasRavines())
								{
									FVoxelRavineAt RavineAt;
									Point.Zone = Ground.Valleys->FindRavineAt(Vertex.Position, RavineAt) ? (RavineAt.Place == EVoxelRavinePlace::Wall ? TEXT('W') : TEXT('F')) : TEXT('O');
								}
								if (bOver)
								{
									++EdgeOver;
									EdgeOverSteep += bSteep ? 1 : 0;
									EdgeList.Add(Point);
								}
								if (bOverMade)
								{
									Point.MadeGround = MadeGround;
									Point.MadeOther = MadeOther;
									Point.MadeExcess = MadeExcess;
									Point.MadeAmplitude = MadeAmplitude;
									MadeNoRelief += VoxelHydrologyMadeGround::IsReliefAmplitudeNone(MadeAmplitude) ? 1 : 0;
									MadeList.Add(Point);
								}
							}
						}
					}
				}
				// Rule 8: the bed is a line and keeps a line's limits (the narrow core and band of a head are meant).
				for (const FString& Warning : Manager.GetConditioningLineWarnings(*Reach.Bed))
				{
					if (!Reach.Profile.bStartsInBody && (Warning.Contains(TEXT("the levelled core is")) || Warning.Contains(TEXT("the band is"))))
					{
						continue;
					}
					++LineWarnings;
					if (FirstWarning.IsEmpty())
					{
						FirstWarning = FString::Printf(TEXT("reach %u: %s"), Reach.Body.Id, *Warning);
					}
				}
				const int32 Num = Vertices.Num();
				const int64 Values[5] = { static_cast<int64>(Reach.Body.Id), Num, FMath::RoundToInt64(Vertices[0].SurfaceLevel * 100.0),
					FMath::RoundToInt64(Last.SurfaceLevel * 100.0), Reach.Bed->GetId() };
				Mix(Values, sizeof(Values));
			}
		}
		double LakeArea = 0.0, LargestLake = 0.0, DeepestLake = 0.0;
		for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
		{
			LakeArea += Lake->Area;
			LargestLake = FMath::Max(LargestLake, Lake->Area);
			DeepestLake = FMath::Max(DeepestLake, Lake->Depth);
			const int64 Values[3] = { static_cast<int64>(Lake->Body.Id), FMath::RoundToInt64(Lake->WaterLevel * 100.0), Lake->Body.Lake->NumCells() };
			Mix(Values, sizeof(Values));
		}
		const int32 Violations = Rises + EndsOnLand + EndsOverBody + BadHeads + LineWarnings + Conflicts;
		// The steep points first (the ones a ravine's wall leaves), then the worst; the first 20 kept for the numbers.
		EdgeList.Sort([](const FEdgePoint& A, const FEdgePoint& B) { return A.bSteep != B.bSteep ? A.bSteep : A.Excess > B.Excess; });
		if (EdgeList.Num() > 20)
		{
			EdgeList.SetNum(20);
		}
		MadeList.Sort([](const FEdgePoint& A, const FEdgePoint& B) { return A.MadeExcess > B.MadeExcess; });

		// The ravines (D238), on a world with ravines alone, none of it in the digest: the descents of the region's springs
		// that came onto a ravine's line (as the survey above made or found them), by where each run came onto its line and
		// how it ended; the systems with a run on one, refused or not, and their runs laid without the line. A world
		// without ravines reads nothing more, and its line and its numbers are what they were.
		const bool bRavines = !Ground.bRadial && Ground.Valleys.IsValid() && Ground.Valleys->HasRavines();
		VoxelHydrologyRavineSurvey::FRavineDescentCounts RavineDescents;
		int32 RavineSystems = 0, RavineRefused = 0, RavineRuns = 0, RavineRunsUnlined = 0;
		// G390's tiers: kept reaches on a ravine by the tier of bank rules each was made with (mended, walls only,
		// version 2's), and kept systems by the tier they were made from whole
		int32 TierReaches[3] = { 0, 0, 0 }, TierSystems[3] = { 0, 0, 0 };
		FString RavineNote;
		FString RavineJson;
		if (bRavines)
		{
			const FVoxelValleyNetwork& Valleys = *Ground.Valleys;
			const FVoxelHydrologySettings Sanitized = FVoxelHydrology::Sanitize(Settings, Ground);
			const FVoxelHydrologyGrid RavineGrid(Ground, Sanitized);
			TMap<FIntPoint, TOptional<VoxelHydrologyRavineSurvey::FRavineFacts>> Known;
			const auto ReadRavine = [&](const FIntPoint& Seed, VoxelHydrologyRavineSurvey::FRavineFacts& OutFacts) -> bool
			{
				if (const TOptional<VoxelHydrologyRavineSurvey::FRavineFacts>* Found = Known.Find(Seed))
				{
					OutFacts = Found->Get(VoxelHydrologyRavineSurvey::FRavineFacts());
					return Found->IsSet();
				}
				TOptional<VoxelHydrologyRavineSurvey::FRavineFacts>& Made = Known.Add(Seed);
				const TSharedRef<const FVoxelRavineTile> Tile = Valleys.GetRavineTile(Valleys.TileOf(Seed));
				const FVoxelRavine* Ravine = Tile->Ravines.FindByPredicate([&Seed](const FVoxelRavine& Each) { return Each.Seed == Seed; });
				VoxelHydrologyRavines::FRavineCells Cells;
				if (!Ravine || !VoxelHydrologyRavines::MakeRavineCells(Valleys, Seed, RavineGrid.GetCellSize(), [&RavineGrid](const FVector& Place) { return RavineGrid.CellAt(Place); }, Cells))
				{
					return false;
				}
				VoxelHydrologyRavineSurvey::FRavineFacts Facts;
				Facts.Length = Ravine->Length;
				Facts.OuterHalfWidth = Ravine->OuterHalfWidth;
				Facts.LastCell = Cells.Cells.Last();
				Made = Facts;
				OutFacts = Facts;
				return true;
			};
			TArray<FIntPoint> Squares;
			FVoxelHydrology::GetSquaresFor(Sanitized, Ground, SurveyRegion, Squares);
			for (const FIntPoint& Square : Squares)
			{
				if (const TSharedPtr<const FVoxelHydrologyTrace> Trace = Network.FindTrace(Square))
				{
					RavineDescents.Add(*Trace, ReadRavine);
				}
			}
			FString RefusedList;
			const auto AddSystem = [&](const FVoxelHydrologySystem& System)
			{
				RavineRuns += System.NumRavineRuns;
				RavineRunsUnlined += System.NumRavineRunsUnlined;
				if (System.NumRavineRuns <= 0)
				{
					return;
				}
				++RavineSystems;
				if (System.Refused.IsEmpty())
				{
					++TierSystems[static_cast<int32>(System.BankRules)];
					for (const FVoxelHydrologyReach& Reach : System.Reaches)
					{
						TierReaches[static_cast<int32>(Reach.BankRules)] += Reach.Zones.Num() > 0 ? 1 : 0;
					}
				}
				else
				{
					++RavineRefused;
					const FString Text = System.Refused.Replace(TEXT("\\"), TEXT("\\\\")).Replace(TEXT("\""), TEXT("\\\""));
					RefusedList += FString::Printf(TEXT("%s\n  {\"mouth\": [%d, %d], \"springs\": %d, \"runs\": %d, \"unlined\": %d, \"refused\": \"%s\"}"),
						RefusedList.IsEmpty() ? TEXT("") : TEXT(","), System.Mouth.X, System.Mouth.Y, System.NumSprings, System.NumRavineRuns, System.NumRavineRunsUnlined, *Text);
				}
			};
			for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
			{
				AddSystem(*System);
			}
			for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Refused)
			{
				AddSystem(*System);
			}
			const VoxelHydrologyRavineSurvey::FRavineDescentCounts& R = RavineDescents;
			RavineNote = FString::Printf(TEXT("; ravines: %d descent(s) came onto one (runs: %d at the head, %d from the side, %d at the mouth; ended %d at the ravine's end, %d in the sea, %d in a valley river, %d at the cap or a cell met before, %d onto a lower ravine, %d otherwise), %d system(s) with a run on one (%d refused), %d run(s) of them, %d laid without the line; kept reaches on one by their banks' tier: %d mended, %d walls only, %d version 2's (systems made whole from a tier: %d mended, %d walls only, %d version 2's)"),
				R.Descents, R.Head, R.Side, R.Mouth, R.EndedAtEnd, R.EndedInSea, R.EndedInValleyRiver, R.EndedAtCap, R.EndedOntoRavine, R.EndedOtherwise,
				RavineSystems, RavineRefused, RavineRuns, RavineRunsUnlined, TierReaches[0], TierReaches[1], TierReaches[2], TierSystems[0], TierSystems[1], TierSystems[2]);
			RavineJson = FString::Printf(TEXT(" \"ravine_descents\": %d, \"ravine_head\": %d, \"ravine_side\": %d, \"ravine_mouth\": %d, \"ravine_ended_at_end\": %d, \"ravine_ended_sea\": %d, \"ravine_ended_valley_river\": %d, \"ravine_ended_cap\": %d, \"ravine_ended_onto_ravine\": %d, \"ravine_ended_otherwise\": %d,\n"),
				R.Descents, R.Head, R.Side, R.Mouth, R.EndedAtEnd, R.EndedInSea, R.EndedInValleyRiver, R.EndedAtCap, R.EndedOntoRavine, R.EndedOtherwise);
			RavineJson += FString::Printf(TEXT(" \"ravine_systems\": %d, \"ravine_refused\": %d, \"ravine_runs\": %d, \"ravine_runs_unlined\": %d, \"ravine_tier_reaches\": [%d, %d, %d], \"ravine_tier_systems\": [%d, %d, %d], \"ravine_refused_list\": [%s%s],\n"),
				RavineSystems, RavineRefused, RavineRuns, RavineRunsUnlined, TierReaches[0], TierReaches[1], TierReaches[2], TierSystems[0], TierSystems[1], TierSystems[2], *RefusedList, RefusedList.IsEmpty() ? TEXT("") : TEXT("\n "));
		}

		// The picture and the land's share: the natural ground on a grid over the window.
		const int32 N = FMath::Clamp(FMath::CeilToInt32(2.0 * Half / (Settings.CellVoxels * Voxel)), 64, 1536);
		const double Pixel = 2.0 * Half / N;
		TArray<float> Heights;
		Heights.SetNumUninitialized(N * N);
		ParallelFor(N, [&](int32 Y)
		{
			for (int32 X = 0; X < N; ++X)
			{
				Heights[Y * N + X] = static_cast<float>(Ground.HeightAt(Window.FromWindow(FVector2D(Box.Min.X + (X + 0.5) * Pixel, Box.Min.Y + (Y + 0.5) * Pixel))));
			}
		});
		int64 Land = 0;
		float Highest = -MAX_flt;
		for (const float Height : Heights)
		{
			Land += (!Ground.bSea || Height > Ground.SeaLevel) ? 1 : 0;
			Highest = FMath::Max(Highest, Height);
		}
		const double LandKm2 = Land * Pixel * Pixel / 1.0e10;
		const float SeaZ = Ground.bSea ? static_cast<float>(Ground.SeaLevel) : 0.0f;

		TArray<FColor> Pixels;
		Pixels.SetNumUninitialized(N * N);
		const auto PixelAt = [&](int32 X, int32 Y) -> FColor& { return Pixels[(N - 1 - Y) * N + X]; };
		for (int32 Y = 0; Y < N; ++Y)
		{
			for (int32 X = 0; X < N; ++X)
			{
				const int32 XI = FMath::Clamp(X, 1, N - 2), YI = FMath::Clamp(Y, 1, N - 2);
				const float Height = Heights[Y * N + X];
				const float Shade = FMath::Clamp(0.5f + ((Heights[YI * N + XI - 1] - Heights[YI * N + XI + 1]) + (Heights[(YI - 1) * N + XI] - Heights[(YI + 1) * N + XI]))
					/ (4.0f * static_cast<float>(Pixel)) * 1.5f, 0.0f, 1.0f);
				const float T = Highest > SeaZ ? FMath::Clamp((Height - SeaZ) / (Highest - SeaZ), 0.0f, 1.0f) : 0.0f;
				FLinearColor Colour = FMath::Lerp(FLinearColor(0.20f, 0.33f, 0.14f), FLinearColor(0.62f, 0.58f, 0.52f), T) * (0.45f + 0.9f * Shade);
				if (Ground.bSea && Height <= SeaZ)
				{
					Colour = FMath::Lerp(FLinearColor(0.10f, 0.30f, 0.52f), FLinearColor(0.02f, 0.07f, 0.20f), FMath::Clamp((SeaZ - Height) / 6000.0f, 0.0f, 1.0f));
				}
				PixelAt(X, Y) = Colour.ToFColorSRGB();
			}
		}
		for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
		{
			if (Ground.bRadial)
			{
				// A planet lake's footprint lies in its own tangent plane: each of its cells at the pixel its middle falls on.
				const FVoxelWaterLake& Shape = *Lake->Body.Lake;
				for (int32 CellY = 0; CellY < Shape.GetSize().Y; ++CellY)
				{
					for (int32 CellX = 0; CellX < Shape.GetSize().X; ++CellX)
					{
						if (!Shape.HasCell(CellX, CellY))
						{
							continue;
						}
						const FVector2D P = Window.ToWindow((Shape.GetCellCentre(CellX, CellY, Lake->Body.Level, Ground.PlanetCenter) - Ground.PlanetCenter).GetSafeNormal());
						const int32 X = FMath::FloorToInt32((P.X - Box.Min.X) / Pixel), Y = FMath::FloorToInt32((P.Y - Box.Min.Y) / Pixel);
						if (X >= 0 && Y >= 0 && X < N && Y < N && Heights[Y * N + X] < Lake->WaterLevel)
						{
							PixelAt(X, Y) = FColor(40, 200, 235);
						}
					}
				}
				continue;
			}
			const FBox2D Bounds = Lake->Body.Lake->GetBounds2D();
			const int32 X0 = FMath::Clamp(FMath::FloorToInt32((Bounds.Min.X - Box.Min.X) / Pixel), 0, N - 1), X1 = FMath::Clamp(FMath::FloorToInt32((Bounds.Max.X - Box.Min.X) / Pixel), 0, N - 1);
			const int32 Y0 = FMath::Clamp(FMath::FloorToInt32((Bounds.Min.Y - Box.Min.Y) / Pixel), 0, N - 1), Y1 = FMath::Clamp(FMath::FloorToInt32((Bounds.Max.Y - Box.Min.Y) / Pixel), 0, N - 1);
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					const double WX = Box.Min.X + (X + 0.5) * Pixel, WY = Box.Min.Y + (Y + 0.5) * Pixel;
					if (Lake->Body.Lake->Covers(WX, WY) && Heights[Y * N + X] < Lake->WaterLevel)
					{
						PixelAt(X, Y) = FColor(40, 200, 235);
					}
				}
			}
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				const FColor Colour = FMath::Lerp(FLinearColor(0.30f, 0.62f, 1.0f), FLinearColor::White, FMath::Clamp(FMath::Log2(static_cast<float>(Reach.Flow)) / 4.0f, 0.0f, 1.0f)).ToFColorSRGB();
				const TArray<FVoxelWaterReachVertex>& Vertices = Reach.Body.Reach->GetVertices();
				for (int32 Index = 0; Index + 1 < Vertices.Num(); ++Index)
				{
					const FVector2D A = Window.ToWindow(Vertices[Index].Position), B = Window.ToWindow(Vertices[Index + 1].Position);
					const int32 Steps = FMath::Max(1, FMath::CeilToInt32(FVector2D::Distance(A, B) / (0.5 * Pixel)));
					for (int32 Step = 0; Step <= Steps; ++Step)
					{
						const FVector2D P = FMath::Lerp(A, B, static_cast<double>(Step) / Steps);
						const int32 X = FMath::FloorToInt32((P.X - Box.Min.X) / Pixel), Y = FMath::FloorToInt32((P.Y - Box.Min.Y) / Pixel);
						if (X >= 0 && Y >= 0 && X < N && Y < N)
						{
							PixelAt(X, Y) = Colour;
						}
					}
				}
			}
		}

		// The numbers, with the reaches and the lakes a script looks for places among.
		FString Json = TEXT("{\n");
		Json += FString::Printf(TEXT(" \"world\": \"%s\", \"net\": \"%s\", \"tag\": \"%s\", \"seed\": %d, \"voxel\": %.1f, \"sea\": %s, \"sea_level\": %.1f,\n"),
			Config ? *Config->GetName() : TEXT(""), NetName(World), *Tag, Ground.Seed, Voxel, Ground.bSea ? TEXT("true") : TEXT("false"), Ground.SeaLevel);
		Json += FString::Printf(TEXT(" \"centre\": [%.0f, %.0f], \"half\": %.0f, \"land_km2\": %.3f, \"land_pct\": %.1f, \"survey_ms\": %.1f,\n"),
			Centre.X, Centre.Y, Half, LandKm2, 100.0 * Land / (static_cast<double>(N) * N), SurveyMs);
		// The frame a script stands a camera in: the up at the window's middle, and east and north there. A planet's
		// places in the lists below are east and north of the middle; every "_world" is a world position at the water.
		Json += FString::Printf(TEXT(" \"radial\": %s, \"blocks\": %s, \"planet_radius\": %.1f, \"planet_centre\": [%.1f, %.1f, %.1f], \"up\": [%.6f, %.6f, %.6f], \"east\": [%.6f, %.6f, %.6f], \"north\": [%.6f, %.6f, %.6f], \"cell\": %.1f, \"cells_per_edge\": %d,\n"),
			Ground.bRadial ? TEXT("true") : TEXT("false"), Ground.bBlocks ? TEXT("true") : TEXT("false"), Ground.PlanetRadius,
			Ground.PlanetCenter.X, Ground.PlanetCenter.Y, Ground.PlanetCenter.Z,
			Ground.bRadial ? Window.Up.X : 0.0, Ground.bRadial ? Window.Up.Y : 0.0, Ground.bRadial ? Window.Up.Z : 1.0,
			Ground.bRadial ? Window.East.X : 1.0, Ground.bRadial ? Window.East.Y : 0.0, Ground.bRadial ? Window.East.Z : 0.0,
			Ground.bRadial ? Window.North.X : 0.0, Ground.bRadial ? Window.North.Y : 1.0, Ground.bRadial ? Window.North.Z : 0.0,
			Grid.GetCellSize(), Grid.GetCellsPerEdge());
		Json += FString::Printf(TEXT(" \"squares\": %d, \"springs\": %d, \"rivers\": %d, \"systems\": %d, \"refused\": %d, \"reaches\": %d, \"reach_km\": %.3f, \"longest_river_m\": %.1f, \"longest_reach_m\": %.1f, \"most_flow\": %d, \"deepest_cut_voxels\": %.2f, \"valley_rivers\": %d, \"valley_river_km\": %.3f,\n"),
			Region.NumSquares, Region.NumSprings, Region.NumRivers, Region.Systems.Num(), Region.NumRefused, NumReaches, ReachLength / 1.0e5, LongestRiver / 100.0,
			LongestReach / 100.0, MostFlow, DeepestCut / Voxel, NumValleyRivers, ValleyRiverLength / 1.0e5);
		Json += FString::Printf(TEXT(" \"lakes\": %d, \"lake_ha\": %.3f, \"largest_lake_ha\": %.3f, \"deepest_lake_m\": %.2f,\n"), Region.Lakes.Num(), LakeArea / 1.0e8, LargestLake / 1.0e8, DeepestLake / 100.0);
		Json += FString::Printf(TEXT(" \"violations\": %d, \"rises\": %d, \"ends_on_land\": %d, \"ends_over_body\": %d, \"bad_heads\": %d, \"line_warnings\": %d, \"conflicts\": %d, \"digest\": \"%08X\",\n"),
			Violations, Rises, EndsOnLand, EndsOverBody, BadHeads, LineWarnings, Conflicts, Digest);
		Json += FString::Printf(TEXT(" \"edge\": %.1f, \"edge_points\": %d, \"edge_over\": %d, \"edge_over_steep\": %d, \"edge_worst_uu\": %.1f,\n"), EdgeThreshold, EdgePoints, EdgeOver, EdgeOverSteep, EdgeWorst);
		Json += RavineJson;
		Json += TEXT(" \"edge_list\": [");
		for (int32 Index = 0; Index < EdgeList.Num(); ++Index)
		{
			const FEdgePoint& Point = EdgeList[Index];
			const FString Other = Point.Other <= NoWater ? FString(TEXT("null")) : FString::Printf(TEXT("%.1f"), Point.Other);
			Json += FString::Printf(TEXT("%s\n  {\"reach\": %u, \"vertex\": %d, \"side\": \"%s\", \"at\": [%.0f, %.0f], \"world\": [%.1f, %.1f, %.1f], \"surface\": %.1f, \"ground\": %.1f, \"other\": %s, \"excess\": %.1f, \"steep\": %s, \"zone\": \"%c\", \"chain_zone\": \"%c\", \"rim\": %s, \"tier\": \"%s\"}"),
				Index ? TEXT(",") : TEXT(""), Point.ReachId, Point.Vertex, Point.Side > 0 ? TEXT("right") : TEXT("left"), Point.At.X, Point.At.Y,
				Point.World.X, Point.World.Y, Point.World.Z, Point.Surface, Point.GroundHeight, *Other, Point.Excess, Point.bSteep ? TEXT("true") : TEXT("false"),
				Point.Zone, Point.ChainZone, Point.bRim ? TEXT("true") : TEXT("false"), Point.Tier);
		}
		Json += EdgeList.IsEmpty() ? TEXT("],\n") : TEXT("\n ],\n");
		FString MadeNote;
		if (bMadeGround)
		{
			MadeNote = FString::Printf(TEXT(" edges_over_made=%d edges_over_made_no_relief=%d edge_made_worst=%.1f"), MadeList.Num(), MadeNoRelief, MadeWorst);
			Json += FString::Printf(TEXT(" \"edges_over_made\": %d, \"edges_over_made_no_relief\": %d, \"edge_made_worst_uu\": %.1f,\n \"edge_made_list\": ["), MadeList.Num(), MadeNoRelief, MadeWorst);
			for (int32 Index = 0; Index < MadeList.Num(); ++Index)
			{
				const FEdgePoint& Point = MadeList[Index];
				const FString Other = Point.MadeOther <= NoWater ? FString(TEXT("null")) : FString::Printf(TEXT("%.1f"), Point.MadeOther);
				Json += FString::Printf(TEXT("%s\n  {\"reach\": %u, \"vertex\": %d, \"side\": \"%s\", \"at\": [%.0f, %.0f], \"world\": [%.1f, %.1f, %.1f], \"surface\": %.1f, \"ground\": %.1f, \"made_ground\": %.1f, \"made_other\": %s, \"made_excess\": %.1f, \"amplitude\": %.9g, \"steep\": %s, \"zone\": \"%c\", \"chain_zone\": \"%c\", \"rim\": %s, \"tier\": \"%s\"}"),
					Index ? TEXT(",") : TEXT(""), Point.ReachId, Point.Vertex, Point.Side > 0 ? TEXT("right") : TEXT("left"), Point.At.X, Point.At.Y,
					Point.World.X, Point.World.Y, Point.World.Z, Point.Surface, Point.GroundHeight, Point.MadeGround, *Other, Point.MadeExcess,
					Point.MadeAmplitude, Point.bSteep ? TEXT("true") : TEXT("false"), Point.Zone, Point.ChainZone, Point.bRim ? TEXT("true") : TEXT("false"), Point.Tier);
			}
			Json += MadeList.IsEmpty() ? TEXT("],\n") : TEXT("\n ],\n");
		}
		Json += TEXT(" \"lake_list\": [");
		for (int32 Index = 0; Index < Region.Lakes.Num(); ++Index)
		{
			const FVoxelHydrologyLake& Lake = Region.Lakes[Index].Get();
			// The lake's middle and its lowest cell as places, and how wide it is.
			FVector MiddlePlace = FVector(Lake.Body.Lake->GetBounds2D().GetCenter(), 0.0);
			FVector2D Size = Lake.Body.Lake->GetBounds2D().GetSize();
			if (Ground.bRadial)
			{
				double CapAngle = 0.0;
				Lake.Body.Lake->GetCap(MiddlePlace, CapAngle);
				Size = FVector2D(2.0 * CapAngle * Ground.PlanetRadius);
			}
			const FVector PitPlace = Grid.PlaceOf(Lake.LowestCell);
			const FVector2D Middle = Window.ToWindow(MiddlePlace);
			const FVector2D Pit = Ground.bRadial ? Window.ToWindow(PitPlace) : FVector2D(Lake.LowestCell.X * Settings.CellVoxels * Voxel, Lake.LowestCell.Y * Settings.CellVoxels * Voxel);
			const FVector MiddleWorld = WorldAt(MiddlePlace, Lake.Body.Level);
			const FVector PitWorld = WorldAt(PitPlace, Lake.Body.Level);
			Json += FString::Printf(TEXT("%s\n  {\"id\": %u, \"level\": %.1f, \"area_m2\": %.0f, \"depth\": %.1f, \"closed\": %d, \"lowered\": %.1f, \"middle\": [%.0f, %.0f], \"pit\": [%.0f, %.0f], \"size\": [%.0f, %.0f], \"middle_world\": [%.1f, %.1f, %.1f], \"pit_world\": [%.1f, %.1f, %.1f]}"),
				Index ? TEXT(",") : TEXT(""), Lake.Body.Id, Lake.WaterLevel, Lake.Area / 1.0e4, Lake.Depth, Lake.Closed, Lake.LoweredForEdge, Middle.X, Middle.Y, Pit.X, Pit.Y,
				Size.X, Size.Y, MiddleWorld.X, MiddleWorld.Y, MiddleWorld.Z, PitWorld.X, PitWorld.Y, PitWorld.Z);
		}
		Json += TEXT("\n ],\n \"reach_list\": [");
		bool bFirst = true;
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				const TArray<FVoxelWaterReachVertex>& Vertices = Reach.Body.Reach->GetVertices();
				const FVoxelWaterReachVertex& First = Vertices[0];
				const FVoxelWaterReachVertex& Middle = Vertices[Vertices.Num() / 2];
				const FVoxelWaterReachVertex& Last = Vertices.Last();
				const FVector2D FirstAt = Window.ToWindow(First.Position), MiddleAt = Window.ToWindow(Middle.Position), LastAt = Window.ToWindow(Last.Position);
				const FVector FirstWorld = WorldAt(First.Position, First.SurfaceLevel), MiddleWorld = WorldAt(Middle.Position, Middle.SurfaceLevel), LastWorld = WorldAt(Last.Position, Last.SurfaceLevel);
				Json += FString::Printf(TEXT("%s\n  {\"id\": %u, \"mouth\": [%d, %d], \"flow\": %d, \"length\": %.0f, \"fall\": %.1f, \"cut\": %.1f, \"grade_holds\": %d, \"join\": %s, \"head\": %s, \"valley\": %s, \"half_width\": %.1f, \"tier\": \"%s\", \"first\": [%.0f, %.0f, %.1f], \"middle\": [%.0f, %.0f, %.1f], \"last\": [%.0f, %.0f, %.1f], \"first_world\": [%.1f, %.1f, %.1f], \"middle_world\": [%.1f, %.1f, %.1f], \"last_world\": [%.1f, %.1f, %.1f]}"),
					bFirst ? TEXT("") : TEXT(","), Reach.Body.Id, System->Mouth.X, System->Mouth.Y, Reach.Flow, Reach.Length, Reach.Profile.Fall, Reach.Profile.DeepestCut,
					Reach.Profile.NumGradeHolds, Reach.bEndsAtJoin ? TEXT("true") : TEXT("false"), Reach.Profile.bStartsInBody ? TEXT("false") : TEXT("true"),
					System->bValleyRiver ? TEXT("true") : TEXT("false"), Middle.HalfWidth, TierName(Reach),
					FirstAt.X, FirstAt.Y, First.SurfaceLevel - LevelBase, MiddleAt.X, MiddleAt.Y, Middle.SurfaceLevel - LevelBase, LastAt.X, LastAt.Y, Last.SurfaceLevel - LevelBase,
					FirstWorld.X, FirstWorld.Y, FirstWorld.Z, MiddleWorld.X, MiddleWorld.Y, MiddleWorld.Z, LastWorld.X, LastWorld.Y, LastWorld.Z);
				bFirst = false;
			}
		}
		Json += TEXT("\n ]\n}\n");

		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Hydro");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Base = Folder / FString::Printf(TEXT("%s_%s_%s"), Config ? *Config->GetName() : TEXT("world"), *Tag, NetName(World));
		TArray64<uint8> Png;
		FImageUtils::PNGCompressImageArray(N, N, TArrayView64<const FColor>(Pixels.GetData(), Pixels.Num()), Png);
		FFileHelper::SaveArrayToFile(Png, *(Base + TEXT(".png")));
		FFileHelper::SaveStringToFile(Json, *(Base + TEXT(".json")), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("voxel.Water.Hydrology.Survey [%s]: net=%s: (%.0f, %.0f) +- %.0f uu, %.2f km2 of land: %d spring(s), %d river(s), %d system(s) (%d refused), %d river reach(es) of %.2f km (the longest river %.0f m, most springs through one %d, deepest cut %.1f voxels), %d lake(s) of %.2f ha (the largest %.2f ha, the deepest %.1f m), %d valley river piece(s) of %.2f km; violations=%d (%d rise(s), %d end(s) on land, %d end(s) over the body, %d head(s), %d line warning(s), %d cell(s) with two ways on) edge_over=%d edge_worst=%.1f (of %d edge point(s), over %.0f uu)%s%s; digest=%08X; %.0f ms -> %s.json"),
			*World->GetName(), NetName(World), Centre.X, Centre.Y, Half, LandKm2, Region.NumSprings, Region.NumRivers, Region.Systems.Num(), Region.NumRefused, NumReaches,
			ReachLength / 1.0e5, LongestRiver / 100.0, MostFlow, DeepestCut / Voxel, Region.Lakes.Num(), LakeArea / 1.0e8, LargestLake / 1.0e8, DeepestLake / 100.0,
			NumValleyRivers, ValleyRiverLength / 1.0e5, Violations, Rises, EndsOnLand, EndsOverBody, BadHeads, LineWarnings, Conflicts, EdgeOver, EdgeWorst, EdgePoints,
			EdgeThreshold, *MadeNote, *RavineNote, Digest, SurveyMs, *Base);
		if (!FirstWarning.IsEmpty())
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.Hydrology.Survey [%s]: the first fault: %s"), *World->GetName(), *FirstWarning);
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Refused)
		{
			// On a world with ravines a refused system with a run on one says so (its runs, and those laid without the line)
			const FString RunNote = (bRavines && System->NumRavineRuns > 0)
				? FString::Printf(TEXT(" (%d ravine run(s), %d laid without the line)"), System->NumRavineRuns, System->NumRavineRunsUnlined) : FString();
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.Hydrology.Survey [%s]: the system at mouth (%d, %d), %d spring(s)%s, is refused: %s"),
				*World->GetName(), System->Mouth.X, System->Mouth.Y, System->NumSprings, *RunNote, *System->Refused);
		}
	}
}

// Console: voxel.Water.Hydrology.Survey [x y | pawn] [half] [tag] [edge=10]
static FAutoConsoleCommandWithWorldAndArgs GVoxelHydrologySurveyCmd(
	TEXT("voxel.Water.Hydrology.Survey"),
	TEXT("The generated hydrology over a window of every play world that has it (the hydrology plan's H7 and H8): voxel.Water.Hydrology.Survey [x y | pawn] [half=300000] [tag] [edge=10]. ")
	TEXT("On a planet x and y are a latitude and a longitude in degrees and the window is a square on the plane tangent there. ")
	TEXT("Works the window's ponds and brooks out (whatever is streamed), checks each river reach against the rules that keep a river watertight, and logs the counts, ")
	TEXT("the violations and a digest of the bodies (the same on a server and its clients), and apart from them the points of the reaches' footprint edges where the surface stands more than edge= uu over the natural ground and any other water there (G390); on a world whose readers answer with the 3D relief also the points where it stands more than edge= uu over the made ground (edges_over_made, every one listed in the numbers with its column's relief amplitude; edges_over_made_no_relief those at an amplitude of 0.001 uu or less, which counts as none; the made ground includes the brooks' beds and the height does not, and a larger amplitude does not by itself prove the relief lowered the bank; D435); a picture and the numbers go to Saved/Hydro/<configuration>_<tag>_<net>.png and .json."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& InArgs, UWorld* World)
	{
		// The keyed option first (edge=<uu>, anywhere), then the places in order.
		double Edge = 10.0;
		TArray<FString> Args;
		for (const FString& Arg : InArgs)
		{
			if (Arg.StartsWith(TEXT("edge="), ESearchCase::IgnoreCase))
			{
				Edge = FMath::Max(FCString::Atod(*Arg.Mid(5)), 0.0);
				continue;
			}
			Args.Add(Arg);
		}
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.Hydrology.Survey: no PIE/Game world found (start PIE first)"));
			return;
		}
		// Where the window is: a world position (the pawn's), or two numbers: world X and Y, a planet's latitude and longitude.
		FVector2D Centre = FVector2D::ZeroVector;
		FVector PawnAt = FVector::ZeroVector;
		bool bPawn = false;
		int32 Next = 0;
		if (Args.Num() >= 1 && Args[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			const APlayerController* PC = TargetWorld->GetFirstPlayerController();
			if (PC && PC->GetPawn())
			{
				PawnAt = PC->GetPawn()->GetActorLocation();
				bPawn = true;
			}
			Next = 1;
		}
		else if (Args.Num() >= 2)
		{
			Centre = FVector2D(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]));
			Next = 2;
		}
		const double Half = Args.Num() > Next ? FMath::Max(FCString::Atod(*Args[Next]), 10000.0) : 300000.0;
		const FString Tag = Args.Num() > Next + 1 ? Args[Next + 1] : TEXT("survey");
		int32 Surveyed = 0;
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			const UWorld* PlayWorld = It->GetWorld();
			if (!PlayWorld || !PlayWorld->IsGameWorld())
			{
				continue;
			}
			if (const TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = It->GetHydrologyNetwork())
			{
				const FVector Place = bPawn ? Network->GetPlaceOf(PawnAt)
					: (Network->GetGround().bRadial ? FVoxelCubeSphere::LatLonToDirection(Centre.X, Centre.Y) : FVector(Centre.X, Centre.Y, 0.0));
				VoxelHydrologyConsole::Survey(**It, *Network, Place, Half, Tag, Edge);
				++Surveyed;
			}
		}
		if (Surveyed == 0)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.Hydrology.Survey: no play world generates hydrology (its world configuration names no hydrology configuration)"));
		}
	}));

// Console: voxel.Water.Hydrology.Digest
static FAutoConsoleCommandWithWorldAndArgs GVoxelHydrologyDigestCmd(
	TEXT("voxel.Water.Hydrology.Digest"),
	TEXT("A digest of what the hydrology network of every play world keeps (G312): every kept tile's bodies and beds, every descent, lake, river system and valley river piece, ")
	TEXT("each field that decides the water, and the last build that waited (voxel.Water.Stats' counters). Two networks that keep the same hydrology log the same; ")
	TEXT("the worker adds tiles as the viewers move, so compare at the same moment of a start (or voxel.Water.Hydrology.BuildDigest 1: each waited build's own). Diagnostic."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		int32 Done = 0;
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			const UWorld* PlayWorld = It->GetWorld();
			if (!PlayWorld || !PlayWorld->IsGameWorld())
			{
				continue;
			}
			if (const TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = It->GetHydrologyNetwork())
			{
				const double Start = FPlatformTime::Seconds();
				const FVoxelHydrologyNetwork::FDigest Digest = Network->ComputeDigest();
				const FVoxelHydrologyStats Stats = Network->GetStats();
				UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.Water.Hydrology.Digest [%s]: net=%s: %s (%.1f ms); %lld build(s) waited, the last: %s"),
					*PlayWorld->GetName(), VoxelHydrologyConsole::NetName(PlayWorld), *Digest.ToString(), (FPlatformTime::Seconds() - Start) * 1000.0,
					Stats.WaitedBuilds, *Stats.LastWaitedBuild.ToString());
				++Done;
			}
		}
		if (Done == 0)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.Hydrology.Digest: no play world generates hydrology"));
		}
	}));

namespace VoxelHydrologyConsole
{
	/** One lake made again by voxel.Water.Hydrology.LakeBench: what it cost and what decides its body. */
	struct FBenchLake
	{
		FIntPoint Pit = FIntPoint::ZeroValue;
		double Seconds = 0.0;
		FVoxelHydrologyLakeCost Cost;
		TArray<FIntPoint> FineCells;
		TSharedPtr<const FVoxelHydrologyLake> Lake;
	};

	/**
	 * What one ground read costs alone and with every worker reading (G318): the whole read (the world mode's height:
	 * the noise, the continentalness, the valleys' carve) and the valleys' carve alone, over the same places, on the
	 * game thread and then over the task workers. The carve is the point query's (ApplyToHeight): on a world with
	 * ravines (D237) it times their cut too.
	 */
	void ProbeReads(const UWorld& PlayWorld, const FVoxelHydrologyGround& Ground, const FVector2D& Centre)
	{
		if (Ground.bRadial || !Ground.Height)
		{
			return;
		}
		constexpr int32 Side = 400;
		const double Step = 2.0 * Ground.VoxelSize;
		TArray<FVector2D> Places;
		Places.Reserve(Side * Side);
		for (int32 Y = 0; Y < Side; ++Y)
		{
			for (int32 X = 0; X < Side; ++X)
			{
				Places.Add(Centre + FVector2D((X - Side / 2) * Step, (Y - Side / 2) * Step));
			}
		}
		const int32 Workers = FMath::Max(FTaskGraphInterface::Get().GetNumWorkerThreads(), 1);
		const auto Time = [&](bool bParallel, bool bValleysOnly)
		{
			TArray<double> Sinks;
			Sinks.SetNumZeroed(Workers);
			TArray<double> Seconds;
			Seconds.SetNumZeroed(Workers);
			const int32 Per = FMath::DivideAndRoundUp(Places.Num(), Workers);
			const double Start = FPlatformTime::Seconds();
			ParallelFor(Workers, [&](int32 Part)
			{
				const double PartStart = FPlatformTime::Seconds();
				double Sink = 0.0;
				for (int32 Index = Part * Per; Index < FMath::Min((Part + 1) * Per, Places.Num()); ++Index)
				{
					const FVector2D& P = Places[Index];
					Sink += bValleysOnly ? (Ground.Valleys.IsValid() ? Ground.Valleys->ApplyToHeight(P.X, P.Y, 1.0e5) : 0.0) : Ground.Height(P.X, P.Y);
				}
				Sinks[Part] = Sink;
				Seconds[Part] = FPlatformTime::Seconds() - PartStart;
			}, bParallel ? EParallelForFlags::None : EParallelForFlags::ForceSingleThread);
			const double Wall = FPlatformTime::Seconds() - Start;
			double Thread = 0.0;
			for (const double S : Seconds)
			{
				Thread += S;
			}
			return FVector2D(Thread * 1.0e6 / Places.Num(), Wall * 1000.0);
		};
		const FVector2D SerialAll = Time(false, false);
		const FVector2D ParallelAll = Time(true, false);
		const FVector2D SerialValleys = Time(false, true);
		const FVector2D ParallelValleys = Time(true, true);
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.Water.Hydrology.LakeBench [%s]: a ground read (%d places every %.0f uu): alone %.3f us, %d workers at once %.3f us of a thread (%.0f ms against %.0f); ")
			TEXT("the valleys' carve alone %.3f us, at once %.3f us (%s)"),
			*PlayWorld.GetName(), Places.Num(), Step, SerialAll.X, Workers, ParallelAll.X, ParallelAll.Y, SerialAll.Y, SerialValleys.X, ParallelValleys.X,
			Ground.Valleys.IsValid() ? TEXT("the world has valleys") : TEXT("no valleys"));
	}

	/**
	 * Every lake a network keeps made again from its pit, each with a set of heights of its own (G318), on the calling
	 * thread or over the task workers: what the floods and the fine floods cost, where the fine flood's time goes, which
	 * lakes are made more than once (from two pits of one hollow) and which fine cells are read by more than one lake.
	 */
	void BenchLakes(const UWorld& PlayWorld, const FVoxelHydrologyNetwork& Network, bool bParallel, int32 MaxLakes, int32 Path)
	{
		const FVoxelHydrologySettings& Settings = Network.GetSettings();
		const FVoxelHydrologyGround& Ground = Network.GetGround();
		TArray<TSharedRef<const FVoxelHydrologyLake>> Kept = Network.GetLakes();
		Kept.Sort([](const TSharedRef<const FVoxelHydrologyLake>& A, const TSharedRef<const FVoxelHydrologyLake>& B)
		{
			return A->Pit.X != B->Pit.X ? A->Pit.X < B->Pit.X : A->Pit.Y < B->Pit.Y;
		});
		if (MaxLakes > 0 && Kept.Num() > MaxLakes)
		{
			Kept.SetNum(MaxLakes);
		}
		TArray<FBenchLake> Made;
		Made.SetNum(Kept.Num());
		const double Start = FPlatformTime::Seconds();
		ParallelFor(Kept.Num(), [&](int32 Index)
		{
			FBenchLake& Out = Made[Index];
			Out.Pit = Kept[Index]->Pit;
			FVoxelHydrologyHeights Heights(Ground, Settings);
			Heights.SetLakeFineGrid(Path);
			Heights.GetLakeCost().FineCellsOut = &Out.FineCells;
			const double LakeStart = FPlatformTime::Seconds();
			Out.Lake = FVoxelHydrology::MakeLake(Settings, Heights, Out.Pit).ToSharedPtr();
			Out.Seconds = FPlatformTime::Seconds() - LakeStart;
			Out.Cost = Heights.GetLakeCost();
			Out.Cost.FineCellsOut = nullptr;
		}, bParallel ? EParallelForFlags::None : EParallelForFlags::ForceSingleThread);
		const double Wall = FPlatformTime::Seconds() - Start;

		FVoxelHydrologyLakeCost Total;
		int32 Different = 0;
		FString FirstDifference;
		TArray<double> BodyMs;
		double SlowestMs = 0.0;
		FIntPoint SlowestPit = FIntPoint::ZeroValue;
		// The lakes made from more than one pit: the same lowest cell, hollow, rim and closure make the same body.
		TMap<FString, int32> Inputs;
		int32 Repeats = 0;
		double RepeatSeconds = 0.0;
		double RepeatBodySeconds = 0.0;
		// The repeats as a network that keeps lakes by their hollow finds them (G326), the lakes taken in pit order: a lake
		// whose last flood starts at a hollow's lowest cell that a lake made before started its own last flood at takes
		// that whole lake (before any flood when that cell is its pit, after its first flood otherwise); a lake whose
		// floods find a hollow a lake was made for takes that lake's body. Each checked field for field.
		TMap<FIntPoint, int32> ByLowest;
		int32 WholeLakes = 0, WholeBeforeFlood = 0, BodiesTaken = 0, TakenDiffer = 0, SameLowestOtherHollow = 0;
		double SavedFloodSeconds = 0.0, SavedBodySeconds = 0.0, AllFloodSeconds = 0.0, AllBodySeconds = 0.0;
		int64 SharedShapeBytes = 0;
		FString FirstTakenDifference;
		const auto ShapeBytes = [](const FVoxelHydrologyLake& Lake) -> int64
		{
			if (!Lake.Body.Lake.IsValid())
			{
				return 0;
			}
			const FIntPoint Size = Lake.Body.Lake->GetSize();
			const int64 Cells = static_cast<int64>(Size.X) * Size.Y;
			return Cells / 8 + (Lake.Body.Lake->HasGround() ? (static_cast<int64>(Size.X + 1) * (Size.Y + 1) + Cells) * sizeof(float) : 0);
		};
		TMap<FIntPoint, int32> ReadBy;
		int64 CellsOnCoarse = 0;
		const int32 FineVoxels = (!Ground.bBlocks && Settings.CellVoxels >= 4 && Settings.CellVoxels % 2 == 0) ? 2 : 1;
		const int32 PerCell = FMath::Max(Settings.CellVoxels / FineVoxels, 1);
		for (int32 Index = 0; Index < Made.Num(); ++Index)
		{
			const FBenchLake& Lake = Made[Index];
			const FVoxelHydrologyLake& Remade = *Lake.Lake;
			const FVoxelHydrologyLake& Old = *Kept[Index];
			Total.Add(Lake.Cost);
			// Field for field against the network's own (made by the warm-up with voxel.Water.Hydrology.LakeFineGrid's path)
			const FString Difference = FVoxelHydrology::FindLakeDifference(Remade, Old);
			if (!Difference.IsEmpty())
			{
				FirstDifference = FirstDifference.IsEmpty() ? FString::Printf(TEXT(" (the first: pit %d,%d, %s)"), Lake.Pit.X, Lake.Pit.Y, *Difference) : FirstDifference;
				++Different;
			}
			if (Lake.Cost.FineFloods > 0)
			{
				BodyMs.Add(Lake.Cost.BodySeconds * 1000.0);
			}
			if (Lake.Cost.BodySeconds * 1000.0 > SlowestMs)
			{
				SlowestMs = Lake.Cost.BodySeconds * 1000.0;
				SlowestPit = Lake.Pit;
			}
			AllFloodSeconds += Lake.Cost.FloodSeconds;
			AllBodySeconds += Lake.Cost.BodySeconds;
			{
				const FIntPoint From = Lake.Cost.LastFloodFrom;
				const int32* Whole = ByLowest.Find(From);
				const int32* Same = ByLowest.Find(Remade.LowestCell);
				const FVoxelHydrologyLake* WholeLake = Whole ? Made[*Whole].Lake.Get() : nullptr;
				const bool bWhole = WholeLake && Made[*Whole].Cost.LastFloodFrom == From && WholeLake->LowestCell == From;
				if (bWhole)
				{
					// The whole lake: the copy by this pit, field for field the lake made from it.
					FVoxelHydrologyLake Copy = *WholeLake;
					Copy.Pit = Remade.Pit;
					const FString TakenDifference = FVoxelHydrology::FindLakeDifference(Copy, Remade);
					FirstTakenDifference = (FirstTakenDifference.IsEmpty() && !TakenDifference.IsEmpty()) ? FString::Printf(TEXT(" (the first: pit %d,%d, the whole lake, %s)"), Lake.Pit.X, Lake.Pit.Y, *TakenDifference) : FirstTakenDifference;
					TakenDiffer += TakenDifference.IsEmpty() ? 0 : 1;
					++WholeLakes;
					const bool bBefore = From == Lake.Pit;
					WholeBeforeFlood += bBefore ? 1 : 0;
					SavedFloodSeconds += bBefore ? Lake.Cost.FloodSeconds : Lake.Cost.LastFloodSeconds;
					SavedBodySeconds += Lake.Cost.BodySeconds;
					SharedShapeBytes += ShapeBytes(Remade);
				}
				else if (Same && FVoxelHydrology::IsSameHollow(*Made[*Same].Lake, Remade))
				{
					// The body alone, on this lake's own floods.
					const FVoxelHydrologyLake& Donor = *Made[*Same].Lake;
					FVoxelHydrologyLake Copy = Remade;
					Copy.WaterLevel = Donor.WaterLevel;
					Copy.Depth = Donor.Depth;
					Copy.Area = Donor.Area;
					Copy.NumWetCells = Donor.NumWetCells;
					Copy.LoweredForEdge = Donor.LoweredForEdge;
					Copy.bKept = Donor.bKept;
					Copy.Body = Donor.Body;
					const FString TakenDifference = FVoxelHydrology::FindLakeDifference(Copy, Remade);
					FirstTakenDifference = (FirstTakenDifference.IsEmpty() && !TakenDifference.IsEmpty()) ? FString::Printf(TEXT(" (the first: pit %d,%d, the body, %s)"), Lake.Pit.X, Lake.Pit.Y, *TakenDifference) : FirstTakenDifference;
					TakenDiffer += TakenDifference.IsEmpty() ? 0 : 1;
					++BodiesTaken;
					SavedBodySeconds += Lake.Cost.BodySeconds;
					SharedShapeBytes += ShapeBytes(Remade);
				}
				else if (Same)
				{
					++SameLowestOtherHollow;
				}
				if (!Same)
				{
					ByLowest.Add(Remade.LowestCell, Index);
				}
			}
			uint64 RimBits = 0;
			FMemory::Memcpy(&RimBits, &Remade.RimLevel, sizeof(RimBits));
			const FString Key = FString::Printf(TEXT("%d,%d:%d:%d:%llx"), Remade.LowestCell.X, Remade.LowestCell.Y, Remade.Cells.Num(), Remade.Closed, RimBits);
			if (Inputs.Contains(Key))
			{
				++Repeats;
				RepeatSeconds += Lake.Seconds;
				RepeatBodySeconds += Lake.Cost.BodySeconds;
				continue;
			}
			Inputs.Add(Key, Index);
			if (!Ground.bRadial)
			{
				for (const FIntPoint& Cell : Lake.FineCells)
				{
					++ReadBy.FindOrAdd(Cell);
					CellsOnCoarse += (!Ground.bBlocks && Cell.X % PerCell == 0 && Cell.Y % PerCell == 0) ? 1 : 0;
				}
			}
		}
		BodyMs.Sort();
		int64 ReadMore = 0;
		int64 ReadsOfShared = 0;
		for (const TPair<FIntPoint, int32>& Entry : ReadBy)
		{
			ReadMore += Entry.Value > 1 ? 1 : 0;
			ReadsOfShared += Entry.Value > 1 ? Entry.Value : 0;
		}
		const auto Pct = [&BodyMs](double P) { return BodyMs.Num() > 0 ? BodyMs[FMath::Min(BodyMs.Num() - 1, static_cast<int32>(P * BodyMs.Num()))] : 0.0; };
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.Water.Hydrology.LakeBench [%s]: net=%s: %d lake(s) made again %s, fine grid %s, in %.0f ms (%d differ from the network's, field for field%s); %s"),
			*PlayWorld.GetName(), NetName(&PlayWorld), Made.Num(), bParallel ? TEXT("on the task workers") : TEXT("on one thread"),
			Path < 0 ? TEXT("as the cvar says") : (Path > 0 ? TEXT("1") : TEXT("0")), Wall * 1000.0, Different, *FirstDifference, *Total.ToString());
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.Water.Hydrology.LakeBench [%s]: the fine floods' bodies: median %.2f ms, P90 %.2f, P99 %.2f, the slowest %.1f ms (pit %d,%d); ")
			TEXT("made again from another pit of the same hollow: %d lake(s), %.0f ms (bodies %.0f ms); fine cells read once a hollow: %d, by more than one hollow: %lld (%lld reads), on the generator's grid: %lld"),
			*PlayWorld.GetName(), Pct(0.5), Pct(0.9), Pct(0.99), SlowestMs, SlowestPit.X, SlowestPit.Y, Repeats, RepeatSeconds * 1000.0, RepeatBodySeconds * 1000.0,
			ReadBy.Num(), ReadMore, ReadsOfShared, CellsOnCoarse);
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.Water.Hydrology.LakeBench [%s]: kept by the hollow (G326; pit order): %d lake(s) take a lake made before: %d the whole lake (%d before any flood, the rest after their first), ")
			TEXT("%d its body after their own floods; %d differ field for field%s; %d lowest cell(s) shared by another hollow; saved: floods %.0f ms of %.0f, bodies %.0f ms of %.0f; their shapes %.1f MB shared"),
			*PlayWorld.GetName(), WholeLakes + BodiesTaken, WholeLakes, WholeBeforeFlood, BodiesTaken, TakenDiffer, *FirstTakenDifference, SameLowestOtherHollow,
			SavedFloodSeconds * 1000.0, AllFloodSeconds * 1000.0, SavedBodySeconds * 1000.0, AllBodySeconds * 1000.0, SharedShapeBytes / (1024.0 * 1024.0));
	}
}

// Console: voxel.Water.Hydrology.LakeBench
static FAutoConsoleCommandWithWorldAndArgs GVoxelHydrologyLakeBenchCmd(
	TEXT("voxel.Water.Hydrology.LakeBench"),
	TEXT("[parallel=1|0|probe|compare] [max=0]: every lake the hydrology network of each play world keeps, made again from its pit (G318): what the floods and the fine floods cost, ")
	TEXT("their ground reads and the rest, the lakes kept and dropped, the lakes made from more than one pit and the fine cells read by more than one hollow. ")
	TEXT("parallel 0 runs on the game thread (the cost of a read without the other threads); probe times one ground read alone and with every worker reading; compare makes them on the task workers ")
	TEXT("with voxel.Water.Hydrology.LakeFineGrid's two paths in turn, each compared with the network's field for field. max limits the lakes, the first by pit. Holds the game thread while it runs. Diagnostic."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		const bool bProbe = Args.Num() >= 1 && Args[0] == TEXT("probe");
		const bool bCompare = Args.Num() >= 1 && Args[0] == TEXT("compare");
		const bool bParallel = Args.Num() < 1 || FCString::Atoi(*Args[0]) != 0;
		const int32 MaxLakes = Args.Num() >= 2 ? FCString::Atoi(*Args[1]) : 0;
		int32 Done = 0;
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			const UWorld* PlayWorld = It->GetWorld();
			if (!PlayWorld || !PlayWorld->IsGameWorld())
			{
				continue;
			}
			if (const TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = It->GetHydrologyNetwork())
			{
				if (bProbe)
				{
					const APlayerController* Controller = PlayWorld->GetFirstPlayerController();
					const APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
					VoxelHydrologyConsole::ProbeReads(*PlayWorld, Network->GetGround(), Pawn ? FVector2D(Pawn->GetActorLocation()) : FVector2D::ZeroVector);
				}
				else if (bCompare)
				{
					VoxelHydrologyConsole::BenchLakes(*PlayWorld, *Network, true, MaxLakes, 0);
					VoxelHydrologyConsole::BenchLakes(*PlayWorld, *Network, true, MaxLakes, 1);
				}
				else
				{
					VoxelHydrologyConsole::BenchLakes(*PlayWorld, *Network, bParallel, MaxLakes, -1);
				}
				++Done;
			}
		}
		if (Done == 0)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.Hydrology.LakeBench: no play world generates hydrology"));
		}
	}));

#endif // !UE_BUILD_SHIPPING
