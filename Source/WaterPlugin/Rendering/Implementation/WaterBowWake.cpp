#include <WaterPlugin/WaterPluginPCH.h>

#include <WaterPlugin/Rendering/WaterBowWake.h>

namespace
{
  constexpr float s_fGravity = 9.81f;
  constexpr float s_fWindowSize = 100.0f;

  // Bessel functions of order zero and one, polynomials 9.4.1 to 9.4.6 of Abramowitz and Stegun. Error below 4e-6.
  double BesselJ0(double x)
  {
    if (x < 3.0)
    {
      const double y = x * x / 9.0;
      return 1.0 + y * (-2.2499997 + y * (1.2656208 + y * (-0.3163866 + y * (0.0444479 + y * (-0.0039444 + y * 0.00021)))));
    }

    const double u = 3.0 / x;
    const double fAmplitude = 0.79788456 + u * (-0.00000077 + u * (-0.0055274 + u * (-0.00009512 + u * (0.00137237 + u * (-0.00072805 + u * 0.00013558)))));
    const double fPhase = x - 0.78539816 + u * (-0.04166397 + u * (-0.00003954 + u * (0.00262573 + u * (-0.00054125 + u * (-0.00029333 + u * 0.00013558)))));
    return fAmplitude * cos(fPhase) / sqrt(x);
  }

  double BesselJ1(double x)
  {
    if (x < 3.0)
    {
      const double y = x * x / 9.0;
      return x * (0.5 + y * (-0.56249985 + y * (0.21093573 + y * (-0.03954289 + y * (0.00443319 + y * (-0.00031761 + y * 0.00001109))))));
    }

    const double u = 3.0 / x;
    const double fAmplitude = 0.79788456 + u * (0.00000156 + u * (0.01659667 + u * (0.00017105 + u * (-0.00249511 + u * (0.00113653 - u * 0.00020033)))));
    const double fPhase = x - 2.35619449 + u * (0.12499612 + u * (0.0000565 + u * (-0.00637879 + u * (0.00074348 + u * (0.00079824 - u * 0.00029166)))));
    return fAmplitude * cos(fPhase) / sqrt(x);
  }

  void BuildTable(plWaterBowWake::Table& out_table)
  {
    using namespace plWaterBowWake;

    // The push holds no water: k^2 exp(-k^2 / 2) has no energy at k = 0. Beyond the last wave number it is negligible.
    constexpr plUInt32 uiWaves = 160;
    constexpr double fWaveStep = 5.5 / uiWaves;

    double fWeights[uiWaves];
    double fWeightSum = 0.0;
    for (plUInt32 i = 0; i < uiWaves; ++i)
    {
      const double k = (i + 0.5) * fWaveStep;
      fWeights[i] = k * k * k * exp(-0.5 * k * k);
      fWeightSum += fWeights[i];
    }

    plDynamicArray<float> cosines;
    cosines.SetCountUninitialized(uiWaves * s_uiTimes);
    for (plUInt32 i = 0; i < uiWaves; ++i)
    {
      const double fFrequency = sqrt((i + 0.5) * fWaveStep);
      for (plUInt32 t = 0; t < s_uiTimes; ++t)
        cosines[i * s_uiTimes + t] = static_cast<float>(cos(fFrequency * t * s_fRange / (s_uiTimes - 1)));
    }

    plMemoryUtils::ZeroFillArray(out_table.m_fReach);
    for (plUInt32 r = 0; r < s_uiRadii; ++r)
    {
      const double fRadius = r * static_cast<double>(s_fRange) / (s_uiRadii - 1);
      float fHeights[s_uiTimes] = {};
      float fSlopes[s_uiTimes] = {};
      for (plUInt32 i = 0; i < uiWaves; ++i)
      {
        const double k = (i + 0.5) * fWaveStep;
        const float fHeightWeight = static_cast<float>(BesselJ0(k * fRadius) * fWeights[i] / fWeightSum);
        const float fSlopeWeight = static_cast<float>(-BesselJ1(k * fRadius) * k * fWeights[i] / fWeightSum);
        const float* pCosines = &cosines[i * s_uiTimes];
        for (plUInt32 t = 0; t < s_uiTimes; ++t)
        {
          fHeights[t] += fHeightWeight * pCosines[t];
          fSlopes[t] += fSlopeWeight * pCosines[t];
        }
      }

      // Waves that outrun the table fade out before its end.
      const float fFadeLength = 0.15f * s_fRange;
      const float x = plMath::Saturate((s_fRange - static_cast<float>(fRadius)) / fFadeLength);
      const float fFade = x * x * (3.0f - 2.0f * x);
      const float fFadeSlope = -6.0f * x * (1.0f - x) / fFadeLength;
      for (plUInt32 t = 0; t < s_uiTimes; ++t)
      {
        out_table.m_Entries[t][r].Set(fHeights[t] * fFade, fSlopes[t] * fFade + fHeights[t] * fFadeSlope);
        if (plMath::Abs(out_table.m_Entries[t][r].x) > 0.002f)
          out_table.m_fReach[t] = static_cast<float>(fRadius) + s_fRange / (s_uiRadii - 1);
      }
    }
  }
} // namespace

const plWaterBowWake::Table& plWaterBowWake::GetTable()
{
  struct Holder
  {
    Holder() { BuildTable(m_Table); }
    Table m_Table;
  };
  static const Holder s_Holder;
  return s_Holder.m_Table;
}

void plWaterBowWake::GetTexels(plDynamicArray<plFloat16Vec2>& out_texels)
{
  const Table& table = GetTable();
  out_texels.SetCountUninitialized(s_uiRadii * s_uiTimes);
  for (plUInt32 t = 0; t < s_uiTimes; ++t)
  {
    for (plUInt32 r = 0; r < s_uiRadii; ++r)
      out_texels[t * s_uiRadii + r] = table.m_Entries[t][r];
  }
}

float plWaterBowWake::GetWidth(float fRadius, plUInt32 uiAtlasSize)
{
  return plMath::Max(0.9f * fRadius, 2.5f * s_fWindowSize / static_cast<float>(plMath::Max(uiAtlasSize, 1u)));
}

float plWaterBowWake::GetLifetime(float fWidth)
{
  return plMath::Min(s_fLongestLifetime, s_fRange * plMath::Sqrt(fWidth / s_fGravity));
}

float plWaterBowWake::GetSpacing(float fRadius)
{
  return plMath::Max(0.85f * fRadius, 0.5f);
}

void plWaterBowWake::MakeEvent(const plVec2& vPosition, float fRadius, float fStrength, float fSpeed, float fAge, plUInt32 uiAtlasSize, plWaterGpuBowWake& out_event)
{
  const float fWidth = GetWidth(fRadius, uiAtlasSize);
  const float fLifetime = GetLifetime(fWidth);
  const float x = plMath::Saturate((fLifetime - fAge) / (0.25f * fLifetime));
  const float fFade = x * x * (3.0f - 2.0f * x) * plMath::Exp(-fAge / s_fDecaySeconds);

  // The hull presses the water down, so the surface under it starts as a trough.
  const float fAmplitude = -s_fHeightPerRadius * fRadius * fStrength * fFade;
  const float fTime = plMath::Clamp(fAge / plMath::Sqrt(fWidth / s_fGravity) / s_fRange, 0.0f, 1.0f);
  const float fFreshness = 1.0f - plMath::Saturate(fAge / 0.35f);
  const float fHullStrength = plMath::Saturate(fStrength * fRadius / GetSpacing(fRadius));
  const float fFoam = fHullStrength * fFade * plMath::SmoothStep(fSpeed, s_fFoamSpeeds[0], s_fFoamSpeeds[1]);
  out_event.PositionWidthTime = plVec4(vPosition.x, vPosition.y, fWidth, fTime);
  out_event.AmplitudeContact = plVec4(fAmplitude, fRadius, fFreshness * fFreshness * (3.0f - 2.0f * fFreshness), fFoam);
}

float plWaterBowWake::GetReach(const plWaterGpuBowWake& event)
{
  const Table& table = GetTable();
  const plUInt32 uiRow = plMath::Min(static_cast<plUInt32>(event.PositionWidthTime.w * (s_uiTimes - 1)), s_uiTimes - 2);
  const float fReach = plMath::Max(table.m_fReach[uiRow], table.m_fReach[uiRow + 1]) * event.PositionWidthTime.z;
  // The contact spot is 1.5 radii wide.
  return plMath::Max(fReach, 1.5f * event.AmplitudeContact.y);
}

plVec3 plWaterBowWake::Evaluate(const plWaterGpuBowWake& event, const plVec2& vPosition)
{
  const plVec2 vDelta = vPosition - event.PositionWidthTime.GetAsVec2();
  const float fDistance = vDelta.GetLength();
  const float fWidth = event.PositionWidthTime.z;
  const float fRadius = fDistance / (fWidth * s_fRange);
  if (fRadius >= 1.0f)
    return plVec3::MakeZero();

  const float fColumn = fRadius * (s_uiRadii - 1);
  const float fRow = event.PositionWidthTime.w * (s_uiTimes - 1);
  const plUInt32 uiColumn = plMath::Min(static_cast<plUInt32>(fColumn), s_uiRadii - 2);
  const plUInt32 uiRow = plMath::Min(static_cast<plUInt32>(fRow), s_uiTimes - 2);
  const Table& table = GetTable();
  const plVec2 vNear = plMath::Lerp(table.m_Entries[uiRow][uiColumn], table.m_Entries[uiRow][uiColumn + 1], fColumn - uiColumn);
  const plVec2 vFar = plMath::Lerp(table.m_Entries[uiRow + 1][uiColumn], table.m_Entries[uiRow + 1][uiColumn + 1], fColumn - uiColumn);
  const plVec2 vEntry = plMath::Lerp(vNear, vFar, fRow - uiRow) * event.AmplitudeContact.x;

  const plVec2 vGradient = fDistance > 1e-4f ? vDelta * (vEntry.y / (fWidth * fDistance)) : plVec2::MakeZero();
  return plVec3(vEntry.x, vGradient.x, vGradient.y);
}

void plWaterBowWake::BuildTiles(plArrayPtr<const plWaterGpuBowWake> events, const plVec2& vAnchor, plDynamicArray<plUInt32>& out_tiles)
{
  constexpr plUInt32 uiTiles = WATER_INTERACTION_TILE_COUNT;
  constexpr float fTileSize = s_fWindowSize / uiTiles;

  // The atlas repeats every window size. Tiles are the atlas's own, and each stands for its copy nearest to the anchor.
  // A tile on the far edge has two such copies, so its centre may be half a tile outside of the window.
  float fCentersX[uiTiles];
  float fCentersY[uiTiles];
  for (plUInt32 i = 0; i < uiTiles; ++i)
  {
    const float fCenter = (i + 0.5f) * fTileSize - 0.5f * s_fWindowSize;
    fCentersX[i] = fCenter + s_fWindowSize * plMath::Floor((vAnchor.x - fCenter) / s_fWindowSize + 0.5f);
    fCentersY[i] = fCenter + s_fWindowSize * plMath::Floor((vAnchor.y - fCenter) / s_fWindowSize + 0.5f);
  }

  auto GetGap = [&](float fEvent, float fCenter, float fAnchor)
  {
    float fGap = plMath::Abs(fEvent - fCenter) - 0.5f * fTileSize;
    // The other copy of a tile on the edge.
    if (plMath::Abs(fCenter - fAnchor) > 0.5f * (s_fWindowSize - fTileSize))
    {
      const float fOther = fCenter > fAnchor ? fCenter - s_fWindowSize : fCenter + s_fWindowSize;
      fGap = plMath::Min(fGap, plMath::Abs(fEvent - fOther) - 0.5f * fTileSize);
    }
    return plMath::Max(fGap, 0.0f);
  };

  constexpr plUInt32 uiCapacity = WATER_BOW_WAKE_EVENTS_PER_TILE;
  plUInt32 uiCounts[uiTiles * uiTiles] = {};
  plDynamicArray<plUInt16> lists;
  lists.SetCountUninitialized(uiTiles * uiTiles * uiCapacity);
  for (plUInt32 uiEvent = events.GetCount(); uiEvent-- > 0;)
  {
    const plWaterGpuBowWake& event = events[uiEvent];
    if (event.AmplitudeContact.x == 0.0f)
      continue;

    const float fReach = GetReach(event);
    for (plUInt32 y = 0; y < uiTiles; ++y)
    {
      const float fGapY = GetGap(event.PositionWidthTime.y, fCentersY[y], vAnchor.y);
      if (fGapY > fReach)
        continue;

      for (plUInt32 x = 0; x < uiTiles; ++x)
      {
        const float fGapX = GetGap(event.PositionWidthTime.x, fCentersX[x], vAnchor.x);
        const plUInt32 uiTile = y * uiTiles + x;
        if (fGapX * fGapX + fGapY * fGapY <= fReach * fReach && uiCounts[uiTile] < uiCapacity)
          lists[uiTile * uiCapacity + uiCounts[uiTile]++] = static_cast<plUInt16>(uiEvent);
      }
    }
  }

  out_tiles.SetCountUninitialized(uiTiles * uiTiles);
  for (plUInt32 i = 0; i < uiTiles * uiTiles; ++i)
  {
    out_tiles[i] = out_tiles.GetCount() * 64u + uiCounts[i];
    for (plUInt32 j = 0; j < uiCounts[i]; ++j)
      out_tiles.PushBack(lists[i * uiCapacity + j]);
  }
}

PL_STATICLINK_FILE(WaterPlugin, WaterPlugin_Rendering_Implementation_WaterBowWake);
