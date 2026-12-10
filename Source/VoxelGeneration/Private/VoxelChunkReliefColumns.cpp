// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelChunkReliefColumns.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelChunkLineSegments.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelWaterLevels.h"

void FVoxelChunkReliefColumns::Build(const FVoxelNoiseGenerationRequest& Request, FVoxelChunkReliefColumns& Out)
{
	Out.Keep.Reset();
	if (!Request.Relief3D.bEnabled)
	{
		return;
	}
	FVoxelChunkLineSegments LineSegments;
	if (Request.Conditioning.Lines.Num() > 0)
	{
		FVoxelChunkLineSegments::Build(Request, LineSegments);
	}
	FVoxelChunkValleyColumns ValleyColumns;
	if (Request.Valleys.IsValid())
	{
		FVoxelChunkValleySegments ValleySegments;
		FVoxelChunkValleySegments::Build(Request, ValleySegments);
		ValleySegments.EvaluateColumns(Request.ChunkSize, Request.VoxelSize, ValleyColumns);
	}
	Build(Request, LineSegments, ValleyColumns, Out);
}

void FVoxelChunkReliefColumns::Build(const FVoxelNoiseGenerationRequest& Request, const FVoxelChunkLineSegments& LineSegments,
	const FVoxelChunkValleyColumns& ValleyColumns, FVoxelChunkReliefColumns& Out)
{
	Out.Keep.Reset();
	// The relief is a heightmap world's: a planet's lists are in another frame
	const FVoxelRelief3DParams& Relief = Request.Relief3D;
	if (!Relief.bEnabled || Request.WorldMode == EWorldMode::SphericalPlanet)
	{
		return;
	}
	bool bZones = false;
	for (const FVoxelConditioningZone& Zone : Request.Conditioning.Zones)
	{
		bZones |= !Zone.IsRadial();
	}
	const bool bLines = LineSegments.Num() > 0;
	const bool bValleys = !ValleyColumns.IsEmpty();
	// The sea is not a body here: a request with the sea alone measures nothing
	const FVoxelWaterLevels* Water = Request.WaterBodies.IsValid() && !Request.WaterBodies->IsSeaAlone() ? Request.WaterBodies.Get() : nullptr;
	if (!bZones && !bLines && !bValleys && !Water)
	{
		return;
	}

	const int32 ChunkSize = Request.ChunkSize;
	const float VoxelSize = Request.VoxelSize;
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	const float WaterMaxDistance = FVoxelRelief3D::WaterMaxDistance(Relief);
	Out.Keep.SetNumUninitialized(ChunkSize * ChunkSize);
	bool bAllKept = true;
	for (int32 Y = 0; Y < ChunkSize; ++Y)
	{
		for (int32 X = 0; X < ChunkSize; ++X)
		{
			const int32 Column = X + Y * ChunkSize;
			// The column's world position as FVoxelColumnHeights forms it, and its offset in the segment lists' frame
			const FVector WorldPos = ChunkWorldPos + FVector(X * VoxelSize, Y * VoxelSize, 0.0f);
			const FVector3f Point(static_cast<float>(X) * VoxelSize, static_cast<float>(Y) * VoxelSize, 0.0f);

			float ZoneKeep = 1.0f;
			if (bZones)
			{
				for (const FVoxelConditioningZone& Zone : Request.Conditioning.Zones)
				{
					ZoneKeep *= 1.0f - Zone.GetProfileAt(WorldPos.X, WorldPos.Y);
				}
			}
			float LineProfile = 0.0f;
			if (bLines && LineSegments.MayReach(Point))
			{
				LineSegments.ForEachLine(Point, [&LineProfile](const FVoxelChunkLineSample& Sample)
				{
					LineProfile = FMath::Max(LineProfile, Sample.Profile);
				});
			}
			float ValleyWeight = 0.0f;
			if (bValleys)
			{
				for (int32 Index = ValleyColumns.First[Column]; Index < ValleyColumns.First[Column + 1]; ++Index)
				{
					ValleyWeight = FMath::Max(ValleyWeight, ValleyColumns.Entries[Index].X);
				}
			}
			const float WaterDistance = Water ? Water->GetDistanceToBodies(WorldPos, WaterMaxDistance) : WaterMaxDistance;

			const float Keep = FVoxelRelief3D::KeepFromTerms(Relief, ZoneKeep, LineProfile, ValleyWeight, WaterDistance);
			Out.Keep[Column] = Keep;
			bAllKept &= Keep == 1.0f;
		}
	}
	if (bAllKept)
	{
		Out.Keep.Reset();
	}
}
