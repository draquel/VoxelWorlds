// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCurveBake.h"

void FVoxelCurveBake::Bake(const FRuntimeFloatCurve& Curve, int32 NumSamples, float MissingValue, TArray<float>& OutSamples)
{
	const int32 N = FMath::Max(NumSamples, 0);
	OutSamples.SetNum(N);

	const FRichCurve* Rich = Curve.GetRichCurveConst();
	const bool bHasKeys = Rich && Rich->GetNumKeys() > 0;
	for (int32 i = 0; i < N; ++i)
	{
		// Evenly spaced over [-1, 1]; this expression is the one the 32-sample bake has always used, so its samples keep
		// their bits
		const float T = N > 1 ? -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(N - 1) : -1.0f;
		OutSamples[i] = bHasKeys ? Rich->Eval(T) : MissingValue;
	}
}

float FVoxelCurveBake::Eval(const TArray<float>& Samples, float Value, float MissingValue)
{
	const int32 N = Samples.Num();
	if (N < 2)
	{
		return MissingValue;
	}

	// The index arithmetic of FVoxelBiomeSnapshot::EvalBakedCurves, on the clamped value
	const float Clamped = FMath::Clamp(Value, -1.0f, 1.0f);
	const float FIdx = (Clamped + 1.0f) * 0.5f * static_cast<float>(N - 1);
	const int32 Idx0 = FMath::Clamp(FMath::FloorToInt(FIdx), 0, N - 2);
	const float Frac = FIdx - static_cast<float>(Idx0);
	return FMath::Lerp(Samples[Idx0], Samples[Idx0 + 1], Frac);
}

uint32 FVoxelCurveBake::Hash(const TArray<float>& Samples, uint32 Crc)
{
	return FCrc::MemCrc32(Samples.GetData(), Samples.Num() * sizeof(float), Crc);
}
