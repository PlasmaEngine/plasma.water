#include <WaterPlugin/WaterPluginPCH.h>

#include <RendererCore/Pipeline/SortingFunctions.h>
#include <WaterPlugin/Rendering/WaterRenderData.h>
#include <WaterPlugin/World/WaterWorldModule.h>

// clang-format off
PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plWaterRenderData, 1, plRTTIDefaultAllocator<plWaterRenderData>)
PL_END_DYNAMIC_REFLECTED_TYPE;
// clang-format on

plUInt64 plWaterRenderData::GetSortingKey(const plRenderData* pRenderData, const plCamera& camera)
{
  const plUInt64 uiBackToFront = plRenderSortingFunctions::BackToFrontThenByRenderData(pRenderData, camera);
  const plUInt64 uiLayer = static_cast<const plWaterRenderData*>(pRenderData)->m_uiSortLayer & 0x3u;
  return (uiBackToFront >> 2) | (uiLayer << 62);
}

void plWaterRenderData::SetRiverSections(plArrayPtr<const plWaterOceanRiverSection> sections, const plVec2& vPatchMin, const plVec2& vPatchMax, const plVec2& vCamera)
{
  m_uiRiverSectionCount = 0;
  m_uiRiverSectionMask = 0;
  m_vRiverSectionBounds.SetZero();

  struct Stretch
  {
    PL_DECLARE_POD_TYPE();

    plUInt32 m_uiSection;
    float m_fDistance;
    bool operator<(const Stretch& other) const { return m_fDistance < other.m_fDistance; }
  };
  plHybridArray<Stretch, 64> stretches;
  for (plUInt32 i = 0; i + 1 < sections.GetCount(); ++i)
  {
    if (sections[i].m_bLast)
      continue;
    const plVec2 vMin = sections[i].m_vLeft.CompMin(sections[i].m_vRight).CompMin(sections[i + 1].m_vLeft.CompMin(sections[i + 1].m_vRight));
    const plVec2 vMax = sections[i].m_vLeft.CompMax(sections[i].m_vRight).CompMax(sections[i + 1].m_vLeft.CompMax(sections[i + 1].m_vRight));
    if (vMin.x > vPatchMax.x || vMin.y > vPatchMax.y || vMax.x < vPatchMin.x || vMax.y < vPatchMin.y)
      continue;
    const plVec2 vNearest(plMath::Clamp(vCamera.x, vMin.x, vMax.x), plMath::Clamp(vCamera.y, vMin.y, vMax.y));
    stretches.PushBack({i, (vNearest - vCamera).GetLengthSquared()});
  }
  if (stretches.IsEmpty())
    return;
  if (stretches.GetCount() >= MaxRiverSections)
    stretches.Sort();

  // Neighbours share a section, so a stretch takes two, one or none more.
  plHybridArray<plUInt32, MaxRiverSections> taken;
  plUInt32 uiUsed = 0;
  for (const Stretch& stretch : stretches)
  {
    const plUInt32 uiNew = 2u - (taken.Contains(stretch.m_uiSection - 1) ? 1u : 0u) - (taken.Contains(stretch.m_uiSection + 1) ? 1u : 0u);
    if (uiUsed + uiNew > MaxRiverSections)
      break;
    uiUsed += uiNew;
    taken.PushBack(stretch.m_uiSection);
  }
  taken.Sort();

  plVec2 vBoundsMin(plMath::HighValue<float>());
  plVec2 vBoundsMax(-plMath::HighValue<float>());
  auto add = [&](const plWaterOceanRiverSection& section)
  {
    m_RiverSections[m_uiRiverSectionCount++].Set(section.m_vLeft.x, section.m_vLeft.y, section.m_vRight.x, section.m_vRight.y);
    vBoundsMin = vBoundsMin.CompMin(section.m_vLeft.CompMin(section.m_vRight));
    vBoundsMax = vBoundsMax.CompMax(section.m_vLeft.CompMax(section.m_vRight));
  };
  for (plUInt32 i = 0; i < taken.GetCount(); ++i)
  {
    if (i == 0 || taken[i - 1] + 1 != taken[i])
      add(sections[taken[i]]);
    m_uiRiverSectionMask |= 1u << (m_uiRiverSectionCount - 1);
    add(sections[taken[i] + 1]);
  }
  m_vRiverSectionBounds.Set(vBoundsMin.x, vBoundsMin.y, vBoundsMax.x, vBoundsMax.y);
}

plRenderData::Category plWaterRenderData::WaterSurface =
  plRenderData::RegisterCategory("WaterSurface", &plWaterRenderData::GetSortingKey);

PL_STATICLINK_FILE(WaterPlugin, WaterPlugin_Rendering_Implementation_WaterRenderData);
