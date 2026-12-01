// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "VoxelCPUDualContourMesher.h"
#include "VoxelCPUMarchingCubesMesher.h"
#include "VoxelMeshing.h"
#include "VoxelMeshingTestFixtures.h"
#include "VoxelMeshingTypes.h"
#include "ChunkRenderData.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G319: the CPU meshers write nothing to the default log per chunk. Each mesher logged a Log line for every chunk it
// meshed ("DC meshing chunk (X,Y,Z) at LOD n", "MarchingCubes meshing chunk ..."): a quarter of a play session's log in
// VoxelDemo, up to 189 lines a second. The line is now at Verbose (`log LogVoxelMeshing Verbose` brings it back).
//
// - HotLogLines.DualContour / .MarchingCubes: 24 chunks meshed (LOD 0 to 2) with LogVoxelMeshing at its default; no
//   line of the category at Log or above arrives while they mesh. Then the same chunks with the category at Verbose:
//   the per-chunk line arrives once a chunk, at Verbose (the line is kept for whoever asks for it).
// Pure CPU; headless.
// ---------------------------------------------------------------------------

namespace VoxelMeshingHotLogLines
{
	/** Every line of one category the log receives while it is registered, with its verbosity. */
	class FCategoryCapture : public FOutputDevice
	{
	public:
		explicit FCategoryCapture(const FName& InCategory) : Category(InCategory) {}

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& InCategory) override
		{
			if (InCategory != Category || !V)
			{
				return;
			}
			FScopeLock Lock(&Mutex);
			Lines.Emplace(static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask), FString(V));
		}

		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

		/** The lines at Log or above (Log, Display, Warning, Error, Fatal). */
		TArray<FString> AtLogOrAbove() const
		{
			FScopeLock Lock(&Mutex);
			TArray<FString> Out;
			for (const TPair<ELogVerbosity::Type, FString>& Line : Lines)
			{
				if (Line.Key <= ELogVerbosity::Log)
				{
					Out.Add(Line.Value);
				}
			}
			return Out;
		}

		/** The lines at exactly this verbosity that hold the text. */
		int32 Count(ELogVerbosity::Type Verbosity, const TCHAR* Text) const
		{
			FScopeLock Lock(&Mutex);
			int32 N = 0;
			for (const TPair<ELogVerbosity::Type, FString>& Line : Lines)
			{
				N += (Line.Key == Verbosity && Line.Value.Contains(Text)) ? 1 : 0;
			}
			return N;
		}

		void Reset()
		{
			FScopeLock Lock(&Mutex);
			Lines.Reset();
		}

	private:
		FName Category;
		mutable FCriticalSection Mutex;
		TArray<TPair<ELogVerbosity::Type, FString>> Lines;
	};

	/** 24 chunks of rolling ground (a surface 7 to 21 voxels up), at LOD 0, 1 and 2 in turn. */
	TArray<FVoxelMeshingRequest> MakeRequests()
	{
		constexpr int32 CS = VoxelMeshingTestFixtures::TestChunkSize;
		TArray<FVoxelMeshingRequest> Requests;
		for (int32 I = 0; I < 24; ++I)
		{
			const FIntVector Chunk(I % 4, I / 4, 0);
			FVoxelMeshingRequest R;
			R.ChunkCoord = Chunk;
			R.LODLevel = I % 3;
			R.ChunkSize = CS;
			R.VoxelSize = VoxelMeshingTestFixtures::TestVoxelSize;
			R.MeshCellDomain = EVoxelMeshCellDomain::Interior;
			R.VoxelData = VoxelMeshingTestFixtures::FillVoxels(Chunk * CS, [](int32 X, int32 Y, int32 Z)
			{
				return Z < 14 + static_cast<int32>(4.0f * FMath::Sin(X * 0.21f) + 3.0f * FMath::Cos(Y * 0.17f));
			});
			Requests.Add(MoveTemp(R));
		}
		return Requests;
	}

	/**
	 * Mesh the chunks at the category's default verbosity and at Verbose, capturing the category.
	 * @param Test the test reporting
	 * @param Mesher an initialized mesher with its config set
	 * @param PerChunkText the per-chunk line's text
	 */
	void Run(FAutomationTestBase& Test, IVoxelMesher& Mesher, const TCHAR* PerChunkText)
	{
		const TArray<FVoxelMeshingRequest> Requests = MakeRequests();
		const ELogVerbosity::Type Default = LogVoxelMeshing.GetVerbosity();
		FCategoryCapture Capture(LogVoxelMeshing.GetCategoryName());
		GLog->AddOutputDevice(&Capture);

		int32 Meshed = 0;
		for (const FVoxelMeshingRequest& Request : Requests)
		{
			FChunkMeshData Mesh;
			Meshed += (Mesher.GenerateMeshCPU(Request, Mesh) && Mesh.GetVertexCount() > 0) ? 1 : 0;
		}
		GLog->Flush();
		const TArray<FString> Loud = Capture.AtLogOrAbove();
		Test.TestEqual(TEXT("Every chunk meshes with a surface"), Meshed, Requests.Num());
		Test.TestEqual(FString::Printf(TEXT("No LogVoxelMeshing line at Log or above while %d chunks mesh (the first: %s)"),
			Requests.Num(), Loud.Num() > 0 ? *Loud[0] : TEXT("none")), Loud.Num(), 0);

		// Raised, the per-chunk line is still there, once a chunk.
		Capture.Reset();
		LogVoxelMeshing.SetVerbosity(ELogVerbosity::Verbose);
		for (const FVoxelMeshingRequest& Request : Requests)
		{
			FChunkMeshData Mesh;
			Mesher.GenerateMeshCPU(Request, Mesh);
		}
		GLog->Flush();
		LogVoxelMeshing.SetVerbosity(Default);
		GLog->RemoveOutputDevice(&Capture);
		Test.TestEqual(TEXT("With LogVoxelMeshing at Verbose the per-chunk line arrives once a chunk, at Verbose"),
			Capture.Count(ELogVerbosity::Verbose, PerChunkText), Requests.Num());
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMeshingHotLogLinesDualContourTest, "VoxelWorlds.Meshing.HotLogLines.DualContour",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMeshingHotLogLinesDualContourTest::RunTest(const FString& Parameters)
{
	FVoxelCPUDualContourMesher Mesher;
	Mesher.Initialize();
	Mesher.SetConfig(VoxelMeshingTestFixtures::MakeDCConfig());
	VoxelMeshingHotLogLines::Run(*this, Mesher, TEXT("DC meshing chunk"));
	Mesher.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMeshingHotLogLinesMarchingCubesTest, "VoxelWorlds.Meshing.HotLogLines.MarchingCubes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMeshingHotLogLinesMarchingCubesTest::RunTest(const FString& Parameters)
{
	FVoxelCPUMarchingCubesMesher Mesher;
	Mesher.Initialize();
	Mesher.SetConfig(VoxelMeshingTestFixtures::MakeMCConfig(false));
	VoxelMeshingHotLogLines::Run(*this, Mesher, TEXT("MarchingCubes meshing chunk"));
	Mesher.Shutdown();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
