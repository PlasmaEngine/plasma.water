#include <WaterPlugin/WaterPluginPCH.h>

#include <WaterPlugin/Rendering/WaterSpectrum.h>

#include <Shaders/Water/WaterSimulationConstants.h>

#include <cmath>

static_assert(plWaterSpectrum::s_uiPhasePeriod == WATER_PHASE_PERIOD);

// The spectrum itself is one text for the shader and for this file. It is written with scalars and a handful of
// functions, which are given their C++ meaning here.
namespace plWaterSpectrumShader
{
  using uint = plUInt32;

  using std::exp;
  using std::log;
  using std::pow;
  using std::sqrt;

  inline float max(float a, float b) { return a > b ? a : b; }
  inline float min(float a, float b) { return a < b ? a : b; }

  // A shader's literals are floats, but doubles here.
  PL_WARNING_PUSH()
  PL_WARNING_DISABLE_MSVC(4244)
  PL_WARNING_DISABLE_MSVC(4305)
#include <Shaders/Water/WaterSpectrumShape.h>
  PL_WARNING_POP()
} // namespace plWaterSpectrumShader

namespace
{
  /// The band and lattice of one cascade, as the spectrum shader derives them.
  struct CascadeLattice
  {
    CascadeLattice(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascade, plUInt32 uiCascadeCount)
    {
      const float fCascade = static_cast<float>(uiCascade);
      const float fCount = static_cast<float>(uiCascadeCount);
      const float fResolution = static_cast<float>(uiResolution);
      const float fCutoff = profile.m_bMatchGameplayWaves ? profile.m_fSmallestGpuWavelength : 0.0f;

      m_fBaseWavelength = plMath::Max(profile.m_fBaseWavelength, 0.05f);
      m_fDeltaK = 6.2831853f / plWaterSpectrumShader::WaterCascadeLength(m_fBaseWavelength, fCascade, fCount);
      m_fHighest = plWaterSpectrumShader::WaterEffectiveBandHigh(m_fBaseWavelength, fCascade, fCount, fResolution, fCutoff);
      m_fLowest = plMath::Max(plWaterSpectrumShader::WaterCascadeBandLow(m_fBaseWavelength, fCascade, fCount, fResolution, fCutoff), m_fDeltaK * 0.5f);
      m_fMode = static_cast<float>(profile.m_SpectrumMode.GetValue());

      m_vWind = profile.m_vWindDirection;
      if (m_vWind.NormalizeIfNotZero(plVec2(1.0f, 0.0f)).Failed())
        m_vWind = plVec2(1.0f, 0.0f);
    }

    /// The energy density at a lattice point. Zero outside the cascade's band.
    float GetDensity(plInt32 x, plInt32 y) const
    {
      const float kx = static_cast<float>(x) * m_fDeltaK;
      const float ky = static_cast<float>(y) * m_fDeltaK;
      const float k = plMath::Sqrt(kx * kx + ky * ky);
      if (k < m_fLowest || k >= m_fHighest)
        return 0.0f;
      return plMath::Max(plWaterSpectrumShader::WaterSpectrumDensity(kx, ky, m_vWind.x, m_vWind.y, m_fBaseWavelength, m_fMode), 0.0f);
    }

    plVec2 m_vWind;
    float m_fBaseWavelength;
    float m_fDeltaK;
    float m_fLowest;
    float m_fHighest;
    float m_fMode;
  };
} // namespace

float plWaterSpectrum::GetCascadeLength(float fBaseWavelength, plUInt32 uiCascade, plUInt32 uiCascadeCount)
{
  return plWaterSpectrumShader::WaterCascadeLength(fBaseWavelength, static_cast<float>(uiCascade), static_cast<float>(uiCascadeCount));
}

plVec2 plWaterSpectrum::GetCascadeBand(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascade, plUInt32 uiCascadeCount)
{
  if (uiResolution < 2 || uiCascade >= uiCascadeCount)
    return plVec2::MakeZero();

  const float fIndex = static_cast<float>(uiCascade);
  const float fCount = static_cast<float>(uiCascadeCount);
  const float fResolution = static_cast<float>(uiResolution);
  const float fCutoff = profile.m_bMatchGameplayWaves ? profile.m_fSmallestGpuWavelength : 0.0f;
  const float fLength = GetCascadeLength(profile.m_fBaseWavelength, uiCascade, uiCascadeCount);
  const float fLow = plWaterSpectrumShader::WaterCascadeBandLow(profile.m_fBaseWavelength, fIndex, fCount, fResolution, fCutoff);
  const float fHigh = plWaterSpectrumShader::WaterEffectiveBandHigh(profile.m_fBaseWavelength, fIndex, fCount, fResolution, fCutoff);
  const float fMin = 6.2831853f / fHigh;
  const float fMax = fLow > 0.0f ? 6.2831853f / fLow : fLength;
  return fMin < fMax ? plVec2(fMin, fMax) : plVec2::MakeZero();
}

double plWaterSpectrum::ComputeUnscaledVariance(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascadeCount)
{
  if (uiResolution < 2 || uiCascadeCount == 0)
    return 0.0;

  // The shader builds h(k) = h0(k) e^(iwt) + conj(h0(-k)) e^(-iwt) with E|h0(k)|^2 = density(k) dk^2 scale^2, so every
  // wave vector of the lattice adds density(k) dk^2 + density(-k) dk^2 to the variance of the height.
  double fVariance = 0.0;
  for (plUInt32 uiCascade = 0; uiCascade < uiCascadeCount; ++uiCascade)
  {
    const CascadeLattice lattice(profile, uiResolution, uiCascade, uiCascadeCount);
    // Nothing lies outside the band, which ends well inside the lattice.
    const plInt32 iEnd = plMath::Min(static_cast<plInt32>(uiResolution / 2), static_cast<plInt32>(lattice.m_fHighest / lattice.m_fDeltaK) + 2);
    double fDensity = 0.0;
    for (plInt32 y = -iEnd; y < iEnd; ++y)
    {
      for (plInt32 x = -iEnd; x < iEnd; ++x)
        fDensity += lattice.GetDensity(x, y);
    }

    // Every wave vector counts as k, and again as the -k of its opposite: the lattice holds both, and the band is symmetric.
    fVariance += 2.0 * fDensity * static_cast<double>(lattice.m_fDeltaK) * static_cast<double>(lattice.m_fDeltaK);
  }
  return fVariance;
}

float plWaterSpectrum::GetSpectrumDeviationShare(const plWaterProfileResourceDescriptor& profile)
{
  if (!profile.m_bMatchGameplayWaves)
    return s_fSpectrumDeviationShare;

  // The variance of an independent sine of amplitude a is a²/2. Preserve the legacy combined
  // variance (WaterWaveCommon.h) after replacing its half-strength base with the full query.
  constexpr float fLegacyBase = 0.5f * s_fBaseWaveShare * s_fBaseWaveShare *
    (0.52f * 0.52f + 0.25f * 0.25f + 0.15f * 0.15f + 0.08f * 0.08f);
  float fSum = 0.0f;
  float fSumSquared = 0.0f;
  float fWeight = 1.0f;
  const plUInt32 uiCount = plMath::Clamp<plUInt32>(profile.m_uiCpuWaveCount, 1, 16);
  for (plUInt32 i = 0; i < uiCount; ++i)
  {
    fSum += fWeight;
    fSumSquared += fWeight * fWeight;
    fWeight *= 0.65f;
  }
  const float fBase = 0.5f * fSumSquared / (fSum * fSum);
  return plMath::Sqrt(plMath::Max(0.0f, s_fSpectrumDeviationShare * s_fSpectrumDeviationShare + fLegacyBase - fBase));
}

float plWaterSpectrum::ComputeAmplitudeScale(const plWaterProfileResourceDescriptor& profile, plUInt32 uiResolution, plUInt32 uiCascadeCount)
{
  if (profile.m_bMatchGameplayWaves)
  {
    uiResolution = s_uiReferenceResolution;
    uiCascadeCount = plMath::Min(uiCascadeCount, s_uiMaxCascades);
  }

  const double fVariance = ComputeUnscaledVariance(profile, uiResolution, uiCascadeCount);
  if (fVariance <= 1.0e-30 || profile.m_fWaveAmplitude <= 0.0f)
    return 0.0f;
  const double fDeviation = static_cast<double>(profile.m_fWaveAmplitude) * GetSpectrumDeviationShare(profile);
  return static_cast<float>(fDeviation / std::sqrt(fVariance));
}

plVec2 plWaterSpectrum::ComputeInitialAmplitude(const plWaterProfileResourceDescriptor& profile, float fAmplitudeScale, plUInt32 uiResolution,
  plUInt32 uiCascade, plUInt32 uiCascadeCount, plInt32 iIndexX, plInt32 iIndexY)
{
  const CascadeLattice lattice(profile, uiResolution, uiCascade, uiCascadeCount);
  const float fDensity = lattice.GetDensity(iIndexX, iIndexY);
  if (fDensity <= 0.0f)
    return plVec2::MakeZero();

  const float fCutoff = profile.m_bMatchGameplayWaves ? profile.m_fSmallestGpuWavelength : 0.0f;
  const plUInt32 uiSeed = plWaterSpectrumShader::WaterCascadeSeed(profile.m_uiWaveSeed, uiCascade, uiCascadeCount, fCutoff);
  const plUInt32 uiHash = plWaterSpectrumShader::WaterWaveHash(iIndexX, iIndexY, uiSeed);
  const float fAngle = plWaterSpectrumShader::WaterGaussianAngle(uiHash);
  const float fRadius = plWaterSpectrumShader::WaterGaussianRadius(uiHash) * std::sqrt(fDensity) * lattice.m_fDeltaK * fAmplitudeScale * 0.70710678f;
  return plVec2(std::cos(fAngle), std::sin(fAngle)) * fRadius;
}

plUInt32 plWaterSpectrum::ComputePhaseSteps(double fWaveNumber)
{
  constexpr double fStepsPerRadian = static_cast<double>(s_uiPhasePeriod) / (2.0 * 3.14159265358979323846 * 60.0);
  return static_cast<plUInt32>(std::sqrt(9.81 * plMath::Max(fWaveNumber, 0.0)) * fStepsPerRadian + 0.5);
}

float plWaterSpectrum::ComputePhase(plUInt32 uiStepsPerTick, plUInt64 uiTick)
{
  const plUInt32 uiSteps = (uiStepsPerTick * static_cast<plUInt32>(uiTick)) & (s_uiPhasePeriod - 1u);
  return static_cast<float>(uiSteps) * (6.2831853f / static_cast<float>(s_uiPhasePeriod));
}

void plWaterSpectrum::ComputePhaseStepTable(float fBaseWavelength, plUInt32 uiCascade, plUInt32 uiCascadeCount, plUInt32 uiStride, plArrayPtr<plUInt32> out_steps)
{
  PL_ASSERT_DEBUG(uiCascade < uiCascadeCount && out_steps.GetCount() == uiStride * uiStride, "Invalid phase table");

  // The tile length of WaterCascadeLength in doubles and without pow, so that every platform rounds to the same steps.
  double fLength = static_cast<double>(plMath::Max(fBaseWavelength, 0.5f)) * 25.3;
  for (plUInt32 i = uiCascade + 1; i < uiCascadeCount; ++i)
    fLength /= 4.3;

  const double fDeltaK = 2.0 * 3.14159265358979323846 / fLength;
  for (plUInt32 y = 0; y < uiStride; ++y)
  {
    for (plUInt32 x = 0; x < uiStride; ++x)
      out_steps[y * uiStride + x] = ComputePhaseSteps(std::sqrt(static_cast<double>(x * x + y * y)) * fDeltaK);
  }
}

float plWaterSpectrum::GetCosmeticHeightBound(const plWaterProfileResourceDescriptor& profile)
{
  return 4.0f * plMath::Max(profile.m_fWaveAmplitude, 0.0f) * GetSpectrumDeviationShare(profile);
}

PL_STATICLINK_FILE(WaterPlugin, WaterPlugin_Rendering_Implementation_WaterSpectrum);
