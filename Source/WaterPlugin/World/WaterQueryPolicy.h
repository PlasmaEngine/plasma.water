#pragma once

#include <GameEngine/Interfaces/WaterWorldModule.h>

namespace plWaterQueryPolicy
{
  /// Rank only the highest-priority candidates. Compare against the true maximum, never against
  /// a previous winner that may already have been two centimetres below that maximum.
  inline plUInt32 SelectSurface(plArrayPtr<const plWaterSurfaceResult> candidates)
  {
    if (candidates.IsEmpty())
      return plInvalidIndex;

    float fHighest = candidates[0].m_vSurfacePosition.z;
    for (const auto& candidate : candidates)
      fHighest = plMath::Max(fHighest, candidate.m_vSurfacePosition.z);

    plUInt32 best = plInvalidIndex;
    for (plUInt32 i = 0; i < candidates.GetCount(); ++i)
    {
      const auto& candidate = candidates[i];
      if (fHighest - candidate.m_vSurfacePosition.z > 0.02f)
        continue;
      if (best == plInvalidIndex || candidate.m_uiNetworkId < candidates[best].m_uiNetworkId ||
          (candidate.m_uiNetworkId == candidates[best].m_uiNetworkId && candidate.m_vSurfacePosition.z > candidates[best].m_vSurfacePosition.z))
        best = i;
    }
    return best;
  }

  inline bool AcceptsDepth(const plWaterSurfaceQuery& query, float fDepth, bool bContained)
  {
#if defined(PL_WATER_QUERY_SUPPORTS_IMMERSION)
    return query.AcceptsDepth(fDepth, bContained);
#else
    PL_IGNORE_UNUSED(bContained);
    return plMath::IsFinite(fDepth) && plMath::Abs(fDepth) <= query.m_fMaxVerticalDistance;
#endif
  }

  inline bool SetDepth(const plWaterSurfaceQuery& query, float fColumnDepth, bool bUnbounded, plWaterSurfaceResult& result)
  {
    const float fDepth = result.m_vSurfacePosition.z - query.m_vPosition.z;
    const bool bContained = fDepth >= 0.0f && (bUnbounded || fDepth <= fColumnDepth);
    if (!AcceptsDepth(query, fDepth, bContained))
      return false;
    result.m_fDepth = fDepth;
    result.m_bContained = bContained;
    result.m_fSubmersion = plMath::Saturate(fDepth / plMath::Max(fColumnDepth, 0.01f));
    return true;
  }

  /// A local profile blend wins over a distant current plume. Prefer the closest relative centre or
  /// the strongest plume, then the other participant's authored ID. Distinct IDs break ties independently of slot order.
  struct JunctionRank
  {
    bool m_bPlumeOnly = false;
    float m_fScore = 0.0f;
    plUInt64 m_uiOtherId = 0;

    bool Beats(const JunctionRank& other) const
    {
      if (m_bPlumeOnly != other.m_bPlumeOnly)
        return !m_bPlumeOnly;
      if (m_fScore != other.m_fScore)
        return m_fScore < other.m_fScore;
      return m_uiOtherId < other.m_uiOtherId;
    }
  };
} // namespace plWaterQueryPolicy
