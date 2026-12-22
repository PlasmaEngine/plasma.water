#include <EditorPluginWater/EditorPluginWaterPCH.h>

#include <EditorPluginWater/WaterProfileAsset/WaterProfileUiServices.h>

#include <GuiFoundation/PropertyGrid/PropertyMetaState.h>
#include <ToolsFoundation/Document/Document.h>
#include <ToolsFoundation/Object/DocumentObjectBase.h>
#include <ToolsFoundation/Object/DocumentObjectManager.h>
#include <WaterPlugin/Rendering/WaterSpectrum.h>

// Matches the tier configuration applied by plWaterProfileViewContext::SetQuality and the runtime quality settings.
const plWaterPreviewQualityTier plWaterProfileUiServices::s_QualityTiers[plWaterProfileUiServices::QualityTierCount] = {
  {"Low", 0, 0, "Analytic only"},
  {"Balanced", 2, 128, "FFT full-rate"},
  {"High", 3, 128, "FFT full-rate"},
  {"Ultra", 4, 256, "FFT full-rate"},
};

namespace
{
  // Preview body type per open document. Pure UI-thread state, cleared when the window closes.
  static plMap<const plDocument*, plInt32> s_PreviewBodyTypes;

  // Mirrors the wave hash in WaterWorldModule.cpp so the spectrum chart shows the ACTUAL CPU wavelengths.
  plUInt32 HashWaterValue(plUInt32 uiValue)
  {
    uiValue ^= uiValue >> 16;
    uiValue *= 0x7feb352du;
    uiValue ^= uiValue >> 15;
    uiValue *= 0x846ca68bu;
    uiValue ^= uiValue >> 16;
    return uiValue;
  }

  float HashToUnitFloat(plUInt32 uiValue)
  {
    return static_cast<float>(HashWaterValue(uiValue) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
  }
} // namespace

plUInt64 plWaterProfileUiServices::GetSpectrumMemoryBytes(plUInt32 uiTier, plUInt32 uiAuthoredCascades)
{
  uiTier = plMath::Min(uiTier, QualityTierCount - 1);
  const plWaterPreviewQualityTier& tier = s_QualityTiers[uiTier];
  // The simulation reserves four slots at the tier cap even when some layers are idle.
  PL_IGNORE_UNUSED(uiAuthoredCascades);
  plUInt64 uiBytes = 68ull * tier.m_uiResolution * tier.m_uiResolution; // four RGBA32F work textures and R32F foam
  for (plUInt32 size = tier.m_uiResolution; size > 0; size >>= 1)
    uiBytes += 16ull * size * size; // two mipmapped RGBA16F outputs
  return uiBytes * 4 * tier.m_uiMaxCascades;
}

void plWaterProfileUiServices::SetPreviewBodyType(const plDocument* pDocument, plInt32 iBodyType)
{
  s_PreviewBodyTypes[pDocument] = plMath::Clamp(iBodyType, 0, 2);
}

plInt32 plWaterProfileUiServices::GetPreviewBodyType(const plDocument* pDocument)
{
  plInt32 iBodyType = 0;
  s_PreviewBodyTypes.TryGetValue(pDocument, iBodyType);
  return iBodyType;
}

void plWaterProfileUiServices::ClearPreviewBodyType(const plDocument* pDocument)
{
  s_PreviewBodyTypes.Remove(pDocument);
}

void plWaterProfileUiServices::PropertyMetaStateEventHandler(plPropertyMetaStateEvent& e)
{
  if (e.m_pObject == nullptr || !e.m_pObject->GetType()->GetTypeName().IsEqual("plWaterProfileResourceDescriptor"))
    return;

  const plDocument* pDocument = e.m_pObject->GetDocumentObjectManager()->GetDocument();
  const plInt32 iBodyType = GetPreviewBodyType(pDocument);

  auto& states = *e.m_pPropertyStates;
  auto Dim = [&states](const char* szProperty)
  { states[szProperty].m_Visibility = plPropertyUiState::Disabled; };

  switch (iBodyType)
  {
    case 0: // Ocean: no finite-body mesh, no flow field, no lake spectrum toggle.
      Dim("FiniteMeshCellSize");
      Dim("MaxRiverCrossSubdivisions");
      Dim("ShoreWaveFadeDistance");
      Dim("RiverCurvatureRefinement");
      Dim("FlowScale");
      Dim("EnableLakeSpectrum");
      break;

    case 1: // River ribbons never request a spectral layer.
      Dim("GpuCascadeCount");
      Dim("SmallestGpuWavelength");
      Dim("SpectrumMode");
      Dim("EnableLakeSpectrum");
      break;

    case 2: // Lake: closed body, no flow advection, no river-specific tessellation.
      Dim("FlowScale");
      Dim("MaxRiverCrossSubdivisions");
      Dim("RiverCurvatureRefinement");
      break;

    default:
      break;
  }
}

void plWaterProfileUiServices::GetCascadeBands(const plWaterProfileResourceDescriptor& profile, plInt32 iBodyMode, plUInt32 uiTier, plDynamicArray<plVec2>& out_bands)
{
  out_bands.Clear();
  if (iBodyMode == 1 || (iBodyMode == 2 && !profile.m_bEnableLakeSpectrum) || (profile.m_bMatchGameplayWaves && profile.m_uiCpuWaveCount == 1))
    return;
  const auto& tier = s_QualityTiers[plMath::Min(uiTier, QualityTierCount - 1)];
  const plUInt32 uiCascades = plMath::Min<plUInt32>(profile.m_uiGpuCascadeCount, tier.m_uiMaxCascades);
  for (plUInt32 i = uiCascades; i > 0; --i)
  {
    const plVec2 band = plWaterSpectrum::GetCascadeBand(profile, tier.m_uiResolution, i - 1, uiCascades);
    if (!band.IsZero())
      out_bands.PushBack(band);
  }
}

void plWaterProfileUiServices::GetCpuWavelengths(const plWaterProfileResourceDescriptor& profile, plDynamicArray<float>& out_wavelengths)
{
  out_wavelengths.Clear();

  const plUInt32 uiWaveCount = plMath::Clamp<plUInt32>(profile.m_uiCpuWaveCount, 1, 16);
  for (plUInt32 i = 0; i < uiWaveCount; ++i)
  {
    const float fWaveLengthScale = plMath::Lerp(0.45f, 1.8f, HashToUnitFloat(profile.m_uiWaveSeed + i * 31u + 7u));
    out_wavelengths.PushBack(plMath::Max(profile.m_fBaseWavelength * fWaveLengthScale, 0.1f));
  }
}
