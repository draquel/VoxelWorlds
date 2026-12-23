// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ChunkRenderData.h"

/**
 * Merge a seam owner's slots into the one mesh its seam bucket submits (the chunk manager's SubmitSeamOwnerBucket; the
 * seam bucket in STREAMING_AND_SEAMS.md). The slots are concatenated in order, an invalid slot (no triangle) skipped:
 * the positions, normals, UVs, UV1s and colours appended as they are, the material blends padded with zeros where a
 * slot has none so the merged array stays one entry per vertex once any slot has them, and each slot's indices rebased
 * by the vertices before it. The Lumen cards and the bucket's LOD are not merged here (the caller's).
 *
 * The prepared path (F1: the slots' render vertices made on their seam workers, FChunkMeshData::PrepareRenderVertices)
 * is taken when bUsePrepared holds, every valid slot has its render vertices and box, each of the normals, UVs and
 * colours is either full-size on every valid slot or absent on every one, and each slot's blends are full-size or
 * absent: then concatenating the slots' conversions equals converting their concatenation, byte for byte. On it only the
 * positions and the render vertices are appended (no normal, UV, UV1, colour or blend), the indices rebased as above,
 * and RenderBounds set to the union of the slots' boxes in slot order, which equals the box made point by point over
 * the merged vertices, signed zeros included. Any other input runs the attribute merge, which the renderer converts.
 *
 * Game thread or any thread, on slots no other thread writes. Pure: reads the slots, writes only OutMerged.
 *
 * @param Slots The owner's slots in slot order (face, edge and corner seams; null or invalid slots are skipped)
 * @param bUsePrepared Whether the prepared path may be taken (voxel.Seam.PrepareRenderVertices)
 * @param OutMerged Receives the merged mesh: its positions, render vertices, box and indices on the prepared path, its
 *        attributes and indices otherwise (expected empty on entry)
 * @param bOutPrepared Receives whether the prepared path was taken
 */
void MergeVoxelSeamSlots(TConstArrayView<FChunkMeshData*> Slots, bool bUsePrepared, FChunkMeshData& OutMerged, bool& bOutPrepared);
