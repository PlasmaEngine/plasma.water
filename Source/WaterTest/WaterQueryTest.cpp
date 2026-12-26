#include <WaterTest/WaterTestPCH.h>

#include <Core/ResourceManager/ResourceManager.h>
#include <Core/World/World.h>
#include <Foundation/Time/Stopwatch.h>
#include <WaterPlugin/Rendering/WaterSpectrum.h>
#include <WaterPlugin/World/WaterQueryPolicy.h>
#include <WaterPlugin/World/WaterWindWaves.h>
#include <WaterPlugin/World/WaterWorldModule.h>

namespace
{
  plWaterProfileResourceDescriptor MakeMatchedProfile(float fAmplitude, float fWavelength, plUInt8 uiCascades = 3)
  {
    plWaterProfileResourceDescriptor profile;
    profile.m_SpectrumMode = plWaterWaveSpectrumMode::JONSWAP;
    profile.m_fWaveAmplitude = fAmplitude;
    profile.m_fBaseWavelength = fWavelength;
    profile.m_vWindDirection = plVec2(0.8f, 0.6f);
    profile.m_uiGpuCascadeCount = uiCascades;
    profile.m_bMatchGameplayWaves = true;
    return profile;
  }

  /// The wind sea as the GPU's High tier defines it, added up wave by wave.
  class WaveSum
  {
  public:
    WaveSum(const plWaterProfileResourceDescriptor& profile, plUInt32 uiCascades)
    {
      const plUInt32 uiCount = profile.m_uiGpuCascadeCount;
      const float fScale = plWaterSpectrum::ComputeAmplitudeScale(profile, 0, uiCount);
      const double fChoppiness = plMath::Saturate(profile.m_fWaveSteepness) * 1.6;
      for (plUInt32 uiFromLargest = 0; uiFromLargest < uiCascades; ++uiFromLargest)
      {
        const plUInt32 uiCascade = uiCount - 1 - uiFromLargest;
        const double fDeltaK = 6.283185307179586 / plWaterSpectrum::GetCascadeLength(profile.m_fBaseWavelength, uiCascade, uiCount);
        for (plInt32 y = -33; y <= 33; ++y)
        {
          for (plInt32 x = -33; x <= 33; ++x)
          {
            const plVec2 h0 = plWaterSpectrum::ComputeInitialAmplitude(profile, fScale, 128, uiCascade, uiCount, x, y);
            if (h0.IsZero())
              continue;
            Wave& wave = m_Waves.ExpandAndGetRef();
            const double fIndex = plMath::Sqrt(static_cast<double>(x * x + y * y));
            wave.m_fAmplitude = 2.0 * h0.GetLength();
            wave.m_fPhase = atan2(static_cast<double>(h0.y), static_cast<double>(h0.x));
            wave.m_vK = plVec2d(x * fDeltaK, y * fDeltaK);
            wave.m_vShift = plVec2d(x / fIndex, y / fIndex) * fChoppiness;
            wave.m_fOmega = plMath::Sqrt(9.81 * fIndex * fDeltaK);
            wave.m_uiSteps = plWaterSpectrum::ComputePhaseSteps(fIndex * fDeltaK);
          }
        }
      }
    }

    /// Displacement in xyz and vertical velocity in w.
    plVec4d Evaluate(const plVec2& vPosition, plUInt64 uiTick) const
    {
      plVec4d result = plVec4d::MakeZero();
      for (const Wave& wave : m_Waves)
      {
        const double fPhase = wave.m_vK.x * vPosition.x + wave.m_vK.y * vPosition.y + wave.m_fPhase - plWaterSpectrum::ComputePhase(wave.m_uiSteps, uiTick);
        const double c = wave.m_fAmplitude * cos(fPhase);
        const double s = wave.m_fAmplitude * sin(fPhase);
        result += plVec4d(-wave.m_vShift.x * s, -wave.m_vShift.y * s, c, wave.m_fOmega * s);
      }
      return result;
    }

    plUInt32 GetCount() const { return m_Waves.GetCount(); }

  private:
    struct Wave
    {
      double m_fAmplitude;
      double m_fPhase;
      plVec2d m_vK;
      plVec2d m_vShift;
      double m_fOmega;
      plUInt32 m_uiSteps;
    };
    plDynamicArray<Wave> m_Waves;
  };

  plVec2 MakePosition(plUInt32 i)
  {
    // Spread over a square kilometre around the origin.
    return plVec2(plMath::Fraction(i * 0.754877666f) * 1000.0f - 500.0f, plMath::Fraction(i * 0.569840291f) * 1000.0f - 500.0f);
  }

  class WaterWorld
  {
  public:
    WaterWorld()
      : m_Desc("WaterQueryTest")
      , m_World(m_Desc)
    {
      PL_LOCK(m_World.GetWriteMarker());
      m_pModule = m_World.GetOrCreateModule<plWaterWorldModule>();
    }

    plWaterBodyId AddBody(const plWaterProfileResourceDescriptor& profile, plWaterBodyType::Enum type = plWaterBodyType::Ocean, float fBaseHeight = 0.0f)
    {
      plStringBuilder sId;
      sId.SetFormat("WaterQueryTest-{}", ++s_uiProfiles);
      plWaterProfileResourceDescriptor copy = profile;

      PL_LOCK(m_World.GetWriteMarker());
      plWaterBodyDescriptor body;
      body.m_Type = type;
      body.m_fBaseHeight = fBaseHeight;
      body.m_hProfile = plResourceManager::CreateResource<plWaterProfileResource>(sId, std::move(copy));
      return m_pModule->RegisterBody(body);
    }

    plWaterBodyId AddFlatSea(plUInt64 uiId, float fHeight, plInt16 iPriority = 0)
    {
      PL_LOCK(m_World.GetWriteMarker());
      plWaterBodyDescriptor sea;
      sea.m_Type = plWaterBodyType::Ocean;
      sea.m_uiNetworkId = uiId;
      sea.m_fBaseHeight = fHeight;
      sea.m_iPriority = iPriority;
      return m_pModule->RegisterBody(sea);
    }

    plWaterSurfaceResult Sample(const plVec2& vPosition, plUInt64 uiTick, bool bWindWaves) const
    {
      plWaterSurfaceQuery query;
      query.m_vPosition = vPosition.GetAsVec3(0.0f);
      query.m_fMaxVerticalDistance = 100.0f;
      if (bWindWaves)
        query.m_Flags.Add(plWaterQueryFlags::IncludeWindWaves);
      plWaterSurfaceResult result;
      PL_TEST_BOOL(m_pModule->TrySampleSurfaceAtTick(query, uiTick, result));
      return result;
    }

    plWaterWorldModule* GetModule() const { return m_pModule; }

  private:
    static inline plUInt32 s_uiProfiles = 0;
    plWorldDesc m_Desc;
    plWorld m_World;
    plWaterWorldModule* m_pModule = nullptr;
  };

  bool IsIdentical(const plWaterSurfaceResult& a, const plWaterSurfaceResult& b)
  {
    return a.m_vSurfacePosition == b.m_vSurfacePosition && a.m_vSurfaceNormal == b.m_vSurfaceNormal && a.m_vFlowVelocity == b.m_vFlowVelocity;
  }
} // namespace

PL_CREATE_SIMPLE_TEST(Water, WindWaves)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "The transform is the sum of the spectrum's waves")
  {
    // One cascade, sampled at its texel centres, where nothing is interpolated.
    const plWaterProfileResourceDescriptor profile = MakeMatchedProfile(0.9f, 40.0f, 1);
    const float fLength = plWaterSpectrum::GetCascadeLength(40.0f, 0, 1);
    const WaveSum reference(profile, 1);
    plWaterWindWaves waves(profile);
    PL_TEST_BOOL(reference.GetCount() > 1000);

    double fWorst = 0.0;
    for (plUInt64 uiTick : {plUInt64(0), plUInt64(777), plUInt64(72 * 216000 + 5)})
    {
      for (plUInt32 i = 0; i < 60; ++i)
      {
        const plVec2 vPosition((((i * 37) % 128) + 0.5f) * fLength / 128.0f, (((i * 59) % 128) + 0.5f) * fLength / 128.0f);
        const plVec4d expected = reference.Evaluate(vPosition, uiTick);
        const plWaterWindWaves::Sample sample = waves.Evaluate(vPosition, uiTick);
        fWorst = plMath::Max(fWorst, plMath::Abs(sample.m_vDisplacement.x - expected.x), plMath::Abs(sample.m_vDisplacement.y - expected.y));
        fWorst = plMath::Max(fWorst, plMath::Abs(sample.m_vDisplacement.z - expected.z), plMath::Abs(sample.m_fVerticalVelocity - expected.w));
      }
    }
    PL_TEST_BOOL_MSG(fWorst < 0.0005, "Largest difference %.6f", fWorst);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A field depends on the tick alone and is computed once")
  {
    const plWaterProfileResourceDescriptor profile = MakeMatchedProfile(0.35f, 12.0f);
    plWaterWindWaves forward(profile);
    plWaterWindWaves backward(profile);
    plVec3 results[6][8];
    for (plUInt32 uiTick = 0; uiTick < 6; ++uiTick)
    {
      for (plUInt32 i = 0; i < 8; ++i)
        results[uiTick][i] = forward.Evaluate(MakePosition(i), uiTick * 1000).m_vDisplacement;
    }
    PL_TEST_INT(forward.GetTransformCount(), 6);

    plUInt32 uiDifferent = 0;
    for (plUInt32 uiTick = 6; uiTick-- > 0;)
    {
      for (plUInt32 i = 8; i-- > 0;)
        uiDifferent += backward.Evaluate(MakePosition(i), uiTick * 1000).m_vDisplacement != results[uiTick][i] ? 1 : 0;
    }
    PL_TEST_INT(uiDifferent, 0);

    // The last few ticks are kept, so alternating between them costs nothing.
    const plUInt32 uiBefore = backward.GetTransformCount();
    for (plUInt32 i = 0; i < 100; ++i)
      backward.Evaluate(MakePosition(i), (i % plWaterWindWaves::TickCapacity) * 1000);
    PL_TEST_INT(backward.GetTransformCount(), uiBefore);
    PL_TEST_BOOL(backward.GetMemoryUsage() < 3 * 1024 * 1024);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Only matched profiles with a wind sea have one")
  {
    plWaterProfileResourceDescriptor profile = MakeMatchedProfile(0.35f, 12.0f);
    const plUInt64 uiKey = plWaterWindWaves::ComputeKey(profile);
    PL_TEST_BOOL(uiKey != 0);
    profile.m_uiWaveSeed++;
    PL_TEST_BOOL(plWaterWindWaves::ComputeKey(profile) != uiKey);
    profile.m_bMatchGameplayWaves = false;
    PL_TEST_BOOL(plWaterWindWaves::ComputeKey(profile) == 0);
    PL_TEST_BOOL(plWaterWindWaves::ComputeKey(MakeMatchedProfile(0.0f, 12.0f)) == 0);
  }
}

PL_CREATE_SIMPLE_TEST(Water, Query)
{
  PL_TEST_BLOCK(plTestBlock::Enabled, "Resolve a height band against the highest surface in every order")
  {
    const plUInt32 orders[][3] = {{1, 2, 3}, {1, 3, 2}, {2, 1, 3}, {2, 3, 1}, {3, 1, 2}, {3, 2, 1}};
    for (const auto& order : orders)
    {
      WaterWorld world;
      for (plUInt32 id : order)
        world.AddFlatSea(id, 0.015f * (id - 1));
      plWaterSurfaceQuery query;
      query.m_Flags.Remove(plWaterQueryFlags::IncludeWaves);
      plWaterSurfaceResult result;
      PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
      PL_TEST_INT(result.m_uiNetworkId, 2);
      world.AddFlatSea(4, -1.0f, 1);
      PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
      PL_TEST_INT(result.m_uiNetworkId, 4);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Overlapping junctions choose the closest blend, then the lower other ID")
  {
    for (bool reverse : {false, true})
    {
      WaterWorld world;
      const auto primary = world.AddFlatSea(99, 0.0f, 1);
      const auto b = world.AddFlatSea(5, 0.1f);
      const auto c = world.AddFlatSea(6, 0.2f);
      plWaterJunctionDescriptor first, second;
      first.m_BodyA = primary;
      first.m_BodyB = b;
      second.m_BodyA = primary;
      second.m_BodyB = c;
      const auto indexA = world.GetModule()->RegisterJunction(reverse ? second : first);
      const auto indexB = world.GetModule()->RegisterJunction(reverse ? first : second);
      plWaterSurfaceQuery query;
      query.m_Flags.Remove(plWaterQueryFlags::IncludeWaves);
      plWaterSurfaceResult result;
      PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
      PL_TEST_BOOL(result.m_BodyId == primary && result.m_SecondaryBodyId == b);
      first.m_vCenter.x = 2.0f;
      PL_TEST_BOOL(world.GetModule()->UpdateJunction(reverse ? indexB : indexA, first));
      PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
      PL_TEST_BOOL(result.m_BodyId == primary && result.m_SecondaryBodyId == c);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Junctions retain priority and cannot bypass exclusions at the query position")
  {
    WaterWorld world;
    plWaterJunctionDescriptor join;
    join.m_BodyA = world.AddFlatSea(11, 0.20f);
    join.m_BodyB = world.AddFlatSea(22, 0.0f, 1);
    join.m_vAnchorA = plVec3(10, 0, 0);
    world.GetModule()->RegisterJunction(join);

    plWaterSurfaceQuery query;
    query.m_Flags.Remove(plWaterQueryFlags::IncludeWaves);
    query.m_vPosition.z = 0.15f;
    plWaterSurfaceResult result;
    PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
    PL_TEST_BOOL(result.m_BodyId == join.m_BodyB && result.m_SecondaryBodyId == join.m_BodyA);
    PL_TEST_FLOAT(result.m_fDepth, -0.05f, 0.0001f);
    PL_TEST_BOOL(!result.m_bContained);
    PL_TEST_FLOAT(result.m_fSubmersion, 0.0f, 0.0001f);

    plWaterExclusionDescriptor exclusion;
    exclusion.m_TargetBody = join.m_BodyA;
    exclusion.m_vExtents = plVec3(1.0f);
    world.GetModule()->RegisterExclusion(exclusion);
    PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
    PL_TEST_BOOL(result.m_BodyId == join.m_BodyB && !result.m_SecondaryBodyId.IsValid());
    PL_TEST_FLOAT(result.m_fDepth, -0.15f, 0.0001f);

    query.m_Flags.Remove(plWaterQueryFlags::IncludeExclusionVolumes);
    query.m_vPosition.z = 0.0f;
    query.m_fMaxVerticalDistance = 0.10f;
    PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
    PL_TEST_BOOL(result.m_BodyId == join.m_BodyB && !result.m_SecondaryBodyId.IsValid());
    query.m_BodyTypes = plWaterBodyTypeFlags::Lake;
    PL_TEST_BOOL(!world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
  }

#if defined(PL_WATER_QUERY_SUPPORTS_IMMERSION)
  PL_TEST_BLOCK(plTestBlock::Enabled, "Immersion reaches deep water, protects finite bottoms and keeps the air gap")
  {
    WaterWorld world;
    world.AddFlatSea(1, 0.0f);
    plWaterSurfaceQuery query;
    query.m_Flags.Remove(plWaterQueryFlags::IncludeWaves);
    query.m_vPosition.z = -2.01f;
    query.m_fMaxVerticalDistance = 2.0f;
    plWaterSurfaceResult result;
    PL_TEST_BOOL(!world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
    query.m_Flags.Add(plWaterQueryFlags::IncludeSubmerged);
    PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
    PL_TEST_BOOL(result.m_bContained);
    PL_TEST_BOOL(!plWaterQueryPolicy::SetDepth(query, 2.0f, false, result));
    query.m_vPosition.z = -2.0f;
    PL_TEST_BOOL(plWaterQueryPolicy::SetDepth(query, 2.0f, false, result));
    PL_TEST_FLOAT(result.m_fSubmersion, 1.0f, 0.0001f);
    query.m_vPosition.z = 2.01f;
    PL_TEST_BOOL(!world.GetModule()->TrySampleSurfaceAtTick(query, 0, result));
  }
#endif

  PL_TEST_BLOCK(plTestBlock::Enabled, "With wind waves, a query lands on the surface that High draws")
  {
    struct Sea
    {
      const char* m_szName;
      float m_fAmplitude;
      float m_fWavelength;
    };
    for (const Sea& sea : {Sea{"calm", 0.14f, 12.0f}, Sea{"rough", 0.9f, 40.0f}})
    {
      const plWaterProfileResourceDescriptor profile = MakeMatchedProfile(sea.m_fAmplitude, sea.m_fWavelength);
      const WaveSum drawn(profile, 3);
      WaterWorld world;
      const plWaterBodyId body = world.AddBody(profile);
      const float fResidual = world.GetModule()->GetWindWaveResidual(body);

      double fSwellError = 0.0;
      double fWindError = 0.0;
      double fWorst = 0.0;
      constexpr plUInt32 uiSamples = 400;
      for (plUInt32 i = 0; i < uiSamples; ++i)
      {
        const plUInt64 uiTick = 100000 + (i / 100) * 5000;
        const plVec2 vStill = MakePosition(i);
        const plVec4d displacement = drawn.Evaluate(vStill, uiTick);
        const plVec2 vDrawn = vStill + plVec2(static_cast<float>(displacement.x), static_cast<float>(displacement.y));
        // The swell on its own is what the default query returns at the still position.
        const double fDrawnHeight = world.Sample(vStill, uiTick, false).m_vSurfacePosition.z + displacement.z;

        const double fDefault = world.Sample(vDrawn, uiTick, false).m_vSurfacePosition.z - fDrawnHeight;
        const double fWind = world.Sample(vDrawn, uiTick, true).m_vSurfacePosition.z - fDrawnHeight;
        fSwellError += fDefault * fDefault;
        fWindError += fWind * fWind;
        fWorst = plMath::Max(fWorst, plMath::Abs(fWind));
      }
      fSwellError = plMath::Sqrt(fSwellError / uiSamples);
      fWindError = plMath::Sqrt(fWindError / uiSamples);
      plTestFramework::Output(plTestOutput::Message, "%s sea: height error %.4f m rms with the swell alone, %.4f m with wind waves (largest %.4f m, stated residual %.4f m)", sea.m_szName, fSwellError, fWindError, fWorst, fResidual);
      PL_TEST_BOOL(fWindError < fSwellError * 0.3);
      PL_TEST_BOOL(fWindError < fResidual * 2.0);
      PL_TEST_BOOL(fResidual > 0.0f && fResidual < sea.m_fAmplitude * 0.1f);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Normal and velocity belong to the height")
  {
    plWaterWindWaves waves(MakeMatchedProfile(0.9f, 40.0f));
    double fSlopeError = 0.0;
    double fSlope = 0.0;
    double fVelocityError = 0.0;
    double fVelocity = 0.0;
    for (plUInt32 i = 0; i < 20; ++i)
    {
      const plVec2 vPosition = MakePosition(i);
      const auto sample = waves.Evaluate(vPosition, 500);
      const float fStep = 0.6f;
      const float fHeightX = (waves.Evaluate(vPosition + plVec2(fStep, 0.0f), 500).m_vDisplacement.z - waves.Evaluate(vPosition - plVec2(fStep, 0.0f), 500).m_vDisplacement.z) / (2.0f * fStep);
      const float fChange = (waves.Evaluate(vPosition, 501).m_vDisplacement.z - waves.Evaluate(vPosition, 499).m_vDisplacement.z) * 30.0f;
      fSlope += plMath::Square(fHeightX);
      fSlopeError += plMath::Square(fHeightX - sample.m_vGradient.x);
      fVelocity += plMath::Square(fChange);
      fVelocityError += plMath::Square(fChange - sample.m_fVerticalVelocity);
    }
    PL_TEST_BOOL(plMath::Sqrt(fSlopeError / fSlope) < 0.35);
    PL_TEST_BOOL(plMath::Sqrt(fVelocityError / fVelocity) < 0.05);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Queries stay with the swell unless they or the session ask for more")
  {
    WaterWorld world;
    world.AddBody(MakeMatchedProfile(0.9f, 40.0f));
    PL_TEST_BOOL(!world.GetModule()->GetWindWaveQueries());

    plUInt32 uiChanged = 0;
    plUInt32 uiSessionDiffers = 0;
    for (plUInt32 i = 0; i < 50; ++i)
    {
      const plWaterSurfaceResult swell = world.Sample(MakePosition(i), 1234, false);
      const plWaterSurfaceResult wind = world.Sample(MakePosition(i), 1234, true);
      uiChanged += IsIdentical(swell, wind) ? 0 : 1;
      PL_TEST_BOOL(IsIdentical(swell, world.Sample(MakePosition(i), 1234, false)));

      world.GetModule()->SetWindWaveQueries(true);
      uiSessionDiffers += IsIdentical(wind, world.Sample(MakePosition(i), 1234, false)) ? 0 : 1;
      world.GetModule()->SetWindWaveQueries(false);
    }
    PL_TEST_INT(uiChanged, 50);
    PL_TEST_INT(uiSessionDiffers, 0);

    // A profile that does not match its waves has nothing more to give.
    WaterWorld legacy;
    plWaterProfileResourceDescriptor profile = MakeMatchedProfile(0.9f, 40.0f);
    profile.m_bMatchGameplayWaves = false;
    const plWaterBodyId body = legacy.AddBody(profile);
    PL_TEST_BOOL(IsIdentical(legacy.Sample(MakePosition(3), 1234, false), legacy.Sample(MakePosition(3), 1234, true)));
    PL_TEST_FLOAT(legacy.GetModule()->GetWindWaveResidual(body), 0.0f, 0.0f);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Two worlds agree to the bit, in any order of ticks and bodies")
  {
    // A server and a client: more seas than are kept, asked for in opposite orders.
    const float fWavelengths[] = {8.0f, 12.0f, 20.0f, 30.0f, 40.0f, 60.0f};
    WaterWorld server;
    WaterWorld client;
    // Seas on top of each other, far enough apart for a query to reach one of them only.
    for (plUInt32 i = 0; i < PL_ARRAY_SIZE(fWavelengths); ++i)
    {
      server.AddBody(MakeMatchedProfile(0.4f, fWavelengths[i]), plWaterBodyType::Ocean, 100.0f * i);
      client.AddBody(MakeMatchedProfile(0.4f, fWavelengths[i]), plWaterBodyType::Ocean, 100.0f * i);
    }

    auto sampleBody = [](const WaterWorld& world, plUInt32 uiBody, plUInt64 uiTick)
    {
      plWaterSurfaceQuery query;
      query.m_vPosition = plVec3(17.0f, -230.0f, 100.0f * uiBody);
      query.m_fMaxVerticalDistance = 20.0f;
      query.m_Flags.Add(plWaterQueryFlags::IncludeWindWaves);
      plWaterSurfaceResult result;
      PL_TEST_BOOL(world.GetModule()->TrySampleSurfaceAtTick(query, uiTick, result));
      PL_TEST_FLOAT(result.m_vSurfacePosition.z, 100.0f * uiBody, 3.0f);
      return result;
    };

    constexpr plUInt32 uiTicks = 5;
    plWaterSurfaceResult results[PL_ARRAY_SIZE(fWavelengths)][uiTicks];
    for (plUInt32 i = 0; i < PL_ARRAY_SIZE(fWavelengths); ++i)
    {
      for (plUInt32 t = 0; t < uiTicks; ++t)
        results[i][t] = sampleBody(server, i, 72 * 216000 + t);
    }
    plUInt32 uiDifferent = 0;
    for (plUInt32 t = uiTicks; t-- > 0;)
    {
      for (plUInt32 i = PL_ARRAY_SIZE(fWavelengths); i-- > 0;)
        uiDifferent += IsIdentical(results[i][t], sampleBody(client, i, 72 * 216000 + t)) ? 0 : 1;
    }
    PL_TEST_INT(uiDifferent, 0);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Cost")
  {
    WaterWorld world;
    world.AddBody(MakeMatchedProfile(0.9f, 40.0f));
    world.Sample(MakePosition(0), 0, true);

    auto measure = [&](bool bWindWaves, plUInt32 uiQueriesPerTick, plUInt32 uiTicks)
    {
      plTime best = plTime::MakeFromHours(1);
      plWaterSurfaceQuery query;
      query.m_fMaxVerticalDistance = 100.0f;
      if (bWindWaves)
        query.m_Flags.Add(plWaterQueryFlags::IncludeWindWaves);
      for (plUInt32 uiTick = 0; uiTick < uiTicks; ++uiTick)
      {
        plStopwatch watch;
        for (plUInt32 i = 0; i < uiQueriesPerTick; ++i)
        {
          query.m_vPosition = MakePosition(i).GetAsVec3(0.0f);
          plWaterSurfaceResult result;
          world.GetModule()->TrySampleSurfaceAtTick(query, 10 + uiTick, result);
        }
        best = plMath::Min(best, watch.GetRunningTotal());
      }
      return best;
    };

    const double fSwell = measure(false, 2000, 50).GetMicroseconds() / 2000.0;
    const plTime first = measure(true, 1, 200);
    const double fWind = (measure(true, 2001, 50) - first).GetMicroseconds() / 2000.0;
    plTestFramework::Output(plTestOutput::Message, "Best case: %.3f us per query with the swell, %.3f us with wind waves, and %.1f us for the first query of a tick", fSwell, fWind, first.GetMicroseconds());
    plWaterWindWaves waves(MakeMatchedProfile(0.9f, 40.0f));
    for (plUInt32 i = 0; i < plWaterWindWaves::TickCapacity; ++i)
      waves.Evaluate(plVec2::MakeZero(), i);
    plTestFramework::Output(plTestOutput::Message, "One sea holds %.2f MB", waves.GetMemoryUsage() / (1024.0 * 1024.0));
  }
}
