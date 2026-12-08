// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IVoxelMesher.h"

/** The cubic chunk pass's bit rows of solid and occluding voxels (G311); defined in VoxelCPUCubicMesher.cpp. */
struct FVoxelCubicRows;

/** One cubic chunk pass's stage times (G311, `voxel.Mesh.CubicStageTimes`); defined in VoxelCPUCubicMesher.cpp. */
struct FVoxelCubicStageTimes;

/**
 * CPU cubic mesher (blocky terrain), the only cubic mesher.
 *
 * Emits a quad for every face of a solid voxel whose neighbour across that face is air (or where
 * either side is a non-occluding material such as leaves), optionally greedy-merging coplanar faces
 * of the same material and biome into larger quads.
 *
 * Seam ownership (SEAM_OWNERSHIP_ARCHITECTURE.md §2.3, "trivially compatible"; world modes review
 * WM-C1): in streaming the chunk manager asks for the Interior domain, which emits every face except
 * those lying on the chunk's six boundary planes, and reads nothing outside the chunk, so it never
 * waits for or re-meshes on a neighbour. The faces on a boundary plane belong to that chunk pair's
 * face seam job (GenerateFaceSeamMeshCPU), which culls them against both chunks' voxels. No cubic
 * face lies only on a chunk edge or corner, so edge and corner seams carry no geometry.
 * The WholeChunk domain (whole chunk, boundary faces culled against the request's face-neighbour slices)
 * serves collision and tests.
 *
 * Vertex AO (colour channel B) samples outside the chunk as air in the Interior domain, and outside
 * the two chunks in a face seam; no voxel material reads it today.
 *
 * The chunk pass's face masks (G311): by default they come from two bit rows per row of the chunk along X, which voxels
 * are solid and which are solid and occlude, built once from the voxel array in its own order; a face is a solid voxel
 * whose neighbour across it is not also an occluding solid while the voxel occludes (ShouldRenderFace, row-wide), the
 * neighbours' planes read once for the boundary slices, and a slice with no face skipped. `voxel.Mesh.CubicRowMasks 0`
 * reads every voxel and its neighbour through FCubicPass for each of the 6 x ChunkSize slices instead (the path before
 * G311). The two give the same mesh, array for array; chunks wider than 64 voxels take the voxel path.
 *
 * Thread safety: GenerateMeshCPU and the seam entry points only read the request and Config, so they
 * may run on worker threads concurrently.
 *
 * @see IVoxelMesher
 */
class VOXELMESHING_API FVoxelCPUCubicMesher : public IVoxelMesher
{
public:
	FVoxelCPUCubicMesher();
	virtual ~FVoxelCPUCubicMesher() override;

	// ============================================================================
	// IVoxelMesher Interface
	// ============================================================================

	virtual void Initialize() override;
	virtual void Shutdown() override;
	virtual bool IsInitialized() const override;

	virtual bool GenerateMeshCPU(
		const FVoxelMeshingRequest& Request,
		FChunkMeshData& OutMeshData) override;

	virtual bool GenerateMeshCPU(
		const FVoxelMeshingRequest& Request,
		FChunkMeshData& OutMeshData,
		FVoxelMeshingStats& OutStats) override;

	virtual void SetConfig(const FVoxelMeshingConfig& Config) override;
	virtual const FVoxelMeshingConfig& GetConfig() const override;

	virtual FString GetMesherTypeName() const override { return TEXT("CPU Cubic"); }

	// ============================================================================
	// Seam-Ownership Meshing (SEAM_OWNERSHIP_ARCHITECTURE.md §2.3)
	// ============================================================================

	/**
	 * Mesh the faces on the plane shared by the owner A and B = A + unit(Axis): A's faces toward +Axis
	 * in its last layer and B's faces toward -Axis in its first, each culled against the other side's
	 * voxel. Positions are in the owner's local frame (the plane sits at ChunkSize * VoxelSize along
	 * Axis). The LOD fields are ignored: cubic always meshes at full resolution (decision D7).
	 *
	 * @param SeamRequest Owner, axis and both chunks' edit-merged voxels
	 * @param OutMeshData Receives the seam's quads (empty when no face is visible on the plane)
	 * @return false only for an invalid request or an uninitialized mesher
	 */
	virtual bool GenerateFaceSeamMeshCPU(const FVoxelFaceSeamRequest& SeamRequest, FChunkMeshData& OutMeshData) override;

	/**
	 * Edge seams carry no cubic geometry (every face lies in a face plane): returns an empty mesh.
	 * The chunk manager does not schedule them for cubic (FVoxelSeamRegistry::SetFaceSeamsOnly).
	 */
	virtual bool GenerateEdgeSeamMeshCPU(const FVoxelEdgeSeamRequest& SeamRequest, FChunkMeshData& OutMeshData) override;

	/** Corner seams carry no cubic geometry: returns an empty mesh. See GenerateEdgeSeamMeshCPU. */
	virtual bool GenerateCornerSeamMeshCPU(const FVoxelCornerSeamRequest& SeamRequest, FChunkMeshData& OutMeshData) override;

	/**
	 * Whether a face of the voxel at (X, Y, Z) lies on one of the chunk's six boundary planes (the
	 * +X face of the last X layer, the -X face of the first, and so on): the faces the Interior domain
	 * leaves to the face seams.
	 */
	static bool IsBoundaryFace(int32 Face, int32 X, int32 Y, int32 Z, int32 ChunkSize);

	/** How a chunk pass builds its face masks (G311). */
	enum class EMaskPath : uint8
	{
		/** As `voxel.Mesh.CubicRowMasks` says (1 = Rows, the default). */
		Default,
		/** Every voxel and its neighbour read through FCubicPass, slice by slice (the path before G311). */
		Voxels,
		/** From the chunk's bit rows of solid and occluding voxels (falls back to Voxels past 64 voxels a chunk). */
		Rows
	};

	/**
	 * GenerateMeshCPU with the face masks built one way, for the tests and the check that compares the two
	 * (`voxel.Mesh.CubicRowMasksCheck`). Both ways give the same mesh and stats.
	 * @param Request The chunk's voxels and, for the WholeChunk domain, its neighbours' planes
	 * @param OutMeshData Receives the mesh
	 * @param OutStats Receives the counts
	 * @param Path The way to build the masks
	 * @return false only for an invalid request or an uninitialized mesher
	 */
	bool GenerateMeshCPUWithPath(const FVoxelMeshingRequest& Request, FChunkMeshData& OutMeshData, FVoxelMeshingStats& OutStats,
		EMaskPath Path);

	/**
	 * Whether two meshes are the same, array for array and bit for bit (positions, normals, UVs, UV1s, colours, material
	 * blends, indices, the masked flag).
	 * @param A One mesh
	 * @param B The other
	 * @return true when every array has the same length and bytes
	 */
	static bool AreMeshesIdentical(const FChunkMeshData& A, const FChunkMeshData& B);

private:
	using FCubicRows = FVoxelCubicRows;
	using FCubicStageTimes = FVoxelCubicStageTimes;
	/**
	 * The voxels one meshing pass reads, in the frame of the chunk whose mesh it emits (for a face
	 * seam, the owner's). Own is that chunk. A face seam adds the neighbour B = Own + unit(OtherAxis),
	 * whose voxels sit at [ChunkSize, 2 * ChunkSize) along OtherAxis. Whole-chunk (WholeChunk domain)
	 * meshing reads one plane of each face neighbour from the request's slices instead. Anything
	 * else reads as air.
	 */
	struct FCubicPass
	{
		const FVoxelData* Own = nullptr;
		const FVoxelData* Other = nullptr;
		int32 OtherAxis = -1;
		const FVoxelMeshingRequest* Slices = nullptr;
		int32 ChunkSize = 0;
		float VoxelSize = 100.0f;

		/** The voxel at (X, Y, Z) in the pass's frame. */
		FVoxelData GetVoxel(int32 X, int32 Y, int32 Z) const;
	};

	/** Build the pass for a whole-chunk request: Full reads the face slices, Interior reads none. */
	static FCubicPass MakeChunkPass(const FVoxelMeshingRequest& Request);

	/**
	 * Read a face neighbour's voxel from the request's slices (one plane per face; anything further,
	 * or diagonal, is air). Used by the WholeChunk domain.
	 */
	static FVoxelData GetSliceVoxel(const FVoxelMeshingRequest& Request, int32 X, int32 Y, int32 Z);

	/**
	 * Check if a face should be rendered: the neighbour across it is air, or either side is a
	 * non-occluding material.
	 */
	bool ShouldRenderFace(
		const FCubicPass& Pass,
		int32 X, int32 Y, int32 Z,
		int32 Face) const;

	/**
	 * Emit a quad face to the mesh data.
	 */
	void EmitQuad(
		FChunkMeshData& MeshData,
		const FCubicPass& Pass,
		int32 X, int32 Y, int32 Z,
		int32 Face,
		const FVoxelData& Voxel) const;

	// ============================================================================
	// Greedy Meshing
	// ============================================================================

	/**
	 * Generate mesh using greedy meshing algorithm.
	 * Merges adjacent coplanar faces with the same material into larger quads.
	 * @param bRows Build the chunk's bit rows and the masks from them, slices with no face skipped (false: every voxel
	 *        read through FCubicPass)
	 * @param Times Stage timings to add to, or null
	 */
	void GenerateMeshGreedy(
		const FVoxelMeshingRequest& Request,
		FChunkMeshData& OutMeshData,
		FVoxelMeshingStats& OutStats,
		bool bRows,
		FCubicStageTimes* Times);

	/**
	 * Generate mesh using simple per-voxel meshing algorithm.
	 * Emits one quad per visible face without merging.
	 * Useful for debugging or when per-voxel face data is needed.
	 * @param bRows Build the chunk's bit rows and read the faces from them (false: every voxel read through FCubicPass)
	 * @param Times Stage timings to add to, or null
	 */
	void GenerateMeshSimple(
		const FVoxelMeshingRequest& Request,
		FChunkMeshData& OutMeshData,
		FVoxelMeshingStats& OutStats,
		bool bRows,
		FCubicStageTimes* Times);

	/**
	 * The chunk's bit rows (G311): for each row along X (index Y + Z * ChunkSize) which voxels are solid and which are
	 * solid and occluding, the neighbours' occluding voxels on the boundary planes the WholeChunk domain reads (none in
	 * the Interior domain, none for a missing neighbour: air), and the material table's non-occluding flags.
	 * @param Request The chunk pass's request (ChunkSize at most 64)
	 * @param OutRows Receives the rows
	 */
	void BuildCubicRows(const FVoxelMeshingRequest& Request, FCubicRows& OutRows) const;

	/**
	 * One slice's face mask from the bit rows: the same mask BuildFaceMask makes for a chunk pass.
	 * @param Face Face direction (0-5)
	 * @param SliceIndex Position along the face's primary axis (0 to ChunkSize - 1)
	 * @param Rows The chunk's bit rows
	 * @param OutMask Receives the mask when the slice has a face (left as it was otherwise)
	 * @param OutRowsWithFaces Bit V set when mask row V holds a face
	 * @param bOutAnyNonOccluding Whether a face of the slice is of a non-occluding material
	 * @return Whether the slice has any face
	 */
	bool BuildFaceMaskFromRows(int32 Face, int32 SliceIndex, const FCubicRows& Rows, TArray<uint16>& OutMask,
		uint64& OutRowsWithFaces, bool& bOutAnyNonOccluding) const;

	/**
	 * Greedy-mesh one slice of one face direction: build its face mask, emit its non-occluding faces
	 * as 1x1 quads and merge the rest.
	 * @param Face Face direction (0-5)
	 * @param SliceIndex Position along the face's primary axis, in the pass's frame
	 * @param Pass The voxels to read
	 * @param FaceMask Scratch mask (ChunkSize^2)
	 * @param Processed Scratch flags (ChunkSize^2)
	 * @param OutMeshData Output mesh data
	 * @param OutGeneratedFaces Counter for generated (merged) faces
	 */
	void ProcessSliceGreedy(
		int32 Face,
		int32 SliceIndex,
		const FCubicPass& Pass,
		TArray<uint16>& FaceMask,
		TArray<bool>& Processed,
		FChunkMeshData& OutMeshData,
		uint32& OutGeneratedFaces) const;

	/**
	 * The part of ProcessSliceGreedy after the mask: the non-occluding faces as 1x1 quads, then the greedy merge of the
	 * rest, in the order ProcessSliceGreedy has always emitted them.
	 * @param Face Face direction (0-5)
	 * @param SliceIndex Position along the face's primary axis, in the pass's frame
	 * @param Pass The voxels to read (the quads' AO and the non-occluding faces' voxels)
	 * @param FaceMask The slice's mask (its non-occluding faces are cleared)
	 * @param Processed Scratch flags (ChunkSize^2)
	 * @param RowsWithFaces Bit V set when mask row V may hold a face (rows without one are skipped; all bits for none known)
	 * @param bAnyNonOccluding Whether a face may be of a non-occluding material (false skips the 1x1 pre-pass)
	 * @param OutMeshData Output mesh data
	 * @param OutGeneratedFaces Counter for generated (merged) faces
	 * @param Times Stage timings to add the quads' emission to, or null
	 */
	void MergeSliceGreedy(
		int32 Face,
		int32 SliceIndex,
		const FCubicPass& Pass,
		TArray<uint16>& FaceMask,
		TArray<bool>& Processed,
		uint64 RowsWithFaces,
		bool bAnyNonOccluding,
		FChunkMeshData& OutMeshData,
		uint32& OutGeneratedFaces,
		FCubicStageTimes* Times) const;

	/**
	 * Mesh one slice of one face direction without merging (one quad per visible face).
	 * @param Face Face direction (0-5)
	 * @param SliceIndex Position along the face's primary axis, in the pass's frame
	 * @param Pass The voxels to read
	 * @param OutMeshData Output mesh data
	 * @param OutGeneratedFaces Counter for generated faces
	 */
	void ProcessSliceSimple(
		int32 Face,
		int32 SliceIndex,
		const FCubicPass& Pass,
		FChunkMeshData& OutMeshData,
		uint32& OutGeneratedFaces) const;

	/**
	 * Build a 2D face mask for a slice perpendicular to a face direction.
	 * @param Face Face direction
	 * @param SliceIndex Position along the primary axis
	 * @param Pass The voxels to read
	 * @param OutMask Output mask (ChunkSize x ChunkSize), 0 = no face, otherwise (MaterialID + 1) | (BiomeID << 8)
	 */
	void BuildFaceMask(
		int32 Face,
		int32 SliceIndex,
		const FCubicPass& Pass,
		TArray<uint16>& OutMask) const;

	/**
	 * Emit a merged quad covering multiple voxels.
	 * @param Face Face direction
	 * @param SliceIndex Position along the primary axis
	 * @param U Start position on first secondary axis
	 * @param V Start position on second secondary axis
	 * @param Width Size along first secondary axis
	 * @param Height Size along second secondary axis
	 * @param MaterialID Material for this quad
	 * @param BiomeID Biome for this quad
	 */
	void EmitMergedQuad(
		FChunkMeshData& MeshData,
		const FCubicPass& Pass,
		int32 Face,
		int32 SliceIndex,
		int32 U, int32 V,
		int32 Width, int32 Height,
		uint8 MaterialID,
		uint8 BiomeID) const;

	/**
	 * Get the axis mapping for a face direction.
	 * @param Face Face direction (0-5)
	 * @param OutPrimaryAxis The axis perpendicular to the face (0=X, 1=Y, 2=Z)
	 * @param OutUAxis The first axis parallel to the face
	 * @param OutVAxis The second axis parallel to the face
	 * @param OutPositive Whether the face points in the positive direction
	 */
	static void GetFaceAxes(int32 Face, int32& OutPrimaryAxis, int32& OutUAxis, int32& OutVAxis, bool& OutPositive);

	/** Whether the mesher is initialized */
	bool bIsInitialized = false;

	/** Current configuration */
	FVoxelMeshingConfig Config;

	/**
	 * The table the non-occluding flags come from: the world's (Config.Materials), or the registry's defaults (G101).
	 * @return The table
	 */
	const FVoxelMaterialTable& GetMaterials() const;

	// ============================================================================
	// Face Data Tables
	// ============================================================================

	/** Face direction offsets (6 faces) */
	static const FIntVector FaceOffsets[6];

	/** Face normals */
	static const FVector3f FaceNormals[6];

	/** Quad vertex offsets for each face (4 vertices per face) */
	static const FVector3f QuadVertices[6][4];

	/** Per-face UV coordinates to ensure consistent texture orientation */
	static const FVector2f FaceUVs[6][4];

	/** AO neighbor offsets: [Face][Vertex][Side1, Side2, Corner] */
	static const FIntVector AONeighborOffsets[6][4][3];

	// ============================================================================
	// Ambient Occlusion
	// ============================================================================

	/**
	 * Calculate AO for a single vertex of a face.
	 * Uses the standard voxel AO algorithm checking side1, side2, and corner neighbors.
	 * @param Pass The voxels to read
	 * @param X, Y, Z Voxel position
	 * @param Face Face direction (0-5)
	 * @param VertexIndex Vertex index within the face (0-3)
	 * @return AO value 0-3 (0=unoccluded, 3=fully occluded)
	 */
	uint8 CalculateVertexAO(
		const FCubicPass& Pass,
		int32 X, int32 Y, int32 Z,
		int32 Face, int32 VertexIndex) const;

	/**
	 * Calculate AO for all 4 vertices of a face.
	 * @param Pass The voxels to read
	 * @param X, Y, Z Voxel position
	 * @param Face Face direction (0-5)
	 * @param OutAO Output array of 4 AO values (0-3 each)
	 */
	void CalculateFaceAO(
		const FCubicPass& Pass,
		int32 X, int32 Y, int32 Z,
		int32 Face, uint8 OutAO[4]) const;
};
