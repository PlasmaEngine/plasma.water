#include <WaterTest/WaterTestPCH.h>

#include <Core/ResourceManager/ResourceManager.h>
#include <Core/World/World.h>
#include <Foundation/Time/Stopwatch.h>
#include <WaterPlugin/Components/WaterInteractorComponent.h>
#include <WaterPlugin/Rendering/WaterBowWake.h>
#include <WaterPlugin/World/WaterWorldModule.h>

namespace
{
  constexpr plUInt32 s_uiAtlas = 1024;

  /// The events behind a hull that moves along +x and is at the origin now.
  void MakeStraightWake(float fRadius, float fSpeed, float fSpacing, plDynamicArray<plWaterGpuBowWake>& out_events)
  {
    const float fLifetime = plWaterBowWake::GetLifetime(plWaterBowWake::GetWidth(fRadius, s_uiAtlas));
    const plUInt32 uiCount = static_cast<plUInt32>(fSpeed * fLifetime / fSpacing);
    out_events.Clear();
    for (plUInt32 i = uiCount; i-- > 0;)
    {
      const float fDistance = (i + 0.5f) * fSpacing;
      plWaterBowWake::MakeEvent(plVec2(-fDistance, 0.0f), fRadius, fSpacing / fRadius, fSpeed, fDistance / fSpeed, s_uiAtlas, out_events.ExpandAndGetRef());
    }
  }

  plVec3 SumWake(plArrayPtr<const plWaterGpuBowWake> events, const plVec2& vPosition)
  {
    plVec3 result = plVec3::MakeZero();
    for (const plWaterGpuBowWake& event : events)
      result += plWaterBowWake::Evaluate(event, vPosition);
    return result;
  }

  class MovingHull
  {
  public:
    MovingHull(plWaterInteractionType::Enum type, float fRadius)
      : m_Desc("WaterWakeTest")
      , m_World(m_Desc)
    {
      static plUInt32 s_uiProfiles = 0;
      plStringBuilder sId;
      sId.SetFormat("WaterWakeTest-{}", ++s_uiProfiles);
      plWaterProfileResourceDescriptor profile;
      profile.m_fWaveAmplitude = 0.0f;

      PL_LOCK(m_World.GetWriteMarker());
      m_World.SetWorldSimulationEnabled(true);
      m_World.GetClock().SetFixedTimeStep(plTime::MakeFromSeconds(1.0 / 60.0));
      m_pModule = m_World.GetOrCreateModule<plWaterWorldModule>();
      plWaterBodyDescriptor body;
      body.m_Type = plWaterBodyType::Ocean;
      body.m_hProfile = plResourceManager::CreateResource<plWaterProfileResource>(sId, std::move(profile));
      m_pModule->RegisterBody(body);

      plGameObjectDesc object;
      object.m_bDynamic = true;
      m_World.CreateObject(object, m_pHull);
      plWaterInteractorComponent* pInteractor = nullptr;
      m_World.GetOrCreateComponentManager<plWaterInteractorComponentManager>()->CreateComponent(m_pHull, pInteractor);
      pInteractor->SetInteractionType(type);
      pInteractor->SetRadius(fRadius);
    }

    void Move(float fSpeed, plUInt32 uiFrames)
    {
      PL_LOCK(m_World.GetWriteMarker());
      for (plUInt32 i = 0; i < uiFrames; ++i)
      {
        m_pHull->SetGlobalPosition(m_pHull->GetGlobalPosition() + plVec3(fSpeed / 60.0f, 0.0f, 0.0f));
        m_World.Update();
      }
      m_pModule->CopyInteractionsSince(0, m_Interactions);
    }

    plDynamicArray<plWaterInteraction> m_Interactions;

  private:
    plWorldDesc m_Desc;
    plWorld m_World;
    plWaterWorldModule* m_pModule = nullptr;
    plGameObject* m_pHull = nullptr;
  };
} // namespace

PL_CREATE_SIMPLE_TEST(Water, BowWake)
{
  using namespace plWaterBowWake;

  PL_TEST_BLOCK(plTestBlock::Enabled, "The ring holds no water and its slope belongs to its height")
  {
    plStopwatch watch;
    const Table& table = GetTable();
    plTestFramework::Output(plTestOutput::Message, "Table built in %.2f ms", watch.GetRunningTotal().GetMilliseconds());

    const float fStep = s_fRange / (s_uiRadii - 1);
    PL_TEST_FLOAT(table.m_Entries[0][0].x, 1.0f, 0.0001f);
    float fWorstSlope = 0.0f;
    for (plUInt32 t = 0; t < s_uiTimes; ++t)
    {
      double fVolume = 0.0;
      double fMoved = 0.0;
      for (plUInt32 r = 1; r + 1 < s_uiRadii; ++r)
      {
        fVolume += r * table.m_Entries[t][r].x;
        fMoved += r * plMath::Abs(table.m_Entries[t][r].x);
        // Integrating the slope over two cells (Simpson) gives the height difference.
        const float fIntegral = (table.m_Entries[t][r - 1].y + 4.0f * table.m_Entries[t][r].y + table.m_Entries[t][r + 1].y) * fStep / 3.0f;
        fWorstSlope = plMath::Max(fWorstSlope, plMath::Abs(fIntegral - (table.m_Entries[t][r + 1].x - table.m_Entries[t][r - 1].x)));
      }
      if (t < s_uiTimes / 4)
        PL_TEST_BOOL_MSG(plMath::Abs(fVolume) < 0.02 * fMoved, "Time %u: volume %.4f of %.4f moved", t, fVolume, fMoved);
      PL_TEST_BOOL(table.m_fReach[t] > 0.0f && table.m_fReach[t] <= s_fRange + fStep);
    }
    PL_TEST_BOOL_MSG(fWorstSlope < 0.003f, "Slope and height differ by %.5f", fWorstSlope);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A moving hull draws a V that narrows with speed and stays behind it")
  {
    constexpr float fRadius = 1.5f;
    float fPreviousAngle = 90.0f;
    for (float fSpeed : {4.0f, 8.0f, 14.0f})
    {
      plDynamicArray<plWaterGpuBowWake> events;
      MakeStraightWake(fRadius, fSpeed, GetSpacing(fRadius), events);

      float fCrest = 0.0f;
      float fAhead = 0.0f;
      float fAsymmetry = 0.0f;
      double fAngleSum = 0.0;
      plUInt32 uiColumns = 0;
      for (float x = -40.0f; x <= -12.0f; x += 1.0f)
      {
        float fHighest = 0.0f;
        float fHighestY = 0.0f;
        for (float y = 0.0f; y <= 25.0f; y += 0.25f)
        {
          const float fHeight = SumWake(events, plVec2(x, y)).x;
          fAsymmetry = plMath::Max(fAsymmetry, plMath::Abs(fHeight - SumWake(events, plVec2(x, -y)).x));
          if (plMath::Abs(fHeight) > fHighest)
          {
            fHighest = plMath::Abs(fHeight);
            fHighestY = y;
          }
        }
        fCrest = plMath::Max(fCrest, fHighest);
        fAngleSum += plAngle::RadToDeg(atan2(fHighestY, -x));
        ++uiColumns;
      }
      for (float y = -10.0f; y <= 10.0f; y += 0.5f)
      {
        for (float x = 4.0f * fRadius; x <= 20.0f; x += 0.5f)
          fAhead = plMath::Max(fAhead, plMath::Abs(SumWake(events, plVec2(x, y)).x));
      }

      const float fAngle = static_cast<float>(fAngleSum / uiColumns);
      plTestFramework::Output(plTestOutput::Message, "%.0f m/s: half angle %.1f degrees, highest crest %.3f m, ahead of the hull %.4f m, %u events", fSpeed, fAngle, fCrest, fAhead, events.GetCount());
      PL_TEST_BOOL(fAsymmetry < 0.0001f);
      PL_TEST_BOOL(fCrest > 0.05f && fCrest < 0.5f);
      PL_TEST_BOOL(fAhead < fCrest * 0.15f);
      // Kelvin's angle is the widest that a deep-water wake gets.
      PL_TEST_BOOL(fAngle < 21.0f && fAngle < fPreviousAngle);
      fPreviousAngle = fAngle;
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The spacing of the events does not show")
  {
    plDynamicArray<plWaterGpuBowWake> coarse;
    plDynamicArray<plWaterGpuBowWake> fine;
    for (float fSpeed : {4.0f, 8.0f, 14.0f})
    {
      MakeStraightWake(1.5f, fSpeed, GetSpacing(1.5f), coarse);
      MakeStraightWake(1.5f, fSpeed, GetSpacing(1.5f) / 4.0f, fine);
      double fDifference = 0.0;
      double fEnergy = 0.0;
      for (float x = -45.0f; x < -4.0f; x += 0.9f)
      {
        for (float y = -15.0f; y <= 15.0f; y += 0.9f)
        {
          const float fExact = SumWake(fine, plVec2(x, y)).x;
          fEnergy += fExact * fExact;
          fDifference += plMath::Square(SumWake(coarse, plVec2(x, y)).x - fExact);
        }
      }
      const double fError = plMath::Sqrt(fDifference / fEnergy);
      PL_TEST_BOOL_MSG(fError < 0.1, "At %.0f m/s: relative error %.4f", fSpeed, fError);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Only a fast hull leaves foam, and it fades")
  {
    auto getFoam = [](float fSpeed, float fAge)
    {
      plWaterGpuBowWake event;
      plWaterBowWake::MakeEvent(plVec2::MakeZero(), 1.5f, GetSpacing(1.5f) / 1.5f, fSpeed, fAge, s_uiAtlas, event);
      return event.AmplitudeContact.w;
    };
    PL_TEST_FLOAT(getFoam(s_fFoamSpeeds[0], 0.0f), 0.0f, 0.0001f);
    PL_TEST_FLOAT(getFoam(s_fFoamSpeeds[1], 0.0f), 1.0f, 0.0001f);
    PL_TEST_BOOL(getFoam(4.0f, 0.0f) > 0.1f && getFoam(4.0f, 0.0f) < 0.9f);

    float fPrevious = getFoam(10.0f, 0.0f);
    for (float fAge = 0.5f; fAge <= GetLifetime(GetWidth(1.5f, s_uiAtlas)); fAge += 0.5f)
    {
      const float fFoam = getFoam(10.0f, fAge);
      PL_TEST_BOOL(fFoam < fPrevious);
      fPrevious = fFoam;
    }
    PL_TEST_BOOL(fPrevious < 0.05f);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "Tiles list every event that reaches them")
  {
    for (const plVec2& vAnchor : {plVec2(0.0f, 0.0f), plVec2(1234.5f, -777.7f), plVec2(-50.0f, 49.9f)})
    {
      plDynamicArray<plWaterGpuBowWake> events;
      MakeStraightWake(1.0f, 9.0f, 1.3f, events);
      for (plWaterGpuBowWake& event : events)
      {
        event.PositionWidthTime.x += vAnchor.x + 46.0f;
        event.PositionWidthTime.y += vAnchor.y - 41.0f;
      }

      plStopwatch watch;
      plDynamicArray<plUInt32> tiles;
      BuildTiles(events, vAnchor, tiles);
      const plTime elapsed = watch.GetRunningTotal();

      constexpr plUInt32 uiTiles = WATER_INTERACTION_TILE_COUNT;
      plUInt32 uiMissing = 0;
      plUInt32 uiFullest = 0;
      for (plUInt32 uiPixelY = 1; uiPixelY < s_uiAtlas; uiPixelY += 13)
      {
        for (plUInt32 uiPixelX = 1; uiPixelX < s_uiAtlas; uiPixelX += 13)
        {
          // As in WaterInteractionUpdate.plShader.
          plVec2 vFromCenter = plVec2((uiPixelX + 0.5f) / s_uiAtlas - 0.5f, (uiPixelY + 0.5f) / s_uiAtlas - 0.5f) * 100.0f - vAnchor;
          vFromCenter.x -= plMath::Round(vFromCenter.x * 0.01f) * 100.0f;
          vFromCenter.y -= plMath::Round(vFromCenter.y * 0.01f) * 100.0f;

          const plUInt32 uiRange = tiles[(uiPixelY * uiTiles / s_uiAtlas) * uiTiles + uiPixelX * uiTiles / s_uiAtlas];
          const plUInt32 uiCount = uiRange & 63u;
          uiFullest = plMath::Max(uiFullest, uiCount);
          const plArrayPtr<const plUInt32> listed = tiles.GetArrayPtr().GetSubArray(uiRange >> 6u, uiCount);
          for (plUInt32 i = 0; i < events.GetCount(); ++i)
          {
            const float fHeight = plMath::Abs(Evaluate(events[i], vAnchor + vFromCenter).x);
            if (fHeight > plMath::Abs(events[i].AmplitudeContact.x) * 0.003f && uiCount < WATER_BOW_WAKE_EVENTS_PER_TILE && !listed.Contains(i))
              ++uiMissing;
          }
        }
      }
      PL_TEST_INT(uiMissing, 0);
      PL_TEST_BOOL(uiFullest > 4);
      plTestFramework::Output(plTestOutput::Message, "%u events binned in %.1f us, the fullest tile holds %u", events.GetCount(), elapsed.GetMicroseconds(), uiFullest);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A hull leaves events at even distances, whatever its speed")
  {
    for (float fSpeed : {3.0f, 9.0f, 25.0f})
    {
      MovingHull hull(plWaterInteractionType::BowWake, 1.5f);
      hull.Move(fSpeed, 121);

      PL_TEST_BOOL(hull.m_Interactions.GetCount() > 4);
      if (hull.m_Interactions.IsEmpty())
        continue;
      PL_TEST_BOOL(hull.m_Interactions[0].m_Type == plWaterInteractionType::Splash);
      float fStrength = 0.0f;
      for (plUInt32 i = 1; i < hull.m_Interactions.GetCount(); ++i)
      {
        const plWaterInteraction& interaction = hull.m_Interactions[i];
        PL_TEST_BOOL(interaction.m_Type == plWaterInteractionType::BowWake);
        fStrength += interaction.m_fStrength;
        if (i < 2)
          continue;
        const plWaterInteraction& previous = hull.m_Interactions[i - 1];
        const float fDistance = interaction.m_vPosition.x - previous.m_vPosition.x;
        PL_TEST_FLOAT(fDistance, GetSpacing(1.5f), 0.01f);
        PL_TEST_FLOAT(static_cast<float>(interaction.m_uiSimulationTick - previous.m_uiSimulationTick) / 60.0f, fDistance / fSpeed, 0.02f);
      }
      // The strength adds up to the way in radii.
      const float fWay = hull.m_Interactions.PeekBack().m_vPosition.x - hull.m_Interactions[0].m_vPosition.x;
      PL_TEST_FLOAT(fStrength, fWay / 1.5f, 0.01f);
    }
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "A hull that rests or jumps leaves none")
  {
    MovingHull hull(plWaterInteractionType::BowWake, 1.5f);
    hull.Move(0.0f, 60);
    PL_TEST_INT(hull.m_Interactions.GetCount(), 1);
    hull.Move(60.0f * 500.0f, 1);
    hull.Move(0.0f, 10);
    PL_TEST_INT(hull.m_Interactions.GetCount(), 1);
  }

  PL_TEST_BLOCK(plTestBlock::Enabled, "The other interaction types are what they were")
  {
    for (plWaterInteractionType::Enum type : {plWaterInteractionType::Splash, plWaterInteractionType::Wake})
    {
      MovingHull hull(type, 0.5f);
      hull.Move(4.0f, 61);
      PL_TEST_BOOL(hull.m_Interactions.GetCount() >= 29 && hull.m_Interactions.GetCount() <= 31);
      for (plUInt32 i = 1; i < hull.m_Interactions.GetCount(); ++i)
      {
        PL_TEST_BOOL(hull.m_Interactions[i].m_Type == plWaterInteractionType::Wake);
        // Speed times the time slice at 30 Hz. The first update after entering covers a single tick.
        if (i > 1)
          PL_TEST_FLOAT(hull.m_Interactions[i].m_fStrength, 4.0f, 0.01f);
      }
    }
  }
}
