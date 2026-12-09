// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "IVoxelMesher.h"
#include "VoxelCPUDualContourMesher.h"
#include "VoxelCPUMarchingCubesMesher.h"
#include "VoxelMeshingTestFixtures.h"
#include "VoxelMeshingTypes.h"
#include "ChunkRenderData.h"
#include "VoxelData.h"

#if WITH_DEV_AUTOMATION_TESTS

// A steep plane (77 degrees from flat) whose density ramps either across the face (the distance along the normal) or
// straight up (that distance divided by the normal's Z, what generation writes on a slope), meshed by both smooth
// meshers at LOD 0, 1 and 2. A ramp across the face puts the vertices on the plane; a ramp straight up leaves the
// horizontal grid edges between two saturated voxels, where the meshers place the vertex at the middle of the edge.

namespace SteepFaceMeshingTestHelpers
{
	constexpr int32 SteepFaceChunkSize = 32;
	constexpr int32 SteepFaceLODCount = 3;

	/** The plane's centre, in voxels: the same offset the saturated-plane fixture of the marching cubes tests uses. */
	FVector3f SteepFaceCentre()
	{
		return FVector3f(SteepFaceChunkSize * 0.5f + 0.3f, SteepFaceChunkSize * 0.5f - 0.2f, SteepFaceChunkSize * 0.5f + 0.15f);
	}

	/** The steep plane's unit normal, pointing into the air. */
	FVector3f SteepFaceNormal()
	{
		return FVector3f(0.9157f, 0.3333f, 0.2250f).GetSafeNormal();
	}

	/**
	 * A plane through the chunk's centre (solid below, the normal pointing into the air) whose density saturates one
	 * ramp-width either side of the surface. bAcross ramps over the distance along the normal; otherwise over the
	 * vertical distance to the plane (that distance divided by the normal's Z).
	 */
	FVoxelMeshingRequest CreateSteepFaceRequest(int32 LODLevel, bool bAcross, EVoxelMeshCellDomain Domain)
	{
		const FVector3f Normal = SteepFaceNormal();
		const FVector3f Centre = SteepFaceCentre();
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = SteepFaceChunkSize;
		Request.VoxelSize = 100.0f;
		Request.LODLevel = LODLevel;
		Request.MeshCellDomain = Domain;
		Request.VoxelData.SetNum(SteepFaceChunkSize * SteepFaceChunkSize * SteepFaceChunkSize);
		for (int32 Z = 0; Z < SteepFaceChunkSize; ++Z)
		{
			for (int32 Y = 0; Y < SteepFaceChunkSize; ++Y)
			{
				for (int32 X = 0; X < SteepFaceChunkSize; ++X)
				{
					float Above = FVector3f::DotProduct(FVector3f(static_cast<float>(X), static_cast<float>(Y), static_cast<float>(Z)) - Centre, Normal);
					if (!bAcross)
					{
						Above /= Normal.Z;
					}
					const float Density = (FMath::Clamp(-Above, -1.0f, 1.0f) + 1.0f) * 127.5f;
					Request.VoxelData[X + Y * SteepFaceChunkSize + Z * SteepFaceChunkSize * SteepFaceChunkSize] =
						FVoxelData(1, static_cast<uint8>(FMath::Clamp(Density, 0.0f, 255.0f)));
				}
			}
		}
		return Request;
	}

	/** Largest and RMS distance (voxels) from the plane of the vertices more than Margin voxels inside the chunk. */
	void MeasureSteepFace(const FChunkMeshData& Mesh, float VoxelSize, float Margin, float& OutMax, float& OutRms, int32& OutCount)
	{
		const FVector3f Normal = SteepFaceNormal();
		const FVector3f Centre = SteepFaceCentre();
		double SumSq = 0.0;
		OutMax = 0.0f;
		OutCount = 0;
		for (const FVector3f& Position : Mesh.Positions)
		{
			const FVector3f V = Position / VoxelSize;
			if (V.GetMin() < Margin || V.GetMax() > SteepFaceChunkSize - Margin)
			{
				continue;
			}
			const float Distance = FMath::Abs(FVector3f::DotProduct(V - Centre, Normal));
			OutMax = FMath::Max(OutMax, Distance);
			SumSq += static_cast<double>(Distance) * Distance;
			++OutCount;
		}
		OutRms = OutCount > 0 ? static_cast<float>(FMath::Sqrt(SumSq / OutCount)) : 0.0f;
	}

	/**
	 * Meshes the steep plane at LOD 0, 1 and 2 with both ramps through Mesher and checks the vertices' distance from it.
	 * MinCountLOD2 is the fewest vertices measured at LOD 2 that still counts as a sample (LOD 0 and 1 need more than 50).
	 */
	void RunSteepFaceTest(FAutomationTestBase& Test, IVoxelMesher& Mesher, EVoxelMeshCellDomain Domain, int32 MinCountLOD2)
	{
		float MaxUp[SteepFaceLODCount] = {};
		float RmsUp[SteepFaceLODCount] = {};
		float MaxAcross[SteepFaceLODCount] = {};
		float RmsAcross[SteepFaceLODCount] = {};
		for (int32 LOD = 0; LOD < SteepFaceLODCount; ++LOD)
		{
			// Away from the chunk's faces, where the taps clamp (no neighbour data here).
			const float Margin = 1.5f * (1 << LOD) + 1.0f;
			const int32 MinCount = LOD < 2 ? 50 : MinCountLOD2;
			for (int32 Ramp = 0; Ramp < 2; ++Ramp)
			{
				const bool bAcross = Ramp == 1;
				const TCHAR* RampLabel = bAcross ? TEXT("across") : TEXT("up");
				const FVoxelMeshingRequest Request = CreateSteepFaceRequest(LOD, bAcross, Domain);
				FChunkMeshData Mesh;
				Test.TestTrue(*FString::Printf(TEXT("LOD %d, %s: meshing succeeds"), LOD, RampLabel), Mesher.GenerateMeshCPU(Request, Mesh));
				int32 Count = 0;
				MeasureSteepFace(Mesh, Request.VoxelSize, Margin, bAcross ? MaxAcross[LOD] : MaxUp[LOD], bAcross ? RmsAcross[LOD] : RmsUp[LOD], Count);
				Test.AddInfo(FString::Printf(TEXT("LOD %d, %s: %d vertices measured"), LOD, RampLabel, Count));
				Test.TestTrue(*FString::Printf(TEXT("LOD %d, %s: vertices measured (%d)"), LOD, RampLabel, Count), Count > MinCount);
			}
		}
		Test.TestTrue(TEXT("control, LOD 0: a ramp straight up puts vertices off a steep face"), RmsUp[0] >= 0.1f);
		Test.TestTrue(*FString::Printf(TEXT("LOD 0: a ramp across the face puts them on it (max %.4f)"), MaxAcross[0]), MaxAcross[0] <= 0.05f);
		Test.TestTrue(*FString::Printf(TEXT("LOD 1 (max %.4f)"), MaxAcross[1]), MaxAcross[1] <= 0.1f);
		Test.TestTrue(*FString::Printf(TEXT("LOD 2 (max %.4f)"), MaxAcross[2]), MaxAcross[2] <= 0.1f);
		Test.AddInfo(FString::Printf(TEXT("Vertex distance from the plane in voxels, LOD 0/1/2. RMS up: %.4f / %.4f / %.4f; RMS across: %.4f / %.4f / %.4f; max up: %.4f / %.4f / %.4f; max across: %.4f / %.4f / %.4f"),
			RmsUp[0], RmsUp[1], RmsUp[2], RmsAcross[0], RmsAcross[1], RmsAcross[2],
			MaxUp[0], MaxUp[1], MaxUp[2], MaxAcross[0], MaxAcross[1], MaxAcross[2]));
	}
} // namespace SteepFaceMeshingTestHelpers

/** Marching Cubes on a steep plane: a ramp across the face puts the vertices on it at every LOD, a ramp straight up does not. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSteepFaceMarchingCubesTest, "VoxelWorlds.Meshing.SteepFace.MarchingCubes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSteepFaceMarchingCubesTest::RunTest(const FString& Parameters)
{
	using namespace SteepFaceMeshingTestHelpers;
	FVoxelCPUMarchingCubesMesher Mesher;
	Mesher.Initialize();
	FVoxelMeshingConfig Config;
	Config.IsoLevel = 0.5f;
	Config.bGenerateUVs = true;
	Config.bCalculateAO = false;
	Mesher.SetConfig(Config);
	RunSteepFaceTest(*this, Mesher, EVoxelMeshCellDomain::WholeChunk, 50);
	Mesher.Shutdown();
	return true;
}

/** Dual Contouring on a steep plane: a ramp across the face puts the vertices on it at every LOD, a ramp straight up does not. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSteepFaceDualContouringTest, "VoxelWorlds.Meshing.SteepFace.DualContouring",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSteepFaceDualContouringTest::RunTest(const FString& Parameters)
{
	using namespace SteepFaceMeshingTestHelpers;
	FVoxelCPUDualContourMesher Mesher;
	Mesher.Initialize();
	Mesher.SetConfig(VoxelMeshingTestFixtures::MakeDCConfig());
	// The interior pass needs no neighbour data. At LOD 2 (stride 4) this mesher makes one vertex per cell, so the measured
	// patch holds about 30 of them where Marching Cubes' several triangles per cell give more than 50: the lower floor.
	RunSteepFaceTest(*this, Mesher, EVoxelMeshCellDomain::Interior, 20);
	Mesher.Shutdown();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
