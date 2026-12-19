// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Async/ParallelFor.h"
#include "VoxelNoise.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The ridged sum's straight creases (D235, G378) and the turned gradient table that removes them.
//
// - Noise.RidgedCreases.Table: the turned table is the classic twelve under one fixed rotation, each row of length the
//   square root of 2, none near orthogonal to an edge of the simplex, its six axes apart on the plane; the classic table
//   has rows orthogonal to an edge (the cause).
// - Noise.RidgedCreases.Octave: one octave's zero contour on the plane z = 0, traced by marching squares, and its straight
//   runs in every direction: long on the classic table, none of 0.75 lattice units or more on the turned one.
// - Noise.RidgedCreases.Profile: ten profiles of the T3 world's ridged height across crease lines of the classic table:
//   a kink there on the classic table, none on the heightmap's own sum.
// - Generation.RidgedNoise.Heightmap: the heightmap's terrain sum reads the turned table only for a ridged Simplex sum.
// - Generation.RidgedNoise.Fingerprint: the save fingerprint's RidgedNoise term where the world reaches the turned table.
// ---------------------------------------------------------------------------

namespace VoxelRidgedCreaseTest
{
	/** The rotation that turns the classic table into the turned one, (w, x, y, z) */
	constexpr double QuatW = -0.041592073;
	constexpr double QuatX = 0.848428654;
	constexpr double QuatY = 0.498931851;
	constexpr double QuatZ = -0.171772894;

	/**
	 * A vector under the test's rotation.
	 * @param V The vector
	 * @return The rotated vector, in double
	 */
	static FVector Rotate(const FVector& V)
	{
		const double W = QuatW, X = QuatX, Y = QuatY, Z = QuatZ;
		return FVector(
			(1.0 - 2.0 * (Y * Y + Z * Z)) * V.X + 2.0 * (X * Y - Z * W) * V.Y + 2.0 * (X * Z + Y * W) * V.Z,
			2.0 * (X * Y + Z * W) * V.X + (1.0 - 2.0 * (X * X + Z * Z)) * V.Y + 2.0 * (Y * Z - X * W) * V.Z,
			2.0 * (X * Z - Y * W) * V.X + 2.0 * (Y * Z + X * W) * V.Y + (1.0 - 2.0 * (X * X + Y * Y)) * V.Z);
	}

	/**
	 * The least |cosine| between a table's rows and the seven edge directions of the simplex (the skewed unit and
	 * diagonal vectors, each less a sixth of its components' sum on every component).
	 * @param Gradients The table
	 * @return The least |cosine|
	 */
	static double LeastEdgeCosine(EVoxelSimplexGradients Gradients)
	{
		static const FVector Skewed[7] = { FVector(1, 0, 0), FVector(0, 1, 0), FVector(0, 0, 1), FVector(1, 1, 0),
			FVector(1, 0, 1), FVector(0, 1, 1), FVector(1, 1, 1) };
		double Least = 1.0;
		for (int32 Row = 0; Row < 12; ++Row)
		{
			const FVector G = FVector(FVoxelNoise::SimplexGradient(Gradients, Row)).GetSafeNormal();
			for (const FVector& E : Skewed)
			{
				const double T = (E.X + E.Y + E.Z) / 6.0;
				const FVector Edge = (E - FVector(T, T, T)).GetSafeNormal();
				Least = FMath::Min(Least, FMath::Abs(FVector::DotProduct(G, Edge)));
			}
		}
		return Least;
	}

	/** One octave's zero contour and its straight runs */
	struct FContourRuns
	{
		/** The runs' lengths in lattice units, longest first */
		TArray<double> Lengths;

		/**
		 * Counts the runs at least a length long.
		 * @param Threshold A length in lattice units
		 * @return The runs at least that long
		 */
		int32 CountAtLeast(double Threshold) const
		{
			int32 Count = 0;
			for (const double Length : Lengths)
			{
				Count += Length >= Threshold ? 1 : 0;
			}
			return Count;
		}
	};

	/**
	 * One Simplex octave's zero contour on the plane z = 0 over 16 by 16 lattice units and its straight runs, as
	 * Saved/QA/terrain_d235/controller_contours.py measures them: the reference sample on a grid of 1025 by 1025 points
	 * 1/64 apart (offset so no point lies on a lattice line), a linear crossing per grid edge, a cell with two crossings
	 * linked (four left unlinked), the lines walked, and along each line, greedily, the longest run whose points all lie
	 * within 5e-4 lattice units of its chord.
	 * @param Seed The noise seed
	 * @param Gradients The table
	 * @return The runs
	 */
	static FContourRuns MeasureContourRuns(int32 Seed, EVoxelSimplexGradients Gradients)
	{
		constexpr int32 N = 1025;
		constexpr double H = 1.0 / 64.0;
		constexpr double Lo = -8.0 + 0.00371;
		constexpr double YOffset = 0.0034;
		constexpr double Tolerance = 5e-4;

		TArray<double> F;
		F.SetNumUninitialized(N * N);
		ParallelFor(N, [&F, Seed, Gradients](int32 J)
		{
			const double Y = Lo + J * H + YOffset;
			for (int32 I = 0; I < N; ++I)
			{
				F[J * N + I] = FVoxelNoise::ReferenceSample(FVector(Lo + I * H, Y, 0.0), EVoxelNoiseType::Simplex, Seed, Gradients);
			}
		});
		auto At = [&F](int32 I, int32 J) { return F[J * N + I]; };

		// A crossing's key: ('h', j, i) for the edge (i, j)-(i + 1, j), ('v', j, i) for (i, j)-(i, j + 1)
		auto Key = [](int32 Type, int32 J, int32 I) { return (static_cast<int64>(Type) * N + J) * N + I; };
		TMap<int64, FVector2D> Points;
		TMap<int64, TArray<int64>> Links;
		auto Cross = [](double A, double B) { return A / (A - B); };
		for (int32 J = 0; J < N - 1; ++J)
		{
			for (int32 I = 0; I < N - 1; ++I)
			{
				const double A = At(I, J), B = At(I + 1, J), C = At(I + 1, J + 1), D = At(I, J + 1);
				int64 Keys[4];
				int32 Count = 0;
				if ((A < 0) != (B < 0)) { const int64 K = Key(0, J, I); Points.Add(K, FVector2D(I + Cross(A, B), J)); Keys[Count++] = K; }
				if ((B < 0) != (C < 0)) { const int64 K = Key(1, J, I + 1); Points.Add(K, FVector2D(I + 1, J + Cross(B, C))); Keys[Count++] = K; }
				if ((D < 0) != (C < 0)) { const int64 K = Key(0, J + 1, I); Points.Add(K, FVector2D(I + Cross(D, C), J + 1)); Keys[Count++] = K; }
				if ((A < 0) != (D < 0)) { const int64 K = Key(1, J, I); Points.Add(K, FVector2D(I, J + Cross(A, D))); Keys[Count++] = K; }
				if (Count == 2)
				{
					Links.FindOrAdd(Keys[0]).Add(Keys[1]);
					Links.FindOrAdd(Keys[1]).Add(Keys[0]);
				}
			}
		}

		// The lines: from each crossing not yet seen, forward along its first link and back along its second
		TSet<int64> Seen;
		auto Walk = [&Links, &Seen](int64 Start, int64 Next)
		{
			TArray<int64> Out = { Start };
			int64 Prev = Start;
			int64 Cur = Next;
			bool bHas = true;
			while (bHas && !Seen.Contains(Cur))
			{
				Seen.Add(Cur);
				Out.Add(Cur);
				bHas = false;
				for (const int64 Neighbour : Links.FindChecked(Cur))
				{
					if (Neighbour != Prev)
					{
						Prev = Cur;
						Cur = Neighbour;
						bHas = true;
						break;
					}
				}
			}
			return Out;
		};
		TArray<TArray<int64>> Lines;
		for (const TPair<int64, TArray<int64>>& Pair : Links)
		{
			if (Seen.Contains(Pair.Key))
			{
				continue;
			}
			Seen.Add(Pair.Key);
			const TArray<int64>& Ns = Pair.Value;
			TArray<int64> Forward = Walk(Pair.Key, Ns[0]);
			TArray<int64> Line;
			if (Ns.Num() > 1 && !Seen.Contains(Ns[1]))
			{
				TArray<int64> Back = Walk(Pair.Key, Ns[1]);
				for (int32 Index = Back.Num() - 1; Index >= 1; --Index)
				{
					Line.Add(Back[Index]);
				}
			}
			Line.Append(Forward);
			Lines.Add(MoveTemp(Line));
		}

		// The straight runs along each line
		FContourRuns Runs;
		for (const TArray<int64>& Line : Lines)
		{
			const int32 Count = Line.Num();
			if (Count < 3)
			{
				continue;
			}
			TArray<FVector2D> P;
			P.Reserve(Count);
			for (const int64 K : Line)
			{
				P.Add(Points.FindChecked(K) * H);
			}
			int32 I = 0;
			while (I < Count - 2)
			{
				int32 Best = I + 1;
				for (int32 J = I + 2; J < Count; ++J)
				{
					const FVector2D D = P[J] - P[I];
					const double L = D.Size();
					if (L <= 0.0)
					{
						break;
					}
					double Deviation = 0.0;
					for (int32 M = I + 1; M < J; ++M)
					{
						Deviation = FMath::Max(Deviation, FMath::Abs((P[M].X - P[I].X) * D.Y - (P[M].Y - P[I].Y) * D.X) / L);
					}
					if (Deviation > Tolerance)
					{
						break;
					}
					Best = J;
				}
				if (Best > I + 1)
				{
					Runs.Lengths.Add((P[Best] - P[I]).Size());
				}
				I = Best;
			}
		}
		Runs.Lengths.Sort([](double A, double B) { return A > B; });
		return Runs;
	}

	/** A profile's kink at its middle and how it stands against the profile's other changes of slope */
	struct FProfileKink
	{
		/** The greatest |change of slope| within 75 uu of the middle */
		double Kink = 0.0;
		/** The kink over the median |change of slope| of the profile */
		double OverMedian = 0.0;
		/** The kink over the greatest |change of slope| further than 75 uu from the middle */
		double OverElsewhere = 0.0;
	};

	/**
	 * The kink of a profile of heights 25 uu apart: the change of slope at each inner point, (h[i-1] - 2 h[i] + h[i+1]) / 25.
	 * @param Heights The heights, the middle one on the line
	 * @return The kink and its two ratios
	 */
	static FProfileKink MeasureKink(const TArray<double>& Heights)
	{
		TArray<double> Changes;
		for (int32 Index = 1; Index + 1 < Heights.Num(); ++Index)
		{
			Changes.Add((Heights[Index - 1] - 2.0 * Heights[Index] + Heights[Index + 1]) / 25.0);
		}
		const int32 Mid = Changes.Num() / 2;
		FProfileKink Out;
		double Elsewhere = 0.0;
		TArray<double> Abs;
		for (int32 Index = 0; Index < Changes.Num(); ++Index)
		{
			const double A = FMath::Abs(Changes[Index]);
			Abs.Add(A);
			if (FMath::Abs(Index - Mid) <= 3)
			{
				Out.Kink = FMath::Max(Out.Kink, A);
			}
			else
			{
				Elsewhere = FMath::Max(Elsewhere, A);
			}
		}
		Abs.Sort();
		const double Median = (Abs.Num() % 2 == 1) ? Abs[Abs.Num() / 2] : 0.5 * (Abs[Abs.Num() / 2 - 1] + Abs[Abs.Num() / 2]);
		Out.OverMedian = Median > 0.0 ? Out.Kink / Median : 0.0;
		Out.OverElsewhere = Elsewhere > 0.0 ? Out.Kink / Elsewhere : 0.0;
		return Out;
	}

	/**
	 * @param A A float
	 * @param B A float
	 * @return Whether the two have the same bits
	 */
	static bool SameBits(float A, float B)
	{
		uint32 BitsA, BitsB;
		FMemory::Memcpy(&BitsA, &A, sizeof(float));
		FMemory::Memcpy(&BitsB, &B, sizeof(float));
		return BitsA == BitsB;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRidgedCreasesTableTest, "VoxelWorlds.Noise.RidgedCreases.Table",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRidgedCreasesTableTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRidgedCreaseTest;

	// The turned rows: the classic ones under the rotation, their length kept
	double WorstLength = 0.0, WorstRotation = 0.0;
	for (int32 Row = 0; Row < 12; ++Row)
	{
		const FVector Turned(FVoxelNoise::SimplexGradient(EVoxelSimplexGradients::Turned, Row));
		const FVector Classic(FVoxelNoise::SimplexGradient(EVoxelSimplexGradients::Classic, Row));
		WorstLength = FMath::Max(WorstLength, FMath::Abs(Turned.Size() - UE_DOUBLE_SQRT_2));
		WorstRotation = FMath::Max(WorstRotation, (Turned - Rotate(Classic)).GetAbsMax());
	}
	AddInfo(FString::Printf(TEXT("Turned rows: worst |length - sqrt(2)| %.3e, worst difference from the rotated classic row %.3e"),
		WorstLength, WorstRotation));
	TestTrue(TEXT("Every turned row has length sqrt(2) within 1e-6"), WorstLength <= 1e-6);
	TestTrue(TEXT("Every turned row is the rotation of its classic row within 1e-6"), WorstRotation <= 1e-6);

	// The cause and its removal: the classic table has rows orthogonal to an edge of the simplex, the turned one none near
	const double LeastTurned = LeastEdgeCosine(EVoxelSimplexGradients::Turned);
	const double LeastClassic = LeastEdgeCosine(EVoxelSimplexGradients::Classic);
	AddInfo(FString::Printf(TEXT("Least |cos| of a row to a simplex edge: turned %.4f (%.1f deg off orthogonal), classic %.2e"),
		LeastTurned, FMath::RadiansToDegrees(FMath::Asin(LeastTurned)), LeastClassic));
	TestTrue(TEXT("No turned row within 0.12 of orthogonal to a simplex edge"), LeastTurned >= 0.12);
	TestTrue(TEXT("A classic row is orthogonal to a simplex edge (the detector works)"), LeastClassic < 1e-6);

	// The six axes' directions on the plane, modulo 180 degrees, pairwise apart (rows 0, 1, 4, 5, 8 and 9: each other row
	// is one of these negated)
	const int32 Axes[6] = { 0, 1, 4, 5, 8, 9 };
	double Directions[6];
	for (int32 Index = 0; Index < 6; ++Index)
	{
		const FVector3f G = FVoxelNoise::SimplexGradient(EVoxelSimplexGradients::Turned, Axes[Index]);
		Directions[Index] = FMath::Fmod(FMath::RadiansToDegrees(FMath::Atan2(static_cast<double>(G.Y), static_cast<double>(G.X))) + 360.0, 180.0);
	}
	double LeastApart = 180.0;
	for (int32 A = 0; A < 6; ++A)
	{
		for (int32 B = A + 1; B < 6; ++B)
		{
			const double Apart = FMath::Abs(Directions[A] - Directions[B]);
			LeastApart = FMath::Min(LeastApart, FMath::Min(Apart, 180.0 - Apart));
		}
	}
	AddInfo(FString::Printf(TEXT("Turned axes on the plane: %.1f, %.1f, %.1f, %.1f, %.1f, %.1f deg; least apart %.1f deg"),
		Directions[0], Directions[1], Directions[2], Directions[3], Directions[4], Directions[5], LeastApart));
	TestTrue(TEXT("The turned axes on the plane are pairwise 20 degrees or more apart"), LeastApart >= 20.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRidgedCreasesOctaveTest, "VoxelWorlds.Noise.RidgedCreases.Octave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRidgedCreasesOctaveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRidgedCreaseTest;

	for (const int32 Seed : { 248675, 77 })
	{
		for (const EVoxelSimplexGradients Gradients : { EVoxelSimplexGradients::Classic, EVoxelSimplexGradients::Turned })
		{
			const bool bClassic = Gradients == EVoxelSimplexGradients::Classic;
			const FContourRuns Runs = MeasureContourRuns(Seed, Gradients);
			const double Longest = Runs.Lengths.Num() > 0 ? Runs.Lengths[0] : 0.0;
			const int32 Over075 = Runs.CountAtLeast(0.75);
			AddInfo(FString::Printf(TEXT("Seed %d, %s: straight runs >= 0.25: %d, >= 0.5: %d, >= 0.75: %d, >= 1.0: %d; longest %.2f units"),
				Seed, bClassic ? TEXT("classic") : TEXT("turned"), Runs.CountAtLeast(0.25), Runs.CountAtLeast(0.5), Over075,
				Runs.CountAtLeast(1.0), Longest));
			if (bClassic)
			{
				TestTrue(*FString::Printf(TEXT("Seed %d, classic: 3 or more straight runs of 0.75 units or more"), Seed), Over075 >= 3);
			}
			else
			{
				TestEqual(*FString::Printf(TEXT("Seed %d, turned: no straight run of 0.75 units or more"), Seed), Over075, 0);
			}
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRidgedCreasesProfileTest, "VoxelWorlds.Noise.RidgedCreases.Profile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRidgedCreasesProfileTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRidgedCreaseTest;

	// The T3 world's terrain noise and height
	FVoxelNoiseParams Params;
	Params.NoiseType = EVoxelNoiseType::Simplex;
	Params.Seed = 248675;
	Params.Frequency = 6e-6f;
	Params.Octaves = 5;
	Params.Lacunarity = 2.0f;
	Params.Persistence = 0.5f;
	Params.bRidged = true;
	const FWorldModeTerrainParams Terrain(0.0f, 4000.0f, 0.0f);

	// Ten profiles of 161 points 25 uu apart, each centred on a crease line of the classic table
	struct FProfile
	{
		FString Name;
		TArray<FVector2f> Points;
	};
	TArray<FProfile> Profiles;
	for (const int32 X : { -30000, -27000, -24000, -21000, -18000 })
	{
		FProfile& Profile = Profiles.AddDefaulted_GetRef();
		Profile.Name = FString::Printf(TEXT("Y = 0 at X %d"), X);
		for (int32 Index = 0; Index < 161; ++Index)
		{
			Profile.Points.Add(FVector2f(static_cast<float>(X), -2000.0f + 25.0f * Index));
		}
	}
	const double Step = 25.0 / UE_DOUBLE_SQRT_2;
	for (const int32 C : { -46000, -42000, -38000, -34000, -30000 })
	{
		FProfile& Profile = Profiles.AddDefaulted_GetRef();
		Profile.Name = FString::Printf(TEXT("X + Y = -62500 at X %d"), C);
		for (int32 Index = 0; Index < 161; ++Index)
		{
			const double T = (Index - 80) * Step;
			Profile.Points.Add(FVector2f(static_cast<float>(C + T), static_cast<float>(-62500.0 - C + T)));
		}
	}

	int32 BeforeKinked = 0, AfterSmooth = 0;
	for (const FProfile& Profile : Profiles)
	{
		TArray<double> Before, After;
		for (const FVector2f& P : Profile.Points)
		{
			const float Classic = FVoxelNoise::FBM3D(FVector(P.X, P.Y, 0.0), Params, EVoxelSimplexGradients::Classic);
			const float Heightmap = FInfinitePlaneWorldMode::SampleTerrainNoise2D(P.X, P.Y, Params);
			Before.Add(FInfinitePlaneWorldMode::NoiseToTerrainHeight(Classic, Terrain));
			After.Add(FInfinitePlaneWorldMode::NoiseToTerrainHeight(Heightmap, Terrain));
		}
		const FProfileKink KinkBefore = MeasureKink(Before);
		const FProfileKink KinkAfter = MeasureKink(After);
		BeforeKinked += KinkBefore.OverMedian >= 20.0 ? 1 : 0;
		AfterSmooth += KinkAfter.OverMedian < 10.0 ? 1 : 0;
		AddInfo(FString::Printf(TEXT("%s: before kink %.4f, over median %.1f, over elsewhere %.2f; after kink %.4f, over median %.1f, over elsewhere %.2f"),
			*Profile.Name, KinkBefore.Kink, KinkBefore.OverMedian, KinkBefore.OverElsewhere, KinkAfter.Kink, KinkAfter.OverMedian,
			KinkAfter.OverElsewhere));
	}
	AddInfo(FString::Printf(TEXT("Profiles kinked before (ratio >= 20): %d of 10; smooth after (ratio < 10): %d of 10"), BeforeKinked, AfterSmooth));
	TestTrue(TEXT("Before: a kink at the line (ratio 20 or more) in at least 6 of the 10 profiles"), BeforeKinked >= 6);
	TestTrue(TEXT("After: no kink at the line (ratio under 10) in at least 9 of the 10 profiles"), AfterSmooth >= 9);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRidgedNoiseHeightmapTest, "VoxelWorlds.Generation.RidgedNoise.Heightmap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRidgedNoiseHeightmapTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRidgedCreaseTest;

	FVoxelNoiseParams Ridged;
	Ridged.NoiseType = EVoxelNoiseType::Simplex;
	Ridged.Frequency = 0.0004f;
	Ridged.Octaves = 6;
	Ridged.Seed = 77;
	Ridged.bRidged = true;
	FVoxelNoiseParams Plain = Ridged;
	Plain.bRidged = false;
	FVoxelNoiseParams RidgedPerlin = Ridged;
	RidgedPerlin.NoiseType = EVoxelNoiseType::Perlin;

	FRandomStream Random(0xD235);
	int32 RidgedSame = 0, PlainSame = 0, PerlinSame = 0, DifferFromClassic = 0;
	constexpr int32 Count = 1000;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const float X = static_cast<float>(Random.FRandRange(-2.0e6, 2.0e6));
		const float Y = static_cast<float>(Random.FRandRange(-2.0e6, 2.0e6));
		const FVector P(X, Y, 0.0);
		const float Sample = FInfinitePlaneWorldMode::SampleTerrainNoise2D(X, Y, Ridged);
		RidgedSame += SameBits(Sample, FVoxelNoise::FBM3D(P, Ridged, EVoxelSimplexGradients::Turned)) ? 1 : 0;
		DifferFromClassic += FMath::Abs(Sample - FVoxelNoise::FBM3D(P, Ridged, EVoxelSimplexGradients::Classic)) > 1e-3f ? 1 : 0;
		PlainSame += SameBits(FInfinitePlaneWorldMode::SampleTerrainNoise2D(X, Y, Plain), FVoxelNoise::FBM3D(P, Plain)) ? 1 : 0;
		PerlinSame += SameBits(FInfinitePlaneWorldMode::SampleTerrainNoise2D(X, Y, RidgedPerlin),
			FVoxelNoise::FBM3D(P, RidgedPerlin, EVoxelSimplexGradients::Classic)) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("Of %d points: ridged sample = turned sum %d, plain sample = plain sum %d, ridged Perlin sample = classic sum %d; ridged sample differs from the classic ridged sum by over 1e-3 at %d"),
		Count, RidgedSame, PlainSame, PerlinSame, DifferFromClassic));
	TestEqual(TEXT("The ridged heightmap sample has the bits of the sum on the turned table"), RidgedSame, Count);
	TestEqual(TEXT("The plain heightmap sample has the bits of the plain sum"), PlainSame, Count);
	TestEqual(TEXT("The ridged Perlin heightmap sample has the bits of the sum on the classic table (only Simplex reads a table)"), PerlinSame, Count);
	TestTrue(TEXT("The ridged heightmap sample differs from the classic ridged sum by over 1e-3 at 900 points or more"), DifferFromClassic >= 900);
	TestTrue(TEXT("A ridged sum reads the turned table"), FVoxelNoise::HeightmapGradients(Ridged) == EVoxelSimplexGradients::Turned);
	TestTrue(TEXT("A plain sum reads the classic table"), FVoxelNoise::HeightmapGradients(Plain) == EVoxelSimplexGradients::Classic);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRidgedNoiseFingerprintTest, "VoxelWorlds.Generation.RidgedNoise.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRidgedNoiseFingerprintTest::RunTest(const FString& Parameters)
{
	const FString Term = FString::Printf(TEXT("RidgedNoise=%d"), FVoxelWorldModeFactory::RidgedNoiseVersion);
	TestEqual(TEXT("The term reads RidgedNoise=2"), Term, FString(TEXT("RidgedNoise=2")));

	auto MakeConfig = [](EWorldMode Mode, bool bRidged, EVoxelNoiseType Type, EMeshingMode Meshing)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = Mode;
		Config->MeshingMode = Meshing;
		Config->NoiseParams.NoiseType = Type;
		Config->NoiseParams.bRidged = bRidged;
		return Config;
	};
	auto MakeErosionBiomes = [](bool bRidgeZero)
	{
		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>();
		Biomes->bEnableErosion = true;
		if (bRidgeZero)
		{
			VoxelGenerationTestRequests::SetLinearCurveKeys(Biomes->ErosionRidgeCurve, { { -1.0f, 0.0f }, { 1.0f, 0.0f } });
		}
		Biomes->RebuildBakedCurves();
		Biomes->BuildGpuData();
		return Biomes;
	};

	struct FCase
	{
		const TCHAR* Label;
		UVoxelWorldConfiguration* Config;
		bool bExpected;
	};
	UVoxelWorldConfiguration* ErosionPlane = MakeConfig(EWorldMode::InfinitePlane, false, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes);
	UVoxelBiomeConfiguration* ErosionBiomes = MakeErosionBiomes(false);
	ErosionPlane->BiomeConfiguration = ErosionBiomes;
	UVoxelWorldConfiguration* FlatErosionPlane = MakeConfig(EWorldMode::InfinitePlane, false, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes);
	UVoxelBiomeConfiguration* FlatErosionBiomes = MakeErosionBiomes(true);
	FlatErosionPlane->BiomeConfiguration = FlatErosionBiomes;
	// Biomes off with the erosion configuration set: generation still reads the erosion field (the factory gives the
	// world mode the biome configuration whatever bEnableBiomes says, and the generators snapshot it ungated), so the
	// term is owed
	UVoxelWorldConfiguration* BiomesOffErosionPlane = MakeConfig(EWorldMode::InfinitePlane, false, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes);
	BiomesOffErosionPlane->bEnableBiomes = false;
	BiomesOffErosionPlane->BiomeConfiguration = ErosionBiomes;
	TestTrue(TEXT("The default ridge curve reaches the ridged form"), ErosionBiomes->ErosionReachesRidgedForm());
	TestFalse(TEXT("A ridge curve constant 0 does not reach the ridged form"), FlatErosionBiomes->ErosionReachesRidgedForm());

	UVoxelWorldConfiguration* RidgedPlane = MakeConfig(EWorldMode::InfinitePlane, true, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes);
	const FCase Cases[] = {
		{ TEXT("ridged plane"), RidgedPlane, true },
		{ TEXT("ridged island"), MakeConfig(EWorldMode::IslandBowl, true, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes), true },
		{ TEXT("ridged block plane"), MakeConfig(EWorldMode::InfinitePlane, true, EVoxelNoiseType::Simplex, EMeshingMode::Cubic), true },
		{ TEXT("plain plane, erosion with the default ridge curve"), ErosionPlane, true },
		{ TEXT("plain plane, biomes off, erosion with the default ridge curve"), BiomesOffErosionPlane, true },
		{ TEXT("ridged planet"), MakeConfig(EWorldMode::SphericalPlanet, true, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes), false },
		{ TEXT("plain plane"), MakeConfig(EWorldMode::InfinitePlane, false, EVoxelNoiseType::Simplex, EMeshingMode::MarchingCubes), false },
		{ TEXT("ridged Perlin plane"), MakeConfig(EWorldMode::InfinitePlane, true, EVoxelNoiseType::Perlin, EMeshingMode::MarchingCubes), false },
		{ TEXT("plain plane, erosion with the ridge curve 0"), FlatErosionPlane, false },
	};
	for (const FCase& Case : Cases)
	{
		const FString Shape = FVoxelWorldModeFactory::MakeFingerprint(*Case.Config).Shape;
		const bool bTerm = Shape.Contains(Term);
		const bool bReaches = FVoxelWorldModeFactory::ReachesRidgedNoise(*Case.Config);
		AddInfo(FString::Printf(TEXT("%s: term %d, ReachesRidgedNoise %d"), Case.Label, bTerm ? 1 : 0, bReaches ? 1 : 0));
		TestTrue(*FString::Printf(TEXT("%s: the RidgedNoise term %s"), Case.Label, Case.bExpected ? TEXT("present") : TEXT("absent")), bTerm == Case.bExpected);
		TestTrue(*FString::Printf(TEXT("%s: ReachesRidgedNoise agrees with the term"), Case.Label), bReaches == bTerm);
	}

	// A save made before the term (the same fingerprint without it) is refused
	const FVoxelWorldFingerprint Current = FVoxelWorldModeFactory::MakeFingerprint(*RidgedPlane);
	FVoxelWorldFingerprint Old = Current;
	Old.Shape = Old.Shape.Replace(TEXT(";RidgedNoise=2"), TEXT(""));
	TestNotEqual(TEXT("The old fingerprint's shape lacks the term"), Old.Shape, Current.Shape);
	TestFalse(TEXT("A ridged plane's fingerprint from before the term is refused"), Old.Matches(Current));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
