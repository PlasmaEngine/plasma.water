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

uint HashWaterSpectrum(uint value)
{
  value ^= value >> 16;
  value *= 0x7feb352du;
  value ^= value >> 15;
  value *= 0x846ca68bu;
  return value ^ (value >> 16);
}

// Two independent normal deviates for one wave vector.
float2 WaterGaussianPair(int2 waveIndex, uint seed)
{
  const uint h0 = HashWaterSpectrum(uint(waveIndex.x + 32768) ^ (HashWaterSpectrum(uint(waveIndex.y + 32768) ^ seed) * 0x9e3779b9u));
  const uint h1 = HashWaterSpectrum(h0 ^ 0x68bc21ebu);
  const float u0 = (float(h0 >> 8) + 1.0) / 16777217.0;
  const float u1 = float(h1 >> 8) / 16777216.0;
  const float radius = sqrt(-2.0 * log(u0));
  float s;
  float c;
  sincos(6.2831853 * u1, s, c);
  return float2(radius * c, radius * s);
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
