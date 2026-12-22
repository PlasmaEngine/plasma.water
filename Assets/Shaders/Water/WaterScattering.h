#pragma once

float3 WaterTransmission(float3 extinction, float distanceInWater)
{
  return exp(-max(extinction, 0.0) * max(distanceInWater, 0.0));
}

// Integrate sunlight along a segment beneath a locally level interface. Evaluate relative
// to the shorter endpoint path to avoid overflow, including for nearly horizontal sunlight.
float3 WaterSingleScattering(float3 extinction, float distanceInWater, float startDepth, float endDepth, float sunZ, float3 light)
{
  if (sunZ <= 0.0 || distanceInWater <= 0.0)
    return 0.0;
  const float invSunZ = rcp(max(sunZ, 1.0e-4));
  const float startPath = max(startDepth, 0.0) * invSunZ;
  const float endPath = distanceInWater + max(endDepth, 0.0) * invSunZ;
  const float3 delta = extinction * abs(endPath - startPath);
  const float3 mean = exp(-extinction * min(startPath, endPath)) *
    lerp(1.0 - 0.5 * min(delta, 0.001), (1.0 - exp(-delta)) / max(delta, 0.001), step(0.001, delta));
  return light * mean * (extinction * distanceInWater);
}
