#pragma once

#include <EditorPluginWater/EditorPluginWaterDLL.h>

#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Math/Vec2.h>
#include <WaterPlugin/Resources/WaterProfileResource.h>

class plDocument;
struct plPropertyMetaStateEvent;

/// \brief Preview quality tier caps, mirrored by the preview view context and the performance estimate.
struct plWaterPreviewQualityTier
{
  const char* m_szName;
  plUInt32 m_uiMaxCascades;
  plUInt32 m_uiResolution;
  const char* m_szSimMode;
};

/// \brief Editor-side helpers shared between the Water Profile window, the property meta state handler,
/// and the diagnostics widgets.
class plWaterProfileUiServices
{
public:
  static constexpr plUInt32 QualityTierCount = 4;
  static const plWaterPreviewQualityTier s_QualityTiers[QualityTierCount];

  /// Spectrum allocations including all reserved layers, workspace and mip chains.
  static plUInt64 GetSpectrumMemoryBytes(plUInt32 uiTier, plUInt32 uiAuthoredCascades);

  /// \name Preview body type registry
  /// The preview body type is window state, not asset data. The meta state handler reads it from here to dim
  /// properties the current body type ignores.
  ///@{
  static void SetPreviewBodyType(const plDocument* pDocument, plInt32 iBodyType);
  static plInt32 GetPreviewBodyType(const plDocument* pDocument);
  static void ClearPreviewBodyType(const plDocument* pDocument);
  ///@}

  /// Dims descriptor properties that the currently previewed body type ignores (e.g. Finite Mesh for oceans).
  static void PropertyMetaStateEventHandler(plPropertyMetaStateEvent& e);

  /// Nonempty runtime wavelength bands in descending order of wavelength.
  static void GetCascadeBands(const plWaterProfileResourceDescriptor& profile, plInt32 iBodyMode, plUInt32 uiTier, plDynamicArray<plVec2>& out_bands);

  /// The exact wavelengths of the deterministic CPU waves; mirrors plWaterWorldModule::EvaluateWaves.
  static void GetCpuWavelengths(const plWaterProfileResourceDescriptor& profile, plDynamicArray<float>& out_wavelengths);
};
