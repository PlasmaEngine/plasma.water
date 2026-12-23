#pragma once

#include <Shaders/Water/WaterSimulationConstants.h>
#include <Shaders/Water/WaterSpectrumShape.h>

float WaterSpectrumPhaseSign(float cutoff)
{
  return cutoff > 0.0 ? -1.0 : 1.0;
}

float WaterFoamDecay(float coverage, float elapsed)
{
  return saturate(coverage) * exp(-elapsed / 4.5);
}

// Two independent normal deviates for one wave vector.
float2 WaterGaussianPair(int2 waveIndex, uint seed)
{
  const uint waveHash = WaterWaveHash(waveIndex.x, waveIndex.y, seed);
  float s;
  float c;
  sincos(WaterGaussianAngle(waveHash), s, c);
  return float2(c, s) * WaterGaussianRadius(waveHash);
}

// The amplitude of one wave of the lattice before time is applied.
float2 WaterInitialAmplitude(int2 waveIndex, float domainLength, float bandLow, float bandHigh, plWaterGpuSpectrumProfile profile, uint seed)
{
  const float deltaK = 6.2831853 / domainLength;
  const float2 k = float2(waveIndex) * deltaK;
  const float waveNumber = length(k);
  // Each cascade carries its own band and nothing else, so no wave is counted in two cascades.
  if (waveNumber < max(bandLow, deltaK * 0.5) || waveNumber >= bandHigh)
    return 0.0;

  const float2 wind = normalize(profile.WindDirectionSpeedAmplitude.xy + float2(1.0e-5, 0.0));
  const float density = WaterSpectrumDensity(k.x, k.y, wind.x, wind.y, profile.WaveParams.x, float(profile.ProfileParams.y));
  const float amplitude = sqrt(max(density, 0.0)) * deltaK * profile.WaveParams.w;
  return WaterGaussianPair(waveIndex, seed) * (amplitude * 0.70710678);
}

float2 ComplexMultiply(float2 a, float2 b)
{
  return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}
