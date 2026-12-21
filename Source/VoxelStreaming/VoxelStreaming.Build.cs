// Copyright Daniel Raquel. All Rights Reserved.

using UnrealBuildTool;

public class VoxelStreaming : ModuleRules
{
	public VoxelStreaming(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicIncludePaths.AddRange(
			new string[] {
			}
		);

		PrivateIncludePaths.AddRange(
			new string[] {
			}
		);

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
			"ChaosCore", // linked, not included: Chaos:: symbols reached through Chaos/TriangleMeshImplicitObject.h
				"Core",
				"CoreUObject",
				"Engine",
				"VoxelCore",
				"VoxelLOD",
				"VoxelRendering",
				"VoxelGeneration",
				"VoxelMeshing",
				"Chaos", // VoxelCollisionManager.h: Chaos/TriangleMeshImplicitObject.h (FAsyncCollisionResult::TriMesh)
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"ProceduralMeshComponent", // the far ocean's meshes (WM-E1)
				"RenderCore", // the bench's game and render thread times (stat unit's)
				"RHI", // the bench's GPU frame time
				"PhysicsCore", // VoxelCollisionManager.cpp: UPhysicalMaterial; the public headers reach FCollisionShape through Engine
				"VoxelScatter", // the chunk manager and the bench; VoxelChunkManager.h only forward-declares UVoxelScatterManager
				"Json", // voxel.World.Caves.RouteCheck reads a route or walk file
			}
		);

		// Editor-only dependencies for viewport camera tracking
		if (Target.bBuildEditor)
		{
			PrivateDependencyModuleNames.Add("UnrealEd");
			// Streaming.CookedFadeMaterial: a cook's save context needs a target platform (G342)
			PrivateDependencyModuleNames.Add("TargetPlatform");
		}

		DynamicallyLoadedModuleNames.AddRange(
			new string[]
			{
			}
		);
	}
}
