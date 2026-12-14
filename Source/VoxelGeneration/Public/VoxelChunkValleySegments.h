// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

struct FVoxelNoiseGenerationRequest;
struct FVoxelValleySegment;
class FVoxelValleyNetwork;

/**
 * The valleys' change to the natural height (Documentation/VALLEYS_PLAN.md, section 6.2), one float evaluation the CPU
 * generator, the shader (GpuApplyValleys, Valleys.ush) and the world modes' point query share, operation for operation.
 *
 * Each valley segment that reaches a point gives a weight there: 1 on the floor (within its half width of the centre
 * curve), a smoothstep down to 0 across the side to the valley's half width, scaled by the head's taper; and a floor:
 * the floor's height interpolated along the segment. Its change to the height is Weight x (Floor - Natural). The
 * segments combine as the deepest cut (the least change under 0) plus the highest fill (the greatest over 0): each is
 * continuous where segments overlap (a junction, two valleys side by side), so the height has no step. Ground under the
 * sea is left as it is: a valley that reaches the sea has reached it.
 *
 * A segment is ValleySegmentStride float4s: [A.xyz, floor at A] [B.xyz, floor at B] [floor half width, valley half width,
 * taper at A, taper at B], positions in the frame of the reader: on a heightmap world a chunk's origin corner for the
 * generators and a tile's corner for the point query, every z 0; on a planet (the plan's V5) points on the datum sphere
 * less the chunk anchor's datum point for the generators (the conditioning lines' frame) and less a tile's middle for
 * the point query. The distance is the chord, the same on the CPU and the GPU.
 *
 * A ravine's pieces (D237) are evaluated by a step of their own, RavineSegmentAt, mirrored in the shader's
 * GpuApplyRavines (Ravines.ush) operation for operation, and folded after the valleys (FoldRavine). Their rows keep the
 * layout, but only on a heightmap world (ravines exist on no planet), where every z is 0: the two z slots hold the
 * direction of the piece before it in its ravine instead (AppendRavineRows), so a ravine row must never go to SegmentAt,
 * which would read that direction as a height.
 */
namespace VoxelValleyCarve
{
	static constexpr int32 SegmentStride = 3;

	/**
	 * A segment's weight and floor at a point.
	 * @param P The point, in the segment's frame (z 0 on a heightmap world)
	 * @param R0, R1, R2 The segment's three rows
	 * @param OutWeight 0 outside the valley, 1 on its floor
	 * @param OutFloor The floor's height at the point's nearest place along the segment
	 */
	FORCEINLINE void SegmentAt(const FVector3f& P, const FVector4f& R0, const FVector4f& R1, const FVector4f& R2, float& OutWeight, float& OutFloor)
	{
		const float ABx = R1.X - R0.X;
		const float ABy = R1.Y - R0.Y;
		const float ABz = R1.Z - R0.Z;
		const float Length2 = ABx * ABx + ABy * ABy + ABz * ABz;
		const float T = Length2 > 0.0f ? FMath::Clamp(((P.X - R0.X) * ABx + (P.Y - R0.Y) * ABy + (P.Z - R0.Z) * ABz) / Length2, 0.0f, 1.0f) : 0.0f;
		const float Dx = P.X - (R0.X + ABx * T);
		const float Dy = P.Y - (R0.Y + ABy * T);
		const float Dz = P.Z - (R0.Z + ABz * T);
		const float D = FMath::Sqrt(Dx * Dx + Dy * Dy + Dz * Dz);
		OutFloor = R0.W + (R1.W - R0.W) * T;
		if (D >= R2.Y)
		{
			OutWeight = 0.0f;
			return;
		}
		const float U = FMath::Clamp((D - R2.X) / FMath::Max(1.0f, R2.Y - R2.X), 0.0f, 1.0f);
		OutWeight = (1.0f - U * U * (3.0f - 2.0f * U)) * (R2.Z + (R2.W - R2.Z) * T);
	}

	/** The cut and the fill so far, folded with one segment's change at a point. */
	FORCEINLINE void Fold(float Weight, float Floor, float Natural, float& InOutCut, float& InOutFill)
	{
		const float Change = Weight * (Floor - Natural);
		InOutCut = FMath::Min(InOutCut, Change);
		InOutFill = FMath::Max(InOutFill, Change);
	}

	/** @return The height with the cut and the fill */
	FORCEINLINE float Finish(float Natural, float Cut, float Fill)
	{
		return (Natural + Cut) + Fill;
	}

	/**
	 * A ravine piece's weight and floor at a point of a heightmap world (D237): the valleys' step (SegmentAt) in XY, a
	 * capsule about the piece, its floor and taper interpolated along it, but for the round cap before the piece's start.
	 *
	 * That cap carries the floor at the start, flat, back over the piece before, whose floor there is higher; the fold
	 * keeps the deepest cut, so on a steep floor it cut a crescent ledge at every joint. So before its start (a parameter
	 * along the piece under 0) a piece counts only where the point also lies past the end of the piece before it, along
	 * that piece's own direction: the wedge on a bend's outer side that neither piece's body covers, where the nearest
	 * place of the line is the joint and both pieces give the same distance, floor and taper. Elsewhere the piece before
	 * holds the point. A ravine's first piece (no predecessor) keeps its whole cap, the head's taper being there; the cap
	 * past a piece's end stays whole (the floor never rises downstream, so the next pieces cut at least as deep there).
	 * A point the rule does not exclude gets the capsule's value, bit for bit.
	 *
	 * The rows are AppendRavineRows': [A.x, A.y, predecessor's direction x, floor at A] [B.x, B.y, predecessor's
	 * direction y, floor at B] [floor half width, outer half width, taper at A, taper at B], the direction (0, 0) on a
	 * first piece. The z slots are never read as a coordinate: the terms they held on a heightmap world were exactly 0, so
	 * dropping them changes no bit. GpuApplyRavines (Ravines.ush) mirrors this operation for operation.
	 * @param P The point, in the rows' frame
	 * @param R0, R1, R2 The piece's three rows
	 * @param OutWeight 0 where the piece does not reach or does not count, 1 on its floor
	 * @param OutFloor The floor's height at the point's nearest place along the piece (the floor at A where the piece
	 *        does not count)
	 */
	FORCEINLINE void RavineSegmentAt(const FVector2f& P, const FVector4f& R0, const FVector4f& R1, const FVector4f& R2, float& OutWeight, float& OutFloor)
	{
		const float ABx = R1.X - R0.X;
		const float ABy = R1.Y - R0.Y;
		const float PAx = P.X - R0.X;
		const float PAy = P.Y - R0.Y;
		const float Along = PAx * ABx + PAy * ABy;
		// Before the start, with a predecessor, and not past its end along its direction: the piece before holds the point
		if (Along < 0.0f && (R0.Z != 0.0f || R1.Z != 0.0f) && PAx * R0.Z + PAy * R1.Z <= 0.0f)
		{
			OutWeight = 0.0f;
			OutFloor = R0.W;
			return;
		}
		const float Length2 = ABx * ABx + ABy * ABy;
		const float T = Length2 > 0.0f ? FMath::Clamp(Along / Length2, 0.0f, 1.0f) : 0.0f;
		const float Dx = P.X - (R0.X + ABx * T);
		const float Dy = P.Y - (R0.Y + ABy * T);
		const float D = FMath::Sqrt(Dx * Dx + Dy * Dy);
		OutFloor = R0.W + (R1.W - R0.W) * T;
		if (D >= R2.Y)
		{
			OutWeight = 0.0f;
			return;
		}
		const float U = FMath::Clamp((D - R2.X) / FMath::Max(1.0f, R2.Y - R2.X), 0.0f, 1.0f);
		OutWeight = (1.0f - U * U * (3.0f - 2.0f * U)) * (R2.Z + (R2.W - R2.Z) * T);
	}

	/**
	 * The ravines' cut so far, folded with one ravine piece's change to a height the valleys have carved: only ever a
	 * lowering (D237). RavineSegmentAt gives the piece's weight and floor; the ravines are folded after the valleys, into
	 * their finished height, and the height is that plus the deepest cut.
	 * @param Weight The ravine piece's weight at the point (RavineSegmentAt)
	 * @param Floor Its floor there (RavineSegmentAt)
	 * @param Carved The height with the valleys (Finish)
	 * @param InOutCut The ravines' cut so far, 0 to begin with
	 */
	FORCEINLINE void FoldRavine(float Weight, float Floor, float Carved, float& InOutCut)
	{
		InOutCut = FMath::Min(InOutCut, Weight * FMath::Min(Floor - Carved, 0.0f));
	}

	/**
	 * FoldRavine, keeping the weight of the piece whose cut is the deepest so far (0 with none): what a ravine column's
	 * material reads (RavineMaterialShift). The cut is FoldRavine's, bit for bit.
	 * @param Weight The ravine piece's weight at the point (RavineSegmentAt)
	 * @param Floor Its floor there (RavineSegmentAt)
	 * @param Carved The height with the valleys (Finish)
	 * @param InOutCut The ravines' cut so far, 0 to begin with
	 * @param InOutWeight The weight of the piece whose cut InOutCut is, 0 to begin with
	 */
	FORCEINLINE void FoldRavine(float Weight, float Floor, float Carved, float& InOutCut, float& InOutWeight)
	{
		const float Change = Weight * FMath::Min(Floor - Carved, 0.0f);
		if (Change < InOutCut)
		{
			InOutCut = Change;
			InOutWeight = Weight;
		}
	}

	/**
	 * The share of a ravine's open cut a wall's material depth takes (D240): 1 up to a weight of 0.75 (the wall), 0 at a
	 * weight of 1 (the floor), a smoothstep between (the wall's foot).
	 * @param Weight The weight of the ravine piece whose cut is the deepest at the point (FoldRavine's five-argument form)
	 * @return The share in [0, 1]
	 */
	FORCEINLINE float RavineWallShare(float Weight)
	{
		const float U = FMath::Clamp((Weight - 0.75f) / 0.25f, 0.0f, 1.0f);
		return 1.0f - U * U * (3.0f - 2.0f * U);
	}

	/**
	 * The depth, uu, a ravine column adds to the depth its material's layer is chosen by (D240): the part of the ravine's
	 * cut still open at the column's final height, times the wall's share. A wall's voxels so read the depth under the
	 * ground the ravine was cut from; a floor, a column a zone filled back to the ground and one a bed or a road cut
	 * further read what they read without the ravine's cut.
	 * @param Weight The weight of the piece whose cut is the deepest (FoldRavine's five-argument form)
	 * @param RavineCut The ravines' cut (0 or less)
	 * @param Carved The height with the valleys, before the ravines
	 * @param FinalHeight The column's height after the ravines, the lines and the zones
	 * @return The depth to add, uu, 0 or more
	 */
	FORCEINLINE float RavineMaterialShift(float Weight, float RavineCut, float Carved, float FinalHeight)
	{
		return RavineWallShare(Weight) * FMath::Clamp(Carved - FinalHeight, 0.0f, -RavineCut);
	}

	/** Appends a network segment as its three rows, its positions less an origin (the reader's frame) */
	VOXELGENERATION_API void AppendRows(const FVoxelValleySegment& Segment, const FVector& Origin, TArray<FVector4f>& Out);

	/**
	 * Appends a ravine piece of a heightmap world as its three rows (RavineSegmentAt's): its XY less an origin's, and in
	 * the two z slots its predecessor's direction (FVoxelValleySegment::RavinePreviousX and Y, as a unit vector; 0 and 0
	 * on a ravine's first piece).
	 * @param Piece The ravine piece
	 * @param Origin The reader's frame's origin (its z is not read)
	 * @param Out The rows, appended
	 */
	VOXELGENERATION_API void AppendRavineRows(const FVoxelValleySegment& Piece, const FVector& Origin, TArray<FVector4f>& Out);

	/**
	 * Sets a ravine piece's predecessor (FVoxelValleySegment::RavinePreviousX and Y): the unit direction in XY of the piece
	 * before it, rounded to 32767ths; none (0, 0) for a ravine's first piece.
	 * @param Piece The piece
	 * @param Previous The piece before it in its ravine, or null for its first piece
	 */
	VOXELGENERATION_API void SetRavinePrevious(FVoxelValleySegment& Piece, const FVoxelValleySegment* Previous);
}

/**
 * The valleys over each XY column of a chunk on a heightmap world: per column, the weight and the floor of every valley
 * segment that reaches it, and of every ravine segment (D237). The CPU generator works it out once per column before
 * its voxel loop (EvaluateColumns), as the conditioning lines' columns, and applies it to the column's natural height
 * (Apply).
 */
struct VOXELGENERATION_API FVoxelChunkValleyColumns
{
	/** Per column (X + Y x ChunkSize) the index of its first valley entry, and one past the last column's end; empty when no column has one */
	TArray<int32> First;

	/** (weight, floor) per valley segment that reaches a column, column after column */
	TArray<FVector2f> Entries;

	/** Per column the index of its first ravine entry, and one past the last column's end; empty when no column has one */
	TArray<int32> RavineFirst;

	/** (weight, floor) per ravine segment that reaches a column (VoxelValleyCarve::RavineSegmentAt), column after column */
	TArray<FVector2f> RavineEntries;

	/** The sea's level: a natural height under it is left as it is. -MAX_flt with no sea */
	float SeaLevel = -MAX_flt;

	/** @return Whether no column has a valley or a ravine */
	bool IsEmpty() const { return Entries.Num() == 0 && RavineEntries.Num() == 0; }

	/**
	 * A column's height with the valleys and then the ravines applied (the ravines cut the valleys' height, and nothing
	 * where the valleys leave a natural height under the sea as it is). With no ravine entry, the valleys' height.
	 * @param Column The column's index, X + Y x ChunkSize
	 * @param Natural The natural height there
	 * @return The height with the valleys and the ravines
	 */
	float Apply(int32 Column, float Natural) const
	{
		if (Natural < SeaLevel)
		{
			return Natural;
		}
		const float Carved = ApplyValleys(Column, Natural);
		if (RavineFirst.Num() == 0 || RavineFirst[Column] == RavineFirst[Column + 1])
		{
			return Carved;
		}
		float RavineCut = 0.0f;
		for (int32 Index = RavineFirst[Column]; Index < RavineFirst[Column + 1]; ++Index)
		{
			VoxelValleyCarve::FoldRavine(RavineEntries[Index].X, RavineEntries[Index].Y, Carved, RavineCut);
		}
		return Carved + RavineCut;
	}

	/**
	 * Apply's height, with what a ravine column's material reads (D240; VoxelValleyCarve::RavineMaterialShift): the height
	 * with the valleys before the ravines, the ravines' cut and the weight of the piece whose cut is the deepest. The
	 * height is Apply's, bit for bit.
	 * @param Column The column's index, X + Y x ChunkSize
	 * @param Natural The natural height there
	 * @param OutCarved The height with the valleys (the natural height where it lies under the sea)
	 * @param OutRavineCut The ravines' cut, 0 or less (0 with no ravine entry, and under the sea)
	 * @param OutRavineWeight The weight of the piece whose cut OutRavineCut is, 0 with none
	 * @return The height with the valleys and the ravines
	 */
	float ApplyKeepingRavine(int32 Column, float Natural, float& OutCarved, float& OutRavineCut, float& OutRavineWeight) const
	{
		OutRavineCut = 0.0f;
		OutRavineWeight = 0.0f;
		if (Natural < SeaLevel)
		{
			OutCarved = Natural;
			return Natural;
		}
		OutCarved = ApplyValleys(Column, Natural);
		if (RavineFirst.Num() == 0 || RavineFirst[Column] == RavineFirst[Column + 1])
		{
			return OutCarved;
		}
		for (int32 Index = RavineFirst[Column]; Index < RavineFirst[Column + 1]; ++Index)
		{
			VoxelValleyCarve::FoldRavine(RavineEntries[Index].X, RavineEntries[Index].Y, OutCarved, OutRavineCut, OutRavineWeight);
		}
		return OutCarved + OutRavineCut;
	}

	/**
	 * A column's height with the valleys alone (the sea's test is the caller's).
	 * @param Column The column's index, X + Y x ChunkSize
	 * @param Natural The natural height there
	 * @return The height with the valleys; the natural height where no valley entry reaches the column
	 */
	float ApplyValleys(int32 Column, float Natural) const
	{
		if (First.Num() == 0 || First[Column] == First[Column + 1])
		{
			return Natural;
		}
		float Cut = 0.0f, Fill = 0.0f;
		for (int32 Index = First[Column]; Index < First[Column + 1]; ++Index)
		{
			VoxelValleyCarve::Fold(Entries[Index].X, Entries[Index].Y, Natural, Cut, Fill);
		}
		return VoxelValleyCarve::Finish(Natural, Cut, Fill);
	}

	/**
	 * A column's greatest carve weight, of its valleys and its ravines: what keeps the 3D relief off a floor.
	 * @param Column The column's index, X + Y x ChunkSize
	 * @return The weight in [0, 1]
	 */
	float GetGreatestWeight(int32 Column) const
	{
		float Weight = 0.0f;
		if (First.Num() > 0)
		{
			for (int32 Index = First[Column]; Index < First[Column + 1]; ++Index)
			{
				Weight = FMath::Max(Weight, Entries[Index].X);
			}
		}
		if (RavineFirst.Num() > 0)
		{
			for (int32 Index = RavineFirst[Column]; Index < RavineFirst[Column + 1]; ++Index)
			{
				Weight = FMath::Max(Weight, RavineEntries[Index].X);
			}
		}
		return Weight;
	}
};

/**
 * A chunk's valley segment list: the segments whose valley reaches the chunk, in the chunk's frame (relative to its
 * origin corner on a heightmap world; to its anchor's point on the datum sphere on a planet, the conditioning lines'
 * frame), in floats. One function builds it (Build) and both generators read it: the CPU generator evaluates it
 * (EvaluateColumns on a heightmap world, Apply at each voxel's datum point on a planet) and the GPU uploads the same
 * float4s and walks them (GpuApplyValleys, Valleys.ush).
 */
struct VOXELGENERATION_API FVoxelChunkValleySegments
{
	/** The segments, VoxelValleyCarve::SegmentStride float4s each: what the GPU uploads as ValleyData */
	TArray<FVector4f> Data;

	/**
	 * The ravine segments (D237), VoxelValleyCarve::SegmentStride float4s each in the valleys' frame, their z slots their
	 * predecessor's direction (AppendRavineRows): evaluated by RavineSegmentAt and folded after the valleys, into their
	 * height (FoldRavine). What the GPU uploads as RavineData. Empty on a planet and on a world whose valleys have no ravines.
	 */
	TArray<FVector4f> RavineData;

	/** The sea's level (a planet: its altitude), -MAX_flt with no sea */
	float SeaLevel = -MAX_flt;

	/**
	 * The segments' bounds in the chunk's frame, widened by their half widths (a planet's voxels test it first: MayReach);
	 * set only on a planet, never on a heightmap world, which nothing tests it on
	 */
	FBox3f Bounds = FBox3f(ForceInit);

	/** @return How many valley segments the list holds */
	int32 Num() const { return Data.Num() / VoxelValleyCarve::SegmentStride; }

	/** @return How many ravine segments the list holds */
	int32 NumRavines() const { return RavineData.Num() / VoxelValleyCarve::SegmentStride; }

	/** @return Whether the list holds no valley segment and no ravine segment */
	bool IsEmpty() const { return Data.Num() == 0 && RavineData.Num() == 0; }

	/**
	 * Build a chunk's list from its request's valley network (a request with none gives an empty list).
	 * @param Request The chunk's generation request
	 * @param Out Reset and filled
	 */
	static void Build(const FVoxelNoiseGenerationRequest& Request, FVoxelChunkValleySegments& Out);

	/**
	 * A planet chunk's list: the segments within a chord of the anchor's datum point (the conditioning lines' cap).
	 * @param Network The network
	 * @param AnchorDirection The chunk anchor's direction from the planet's centre
	 * @param PlanetRadius The datum radius
	 * @param CapChord How far from the anchor's datum point the chunk's voxels' datum points lie; negative: all of them
	 * @param Out Reset and filled
	 */
	static void BuildOnSphere(const FVoxelValleyNetwork& Network, const FVector& AnchorDirection, double PlanetRadius, double CapChord, FVoxelChunkValleySegments& Out);

	/**
	 * The list at a point of the chunk's frame: the height with the valleys, then the ravines' cut in it (none where the
	 * valleys leave a natural height under the sea as it is). The shader's loop, operation for operation.
	 * @param P The point, in the chunk's frame (z 0 on a heightmap world)
	 * @param Natural The natural height there
	 * @return The height with the valleys and the ravines; with no ravine segment, the valleys' height
	 */
	float Apply(const FVector3f& P, float Natural) const;

	/** @return Whether a point of the chunk's frame lies inside the list's bounds (a planet's voxel: the walk is skipped outside) */
	bool MayReach(const FVector3f& P) const { return Bounds.IsValid && Bounds.IsInsideOrOn(P); }

	/**
	 * Each column's (weight, floor) entries of both lists, at the columns' offsets as the shader forms them (X x VoxelSize,
	 * Y x VoxelSize).
	 * @param ChunkSize Voxels along the chunk's edge
	 * @param VoxelSize The request's voxel size
	 * @param Out Reset and filled
	 */
	void EvaluateColumns(int32 ChunkSize, float VoxelSize, FVoxelChunkValleyColumns& Out) const;
};
