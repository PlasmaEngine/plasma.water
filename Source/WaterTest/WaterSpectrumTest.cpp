#include <WaterTest/WaterTestPCH.h>

#include <WaterPlugin/Rendering/WaterSpectrum.h>

PL_CREATE_SIMPLE_TEST(Water, Spectrum)
{
  auto makeProfile = [](plWaterWaveSpectrumMode::Enum mode, float fAmplitude, float fWavelength)
  {
    plWaterProfileResourceDescriptor profile;
    profile.m_SpectrumMode = mode;
    profile.m_fWaveAmplitude = fAmplitude;
    profile.m_fBaseWavelength = fWavelength;
    profile.m_vWindDirection = plVec2(0.8f, 0.6f);
    return profile;
  };

  PL_TEST_BLOCK(plTestBlock::Enabled, "The spectrum is scaled to the profile's amplitude, whatever its shape")
  {
    // The shader's field has the variance that is added up here, times the square of the scale it is given. So with
    // the scale applied, the field's standard deviation is the profile's amplitude times the spectrum's share.
    for (plWaterWaveSpectrumMode::Enum mode : {plWaterWaveSpectrumMode::Analytic, plWaterWaveSpectrumMode::Phillips, plWaterWaveSpectrumMode::JONSWAP})
    {
      for (float fAmplitude : {0.07f, 0.14f, 1.4f})
      {
        for (float fWavelength : {4.5f, 12.0f, 48.0f})
        {
          for (plUInt32 uiCascades : {1u, 2u, 3u, 4u})
          {
            for (plUInt32 uiResolution : {128u, 256u})
            {
              const plWaterProfileResourceDescriptor profile = makeProfile(mode, fAmplitude, fWavelength);
              const double fVariance = plWaterSpectrum::ComputeUnscaledVariance(profile, uiResolution, uiCascades);
              const float fScale = plWaterSpectrum::ComputeAmplitudeScale(profile, uiResolution, uiCascades);
              if (!PL_TEST_BOOL_MSG(fVariance > 0.0 && fScale > 0.0f, "Mode %d, wavelength %.1f, %u cascades at %u: no wave energy on the lattice", static_cast<int>(mode), fWavelength, uiCascades, uiResolution))
                continue;
              const double fDeviation = plMath::Sqrt(fVariance) * fScale;
              PL_TEST_DOUBLE(fDeviation, fAmplitude * plWaterSpectrum::s_fSpectrumDeviationShare, fAmplitude * 0.001);
            }
          }
        }
      }
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Only matched spectra enforce the minimum wavelength")
  {
    auto profile = makeProfile(plWaterWaveSpectrumMode::Phillips, 0.14f, 12.0f);
    const double fLegacy = plWaterSpectrum::ComputeUnscaledVariance(profile, 128, 3);
    profile.m_fSmallestGpuWavelength = 2.0f;
    PL_TEST_DOUBLE(plWaterSpectrum::ComputeUnscaledVariance(profile, 128, 3), fLegacy, 0.0);
    PL_TEST_FLOAT(plWaterSpectrum::GetCascadeBand(profile, 128, 0, 3).x, 0.513f, 0.001f);
    profile.m_bMatchGameplayWaves = true;
    PL_TEST_FLOAT(plWaterSpectrum::GetCascadeBand(profile, 128, 0, 3).x, 2.0f, 0.0001f);
    const double fFiltered = plWaterSpectrum::ComputeUnscaledVariance(profile, 128, 3);
    PL_TEST_BOOL(fFiltered > 0.0 && fFiltered < fLegacy);
    const float fShare = plWaterSpectrum::GetSpectrumDeviationShare(profile);
    PL_TEST_BOOL(fShare > 0.42f && fShare < 0.44f);

    // The full spectrum has the wanted deviation. A tier that leaves out short waves has a little less.
    const float fScale = plWaterSpectrum::ComputeAmplitudeScale(profile, 128, 3);
    PL_TEST_FLOAT(plWaterSpectrum::ComputeAmplitudeScale(profile, 256, 3), fScale, 0.0f);
    PL_TEST_DOUBLE(plMath::Sqrt(plWaterSpectrum::ComputeUnscaledVariance(profile, 256, 3)) * fScale, 0.14 * fShare, 0.00001);
    PL_TEST_BOOL(plMath::Sqrt(fFiltered) * fScale > 0.95 * 0.14 * fShare);

    profile.m_uiCpuWaveCount = 1;
    PL_TEST_FLOAT(plWaterSpectrum::ComputeAmplitudeScale(profile, 128, 3), 0.0f, 0.0f);
    profile.m_fSmallestGpuWavelength = 10.0f;
    PL_TEST_BOOL(plWaterSpectrum::GetCascadeBand(profile, 128, 0, 3).IsZero());
    PL_TEST_BOOL(plWaterSpectrum::GetCascadeBand(profile, 128, 1, 3).IsZero());
    PL_TEST_BOOL(!plWaterSpectrum::GetCascadeBand(profile, 128, 2, 3).IsZero());
    PL_TEST_BOOL(plWaterSpectrum::GetCascadeBand(profile, 0, 0, 0).IsZero());
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Matched waves are the same on every tier, and a lower tier only leaves out short ones")
  {
    struct Tier
    {
      const char* m_szName;
      plUInt32 m_uiResolution;
      plUInt32 m_uiCascades;
    };
    const Tier tiers[] = {{"Balanced", 128, 2}, {"High", 128, 3}, {"Ultra", 256, 4}};

    for (float fWavelength : {4.5f, 12.0f, 40.0f})
    {
      plWaterProfileResourceDescriptor profile = makeProfile(plWaterWaveSpectrumMode::JONSWAP, 0.9f, fWavelength);
      profile.m_bMatchGameplayWaves = true;
      profile.m_uiGpuCascadeCount = 4;
      const float fScale = plWaterSpectrum::ComputeAmplitudeScale(profile, 0, profile.m_uiGpuCascadeCount);

      for (plUInt32 uiTier = 0; uiTier + 1 < PL_ARRAY_SIZE(tiers); ++uiTier)
      {
        const Tier& low = tiers[uiTier];
        const Tier& high = tiers[uiTier + 1];
        plUInt32 uiShared = 0;
        plUInt32 uiDifferent = 0;
        for (plUInt32 uiFromLargest = 0; uiFromLargest < low.m_uiCascades; ++uiFromLargest)
        {
          const plUInt32 uiLow = low.m_uiCascades - 1 - uiFromLargest;
          const plUInt32 uiHigh = high.m_uiCascades - 1 - uiFromLargest;
          PL_TEST_FLOAT(plWaterSpectrum::GetCascadeLength(fWavelength, uiLow, low.m_uiCascades), plWaterSpectrum::GetCascadeLength(fWavelength, uiHigh, high.m_uiCascades), fWavelength * 0.0001f);

          for (plInt32 y = -33; y <= 33; ++y)
          {
            for (plInt32 x = -33; x <= 33; ++x)
            {
              const plVec2 a = plWaterSpectrum::ComputeInitialAmplitude(profile, fScale, low.m_uiResolution, uiLow, low.m_uiCascades, x, y);
              const plVec2 b = plWaterSpectrum::ComputeInitialAmplitude(profile, fScale, high.m_uiResolution, uiHigh, high.m_uiCascades, x, y);
              if (a.IsZero())
                continue;
              ++uiShared;
              if (!a.IsEqual(b, 0.0001f * a.GetLength()))
                ++uiDifferent;
            }
          }
        }
        PL_TEST_BOOL(uiShared > 1000);
        PL_TEST_BOOL_MSG(uiDifferent == 0, "Wavelength %.1f: %u of %u waves differ between %s and %s", fWavelength, uiDifferent, uiShared, low.m_szName, high.m_szName);

        const double fLow = plWaterSpectrum::ComputeUnscaledVariance(profile, low.m_uiResolution, low.m_uiCascades);
        const double fHigh = plWaterSpectrum::ComputeUnscaledVariance(profile, high.m_uiResolution, high.m_uiCascades);
        PL_TEST_BOOL(fLow <= fHigh * 1.0001);
        plTestFramework::Output(plTestOutput::Message, "Wavelength %.1f: %s has %.4f of the height deviation of %s", fWavelength, low.m_szName, plMath::Sqrt(fLow / fHigh), high.m_szName);
      }
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Phases stay exact for days")
  {
    constexpr plUInt64 uiHour = 60 * 60 * 60;
    for (plUInt32 uiCascade = 0; uiCascade < 4; ++uiCascade)
    {
      constexpr plUInt32 uiStride = 33;
      plDynamicArray<plUInt32> steps;
      steps.SetCount(uiStride * uiStride);
      plWaterSpectrum::ComputePhaseStepTable(12.0f, uiCascade, 4, uiStride, steps);
      PL_TEST_INT(steps[0], 0);

      plUInt32 uiWrong = 0;
      float fLargestTurn = 0.0f;
      const double fDeltaK = 6.283185307179586 / plWaterSpectrum::GetCascadeLength(12.0f, uiCascade, 4);
      for (plUInt32 i = 1; i < steps.GetCount(); ++i)
      {
        for (plUInt64 uiTick : {plUInt64(0), uiHour, 24 * uiHour, 72 * uiHour, plUInt64(1) << 33})
        {
          const double fExact = static_cast<double>((steps[i] * uiTick) % plWaterSpectrum::s_uiPhasePeriod) * 6.283185307179586 / plWaterSpectrum::s_uiPhasePeriod;
          const float fPhase = plWaterSpectrum::ComputePhase(steps[i], uiTick);
          if (plMath::Abs(fPhase - fExact) > 0.00001)
            ++uiWrong;

          float fTurn = plWaterSpectrum::ComputePhase(steps[i], uiTick + 1) - fPhase;
          if (fTurn < 0.0f)
            fTurn += 6.2831853f;
          fLargestTurn = plMath::Max(fLargestTurn, fTurn);
        }

        // Half a step of rounding is all that separates a wave from its true speed.
        const double fOmega = plMath::Sqrt(9.81 * fDeltaK * plMath::Sqrt(static_cast<double>((i % uiStride) * (i % uiStride) + (i / uiStride) * (i / uiStride))));
        const double fRounded = steps[i] * 60.0 * 6.283185307179586 / plWaterSpectrum::s_uiPhasePeriod;
        if (plMath::Abs(fRounded - fOmega) > 0.000181 + fOmega * 0.00001)
          ++uiWrong;
      }
      PL_TEST_INT(uiWrong, 0);
      PL_TEST_BOOL(fLargestTurn < 1.0f);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A profile without waves gets no spectrum")
  {
    plWaterProfileResourceDescriptor profile = makeProfile(plWaterWaveSpectrumMode::JONSWAP, 0.0f, 12.0f);
    PL_TEST_FLOAT(plWaterSpectrum::ComputeAmplitudeScale(profile, 128, 3), 0.0f, 0.0f);
    PL_TEST_FLOAT(plWaterSpectrum::ComputeAmplitudeScale(makeProfile(plWaterWaveSpectrumMode::JONSWAP, 0.5f, 12.0f), 128, 0), 0.0f, 0.0f);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Cascades: the largest tile holds the dominant wave many times, and tiles never repeat in step")
  {
    for (plUInt32 uiCascades = 1; uiCascades <= 4; ++uiCascades)
    {
      // About 25 dominant wavelengths across, for any number of cascades.
      PL_TEST_FLOAT(plWaterSpectrum::GetCascadeLength(12.0f, uiCascades - 1, uiCascades), 12.0f * 25.3f, 0.01f);
      for (plUInt32 uiCascade = 0; uiCascade + 1 < uiCascades; ++uiCascade)
      {
        const float fSmall = plWaterSpectrum::GetCascadeLength(12.0f, uiCascade, uiCascades);
        const float fLarge = plWaterSpectrum::GetCascadeLength(12.0f, uiCascade + 1, uiCascades);
        PL_TEST_BOOL(fLarge > fSmall * 4.0f);
        // Not a whole multiple: the small tile's repeat does not line up with the large one's.
        const float fRatio = fLarge / fSmall;
        PL_TEST_BOOL(plMath::Abs(fRatio - plMath::Round(fRatio)) > 0.2f);
      }
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The cosmetic layer has a stated height bound")
  {
    // Gameplay queries do not see the spectrum. Four standard deviations is the room to leave above what they return.
    const plWaterProfileResourceDescriptor profile = makeProfile(plWaterWaveSpectrumMode::JONSWAP, 1.4f, 48.0f);
    PL_TEST_FLOAT(plWaterSpectrum::GetCosmeticHeightBound(profile), 4.0f * 1.4f * plWaterSpectrum::s_fSpectrumDeviationShare, 0.0001f);
  }
}
