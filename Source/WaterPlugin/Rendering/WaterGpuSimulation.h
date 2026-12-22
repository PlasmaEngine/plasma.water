#pragma once

#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Containers/StaticArray.h>
#include <Foundation/Time/Time.h>
#include <Foundation/Types/Delegate.h>
#include <GameEngine/Interfaces/WaterWorldModule.h>
#include <RendererCore/RenderGraph/Declarations.h>
#include <RendererCore/Shader/ConstantBufferStorage.h>
#include <RendererCore/Shader/ShaderResource.h>
#include <WaterPlugin/Rendering/WaterQuality.h>
#include <WaterPlugin/Resources/WaterProfileResource.h>
#include <WaterPlugin/WaterPluginDLL.h>

class plRenderGraph;
class plRenderPipeline;

/// \brief Owns bounded water simulation resources. A world module should own one instance and call AddRenderPasses once per frame.
///
/// The class deliberately has no global callbacks and therefore cannot outlive WaterPlugin on unload.
class PL_WATER_DLL plWaterGpuSimulation
{
public:
  static constexpr plUInt32 MaxSpectrumProfiles = 4;

  plWaterGpuSimulation();
  ~plWaterGpuSimulation();

  bool Initialize(const plWaterQualitySettings& quality);
  void Deinitialize();

  /// Equal spectra share a slot. A fifth distinct spectrum keeps the profile's deterministic base only.
  plUInt32 RegisterSpectrumProfile(const plWaterProfileResourceDescriptor& profile, plUInt32 uiPreferredSlot = plInvalidIndex);
  void ClearSpectrumProfiles();
  void UnregisterSpectrumProfile(plUInt32 uiSlot);

  void QueueInteractions(plArrayPtr<const plWaterInteraction> interactions);
  void AddRenderPasses(plRenderGraph& ref_graph, plRenderPipeline* pPipeline, plDelegate<void()> profileRefreshCallback = {});

  /// Per profile slot and cascade: where the waves move a point of the still surface to (xyz) and how far the
  /// surface is folded there (w). With mips.
  plGALTextureHandle GetSpectrumDisplacement() const;
  /// Per profile slot and cascade: the height gradient (xy), its squared length (z) and the Jacobian (w). With mips.
  plGALTextureHandle GetSpectrumSlope() const { return m_hSpectrumSlope; }
  plGALTextureHandle GetInteractionAtlas() const;
  bool HasValidSpectrum() const { return m_bSpectrumValid; }
  bool HasInteractionData() const { return m_bInteractionAtlasContainsData; }
  bool GetActiveInteractionBounds(plVec4& out_bounds) const
  {
    out_bounds = m_vActiveInteractionBounds;
    return m_bActiveInteractionBoundsValid;
  }
  plUInt32 GetDroppedInteractionCount() const { return m_uiDroppedInteractions; }

private:
  void DestroyResources();

  plWaterQualitySettings m_Quality;
  plShaderResourceHandle m_hSpectrumShader;
  plShaderResourceHandle m_hSpectrumFftShader;
  plShaderResourceHandle m_hSpectrumAssembleShader;
  plShaderResourceHandle m_hInteractionShader;
  plConstantBufferStorageHandle m_hConstants; ///< Spectrum pass constants.
  plGALTextureHandle m_hSpectrum;
  plGALTextureHandle m_hSpectrumSlope;
  /// What is left of the foam that breaking waves made in earlier frames, per cascade.
  plGALTextureHandle m_hSpectrumFoam;
  float m_fFoamBank = 0.0f; ///< Zero for in-place decay. +/-1 select disjoint halves of the High drift texture.
  plTime m_LastFoamTime;
  bool m_bFoamHistoryValid = false;
  plUuid m_SimulationEpoch;
  plUInt64 m_uiHistoryKeys[MaxSpectrumProfiles] = {};
  plUInt64 m_uiPendingKeys[MaxSpectrumProfiles] = {};
  /// The wave field in the frequency domain, and the scratch pair for the first half of its transform.
  plGALTextureHandle m_hSpectrumFrequency[2];
  plGALTextureHandle m_hSpectrumScratch[2];
  plGALTextureHandle m_hInteraction;
  plGALBufferHandle m_hProfileBuffer;
  plGALBufferHandle m_hPhaseStepBuffer; ///< Phase steps per tick of every matched wave (plWaterSpectrum::ComputePhaseStepTable).
  plGALBufferHandle m_hInteractionBuffer;
  plGALBufferHandle m_hInteractionTileBuffer;
  /// Bow wakes. Invalid on tiers without them.
  plGALTextureHandle m_hBowWakeKernel;
  plGALBufferHandle m_hBowWakeBuffer;
  plGALBufferHandle m_hBowWakeTileBuffer;

  struct ProfileSlot
  {
    plWaterProfileResourceDescriptor m_Profile;
    bool m_bInUse = false;
  };
  /// The amplitude scale of a slot's spectrum, and what it was computed for. Adding the spectrum up takes about a
  /// millisecond, so it is done when a profile changes and not every frame.
  struct ScaleCache
  {
    plUInt64 m_uiKey = 0;
    float m_fScale = 0.0f;
  };
  ScaleCache m_ScaleCache[MaxSpectrumProfiles];
  float GetAmplitudeScale(plUInt32 uiSlot);

  plUInt32 GetPhaseStepStride() const { return m_Quality.m_uiSpectrumResolution / 4u + 1u; }
  /// Uploads the phase steps of the slots whose waves changed since the last call.
  void UploadPhaseSteps(const plRenderGraphContext& ctx, plRenderGraphBufferHandle hPhaseStepBuffer);
  plUInt64 m_uiPhaseStepKeys[MaxSpectrumProfiles] = {};

  plStaticArray<ProfileSlot, MaxSpectrumProfiles> m_Profiles;

  /// An admitted interaction: one analytic expanding ring, alive until its lifetime expires. The atlas is a
  /// pure function of this list (redrawn every frame) - there is no integrated feedback state.
  struct LiveInteraction
  {
    plVec3 m_vPosition;
    plVec3 m_vDirection;
    float m_fRadius = 0.5f;
    float m_fStrength = 1.0f; ///< Raw event strength; gain cvars apply at upload so they stay live-tunable.
    plUInt32 m_uiType = 0;
    double m_fBirthSeconds = 0.0;
  };
  plDynamicArray<LiveInteraction> m_LiveInteractions;
  plDynamicArray<LiveInteraction> m_LiveBowWakes;

  bool CreateBowWakeResources();
  void DestroyBowWakeResources();
  bool HasBowWakes() const { return !m_hBowWakeTileBuffer.IsInvalidated(); }
  void AdmitInteraction(const plWaterInteraction& interaction);
  void ClearInteractions();
  void ExtendInteractionBounds(const plVec4& vBounds);
  void UploadBowWakes(const plRenderGraphContext& ctx, plRenderGraphBufferHandle hEvents, plRenderGraphBufferHandle hTiles);

  plTime m_TotalTime;
  plUInt64 m_uiSimulationTick = 0;
  plTime m_LastExecuteWorldTime;
  plTime m_LastDropLogTime;
  plVec2 m_vInteractionAnchor = plVec2::MakeZero();
  /// World XY min/max of the live crest/trough annuli, used to refine only procedural patches they touch.
  plVec4 m_vActiveInteractionBounds = plVec4::MakeZero();
  plUInt64 m_uiLastAppliedSequence = 0; ///< Re-delivery guard: highest event sequence already admitted.
  plUInt32 m_uiDroppedInteractions = 0;
  plUInt32 m_uiCurrentEventCount = 0;
  plUInt32 m_uiCurrentBowWakeCount = 0;
  bool m_bSpectrumValid = false;
  bool m_bInteractionAtlasContainsData = false;
  bool m_bActiveInteractionBoundsValid = false;
  bool m_bWarnedProfileOverflow = false;
  bool m_bHaveSimulationMode = false;
  bool m_bLastSimulationMode = false;
  bool m_bInitialized = false;
};
