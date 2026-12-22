#include <WaterPlugin/WaterPluginPCH.h>

#include <Foundation/SimdMath/SimdMat4f.h>
#include <Foundation/SimdMath/SimdVec4f.h>
#include <WaterPlugin/Rendering/WaterSpectrum.h>
#include <WaterPlugin/World/WaterWindWaves.h>

namespace
{
  constexpr plUInt32 N = plWaterWindWaves::Resolution;
  constexpr plUInt32 s_uiStages = 7;
  static_assert((1u << s_uiStages) == N);

  /// Sine and cosine of a phase given in steps, as the product of a coarse and a fine rotation.
  struct WaterWaveTables
  {
    static constexpr plUInt32 Half = 1024;
    static_assert(Half * Half == plWaterSpectrum::s_uiPhasePeriod);

    WaterWaveTables()
    {
      constexpr double fTurn = 2.0 * 3.14159265358979323846;
      for (plUInt32 i = 0; i < Half; ++i)
      {
        const double fCoarse = fTurn * i / Half;
        const double fFine = fCoarse / Half;
        m_Coarse[i] = plVec2(static_cast<float>(cos(fCoarse)), static_cast<float>(sin(fCoarse)));
        m_Fine[i] = plVec2(static_cast<float>(cos(fFine)), static_cast<float>(sin(fFine)));
      }
      for (plUInt32 i = 0; i < N / 2; ++i)
        m_Twiddles[i] = plVec2(static_cast<float>(cos(fTurn * i / N)), static_cast<float>(sin(fTurn * i / N)));
      for (plUInt32 i = 0; i < N; ++i)
      {
        m_uiReversed[i] = 0;
        for (plUInt32 uiBit = 0; uiBit < s_uiStages; ++uiBit)
          m_uiReversed[i] |= static_cast<plUInt8>(((i >> uiBit) & 1u) << (s_uiStages - 1 - uiBit));
      }
    }

    plVec2 GetRotation(plUInt32 uiSteps) const
    {
      const plVec2 a = m_Coarse[(uiSteps / Half) % Half];
      const plVec2 b = m_Fine[uiSteps % Half];
      return plVec2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
    }

    plVec2 m_Coarse[Half];
    plVec2 m_Fine[Half];
    plVec2 m_Twiddles[N / 2];
    plUInt8 m_uiReversed[N];
  };

  const WaterWaveTables& GetWaterWaveTables()
  {
    static const WaterWaveTables s_Tables;
    return s_Tables;
  }

  /// Four inverse transforms at once, in place. The input is in bit-reversed order.
  void TransformFourLines(plSimdVec4f* pRe, plSimdVec4f* pIm, const WaterWaveTables& tables)
  {
    for (plUInt32 i = 0; i < N; i += 2)
    {
      const plSimdVec4f re = pRe[i + 1];
      const plSimdVec4f im = pIm[i + 1];
      pRe[i + 1] = pRe[i] - re;
      pIm[i + 1] = pIm[i] - im;
      pRe[i] += re;
      pIm[i] += im;
    }

    for (plUInt32 uiHalf = 2; uiHalf < N; uiHalf *= 2)
    {
      const plUInt32 uiStep = N / (2 * uiHalf);
      for (plUInt32 j = 0; j < uiHalf; ++j)
      {
        const plSimdVec4f c(tables.m_Twiddles[j * uiStep].x);
        const plSimdVec4f s(tables.m_Twiddles[j * uiStep].y);
        for (plUInt32 i = j; i < N; i += 2 * uiHalf)
        {
          const plSimdVec4f oddRe = pRe[i + uiHalf];
          const plSimdVec4f oddIm = pIm[i + uiHalf];
          const plSimdVec4f re = oddRe.CompMul(c) - oddIm.CompMul(s);
          const plSimdVec4f im = oddRe.CompMul(s) + oddIm.CompMul(c);
          pRe[i + uiHalf] = pRe[i] - re;
          pIm[i + uiHalf] = pIm[i] - im;
          pRe[i] += re;
          pIm[i] += im;
        }
      }
    }
  }
} // namespace

plUInt64 plWaterWindWaves::ComputeKey(const plWaterProfileResourceDescriptor& profile)
{
  if (!profile.m_bMatchGameplayWaves || profile.m_uiGpuCascadeCount == 0 || profile.m_fWaveAmplitude <= 0.0f || profile.m_uiCpuWaveCount <= 1)
    return 0;

  const float values[] = {profile.m_vWindDirection.x, profile.m_vWindDirection.y, profile.m_fWaveAmplitude, profile.m_fBaseWavelength,
    profile.m_fWaveSteepness, profile.m_fSmallestGpuWavelength, static_cast<float>(profile.m_uiGpuCascadeCount),
    static_cast<float>(profile.m_uiCpuWaveCount), static_cast<float>(profile.m_SpectrumMode.GetValue())};
  return plMath::Max<plUInt64>(plHashingUtils::xxHash64(values, sizeof(values), profile.m_uiWaveSeed), 1);
}

plWaterWindWaves::plWaterWindWaves(const plWaterProfileResourceDescriptor& profile)
  : m_uiKey(ComputeKey(profile))
{
  if (m_uiKey == 0)
    return;

  const plUInt32 uiCount = plMath::Min<plUInt32>(profile.m_uiGpuCascadeCount, plWaterSpectrum::s_uiMaxCascades);
  const float fScale = plWaterSpectrum::ComputeAmplitudeScale(profile, 0, uiCount);

  m_Cascades.SetCount(plMath::Min(uiCount, MaxCascades));
  for (plUInt32 i = 0; i < m_Cascades.GetCount(); ++i)
    BuildCascade(profile, fScale, uiCount - 1 - i, uiCount, m_Cascades[i]);

  const double fAll = plWaterSpectrum::ComputeUnscaledVariance(profile, plWaterSpectrum::s_uiReferenceResolution, uiCount);
  const double fHeld = plWaterSpectrum::ComputeUnscaledVariance(profile, Resolution, m_Cascades.GetCount());
  m_fResidualDeviation = fScale * static_cast<float>(plMath::Sqrt(plMath::Max(fAll - fHeld, 0.0)));
}

void plWaterWindWaves::BuildCascade(const plWaterProfileResourceDescriptor& profile, float fAmplitudeScale, plUInt32 uiCascade, plUInt32 uiCascadeCount, Cascade& out_cascade)
{
  constexpr plInt32 iEnd = s_uiSpectrumRows / 2;
  constexpr plUInt32 uiStride = iEnd + 1;

  const float fLength = plWaterSpectrum::GetCascadeLength(plMath::Max(profile.m_fBaseWavelength, 0.05f), uiCascade, uiCascadeCount);
  // As in WaterSpectrumAssemble.plShader.
  const float fChoppiness = plMath::Saturate(profile.m_fWaveSteepness) * 1.6f;
  out_cascade.m_fInverseLength = 1.0 / fLength;
  out_cascade.m_fTexelSize = fLength / N;

  plDynamicArray<plUInt32> steps;
  steps.SetCountUninitialized(uiStride * uiStride);
  plWaterSpectrum::ComputePhaseStepTable(plMath::Max(profile.m_fBaseWavelength, 0.05f), uiCascade, uiCascadeCount, uiStride, steps);

  const WaterWaveTables& tables = GetWaterWaveTables();
  for (plInt32 y = -iEnd + 1; y < iEnd; ++y)
  {
    for (plInt32 x = -iEnd + 1; x < iEnd; ++x)
    {
      const plVec2 h0 = plWaterSpectrum::ComputeInitialAmplitude(profile, fAmplitudeScale, N, uiCascade, uiCascadeCount, x, y);
      const plVec2 opposite = plWaterSpectrum::ComputeInitialAmplitude(profile, fAmplitudeScale, N, uiCascade, uiCascadeCount, -x, -y);
      if (h0.IsZero() && opposite.IsZero())
        continue;

      const float fIndex = plMath::Sqrt(static_cast<float>(x * x + y * y));
      // Moves the field to the texel centres, as in WaterSpectrumUpdate.plShader.
      const plVec2 centre = tables.GetRotation(static_cast<plUInt32>((x + y) * static_cast<plInt32>(plWaterSpectrum::s_uiPhasePeriod / (2 * N))) & (plWaterSpectrum::s_uiPhasePeriod - 1u));
      Mode& mode = out_cascade.m_Modes.ExpandAndGetRef();
      mode.m_fRe = h0.x * centre.x - h0.y * centre.y;
      mode.m_fIm = h0.x * centre.y + h0.y * centre.x;
      mode.m_fOppositeRe = opposite.x * centre.x + opposite.y * centre.y;
      mode.m_fOppositeIm = opposite.x * centre.y - opposite.y * centre.x;
      mode.m_fDirectionX = fChoppiness * static_cast<float>(x) / fIndex;
      mode.m_fDirectionY = fChoppiness * static_cast<float>(y) / fIndex;
      mode.m_fOmega = plMath::Sqrt(9.81f * fIndex * 6.2831853f / fLength);
      mode.m_uiSteps = steps[plMath::Abs(y) * uiStride + plMath::Abs(x)];

      // Rows are transformed four at a time, so four rows share a vector. Row 0 of the input is index -iEnd.
      const plUInt32 uiRow = static_cast<plUInt32>(y + iEnd);
      const plUInt32 uiColumn = tables.m_uiReversed[static_cast<plUInt32>(x) & (N - 1)];
      mode.m_uiTarget = ((uiRow / 4) * N + uiColumn) * 4 + uiRow % 4;
    }
  }
}

void plWaterWindWaves::Transform(const Cascade& cascade, plUInt64 uiTick, plDynamicArray<plVec4>& out_texels)
{
  constexpr plUInt32 uiRowGroups = s_uiSpectrumRows / 4;
  const WaterWaveTables& tables = GetWaterWaveTables();

  constexpr plUInt32 uiFieldSize = uiRowGroups * N;

  // Four real fields as two complex ones: height + i * displacement x, and displacement y + i * vertical velocity.
  m_Work.SetCountUninitialized(4 * uiFieldSize);
  plMemoryUtils::ZeroFill(reinterpret_cast<plUInt8*>(m_Work.GetData()), m_Work.GetCount() * sizeof(plSimdVec4f));
  plSimdVec4f* pWorkRe[2] = {m_Work.GetData(), m_Work.GetData() + uiFieldSize};
  plSimdVec4f* pWorkIm[2] = {m_Work.GetData() + 2 * uiFieldSize, m_Work.GetData() + 3 * uiFieldSize};

  float* pRe[2] = {reinterpret_cast<float*>(pWorkRe[0]), reinterpret_cast<float*>(pWorkRe[1])};
  float* pIm[2] = {reinterpret_cast<float*>(pWorkIm[0]), reinterpret_cast<float*>(pWorkIm[1])};
  for (const Mode& mode : cascade.m_Modes)
  {
    // h0(k) turns by -omega t and the conjugate of h0(-k) by +omega t.
    const plVec2 turn = tables.GetRotation((mode.m_uiSteps * static_cast<plUInt32>(uiTick)) & (plWaterSpectrum::s_uiPhasePeriod - 1u));
    const float fRe = mode.m_fRe * turn.x + mode.m_fIm * turn.y;
    const float fIm = mode.m_fIm * turn.x - mode.m_fRe * turn.y;
    const float fOppositeRe = mode.m_fOppositeRe * turn.x - mode.m_fOppositeIm * turn.y;
    const float fOppositeIm = mode.m_fOppositeIm * turn.x + mode.m_fOppositeRe * turn.y;

    const float fHeightRe = fRe + fOppositeRe;
    const float fHeightIm = fIm + fOppositeIm;
    // d/dt: -i omega for the first wave and +i omega for the second.
    const float fVelocityRe = mode.m_fOmega * (fIm - fOppositeIm);
    const float fVelocityIm = mode.m_fOmega * (fOppositeRe - fRe);

    // The displacement is i * height * direction.
    pRe[0][mode.m_uiTarget] = fHeightRe - fHeightRe * mode.m_fDirectionX;
    pIm[0][mode.m_uiTarget] = fHeightIm - fHeightIm * mode.m_fDirectionX;
    pRe[1][mode.m_uiTarget] = -fHeightIm * mode.m_fDirectionY - fVelocityIm;
    pIm[1][mode.m_uiTarget] = fHeightRe * mode.m_fDirectionY + fVelocityRe;
  }

  for (plUInt32 uiField = 0; uiField < 2; ++uiField)
  {
    for (plUInt32 uiGroup = 0; uiGroup < uiRowGroups; ++uiGroup)
      TransformFourLines(pWorkRe[uiField] + uiGroup * N, pWorkIm[uiField] + uiGroup * N, tables);
  }

  out_texels.SetCountUninitialized(N * N);
  for (plUInt32 x = 0; x < N; x += 4)
  {
    plSimdVec4f re[2][N];
    plSimdVec4f im[2][N];
    for (plUInt32 uiField = 0; uiField < 2; ++uiField)
    {
      for (plUInt32 y = 0; y < N; ++y)
      {
        re[uiField][y] = plSimdVec4f::MakeZero();
        im[uiField][y] = plSimdVec4f::MakeZero();
      }

      // From four rows per vector to four columns per vector.
      for (plUInt32 uiGroup = 0; uiGroup < uiRowGroups; ++uiGroup)
      {
        const plSimdVec4f* pSourceRe = pWorkRe[uiField] + uiGroup * N + x;
        const plSimdVec4f* pSourceIm = pWorkIm[uiField] + uiGroup * N + x;
        plSimdMat4f blockRe = plSimdMat4f::MakeFromColumns(pSourceRe[0], pSourceRe[1], pSourceRe[2], pSourceRe[3]);
        plSimdMat4f blockIm = plSimdMat4f::MakeFromColumns(pSourceIm[0], pSourceIm[1], pSourceIm[2], pSourceIm[3]);
        blockRe.Transpose();
        blockIm.Transpose();

        const plUInt32 uiFirstRow = (uiGroup * 4 + N - s_uiSpectrumRows / 2) & (N - 1);
        const plSimdVec4f rowsRe[4] = {blockRe.m_col0, blockRe.m_col1, blockRe.m_col2, blockRe.m_col3};
        const plSimdVec4f rowsIm[4] = {blockIm.m_col0, blockIm.m_col1, blockIm.m_col2, blockIm.m_col3};
        for (plUInt32 i = 0; i < 4; ++i)
        {
          const plUInt32 uiTarget = tables.m_uiReversed[uiFirstRow + i];
          re[uiField][uiTarget] = rowsRe[i];
          im[uiField][uiTarget] = rowsIm[i];
        }
      }
      TransformFourLines(re[uiField], im[uiField], tables);
    }

    for (plUInt32 y = 0; y < N; ++y)
    {
      plSimdMat4f texels = plSimdMat4f::MakeFromColumns(im[0][y], re[1][y], re[0][y], im[1][y]);
      texels.Transpose();
      float* pTarget = &out_texels[y * N + x].x;
      texels.m_col0.Store<4>(pTarget);
      texels.m_col1.Store<4>(pTarget + 4);
      texels.m_col2.Store<4>(pTarget + 8);
      texels.m_col3.Store<4>(pTarget + 12);
    }
  }
}

const plWaterWindWaves::Field& plWaterWindWaves::AcquireField(plUInt64 uiTick)
{
  ++m_uiUseCounter;

  Field* pOldest = &m_Fields[0];
  for (Field& field : m_Fields)
  {
    if (field.m_uiTick == uiTick)
    {
      field.m_uiLastUse = m_uiUseCounter;
      return field;
    }
    if (field.m_uiLastUse < pOldest->m_uiLastUse)
      pOldest = &field;
  }

  pOldest->m_uiTick = uiTick;
  pOldest->m_uiLastUse = m_uiUseCounter;
  for (plUInt32 i = 0; i < m_Cascades.GetCount(); ++i)
    Transform(m_Cascades[i], uiTick, pOldest->m_Texels[i]);
  ++m_uiTransformCount;
  return *pOldest;
}

plVec4 plWaterWindWaves::SampleField(const Field& field, plUInt32 uiCascade, const plVec2& vPosition) const
{
  // Texels hold the field at their centres, the first one half a texel in from the tile's edge.
  const double fTexelsPerMetre = m_Cascades[uiCascade].m_fInverseLength * N;
  const double u = vPosition.x * fTexelsPerMetre - 0.5;
  const double v = vPosition.y * fTexelsPerMetre - 0.5;
  const double fFloorU = plMath::Floor(u);
  const double fFloorV = plMath::Floor(v);

  const plUInt32 x0 = static_cast<plUInt32>(static_cast<plInt64>(fFloorU)) & (N - 1);
  const plUInt32 y0 = static_cast<plUInt32>(static_cast<plInt64>(fFloorV)) & (N - 1);
  const plUInt32 x1 = (x0 + 1) & (N - 1);
  const plUInt32 y1 = (y0 + 1) & (N - 1);
  const plSimdFloat fx(static_cast<float>(u - fFloorU));
  const plSimdFloat fy(static_cast<float>(v - fFloorV));

  auto Load = [&](plUInt32 x, plUInt32 y)
  {
    plSimdVec4f result;
    result.Load<4>(&field.m_Texels[uiCascade][y * N + x].x);
    return result;
  };

  const plSimdVec4f a = Load(x0, y0);
  const plSimdVec4f c = Load(x0, y1);
  const plSimdVec4f top = a + (Load(x1, y0) - a) * fx;
  const plSimdVec4f bottom = c + (Load(x1, y1) - c) * fx;

  plVec4 vResult;
  (top + (bottom - top) * fy).Store<4>(&vResult.x);
  return vResult;
}

plWaterWindWaves::Sample plWaterWindWaves::Evaluate(const plVec2& vStillPosition, plUInt64 uiTick)
{
  Sample result;
  if (m_Cascades.IsEmpty())
    return result;

  const Field& field = AcquireField(uiTick);
  for (plUInt32 i = 0; i < m_Cascades.GetCount(); ++i)
  {
    const plVec4 value = SampleField(field, i, vStillPosition);
    result.m_vDisplacement += value.GetAsVec3();
    result.m_fVerticalVelocity += value.w;

    const float fTexel = m_Cascades[i].m_fTexelSize;
    const float fInverse = 0.5f / fTexel;
    result.m_vGradient.x += (SampleField(field, i, vStillPosition + plVec2(fTexel, 0.0f)).z - SampleField(field, i, vStillPosition - plVec2(fTexel, 0.0f)).z) * fInverse;
    result.m_vGradient.y += (SampleField(field, i, vStillPosition + plVec2(0.0f, fTexel)).z - SampleField(field, i, vStillPosition - plVec2(0.0f, fTexel)).z) * fInverse;
  }
  return result;
}

plVec2 plWaterWindWaves::FindStillPosition(const plVec2& vPosition, float fAttenuation, plUInt64 uiTick)
{
  if (m_Cascades.IsEmpty())
    return vPosition;

  // Two steps leave an error well below the waves that the fields do not hold.
  constexpr plUInt32 uiSteps = 2;

  const Field& field = AcquireField(uiTick);
  plVec2 vStill = vPosition;
  for (plUInt32 uiStep = 0; uiStep < uiSteps; ++uiStep)
  {
    plVec2 vShift = plVec2::MakeZero();
    for (plUInt32 i = 0; i < m_Cascades.GetCount(); ++i)
      vShift += SampleField(field, i, vStill).GetAsVec2();
    vStill = vPosition - vShift * fAttenuation;
  }
  return vStill;
}

plUInt64 plWaterWindWaves::GetMemoryUsage() const
{
  plUInt64 uiBytes = sizeof(*this) + m_Work.GetHeapMemoryUsage();
  for (const Cascade& cascade : m_Cascades)
    uiBytes += cascade.m_Modes.GetHeapMemoryUsage();
  for (const Field& field : m_Fields)
  {
    for (const auto& texels : field.m_Texels)
      uiBytes += texels.GetHeapMemoryUsage();
  }
  return uiBytes;
}

PL_STATICLINK_FILE(WaterPlugin, WaterPlugin_World_Implementation_WaterWindWaves);
