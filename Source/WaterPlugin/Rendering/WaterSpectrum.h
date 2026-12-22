#pragma once

#include <WaterPlugin/Resources/WaterProfileResource.h>
#include <WaterPlugin/WaterPluginDLL.h>

/// \brief The CPU's side of the wave spectrum that WaterSpectrumUpdate.plShader evaluates.
///
/// The spectrum decides how wave energy is spread over wavelengths and directions. How tall the waves are is the
/// profile's amplitude. To bring the two together, the same sum the shader builds its wave field from is added up
/// here once per profile change, and the shader is handed the factor that makes its field come out at the wanted
/// height. Both sides include the same text for the spectrum itself (Shaders/Water/WaterSpectrumShape.h).
///
/// Matched waves are the same on every tier: a lower tier leaves out the shortest waves and changes nothing else.
namespace plWaterSpectrum
{
  /// Legacy amplitude split between the four Gerstner components and the spectrum.
  constexpr float s_fSpectrumDeviationShare = 0.5f;
  constexpr float s_fBaseWaveShare = 0.5f;

  /// Matched waves turn by a whole number of steps per 60 Hz tick, this many to a full turn. The surface repeats after
  /// this many ticks, which is 4.85 hours, and its phases are exact for any uptime.
  constexpr plUInt32 s_uiPhasePeriod = 1u << 20;

  /// The spectrum that normalises matched waves, whatever the tier draws of it.
  constexpr plUInt32 s_uiReferenceResolution = 256;
  constexpr plUInt32 s_uiMaxCascades = 4;

  /// Remaining RMS height after accounting for the matched gameplay waves.
  PL_WATER_DLL float GetSpectrumDeviationShare(const plWaterProfileResourceDescriptor& profile);

  /// Side length in metres of a cascade's tile. Cascade 0 is the smallest.
  PL_WATER_DLL float GetCascadeLength(float fBaseWavelength, plUInt32 uiCascade, plUInt32 uiCascadeCount);

  /// Effective [shortest, longest] wavelengths in metres. Empty bands return zero.
  PL_WATER_DLL plVec2 GetCascadeBand(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascade, plUInt32 uiCascadeCount);

  /// The variance of the height field that the shader would produce with an amplitude scale of one.
  PL_WATER_DLL double ComputeUnscaledVariance(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascadeCount);

  /// The factor for plWaterGpuSpectrumProfile::WaveParams.w. Zero for a profile without waves.
  ///
  /// With it, the standard deviation of a legacy field is the profile's amplitude times s_fSpectrumDeviationShare.
  /// Matched waves get one factor for every tier: uiCascadeCount has to be the profile's own count and uiResolution is
  /// ignored. The full spectrum then has the wanted deviation, and a tier that leaves out short waves has a little less.
  PL_WATER_DLL float ComputeAmplitudeScale(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascadeCount);

  /// The amplitude of one wave of the lattice at time zero, as the shader's WaterInitialAmplitude computes it.
  PL_WATER_DLL plVec2 ComputeInitialAmplitude(const plWaterProfileResourceDescriptor& profile, float fAmplitudeScale, plUInt32 uiResolution,
    plUInt32 uiCascade, plUInt32 uiCascadeCount, plInt32 iIndexX, plInt32 iIndexY);

  /// Phase steps per tick of a deep-water wave.
  PL_WATER_DLL plUInt32 ComputePhaseSteps(double fWaveNumber);

  /// How far a wave has turned at a tick, in [0, 2 pi).
  PL_WATER_DLL float ComputePhase(plUInt32 uiStepsPerTick, plUInt64 uiTick);

  /// The phase steps of a cascade's waves with absolute indices below uiStride, row by row. out_steps holds uiStride squared entries.
  PL_WATER_DLL void ComputePhaseStepTable(float fBaseWavelength, plUInt32 uiCascade, plUInt32 uiCascadeCount, plUInt32 uiStride, plArrayPtr<plUInt32> out_steps);

  /// What the spectrum's field adds to the surface at most, as far as that can be said of a random field: four
  /// standard deviations, which one point in thirty thousand exceeds. Gameplay does not see this layer, so anything
  /// that has to stay clear of the visible surface (a camera, a floating label) keeps this much room above what a
  /// query returns.
  PL_WATER_DLL float GetCosmeticHeightBound(const plWaterProfileResourceDescriptor& profile);
} // namespace plWaterSpectrum
