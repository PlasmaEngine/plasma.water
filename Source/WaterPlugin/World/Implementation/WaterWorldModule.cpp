#include <WaterPlugin/WaterPluginPCH.h>

#include <Core/ResourceManager/ResourceManager.h>
#include <Core/ResourceManager/Implementation/ResourceLock.h>
#include <Core/World/World.h>
#include <Foundation/Configuration/CVar.h>
#include <Foundation/Containers/HashSet.h>
#include <Foundation/Containers/HashTable.h>
#include <Foundation/Containers/Map.h>
#include <Foundation/Threading/AtomicInteger.h>
#include <RendererCore/Debug/DebugRenderer.h>
#include <RendererCore/Meshes/MeshBufferResource.h>
#include <WaterPlugin/Components/OceanComponent.h>
#include <WaterPlugin/Rendering/WaterSpectrum.h>
#include <WaterPlugin/World/WaterQueryPolicy.h>
#include <WaterPlugin/World/WaterWorldModule.h>

#include <Shaders/Water/WaterProfileData.h>
#include <WaterPlugin/Utils/WaterNetworkMesher.h>

plCVarBool cvar_WaterDebugShowBodies("Water.Debug.ShowBodies", false, plCVarFlags::Default, "Shows authored water surface topology.");
plCVarBool cvar_WaterDebugShowLod("Water.Debug.ShowLod", false, plCVarFlags::Default, "Shows water patch and clipmap LOD information.");
plCVarBool cvar_WaterDebugShowFlow("Water.Debug.ShowFlow", false, plCVarFlags::Default, "Shows deterministic river flow vectors.");
plCVarBool cvar_WaterDebugShowJunctions("Water.Debug.ShowJunctions", false, plCVarFlags::Default, "Shows water attachment anchors and blend radii.");
plCVarBool cvar_WaterDebugShowInteractions("Water.Debug.ShowInteractions", false, plCVarFlags::Default, "Shows recent splash and wake events, faded by age.");
plCVarBool cvar_WaterDebugStitch("Water.Debug.Stitch", false, plCVarFlags::Default,
  "Shows how rivers, lakes and the ocean are stitched: mouth lines with their shared vertex counts, junctions that were left out, and the profile weights on the water itself.");
plCVarBool cvar_WaterQueryWindWaves("Water.Query.WindWaves", false, plCVarFlags::Default,
  "What new worlds start with: water queries, and with them buoyancy, also follow the longer waves of the drawn wind sea. For sessions where every client draws it (Balanced and up).");
plCVarBool cvar_WaterDebugShowUnderwaterVolumes("Water.Debug.ShowUnderwaterVolumes", false, plCVarFlags::Default, "Shows finite underwater proxy bounds.");

// clang-format off
PL_IMPLEMENT_WORLD_MODULE(plWaterWorldModule);

PL_BEGIN_DYNAMIC_REFLECTED_TYPE(plWaterWorldModule, 1, plRTTINoAllocator)
PL_END_DYNAMIC_REFLECTED_TYPE;
// clang-format on

namespace
{
  constexpr plUInt32 s_uiMaximumFiniteMeshVertices = 262144;
  constexpr plUInt32 s_uiMaximumFiniteWaterIndices = 3145728;

  bool ValidateFiniteWaterTopology(plArrayPtr<const plWaterGeometryVertex> vertices, plArrayPtr<const plUInt32> indices)
  {
    if (vertices.IsEmpty() || indices.IsEmpty() || vertices.GetCount() > s_uiMaximumFiniteMeshVertices ||
        indices.GetCount() > s_uiMaximumFiniteWaterIndices || indices.GetCount() % 3 != 0)
      return false;

    for (const plWaterGeometryVertex& vertex : vertices)
    {
      if (!vertex.m_vPosition.IsValid() || !vertex.m_vNormal.IsValid() || !vertex.m_vFlow.IsValid() || !vertex.m_vTexCoord.IsValid() ||
          !plMath::IsFinite(vertex.m_fDepth) || !plMath::IsFinite(vertex.m_fWaveAttenuation) || !plMath::IsFinite(vertex.m_fProfileBlend))
        return false;
    }

    for (plUInt32 index : indices)
    {
      if (index >= vertices.GetCount())
        return false;
    }
    return true;
  }

  plUInt32 HashWaterValue(plUInt32 value)
  {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
  }

  float HashToUnitFloat(plUInt32 value)
  {
    return static_cast<float>(HashWaterValue(value) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
  }

  plVec2 NormalizeOr(const plVec2& value, const plVec2& fallback)
  {
    const float fLengthSquared = value.GetLengthSquared();
    return fLengthSquared > plMath::SmallEpsilon<float>() ? value / plMath::Sqrt(fLengthSquared) : fallback;
  }

  float EvaluateJunctionFlowInfluence(const plWaterJunctionRenderSnapshot& junction, const plVec2& position)
  {
    if (!junction.m_bValid || junction.m_fFlowFieldLength <= 0.0f || junction.m_fFlowFieldHalfWidth <= 0.0f ||
        junction.m_fFlowFieldSpeed <= 0.0f)
      return 0.0f;

    const plVec2 inward = NormalizeOr(junction.m_vFlowFieldDirection, plVec2(1.0f, 0.0f));
    const plVec2 lateralAxis(-inward.y, inward.x);
    const plVec2 delta = position - junction.m_vFlowFieldOrigin;
    const float fNormalizedDistance = plMath::Saturate(delta.Dot(inward) / junction.m_fFlowFieldLength);
    const float fLeadingFade = plMath::SmoothStep(fNormalizedDistance, 0.0f, 0.12f);
    const float fTrailingFade = 1.0f - plMath::SmoothStep(fNormalizedDistance, 0.58f, 1.0f);
    const float fLocalHalfWidth = junction.m_fFlowFieldHalfWidth * plMath::Lerp(0.72f, 1.45f, fNormalizedDistance);
    const float fLateralDistance = plMath::Abs(delta.Dot(lateralAxis));
    const float fLateralFade = 1.0f - plMath::SmoothStep(fLateralDistance, fLocalHalfWidth * 0.55f, fLocalHalfWidth);
    return fLeadingFade * fTrailingFade * fLateralFade;
  }

  bool IsTypeEnabled(const plWaterSurfaceQuery& query, plWaterBodyType::Enum type)
  {
    switch (type)
    {
      case plWaterBodyType::Ocean:
        return query.m_BodyTypes.IsSet(plWaterBodyTypeFlags::Ocean);
      case plWaterBodyType::River:
        return query.m_BodyTypes.IsSet(plWaterBodyTypeFlags::River);
      case plWaterBodyType::Lake:
        return query.m_BodyTypes.IsSet(plWaterBodyTypeFlags::Lake);
    }

    return false;
  }

  plMeshBufferResourceHandle CreateFiniteWaterMesh(plArrayPtr<const plWaterGeometryVertex> vertices, plArrayPtr<const plUInt32> indices,
    plUInt64 uiNetworkId, plUInt32 uiRevision, const char* szSuffix)
  {
    if (!ValidateFiniteWaterTopology(vertices, indices))
      return {};

    plMeshBufferResourceDescriptor mesh;
    mesh.AddCommonStreams(true);
    mesh.AddStream(plMeshVertexStreamType::TexCoord1, true);
    mesh.AddStream(plMeshVertexStreamType::Color0);
    mesh.AllocateStreams(vertices.GetCount(), plGALPrimitiveTopology::Triangles, indices.GetCount() / 3);
    for (plUInt32 i = 0; i < vertices.GetCount(); ++i)
    {
      const plWaterGeometryVertex& source = vertices[i];
      plVec3 tangent = source.m_vFlow;
      tangent.NormalizeIfNotZero(plVec3::MakeAxisX()).IgnoreResult();
      mesh.SetPosition(i, source.m_vPosition);
      mesh.SetNormal(i, source.m_vNormal);
      mesh.SetTangent(i, tangent.GetAsVec4(1.0f));
      mesh.SetTexCoord0(i, source.m_vTexCoord);
      mesh.SetTexCoord1(i, plVec2(source.m_fWaveAttenuation, source.m_fDepth));
      // (weight of the second profile, first profile, second profile): see DecodeWaterProfilePair in WaterProfile.h.
      mesh.SetColor0(i, plColorLinearUB(plMath::ColorFloatToByte(plMath::Saturate(source.m_fProfileBlend)), source.m_uiProfileA, source.m_uiProfileB,
                          plMath::ColorFloatToByte(plMath::Saturate(source.m_fFrontBreakup))));
    }
    for (plUInt32 i = 0; i < indices.GetCount(); i += 3)
      mesh.SetTriangleIndices(i / 3, indices[i], indices[i + 1], indices[i + 2]);

    plStringBuilder resourceName;
    // Network ID and revision can recur in another world or after a slot is reused while old snapshots are alive.
    static plAtomicInteger64 s_iNextMesh = 0;
    resourceName.SetFormat("WaterFiniteMesh_{}_{}_{}_{}", uiNetworkId, uiRevision, szSuffix, s_iNextMesh.Increment());
    return plResourceManager::CreateResource<plMeshBufferResource>(resourceName, std::move(mesh), resourceName);
  }

} // namespace

plWaterWorldModule::plWaterWorldModule(plWorld* pWorld)
  : plWaterWorldModuleInterface(pWorld)
  , m_bWindWaveQueries(cvar_WaterQueryWindWaves)
{
}

plWaterWorldModule::~plWaterWorldModule() = default;

void plWaterWorldModule::Initialize()
{
  m_LastWallClockTime = plTime::Now();
  auto desc = PL_CREATE_MODULE_UPDATE_FUNCTION_DESC(plWaterWorldModule::Update, this);
  desc.m_Phase = plWorldUpdatePhase::PostTransform;
  desc.m_bOnlyUpdateWhenSimulating = false;
  desc.m_fPriority = 1000.0f;
  RegisterUpdateFunction(desc);
}

void plWaterWorldModule::Update(const plWorldModule::UpdateContext& context)
{
  PL_IGNORE_UNUSED(context);
  const plTime wallClockNow = plTime::Now();
  const double fDeltaSeconds = GetWorldSimulationEnabled()
                                 ? GetWorld()->GetClock().GetTimeDiff().GetSeconds()
                                 : (wallClockNow - m_LastWallClockTime).GetSeconds();
  m_LastWallClockTime = wallClockNow;
  {
    PL_LOCK(m_Mutex);
    m_fSimulationAccumulator += plMath::Clamp(fDeltaSeconds, 0.0, 0.25);
    plUInt32 uiCatchUpSteps = 0;
    while (m_fSimulationAccumulator >= s_fFixedStepSeconds && uiCatchUpSteps < 8)
    {
      m_fSimulationAccumulator -= s_fFixedStepSeconds;
      ++m_uiSimulationTick;
      ++uiCatchUpSteps;
    }
    if (m_fSimulationAccumulator >= s_fFixedStepSeconds)
      m_fSimulationAccumulator = s_fFixedStepSeconds;

    // Profile resources can be hot-reloaded without touching the component. Refresh immutable body snapshots when
    // their resource changes so editor previews and running worlds see profile edits immediately.
    plHybridArray<plUInt32, 8> reloaded;
    for (plUInt32 uiBody = 0; uiBody < m_Bodies.GetCount(); ++uiBody)
    {
      BodySlot& slot = m_Bodies[uiBody];
      if (!slot.m_bInUse || !slot.m_Data.m_Descriptor.m_hProfile.IsValid())
        continue;

      plResourceLock<plWaterProfileResource> profile(slot.m_Data.m_Descriptor.m_hProfile, plResourceAcquireMode::AllowLoadingFallback_NeverFail);
      if (!profile || profile->GetCurrentResourceChangeCounter() == slot.m_Data.m_uiProfileChangeCounter)
        continue;

      const plWaterBodyDescriptor descriptor = slot.m_Data.m_Descriptor;
      const plWaterBodyId bodyId = slot.m_Data.m_BodyId;
      PrepareBody(slot, descriptor);
      slot.m_Data.m_BodyId = bodyId;
      // PrepareBody blocks until the profile is loaded, so the counter it stored is the one just compared against.
      slot.m_Data.m_uiProfileChangeCounter = profile->GetCurrentResourceChangeCounter();
      reloaded.PushBack(uiBody);
    }
    // The mesh settings, mix lengths and mouth weights all come from profiles.
    for (plUInt32 uiBody : reloaded)
      RebuildNetworksAround(uiBody);

    // Bodies that changed since the last update get their draft: one for however many changes there were.
    if (!m_BodiesAwaitingDraft.IsEmpty())
    {
      plHybridArray<plUInt32, 16> seeds;
      for (plUInt32 uiBody : m_BodiesAwaitingDraft)
      {
        seeds.PushBack(uiBody);
        CollectJunctionNeighbours(uiBody, seeds);
      }
      m_BodiesAwaitingDraft.Clear();
      RebuildDraftNow(seeds);
    }

    // Drafts that have been left alone for a moment are replaced by the full meshes.
    if (!m_BodiesAwaitingFullMeshes.IsEmpty() && (wallClockNow - m_LastDraftTime).GetSeconds() >= s_fDraftSettleSeconds)
    {
      const plHybridArray<plUInt32, 8> settled = m_BodiesAwaitingFullMeshes;
      m_BodiesAwaitingFullMeshes.Clear();
      RebuildNetworks(settled);
    }
  }

  {
    // Interaction records are a short-lived feed for consumers (render extractors, debug overlay), not
    // permanent history: without an age bound the ring retained the session's entire event list forever,
    // the debug overlay drew every event ever created, and stale events could resurface through consumer
    // cursor resyncs. Ten seconds comfortably outlives every legitimate consumer.
    PL_LOCK(m_Mutex);
    while (!m_Interactions.IsEmpty() && m_Interactions[0].m_uiSimulationTick + 600 < m_uiSimulationTick)
      m_Interactions.RemoveAtAndCopy(0);
  }

  FlushPendingInteractions();
  DrawDebug();
}

plArrayPtr<const plDebugRenderer::Line> plWaterWorldModule::GetDebugBodyLines(plUInt32 uiSlot, const BodySlot& slot, const plColor& color) const
{
  if (m_DebugBodyLines.GetCount() <= uiSlot)
    m_DebugBodyLines.SetCount(uiSlot + 1);

  DebugBodyLines& cache = m_DebugBodyLines[uiSlot];
  const plWaterBodySnapshot& body = slot.m_Data;

  if (cache.m_uiGeneration != slot.m_uiGeneration || cache.m_uiGeometryRevision != body.m_uiGeometryRevision || cache.m_uiIndexCount != body.m_Indices.GetCount())
  {
    cache.m_uiGeneration = slot.m_uiGeneration;
    cache.m_uiGeometryRevision = body.m_uiGeometryRevision;
    cache.m_uiIndexCount = body.m_Indices.GetCount();
    cache.m_Lines.Clear();

    // Two triangles share most edges; each is drawn once.
    plHashSet<plUInt64> edges;
    edges.Reserve(body.m_Indices.GetCount());
    auto AddEdge = [&](plUInt32 uiA, plUInt32 uiB)
    {
      const plUInt64 uiKey = (static_cast<plUInt64>(plMath::Min(uiA, uiB)) << 32) | plMath::Max(uiA, uiB);
      if (!edges.Insert(uiKey))
        cache.m_Lines.PushBack(plDebugRenderer::Line(body.m_Vertices[uiA].m_vPosition, body.m_Vertices[uiB].m_vPosition, color));
    };

    for (plUInt32 i = 0; i + 2 < body.m_Indices.GetCount(); i += 3)
    {
      AddEdge(body.m_Indices[i], body.m_Indices[i + 1]);
      AddEdge(body.m_Indices[i + 1], body.m_Indices[i + 2]);
      AddEdge(body.m_Indices[i + 2], body.m_Indices[i]);
    }
  }

  return cache.m_Lines.GetArrayPtr();
}

void plWaterWorldModule::DrawDebug() const
{
  if (!cvar_WaterDebugShowBodies && !m_DebugBodyLines.IsEmpty())
  {
    PL_LOCK(m_Mutex);
    m_DebugBodyLines.Clear();
    m_DebugBodyLines.Compact();
  }

  if (!cvar_WaterDebugShowBodies && !cvar_WaterDebugShowLod && !cvar_WaterDebugShowFlow && !cvar_WaterDebugShowJunctions &&
      !cvar_WaterDebugShowInteractions && !cvar_WaterDebugShowUnderwaterVolumes)
    return;

  PL_LOCK(m_Mutex);
  for (plUInt32 uiSlot = 0; uiSlot < m_Bodies.GetCount(); ++uiSlot)
  {
    const BodySlot& slot = m_Bodies[uiSlot];
    if (!slot.m_bInUse)
      continue;

    const plWaterBodySnapshot& body = slot.m_Data;
    const plColor bodyColor = body.m_Descriptor.m_Type == plWaterBodyType::Ocean ? plColor::DeepSkyBlue
                              : body.m_Descriptor.m_Type == plWaterBodyType::River ? plColor::Cyan
                                                                                  : plColor::CornflowerBlue;
    if (cvar_WaterDebugShowBodies && body.m_Descriptor.m_Type != plWaterBodyType::Ocean)
    {
      const plArrayPtr<const plDebugRenderer::Line> lines = GetDebugBodyLines(uiSlot, slot, bodyColor);
      if (!lines.IsEmpty())
        plDebugRenderer::DrawLines(GetWorld(), lines, bodyColor);
    }

    if (cvar_WaterDebugShowFlow && body.m_Descriptor.m_Type == plWaterBodyType::River)
    {
      plHybridArray<plDebugRenderer::Line, 64> lines;
      const auto& points = body.m_Descriptor.m_ControlPoints;
      for (plUInt32 i = 0; i + 1 < points.GetCount(); ++i)
      {
        plVec3 direction = points[i + 1].m_vPosition - points[i].m_vPosition;
        direction.NormalizeIfNotZero(plVec3::MakeAxisX()).IgnoreResult();
        const float fLength = plMath::Max(plMath::Abs(body.m_Descriptor.m_fFlowSpeed * points[i].m_fFlowScale), 0.25f);
        lines.PushBack(plDebugRenderer::Line(points[i].m_vPosition, points[i].m_vPosition + direction * fLength, plColor::LimeGreen));
      }
      plDebugRenderer::DrawLines(GetWorld(), lines, plColor::LimeGreen);
    }

    if (cvar_WaterDebugShowUnderwaterVolumes && body.m_Descriptor.m_Type != plWaterBodyType::Ocean && body.m_WorldBounds.IsValid())
      plDebugRenderer::DrawLineBox(GetWorld(), body.m_WorldBounds, plColor::BlueViolet);

    if (cvar_WaterDebugShowLod && body.m_WorldBounds.IsValid())
    {
      if (body.m_Descriptor.m_Type == plWaterBodyType::Ocean)
      {
        plDebugRenderer::Draw3DText(GetWorld(),
          plFmt("Water {}: ocean patch grid {}", body.m_BodyId.m_uiIndex, body.m_Descriptor.m_uiPatchResolution),
          body.m_WorldBounds.GetCenter(), bodyColor);
      }
      else
      {
        plDebugRenderer::Draw3DText(GetWorld(),
          plFmt("Water {}: {} vertices, {} triangles, {} LODs, {} m target edge", body.m_BodyId.m_uiIndex,
            body.m_Vertices.GetCount(), body.m_Indices.GetCount() / 3, body.m_FiniteMeshLods.GetCount(), body.m_Profile.m_fFiniteMeshCellSize),
          body.m_WorldBounds.GetCenter(), bodyColor);
      }
    }
  }

  if (cvar_WaterDebugShowJunctions || cvar_WaterDebugShowFlow || cvar_WaterDebugStitch)
  {
    for (const JunctionSlot& slot : m_Junctions)
    {
      if (!slot.m_bInUse)
        continue;
      if (cvar_WaterDebugShowJunctions)
      {
        const plDebugRenderer::Line line(slot.m_Data.m_vAnchorA, slot.m_Data.m_vAnchorB, plColor::Yellow);
        plDebugRenderer::DrawLines(GetWorld(), plMakeArrayPtr(&line, 1), plColor::Yellow);
        plDebugRenderer::DrawLineSphere(GetWorld(),
          plBoundingSphere::MakeFromCenterAndRadius(slot.m_Data.m_vCenter, slot.m_Data.m_fBlendDistance), plColor::Yellow);
      }

      if ((cvar_WaterDebugShowJunctions || cvar_WaterDebugStitch) && (slot.m_RenderData.m_bValid || !slot.m_RenderData.m_sProblem.IsEmpty()))
      {
        // The mouth line: green where the river's mesh and the receiver's share every vertex of it, red where they
        // do not or where the junction was left out. With the vertex counts of the three levels of detail.
        const plWaterJunctionRenderSnapshot& render = slot.m_RenderData;
        const bool bSound = render.m_bValid && render.m_fMaximumSeamError <= 0.0f;
        const plColor color = bSound ? plColor::LimeGreen : plColor::Red;
        const plVec3 vLift(0.0f, 0.0f, 0.08f);
        if (render.m_bValid)
        {
          const plDebugRenderer::Line seam(render.m_vMouthLeft + vLift, render.m_vMouthRight + vLift, color);
          plDebugRenderer::DrawLines(GetWorld(), plMakeArrayPtr(&seam, 1), color);
          plDebugRenderer::DrawCross(GetWorld(), render.m_vMouthLeft + vLift, 0.3f, color);
          plDebugRenderer::DrawCross(GetWorld(), render.m_vMouthRight + vLift, 0.3f, color);
        }
        if (cvar_WaterDebugStitch)
        {
          plStringBuilder sText;
          if (!render.m_bValid)
            sText.SetFormat("Junction left out: {}", render.m_sProblem);
          else if (render.m_SecondaryType == plWaterBodyType::Ocean)
            sText.SetFormat("River {} into ocean {}: apron, mix {} m", render.m_PrimaryBody.m_uiIndex, render.m_SecondaryBody.m_uiIndex, plArgF(render.m_fMixLengthReceiver, 1));
          else
            sText.SetFormat("River {} and lake {}: {} / {} / {} shared vertices, seam error {}", render.m_PrimaryBody.m_uiIndex, render.m_SecondaryBody.m_uiIndex,
              render.m_uiSharedVertexCount[0], render.m_uiSharedVertexCount[1], render.m_uiSharedVertexCount[2], plArgF(render.m_fMaximumSeamError, 5));
          plDebugRenderer::Draw3DText(GetWorld(), sText.GetData(), slot.m_Data.m_vCenter + plVec3(0.0f, 0.0f, 0.6f), color);
        }
      }

      if (cvar_WaterDebugShowFlow && slot.m_RenderData.m_bValid && slot.m_RenderData.m_fFlowFieldLength > 0.0f)
      {
        const plVec2 inward = NormalizeOr(slot.m_RenderData.m_vFlowFieldDirection, plVec2(1.0f, 0.0f));
        const plVec2 velocityDirection = inward * slot.m_RenderData.m_fFlowFieldDirectionSign;
        plHybridArray<plDebugRenderer::Line, 8> flowLines;
        for (plUInt32 i = 1; i <= 5; ++i)
        {
          const float t = static_cast<float>(i) / 6.0f;
          const plVec2 position = slot.m_RenderData.m_vFlowFieldOrigin + inward * (slot.m_RenderData.m_fFlowFieldLength * t);
          const float fInfluence = EvaluateJunctionFlowInfluence(slot.m_RenderData, position);
          const plVec3 start(position.x, position.y, slot.m_Data.m_vCenter.z + 0.1f);
          const plVec2 arrow = velocityDirection * plMath::Max(slot.m_RenderData.m_fFlowFieldSpeed * fInfluence, 0.25f);
          flowLines.PushBack(plDebugRenderer::Line(start, start + plVec3(arrow.x, arrow.y, 0.0f), plColor::LimeGreen));
        }
        plDebugRenderer::DrawLines(GetWorld(), flowLines, plColor::LimeGreen);
      }
    }
  }

  if (cvar_WaterDebugShowInteractions)
  {
    for (const plWaterInteraction& interaction : m_Interactions)
    {
      // Fade by age so the overlay reflects actual liveness: an event integrates into the wave field once and
      // its ripple decays within seconds - drawing old records at full brightness makes consumed events look
      // immortal and misleads debugging.
      const plUInt64 uiAgeTicks = m_uiSimulationTick > interaction.m_uiSimulationTick ? m_uiSimulationTick - interaction.m_uiSimulationTick : 0;
      if (uiAgeTicks > 300)
        continue;
      const float fFade = plMath::Max(0.15f, 1.0f - static_cast<float>(uiAgeTicks) / 300.0f);
      plColor eventColor = plColor::OrangeRed;
      eventColor.ScaleRGB(fFade);
      plDebugRenderer::DrawLineSphere(GetWorld(),
        plBoundingSphere::MakeFromCenterAndRadius(interaction.m_vPosition, interaction.m_fRadius), eventColor);
      plDebugRenderer::Line direction(interaction.m_vPosition,
        interaction.m_vPosition + interaction.m_vDirection * plMath::Max(interaction.m_fStrength * 0.05f, 0.25f), eventColor);
      plDebugRenderer::DrawLines(GetWorld(), plMakeArrayPtr(&direction, 1), eventColor);
    }

    // The currently valid 100 m interaction window (published by the primary view's extractor). Ripples only
    // exist inside this region; events outside it are dropped at GPU upload.
    plVec2 vWindowCenter;
    bool bWindowValid = false;
    {
      PL_LOCK(m_Mutex);
      vWindowCenter = m_vDebugInteractionWindow;
      bWindowValid = m_bDebugInteractionWindowValid;
    }
    if (bWindowValid)
    {
      float fHeight = 0.0f;
      plWaterSurfaceQuery query;
      query.m_vPosition = plVec3(vWindowCenter.x, vWindowCenter.y, 0.0f);
      query.m_BodyTypes.Add(plWaterBodyTypeFlags::Ocean);
      query.m_BodyTypes.Add(plWaterBodyTypeFlags::River);
      query.m_BodyTypes.Add(plWaterBodyTypeFlags::Lake);
      plWaterSurfaceResult surface;
      if (TrySampleSurface(query, surface))
        fHeight = surface.m_vSurfacePosition.z;

      const float fHalfExtent = 50.0f;
      const plVec3 corners[4] = {
        plVec3(vWindowCenter.x - fHalfExtent, vWindowCenter.y - fHalfExtent, fHeight),
        plVec3(vWindowCenter.x + fHalfExtent, vWindowCenter.y - fHalfExtent, fHeight),
        plVec3(vWindowCenter.x + fHalfExtent, vWindowCenter.y + fHalfExtent, fHeight),
        plVec3(vWindowCenter.x - fHalfExtent, vWindowCenter.y + fHalfExtent, fHeight),
      };
      const plVec3 vCenter(vWindowCenter.x, vWindowCenter.y, fHeight);
      const plDebugRenderer::Line windowLines[6] = {
        {corners[0], corners[1], plColor::Cyan},
        {corners[1], corners[2], plColor::Cyan},
        {corners[2], corners[3], plColor::Cyan},
        {corners[3], corners[0], plColor::Cyan},
        {vCenter - plVec3(1, 0, 0), vCenter + plVec3(1, 0, 0), plColor::Cyan},
        {vCenter - plVec3(0, 1, 0), vCenter + plVec3(0, 1, 0), plColor::Cyan},
      };
      plDebugRenderer::DrawLines(GetWorld(), plMakeArrayPtr(windowLines, 6), plColor::Cyan);
    }
  }
}

void plWaterWorldModule::ResetSimulationClock(plTime startTime)
{
  PL_LOCK(m_Mutex);
  m_uiSimulationTick = static_cast<plUInt64>(plMath::Max(startTime.GetSeconds(), 0.0) / s_fFixedStepSeconds);
  m_SimulationEpoch = plUuid::MakeUuid();
  m_fSimulationAccumulator = 0.0;
  m_LastWallClockTime = plTime::Now();
  m_PendingInteractions.Clear();
  m_Interactions.Clear();
}

void plWaterWorldModule::SetDebugInteractionWindow(const plVec2& vCenter) const
{
  PL_LOCK(m_Mutex);
  m_vDebugInteractionWindow = vCenter;
  m_bDebugInteractionWindowValid = true;
}

plWaterBodyId plWaterWorldModule::RegisterBody(const plWaterBodyDescriptor& descriptor)
{
  PL_LOCK(m_Mutex);

  plUInt32 uiIndex = 0;
  for (; uiIndex < m_Bodies.GetCount(); ++uiIndex)
  {
    if (!m_Bodies[uiIndex].m_bInUse)
      break;
  }
  if (uiIndex == m_Bodies.GetCount())
    m_Bodies.ExpandAndGetRef();

  BodySlot& slot = m_Bodies[uiIndex];
  slot.m_bInUse = true;
  slot.m_uiGeneration = plMath::Max(slot.m_uiGeneration, 1u);
  slot.m_Data = plWaterBodySnapshot();
  PrepareBody(slot, descriptor);
  slot.m_Data.m_BodyId.m_uiIndex = uiIndex;
  slot.m_Data.m_BodyId.m_uiGeneration = slot.m_uiGeneration;
  RebuildNetworksAround(uiIndex);
  return slot.m_Data.m_BodyId;
}

bool plWaterWorldModule::UpdateBody(plWaterBodyId bodyId, const plWaterBodyDescriptor& descriptor)
{
  PL_LOCK(m_Mutex);
  if (!IsBodyIdValid(bodyId))
    return false;

  BodySlot& slot = m_Bodies[bodyId.m_uiIndex];
  const bool bHadMesh = !slot.m_Data.m_FiniteMeshLods.IsEmpty();
  PrepareBody(slot, descriptor);
  slot.m_Data.m_BodyId = bodyId;
  if (bHadMesh)
  {
    // A body that is being edited changes many times a second, and often more than once a frame. It keeps the mesh
    // it has until the next update, which builds one draft for all of its changes.
    if (!m_BodiesAwaitingDraft.Contains(bodyId.m_uiIndex))
      m_BodiesAwaitingDraft.PushBack(bodyId.m_uiIndex);
  }
  else
  {
    RebuildNetworksAround(bodyId.m_uiIndex);
  }
  return true;
}

void plWaterWorldModule::UnregisterBody(plWaterBodyId& inout_bodyId)
{
  PL_LOCK(m_Mutex);
  if (IsBodyIdValid(inout_bodyId))
  {
    // Whatever was joined to this body has to be meshed again without it.
    plHybridArray<plUInt32, 8> neighbours;
    CollectJunctionNeighbours(inout_bodyId.m_uiIndex, neighbours);

    BodySlot& slot = m_Bodies[inout_bodyId.m_uiIndex];
    slot.m_bInUse = false;
    slot.m_Data = plWaterBodySnapshot();
    slot.m_uiWindWaveKey = 0;
    ++slot.m_uiGeneration;
    if (slot.m_uiGeneration == 0)
      slot.m_uiGeneration = 1;
    ReleaseUnusedWindWaves();

    for (JunctionSlot& junction : m_Junctions)
    {
      if (junction.m_bInUse && (junction.m_Data.m_BodyA.m_uiIndex == inout_bodyId.m_uiIndex || junction.m_Data.m_BodyB.m_uiIndex == inout_bodyId.m_uiIndex))
        ResetJunctionRenderData(junction);
    }
    RebuildNetworks(neighbours);
  }
  inout_bodyId.Invalidate();
}

void plWaterWorldModule::CollectJunctionNeighbours(plUInt32 uiBody, plDynamicArray<plUInt32>& out_bodies) const
{
  for (const JunctionSlot& junction : m_Junctions)
  {
    if (!junction.m_bInUse)
      continue;
    if (junction.m_Data.m_BodyA.m_uiIndex == uiBody && IsBodyIdValid(junction.m_Data.m_BodyB))
      out_bodies.PushBack(junction.m_Data.m_BodyB.m_uiIndex);
    if (junction.m_Data.m_BodyB.m_uiIndex == uiBody && IsBodyIdValid(junction.m_Data.m_BodyA))
      out_bodies.PushBack(junction.m_Data.m_BodyA.m_uiIndex);
  }
}

void plWaterWorldModule::RebuildNetworksAround(plUInt32 uiBody, bool bDraft)
{
  // The body's own network, and the networks of everything a junction ties it to: an ocean is in no network, but
  // the rivers that reach it carry its level and its profile in their aprons.
  plHybridArray<plUInt32, 8> seeds;
  seeds.PushBack(uiBody);
  CollectJunctionNeighbours(uiBody, seeds);
  RebuildNetworks(seeds, bDraft);
}

void plWaterWorldModule::RebuildDraftNow(plArrayPtr<const plUInt32> seedBodies)
{
  RebuildNetworks(seedBodies, true);
  for (plUInt32 uiBody : seedBodies)
  {
    if (!m_BodiesAwaitingFullMeshes.Contains(uiBody))
      m_BodiesAwaitingFullMeshes.PushBack(uiBody);
  }
  m_LastDraftTime = plTime::Now();
}

void plWaterWorldModule::ResetJunctionRenderData(JunctionSlot& junction)
{
  const plUInt32 uiRevision = junction.m_RenderData.m_uiRevision + 1;
  junction.m_RenderData = plWaterJunctionRenderSnapshot();
  junction.m_RenderData.m_Descriptor = junction.m_Data;
  junction.m_RenderData.m_uiRevision = uiRevision;
}

plWaterBodyId plWaterWorldModule::RegisterLegacyOcean(plOceanComponent* pComponent)
{
  if (pComponent == nullptr)
    return plWaterBodyId();

  plWaterBodyDescriptor descriptor;
  descriptor.m_Type = plWaterBodyType::Ocean;
  descriptor.m_hOwnerObject = pComponent->GetOwner()->GetHandle();
  descriptor.m_uiNetworkId = (static_cast<plUInt64>(pComponent->GetOwner()->GetStableRandomSeed()) << 32) | pComponent->GetUniqueIdForRendering();
  descriptor.m_iPriority = plMath::MinValue<plInt16>();
  descriptor.m_fBaseHeight = pComponent->GetWaterLevel();
  descriptor.m_fDefaultDepth = 10000.0f;
  descriptor.m_fOceanPatchSize = pComponent->GetTileSize();
  descriptor.m_fOceanExtent = plMath::Max(pComponent->GetTileSize() * pComponent->GetTileCountXZ() * 0.5f, pComponent->GetLodDistance3());
  descriptor.m_uiPatchResolution = static_cast<plUInt16>(plMath::Clamp(pComponent->GetTileTesselation().x, 4u, 512u));
  descriptor.m_uiOceanRingCount = 6;
  descriptor.m_bOverrideWaveAmplitude = true;
  descriptor.m_fWaveAmplitudeOverride = pComponent->GetWaveAmplitude();
  return RegisterBody(descriptor);
}

bool plWaterWorldModule::UpdateLegacyOcean(plWaterBodyId bodyId, const plOceanComponent* pComponent)
{
  if (pComponent == nullptr)
    return false;

  plWaterBodyDescriptor descriptor;
  descriptor.m_Type = plWaterBodyType::Ocean;
  descriptor.m_hOwnerObject = pComponent->GetOwner()->GetHandle();
  descriptor.m_uiNetworkId = (static_cast<plUInt64>(pComponent->GetOwner()->GetStableRandomSeed()) << 32) | pComponent->GetUniqueIdForRendering();
  descriptor.m_iPriority = plMath::MinValue<plInt16>();
  descriptor.m_fBaseHeight = pComponent->GetWaterLevel();
  descriptor.m_fDefaultDepth = 10000.0f;
  descriptor.m_fOceanPatchSize = pComponent->GetTileSize();
  descriptor.m_fOceanExtent = plMath::Max(pComponent->GetTileSize() * pComponent->GetTileCountXZ() * 0.5f, pComponent->GetLodDistance3());
  descriptor.m_uiPatchResolution = static_cast<plUInt16>(plMath::Clamp(pComponent->GetTileTesselation().x, 4u, 512u));
  descriptor.m_uiOceanRingCount = 6;
  descriptor.m_bOverrideWaveAmplitude = true;
  descriptor.m_fWaveAmplitudeOverride = pComponent->GetWaveAmplitude();
  return UpdateBody(bodyId, descriptor);
}

plUInt32 plWaterWorldModule::RegisterJunction(const plWaterJunctionDescriptor& descriptor)
{
  PL_LOCK(m_Mutex);
  plUInt32 uiIndex = 0;
  for (; uiIndex < m_Junctions.GetCount(); ++uiIndex)
  {
    if (!m_Junctions[uiIndex].m_bInUse)
      break;
  }
  if (uiIndex == m_Junctions.GetCount())
    m_Junctions.ExpandAndGetRef();
  m_Junctions[uiIndex].m_Data = descriptor;
  m_Junctions[uiIndex].m_bInUse = true;
  ResetJunctionRenderData(m_Junctions[uiIndex]);
  const plUInt32 seeds[] = {descriptor.m_BodyA.m_uiIndex, descriptor.m_BodyB.m_uiIndex};
  RebuildNetworks(seeds);
  return uiIndex;
}

bool plWaterWorldModule::UpdateJunction(plUInt32 uiIndex, const plWaterJunctionDescriptor& descriptor)
{
  PL_LOCK(m_Mutex);
  if (uiIndex >= m_Junctions.GetCount() || !m_Junctions[uiIndex].m_bInUse)
    return false;
  // The bodies the junction joined before may not be the ones it joins now.
  const plUInt32 seeds[] = {m_Junctions[uiIndex].m_Data.m_BodyA.m_uiIndex, m_Junctions[uiIndex].m_Data.m_BodyB.m_uiIndex, descriptor.m_BodyA.m_uiIndex, descriptor.m_BodyB.m_uiIndex};
  m_Junctions[uiIndex].m_Data = descriptor;
  ResetJunctionRenderData(m_Junctions[uiIndex]);
  // A junction that is being moved changes many times a second, like a body that is being edited.
  RebuildDraftNow(seeds);
  return true;
}

void plWaterWorldModule::UnregisterJunction(plUInt32& inout_uiIndex)
{
  PL_LOCK(m_Mutex);
  if (inout_uiIndex < m_Junctions.GetCount())
  {
    const plUInt32 seeds[] = {m_Junctions[inout_uiIndex].m_Data.m_BodyA.m_uiIndex, m_Junctions[inout_uiIndex].m_Data.m_BodyB.m_uiIndex};
    m_Junctions[inout_uiIndex].m_bInUse = false;
    m_Junctions[inout_uiIndex].m_RenderData = plWaterJunctionRenderSnapshot();
    RebuildNetworks(seeds);
  }
  inout_uiIndex = plInvalidIndex;
}

plUInt32 plWaterWorldModule::RegisterExclusion(const plWaterExclusionDescriptor& descriptor)
{
  PL_LOCK(m_Mutex);
  plUInt32 uiIndex = 0;
  for (; uiIndex < m_Exclusions.GetCount(); ++uiIndex)
  {
    if (!m_Exclusions[uiIndex].m_bInUse)
      break;
  }
  if (uiIndex == m_Exclusions.GetCount())
    m_Exclusions.ExpandAndGetRef();
  m_Exclusions[uiIndex].m_Data = descriptor;
  m_Exclusions[uiIndex].m_bInUse = true;
  return uiIndex;
}

bool plWaterWorldModule::UpdateExclusion(plUInt32 uiIndex, const plWaterExclusionDescriptor& descriptor)
{
  PL_LOCK(m_Mutex);
  if (uiIndex >= m_Exclusions.GetCount() || !m_Exclusions[uiIndex].m_bInUse)
    return false;
  m_Exclusions[uiIndex].m_Data = descriptor;
  return true;
}

void plWaterWorldModule::UnregisterExclusion(plUInt32& inout_uiIndex)
{
  PL_LOCK(m_Mutex);
  if (inout_uiIndex < m_Exclusions.GetCount())
    m_Exclusions[inout_uiIndex].m_bInUse = false;
  inout_uiIndex = plInvalidIndex;
}

bool plWaterWorldModule::TryGetBodyId(plGameObjectHandle hObject, plWaterBodyId& out_bodyId) const
{
  PL_LOCK(m_Mutex);
  for (plUInt32 i = 0; i < m_Bodies.GetCount(); ++i)
  {
    if (m_Bodies[i].m_bInUse && m_Bodies[i].m_Data.m_Descriptor.m_hOwnerObject == hObject)
    {
      out_bodyId = m_Bodies[i].m_Data.m_BodyId;
      return true;
    }
  }
  out_bodyId.Invalidate();
  return false;
}

bool plWaterWorldModule::TryGetBodySnapshot(plWaterBodyId bodyId, plWaterBodySnapshot& out_snapshot) const
{
  PL_LOCK(m_Mutex);
  if (!IsBodyIdValid(bodyId))
    return false;
  out_snapshot = m_Bodies[bodyId.m_uiIndex].m_Data;
  return true;
}

void plWaterWorldModule::CopyBodySnapshots(plDynamicArray<plWaterBodySnapshot>& out_snapshots) const
{
  PL_LOCK(m_Mutex);
  out_snapshots.Clear();
  out_snapshots.Reserve(m_Bodies.GetCount());
  for (const BodySlot& slot : m_Bodies)
  {
    if (slot.m_bInUse)
      out_snapshots.PushBack(slot.m_Data);
  }
}

bool plWaterWorldModule::TryGetBodyRenderInfo(plWaterBodyId bodyId, plWaterBodyRenderInfo& out_info) const
{
  PL_LOCK(m_Mutex);
  if (!IsBodyIdValid(bodyId))
    return false;

  const plWaterBodySnapshot& body = m_Bodies[bodyId.m_uiIndex].m_Data;
  out_info.m_BodyId = body.m_BodyId;
  out_info.m_Type = body.m_Descriptor.m_Type;
  out_info.m_fBaseHeight = body.m_Descriptor.m_fBaseHeight;
  out_info.m_fOceanPatchSize = body.m_Descriptor.m_fOceanPatchSize;
  out_info.m_fFlowSpeed = body.m_Descriptor.m_fFlowSpeed;
  out_info.m_Profile = body.m_Profile;
  out_info.m_WorldBounds = body.m_WorldBounds;
  out_info.m_FiniteMeshLods = body.m_FiniteMeshLods;
  out_info.m_OceanPatches = body.m_OceanPatches;
  out_info.m_uiGeometryRevision = body.m_uiGeometryRevision;
  out_info.m_bGeometryValid = body.m_bGeometryValid;
  return true;
}

void plWaterWorldModule::CopyOceanCutouts(plWaterBodyId oceanId, plDynamicArray<plWaterOceanCutout>& out_cutouts) const
{
  PL_LOCK(m_Mutex);
  out_cutouts.Clear();
  for (const JunctionSlot& slot : m_Junctions)
  {
    const plWaterJunctionRenderSnapshot& render = slot.m_RenderData;
    if (!slot.m_bInUse || !render.m_bValid || render.m_SecondaryBody != oceanId || render.m_fCutoutHalfLength <= 0.0f)
      continue;

    plWaterOceanCutout& cutout = out_cutouts.ExpandAndGetRef();
    cutout.m_vCenter = render.m_vCutoutCenter;
    cutout.m_vDirection = render.m_vCutoutDirection;
    cutout.m_fHalfLength = render.m_fCutoutHalfLength;
    cutout.m_fStartHalfWidth = render.m_fStartHalfWidth;
    cutout.m_fEndHalfWidth = render.m_fEndHalfWidth;
    cutout.m_fHoldFraction = render.m_fCutoutHoldFraction;
  }
}

void plWaterWorldModule::CopyOceanRiverSections(plWaterBodyId oceanId, plDynamicArray<plWaterOceanRiverSection>& out_sections) const
{
  PL_LOCK(m_Mutex);
  out_sections.Clear();
  if (!IsBodyIdValid(oceanId))
    return;

  const plWaterBodySnapshot& ocean = m_Bodies[oceanId.m_uiIndex].m_Data;
  const float fOceanHeight = ocean.m_Descriptor.m_fBaseHeight;
  // The bed of the terrain is not known here. A river's own depth, twice over, and the ocean's waves are on the safe side of it.
  const float fHighestOcean = fOceanHeight + plMath::Max(ocean.m_Profile.m_fWaveAmplitude, 0.0f) * 2.0f + 1.0f;

  for (const BodySlot& slot : m_Bodies)
  {
    if (!slot.m_bInUse || slot.m_Data.m_Descriptor.m_Type != plWaterBodyType::River || !slot.m_Data.m_bGeometryValid)
      continue;

    // A river below the ocean's surface is flooded: there the ocean is what is seen.
    auto isOverOcean = [&](const plWaterRiverSection& section)
    { return section.m_fHeight >= fOceanHeight - 0.25f; };
    auto reachesOcean = [&](const plWaterRiverSection& section)
    { return section.m_fHeight - section.m_fDepth * 2.0f <= fHighestOcean; };

    const plDynamicArray<plWaterRiverSection>& sections = slot.m_RiverSections;
    bool bOpen = false;
    for (plUInt32 i = 0; i + 1 < sections.GetCount(); ++i)
    {
      if (!isOverOcean(sections[i]) || !isOverOcean(sections[i + 1]) || (!reachesOcean(sections[i]) && !reachesOcean(sections[i + 1])))
      {
        bOpen = false;
        continue;
      }
      if (!bOpen)
        out_sections.PushBack({sections[i].m_vLeft, sections[i].m_vRight, false});
      else
        out_sections.PeekBack().m_bLast = false;
      out_sections.PushBack({sections[i + 1].m_vLeft, sections[i + 1].m_vRight, true});
      bOpen = true;
    }
  }
}

static void BuildWaterSwell(const plWaterProfileResourceDescriptor& profile, plVec4 (&out_swell)[16], plUInt32 (&out_uiSteps)[16])
{
  for (plUInt32 i = 0; i < 16; ++i)
  {
    const float fJitter = (HashToUnitFloat(profile.m_uiWaveSeed + i * 17u) - 0.5f) * 1.4f;
    const float fScale = plMath::Lerp(0.45f, 1.8f, HashToUnitFloat(profile.m_uiWaveSeed + i * 31u + 7u));
    const float k = 2.0f * plMath::Pi<float>() / plMath::Max(profile.m_fBaseWavelength * fScale, 0.1f);
    const float fPhase = HashToUnitFloat(profile.m_uiWaveSeed + i * 53u + 13u) * 2.0f * plMath::Pi<float>();
    out_swell[i] = plVec4(fJitter, k, fPhase, plMath::Pow(0.65f, static_cast<float>(i)));
    out_uiSteps[i] = plWaterSpectrum::ComputePhaseSteps(k);
  }
}

static void FillWaterProfileFields(plWaterGpuProfile& out_entry, const plWaterProfileResourceDescriptor& profile, plWaterBodyType::Enum type, float fFlowSpeed)
{
  const bool bRiver = type == plWaterBodyType::River;
  // The ocean always may use the spectrum, a lake only when its profile says so, a river never.
  const bool bSpectrumAllowed = type == plWaterBodyType::Ocean || (type == plWaterBodyType::Lake && profile.m_bEnableLakeSpectrum);
  // Reflected caustics are for finite water only. An ocean would project them over the whole scene.
  const float fReflectedCaustics = type == plWaterBodyType::Ocean ? 0.0f : profile.m_fReflectedCaustics;
  const plVec2 vWind = profile.m_vWindDirection.IsZero() ? plVec2(1.0f, 0.0f) : profile.m_vWindDirection;

  out_entry.WaveParams = plVec4(profile.m_fWaveAmplitude, profile.m_fBaseWavelength, profile.m_fWindSpeed, profile.m_fWaveSteepness);
  // An ocean has no current: its detail and foam drift with the wind only.
  const bool bOcean = type == plWaterBodyType::Ocean;
  out_entry.WindAndFlow = plVec4(vWind.x, vWind.y, bOcean ? 0.0f : fFlowSpeed, bOcean ? 0.0f : profile.m_fFlowScale);
  out_entry.SpectrumParams = plVec4(0.0f, bSpectrumAllowed ? static_cast<float>(profile.m_uiGpuCascadeCount) : 0.0f, profile.m_fRippleMaxAmplitude, bRiver ? 1.0f : (bOcean ? -1.0f : 0.0f));
  const plVec3 vExtinction = profile.GetSurfaceExtinction();
  out_entry.AbsorptionAndRoughness = plVec4(vExtinction.x, vExtinction.y, vExtinction.z, profile.m_fRoughness);
  out_entry.ScatteringAndIor = plVec4(profile.m_vScattering.x, profile.m_vScattering.y, profile.m_vScattering.z, profile.m_fIndexOfRefraction);
  out_entry.ShallowColor = profile.m_ShallowColor.GetAsVec4();
  out_entry.DeepColor = profile.m_DeepColor.GetAsVec4();
  out_entry.OpticalParams = plVec4(profile.m_fReflectionStrength, profile.m_fEnvironmentReflectionWeight, profile.m_fRefractionDepth, profile.m_fShoreFadeDepth);
  out_entry.FoamParams = plVec4(profile.m_fFoamStrength, profile.m_fFoamCrestThreshold, profile.m_fFoamShoreDepth, profile.m_fRefractionStrength);
  out_entry.SurfaceDetailParams = plVec4(profile.m_fMicroNormalScale, profile.m_fMicroNormalStrength, profile.m_fSunGlitterStrength, profile.m_fRefractionEdgeRejection);
  out_entry.FoamMaterialParams = plVec4(profile.m_fFoamRoughness, profile.m_fFoamBreakupScale, profile.m_sFoamTexture.IsEmpty() ? 0.0f : 1.0f, profile.m_sNormalTexture.IsEmpty() ? 0.0f : 1.0f);
  out_entry.FoamColor = profile.m_FoamColor.GetAsVec4();
  out_entry.CausticParams = plVec4(profile.m_fUnderwaterCaustics, fReflectedCaustics, 0.0f, 0.0f);
  out_entry.SwellParams = plVec4(profile.m_bMatchGameplayWaves ? static_cast<float>(profile.m_uiCpuWaveCount) : 0.0f,
    profile.m_bSharedExtinction && profile.m_bSharedScattering ? 1.0f : 0.0f, profile.m_fUnderwaterScattering, 1.0f);
}

void plWaterFillGpuProfile(plWaterGpuProfile& out_entry, const plWaterProfileResourceDescriptor& profile, plWaterBodyType::Enum type, float fFlowSpeed)
{
  FillWaterProfileFields(out_entry, profile, type, fFlowSpeed);
  plUInt32 uiSteps[16];
  BuildWaterSwell(profile, out_entry.Swell, uiSteps);
}

plUInt32 plWaterWorldModule::FillGpuProfileTable(plArrayPtr<plWaterGpuProfile> out_entries) const
{
  return FillGpuProfileTableAtTick(out_entries, GetSimulationTick());
}

plUInt32 plWaterWorldModule::FillGpuProfileTableAtTick(plArrayPtr<plWaterGpuProfile> out_entries, plUInt64 uiSimulationTick) const
{
  PL_LOCK(m_Mutex);

  // A body that is not there leaves a hole in the table. Holes hold the default profile, so an index that outlived
  // its body still reads something sane.
  const plWaterProfileResourceDescriptor defaultProfile;
  plUInt32 uiCount = 0;
  for (plUInt32 i = 0; i < m_Bodies.GetCount() && i < out_entries.GetCount(); ++i)
  {
    const BodySlot& slot = m_Bodies[i];
    if (slot.m_bInUse)
    {
      FillWaterProfileFields(out_entries[i], slot.m_Data.m_Profile, slot.m_Data.m_Descriptor.m_Type, slot.m_Data.m_Descriptor.m_fFlowSpeed);
      plMemoryUtils::Copy(out_entries[i].Swell, slot.m_Swell, PL_ARRAY_SIZE(slot.m_Swell));
      for (plUInt32 uiWave = 0; uiWave < PL_ARRAY_SIZE(slot.m_Swell); ++uiWave)
        out_entries[i].Swell[uiWave].z -= plWaterSpectrum::ComputePhase(slot.m_uiSwellSteps[uiWave], uiSimulationTick);
      uiCount = i + 1;
    }
    else
    {
      plWaterFillGpuProfile(out_entries[i], defaultProfile, plWaterBodyType::Lake, 0.0f);
    }
  }
  return uiCount;
}

void plWaterWorldModule::CopyJunctionRenderSnapshots(plDynamicArray<plWaterJunctionRenderSnapshot>& out_snapshots) const
{
  PL_LOCK(m_Mutex);
  out_snapshots.Clear();
  for (const JunctionSlot& slot : m_Junctions)
  {
    if (slot.m_bInUse)
      out_snapshots.PushBack(slot.m_RenderData);
  }
}

void plWaterWorldModule::PrepareBody(BodySlot& slot, const plWaterBodyDescriptor& descriptor)
{
  // The descriptor, the resolved profile and, for an ocean, its clipmap. The meshes of rivers and lakes are built per
  // network (RebuildNetworks), because where a river meets a lake both meshes depend on each other.
  const plWaterBodyId oldId = slot.m_Data.m_BodyId;
  const plWaterBodySnapshot previous = std::move(slot.m_Data);
  slot.m_Data = plWaterBodySnapshot();
  slot.m_Data.m_BodyId = oldId;
  slot.m_Data.m_uiGeometryRevision = previous.m_uiGeometryRevision;
  slot.m_Data.m_Descriptor = descriptor;
  slot.m_Data.m_Descriptor.m_fDefaultWidth = plMath::Max(descriptor.m_fDefaultWidth, 0.01f);
  slot.m_Data.m_Descriptor.m_fDefaultDepth = plMath::Max(descriptor.m_fDefaultDepth, 0.01f);
  slot.m_Data.m_Descriptor.m_fOceanExtent = plMath::Max(descriptor.m_fOceanExtent, 1.0f);
  slot.m_Data.m_Descriptor.m_fOceanPatchSize = plMath::Max(descriptor.m_fOceanPatchSize, 1.0f);
  slot.m_Data.m_Descriptor.m_uiOceanRingCount = plMath::Clamp<plUInt8>(descriptor.m_uiOceanRingCount, 1, 12);
  slot.m_Data.m_Descriptor.m_uiPatchResolution = plMath::Clamp<plUInt16>(descriptor.m_uiPatchResolution, 4, 512);

  const plWaterProfileResourceDescriptor defaultProfile;
  slot.m_Data.m_Profile = defaultProfile;
  if (descriptor.m_hProfile.IsValid())
  {
    plResourceLock<plWaterProfileResource> profile(descriptor.m_hProfile, plResourceAcquireMode::BlockTillLoaded_NeverFail);
    if (profile)
    {
      slot.m_Data.m_Profile = profile->GetDescriptor();
      slot.m_Data.m_uiProfileChangeCounter = profile->GetCurrentResourceChangeCounter();
    }
  }
  if (descriptor.m_bOverrideWaveAmplitude)
    slot.m_Data.m_Profile.m_fWaveAmplitude = plMath::Max(descriptor.m_fWaveAmplitudeOverride, 0.0f);
  BuildWaterSwell(slot.m_Data.m_Profile, slot.m_Swell, slot.m_uiSwellSteps);
  const bool bWindSea = descriptor.m_Type == plWaterBodyType::Ocean || (descriptor.m_Type == plWaterBodyType::Lake && slot.m_Data.m_Profile.m_bEnableLakeSpectrum);
  slot.m_uiWindWaveKey = bWindSea ? plWaterWindWaves::ComputeKey(slot.m_Data.m_Profile) : 0;
  ReleaseUnusedWindWaves();

  if (descriptor.m_Type == plWaterBodyType::Ocean)
  {
    ++slot.m_Data.m_uiGeometryRevision;
    plWaterGeometry::BuildOceanClipmap(slot.m_Data.m_Descriptor.m_uiOceanRingCount, slot.m_Data.m_Descriptor.m_uiPatchResolution,
      slot.m_Data.m_Descriptor.m_fOceanPatchSize, slot.m_Data.m_OceanPatches);
    const float fExtent = slot.m_Data.m_Descriptor.m_fOceanExtent;
    const float fHeightMargin = slot.m_Data.m_Profile.m_fWaveAmplitude * 2.0f + 1.0f;
    slot.m_Data.m_WorldBounds = plBoundingBox::MakeFromMinMax(
      plVec3(-fExtent, -fExtent, descriptor.m_fBaseHeight - slot.m_Data.m_Descriptor.m_fDefaultDepth),
      plVec3(fExtent, fExtent, descriptor.m_fBaseHeight + fHeightMargin));
    slot.m_Data.m_bGeometryValid = !slot.m_Data.m_OceanPatches.IsEmpty();
    return;
  }

  if (previous.m_Descriptor.m_Type != descriptor.m_Type)
    return;

  // A river or lake keeps the meshes it has until its network is rebuilt. If the new outline cannot be meshed, they
  // stay: a body that was visible does not vanish while its spline is being repaired.
  slot.m_Data.m_Vertices = previous.m_Vertices;
  slot.m_Data.m_Indices = previous.m_Indices;
  slot.m_Data.m_hSurfaceMesh = previous.m_hSurfaceMesh;
  slot.m_Data.m_hVolumeMesh = previous.m_hVolumeMesh;
  slot.m_Data.m_FiniteMeshLods = previous.m_FiniteMeshLods;
  slot.m_Data.m_WorldBounds = previous.m_WorldBounds;
  slot.m_Data.m_bGeometryValid = previous.m_bGeometryValid;
}

bool plWaterWorldModule::ResolveJoin(const JunctionSlot& junction, plUInt32& out_uiRiver, plUInt32& out_uiReceiver, bool& out_bRiverEnd) const
{
  if (!junction.m_bInUse || !IsBodyIdValid(junction.m_Data.m_BodyA) || !IsBodyIdValid(junction.m_Data.m_BodyB))
    return false;

  const plWaterBodySnapshot& bodyA = m_Bodies[junction.m_Data.m_BodyA.m_uiIndex].m_Data;
  const plWaterBodySnapshot& bodyB = m_Bodies[junction.m_Data.m_BodyB.m_uiIndex].m_Data;
  plVec3 vRiverAnchor;
  if (bodyA.m_Descriptor.m_Type == plWaterBodyType::River && bodyB.m_Descriptor.m_Type != plWaterBodyType::River)
  {
    out_uiRiver = junction.m_Data.m_BodyA.m_uiIndex;
    out_uiReceiver = junction.m_Data.m_BodyB.m_uiIndex;
    vRiverAnchor = junction.m_Data.m_vAnchorA;
  }
  else if (bodyB.m_Descriptor.m_Type == plWaterBodyType::River && bodyA.m_Descriptor.m_Type != plWaterBodyType::River)
  {
    out_uiRiver = junction.m_Data.m_BodyB.m_uiIndex;
    out_uiReceiver = junction.m_Data.m_BodyA.m_uiIndex;
    vRiverAnchor = junction.m_Data.m_vAnchorB;
  }
  else
  {
    // Lake to lake, lake to ocean and river to river have no mesh of their own. Queries still blend across them.
    return false;
  }

  const auto& points = m_Bodies[out_uiRiver].m_Data.m_Descriptor.m_ControlPoints;
  if (points.GetCount() < 2)
    return false;
  out_bRiverEnd = (points.PeekBack().m_vPosition - vRiverAnchor).GetLengthSquared() < (points[0].m_vPosition - vRiverAnchor).GetLengthSquared();
  return true;
}

void plWaterWorldModule::CollectNetwork(plUInt32 uiSeedBody, plDynamicArray<plUInt32>& out_bodies, plDynamicArray<plUInt32>& out_junctions) const
{
  out_bodies.Clear();
  out_junctions.Clear();
  if (uiSeedBody >= m_Bodies.GetCount() || !m_Bodies[uiSeedBody].m_bInUse || m_Bodies[uiSeedBody].m_Data.m_Descriptor.m_Type == plWaterBodyType::Ocean)
    return;

  out_bodies.PushBack(uiSeedBody);
  for (plUInt32 uiNext = 0; uiNext < out_bodies.GetCount(); ++uiNext)
  {
    const plUInt32 uiBody = out_bodies[uiNext];
    for (plUInt32 uiJunction = 0; uiJunction < m_Junctions.GetCount(); ++uiJunction)
    {
      plUInt32 uiRiver = 0;
      plUInt32 uiReceiver = 0;
      bool bRiverEnd = false;
      if (!ResolveJoin(m_Junctions[uiJunction], uiRiver, uiReceiver, bRiverEnd) || (uiRiver != uiBody && uiReceiver != uiBody))
        continue;

      if (!out_junctions.Contains(uiJunction))
        out_junctions.PushBack(uiJunction);
      // The ocean is not a member of a network: a river only borrows its level and its profile for the apron.
      const plUInt32 uiOther = uiRiver == uiBody ? uiReceiver : uiRiver;
      if (m_Bodies[uiOther].m_Data.m_Descriptor.m_Type != plWaterBodyType::Ocean && !out_bodies.Contains(uiOther))
        out_bodies.PushBack(uiOther);
    }
  }
}

void plWaterWorldModule::RebuildNetworks(plArrayPtr<const plUInt32> seedBodies, bool bDraft)
{
  plHybridArray<plUInt32, 16> done;
  plDynamicArray<plUInt32> networkBodies;
  plDynamicArray<plUInt32> networkJunctions;
  for (plUInt32 uiSeed : seedBodies)
  {
    if (done.Contains(uiSeed))
      continue;
    CollectNetwork(uiSeed, networkBodies, networkJunctions);
    if (networkBodies.IsEmpty())
      continue;
    for (plUInt32 uiBody : networkBodies)
      done.PushBack(uiBody);
    RebuildNetwork(networkBodies, networkJunctions, bDraft);
  }
}

void plWaterWorldModule::RebuildNetwork(plArrayPtr<const plUInt32> networkBodies, plArrayPtr<const plUInt32> networkJunctions, bool bDraft)
{
  if (!bDraft)
  {
    // The full meshes are being built now, whatever asked for them.
    for (plUInt32 uiBody : networkBodies)
      m_BodiesAwaitingFullMeshes.RemoveAndSwap(uiBody);
  }

  // What the mesher needs of each body.
  plDynamicArray<plWaterNetworkBody> bodies;
  bodies.SetCount(networkBodies.GetCount());
  for (plUInt32 i = 0; i < networkBodies.GetCount(); ++i)
  {
    const plWaterBodySnapshot& source = m_Bodies[networkBodies[i]].m_Data;
    plWaterNetworkBody& body = bodies[i];
    body.m_Type = source.m_Descriptor.m_Type;
    body.m_uiProfileIndex = static_cast<plUInt8>(plMath::Min<plUInt32>(networkBodies[i], WATER_MAX_PROFILES - 1));
    body.m_Points = source.m_Descriptor.m_ControlPoints;
    body.m_fDefaultDepth = source.m_Descriptor.m_fDefaultDepth;
    body.m_Settings.m_fTargetEdgeLength = plMath::Clamp(source.m_Profile.m_fFiniteMeshCellSize, 0.1f, 20.0f);
    body.m_Settings.m_uiMaxRiverCrossSubdivisions = plMath::Clamp<plUInt16>(source.m_Profile.m_uiMaxRiverCrossSubdivisions, 2, 128);
    body.m_Settings.m_fShoreWaveFadeDistance = plMath::Clamp(source.m_Profile.m_fShoreWaveFadeDistance, 0.01f, 100.0f);
    body.m_Settings.m_fRiverCurvatureRefinement = plMath::Saturate(source.m_Profile.m_fRiverCurvatureRefinement);
  }

  // And of each junction that joins a river of the network to a lake of it, or to an ocean.
  struct JoinSource
  {
    PL_DECLARE_POD_TYPE();

    plUInt32 m_uiJunction;
    plUInt32 m_uiRiverBody;
    plUInt32 m_uiReceiverBody;
    float m_fRiverPush;
    float m_fDirectionSign;
  };
  plDynamicArray<plWaterNetworkJoin> joins;
  plDynamicArray<JoinSource> joinSources;
  for (plUInt32 uiJunction : networkJunctions)
  {
    JunctionSlot& junction = m_Junctions[uiJunction];
    plUInt32 uiRiver = 0;
    plUInt32 uiReceiver = 0;
    bool bRiverEnd = false;
    if (!ResolveJoin(junction, uiRiver, uiReceiver, bRiverEnd))
      continue;

    const plWaterBodySnapshot& river = m_Bodies[uiRiver].m_Data;
    const plWaterBodySnapshot& receiver = m_Bodies[uiReceiver].m_Data;
    const bool bOcean = receiver.m_Descriptor.m_Type == plWaterBodyType::Ocean;
    const plWaterControlPoint& endPoint = bRiverEnd ? river.m_Descriptor.m_ControlPoints.PeekBack() : river.m_Descriptor.m_ControlPoints[0];

    // The river pushes out with its current, the receiver pushes back with its waves. Whichever is stronger owns more
    // of the mouth line, and how hard both push decides how much the mouth churns.
    const float fFlowScalar = river.m_Descriptor.m_fFlowSpeed * river.m_Profile.m_fFlowScale;
    const float fRiverPush = plMath::Abs(fFlowScalar) * plMath::Max(endPoint.m_fFlowScale, 0.0f);
    const float fWavePush = plMath::Max(receiver.m_Profile.m_fWaveAmplitude, 0.0f) * plMath::Max(receiver.m_Profile.m_fWindSpeed, 0.1f);
    const float fPushback = fWavePush / plMath::Max(fWavePush + fRiverPush, 0.0001f);
    // Water enters the receiver at a river's end and leaves it at a river's start, unless the flow speed is negative.
    const bool bInflow = bRiverEnd == (fFlowScalar >= 0.0f);
    const float fBlend = plMath::Max(junction.m_Data.m_fBlendDistance, 0.5f);
    const float fRiverWidth = endPoint.m_fLeftWidth + endPoint.m_fRightWidth;

    plWaterNetworkJoin& join = joins.ExpandAndGetRef();
    join.m_uiRiver = networkBodies.IndexOf(uiRiver);
    join.m_bRiverEnd = bRiverEnd;
    join.m_uiLake = bOcean ? plInvalidIndex : networkBodies.IndexOf(uiReceiver);
    join.m_uiOceanProfileIndex = static_cast<plUInt8>(plMath::Min<plUInt32>(uiReceiver, WATER_MAX_PROFILES - 1));
    join.m_fOceanHeight = receiver.m_Descriptor.m_fBaseHeight;
    if (bInflow)
    {
      join.m_fMixLengthRiver = fBlend * 0.4f;
      join.m_fMixLengthReceiver = bOcean ? plMath::Max(fBlend * 1.5f, fRiverWidth * 2.5f) : fBlend;
      join.m_fMouthWeight = plMath::Lerp(0.35f, 0.65f, fPushback);
    }
    else
    {
      // The receiver's water runs into the river: its look reaches up the river, and the river's hardly into it.
      join.m_fMixLengthRiver = fBlend;
      join.m_fMixLengthReceiver = bOcean ? plMath::Max(fBlend, fRiverWidth * 1.5f) : fBlend * 0.3f;
      join.m_fMouthWeight = 0.75f;
    }
    // The junction component has already checked its own snap radius. This one only has to cover the same ground.
    join.m_fSnapRadius = (junction.m_Data.m_vAnchorA - junction.m_Data.m_vAnchorB).GetLength() + fRiverWidth + 1.0f;
    join.m_fHeightTolerance = plMath::Max(junction.m_Data.m_fHeightTolerance, 0.01f);
    join.m_fFrontBreakup = plMath::Saturate(junction.m_Data.m_fFrontBreakup);

    JoinSource& source = joinSources.ExpandAndGetRef();
    source.m_uiJunction = uiJunction;
    source.m_uiRiverBody = uiRiver;
    source.m_uiReceiverBody = uiReceiver;
    source.m_fRiverPush = fRiverPush;
    source.m_fDirectionSign = bInflow ? 1.0f : -1.0f;
  }

  // Three levels of detail, each a conforming network of its own. A draft is the coarsest of them alone.
  constexpr plUInt32 uiLodCount = 3;
  const plUInt32 uiFirstLod = bDraft ? uiLodCount - 1 : 0;
  plWaterNetworkMesh meshes[uiLodCount];
  for (plUInt32 uiLod = uiFirstLod; uiLod < uiLodCount; ++uiLod)
    plWaterNetworkMesher::Build(bodies, joins, uiLod, meshes[uiLod]);

  for (plUInt32 i = 0; i < networkBodies.GetCount(); ++i)
  {
    plWaterBodySnapshot& body = m_Bodies[networkBodies[i]].m_Data;
    const plWaterNetworkPart& part = meshes[uiFirstLod].m_Parts[i];
    if (!part.m_bValid)
    {
      if (body.m_bGeometryValid)
        plLog::Warning("Water body {} cannot be meshed as it is now. It keeps its last mesh (revision {}) until its spline or profile is repaired.", networkBodies[i], body.m_uiGeometryRevision);
      else
        plLog::Warning("Water body {} cannot be meshed and is not drawn: {}.", networkBodies[i],
          body.m_Descriptor.m_Type == plWaterBodyType::Lake ? "its outline has to be a closed, flat loop that does not cross itself" : "its spline needs at least two points");
      continue;
    }
    if (part.m_uiFoldedTriangles > 0)
      plLog::Warning("Water body {}: the river bends more tightly than it is wide, and {} triangles were left out where it folds over itself. Widen the bend or narrow the river there.", networkBodies[i], part.m_uiFoldedTriangles);

    const plUInt32 uiRevision = body.m_uiGeometryRevision + 1;
    plHybridArray<plWaterFiniteMeshLod, 3> lods;
    bool bFailed = false;
    for (plUInt32 uiLod = uiFirstLod; uiLod < uiLodCount; ++uiLod)
    {
      const plWaterNetworkPart& lodPart = meshes[uiLod].m_Parts[i];
      if (!lodPart.m_bValid)
        break;

      plDynamicArray<plWaterGeometryVertex> volumeVertices;
      plDynamicArray<plUInt32> volumeIndices;
      if (!plWaterNetworkMesher::BuildVolume(lodPart.m_TopologyVertices, lodPart.m_TopologyIndices, body.m_Descriptor.m_fDefaultDepth, volumeVertices, volumeIndices))
      {
        bFailed = uiLod == uiFirstLod;
        break;
      }

      plStringBuilder sSurface;
      plStringBuilder sVolume;
      sSurface.SetFormat("SurfaceLod{}", uiLod);
      sVolume.SetFormat("VolumeLod{}", uiLod);
      plWaterFiniteMeshLod lod;
      // A junction triangle has one ordered pair of profile IDs. Batch those pairs once at bake time
      // so even a lake with several mouths can bind each neighbour's maps without bindless textures.
      plMap<plUInt16, plDynamicArray<plUInt32>> batches;
      for (plUInt32 tri = 0; tri + 2 < lodPart.m_Indices.GetCount(); tri += 3)
      {
        const auto& vertex = lodPart.m_Vertices[lodPart.m_Indices[tri]];
        const plUInt16 pair = static_cast<plUInt16>((vertex.m_uiProfileA << 8) | vertex.m_uiProfileB);
        batches[pair].PushBackRange(lodPart.m_Indices.GetArrayPtr().GetSubArray(tri, 3));
      }
      plDynamicArray<plUInt32> sortedIndices;
      sortedIndices.Reserve(lodPart.m_Indices.GetCount());
      for (auto it = batches.GetIterator(); it.IsValid(); ++it)
      {
        auto& range = lod.m_SurfaceRanges.ExpandAndGetRef();
        range.m_uiFirstPrimitive = sortedIndices.GetCount() / 3;
        range.m_uiPrimitiveCount = it.Value().GetCount() / 3;
        sortedIndices.PushBackRange(it.Value());
        for (plUInt32 side = 0; side < 2; ++side)
        {
          const plUInt32 index = (it.Key() >> (side == 0 ? 8 : 0)) & 255u;
          const auto& profile = index < m_Bodies.GetCount() && m_Bodies[index].m_bInUse ? m_Bodies[index].m_Data.m_Profile : body.m_Profile;
          if (!profile.m_sNormalTexture.IsEmpty())
            range.m_hNormal[side] = plResourceManager::LoadResource<plTexture2DResource>(profile.m_sNormalTexture);
          if (!profile.m_sFoamTexture.IsEmpty())
            range.m_hFoam[side] = plResourceManager::LoadResource<plTexture2DResource>(profile.m_sFoamTexture);
        }
      }
      lod.m_hSurfaceMesh = CreateFiniteWaterMesh(lodPart.m_Vertices, sortedIndices, body.m_Descriptor.m_uiNetworkId, uiRevision, sSurface);
      lod.m_hVolumeMesh = CreateFiniteWaterMesh(volumeVertices, volumeIndices, body.m_Descriptor.m_uiNetworkId, uiRevision, sVolume);
      if (!lod.m_hSurfaceMesh.IsValid() || !lod.m_hVolumeMesh.IsValid())
      {
        bFailed = uiLod == uiFirstLod;
        break;
      }
      lod.m_uiLevel = static_cast<plUInt8>(uiLod);
      lod.m_uiSurfacePrimitiveCount = lodPart.m_Indices.GetCount() / 3;
      lod.m_uiVolumePrimitiveCount = volumeIndices.GetCount() / 3;
      lod.m_fMaximumDistanceScale = uiLod == 0 ? 2.0f : (uiLod == 1 ? 6.0f : plMath::HighValue<float>());
      lods.PushBack(lod);
    }
    if (bFailed || lods.IsEmpty())
    {
      plLog::Warning("Water body {} produced a mesh that is invalid or too large. It keeps what it had.", networkBodies[i]);
      continue;
    }
    // The last level is used at any distance, whichever it is.
    lods.PeekBack().m_fMaximumDistanceScale = plMath::HighValue<float>();

    body.m_uiGeometryRevision = uiRevision;
    body.m_Vertices = part.m_TopologyVertices;
    body.m_Indices = part.m_TopologyIndices;
    m_Bodies[networkBodies[i]].m_RiverSections = part.m_Sections;
    body.m_FiniteMeshLods = lods;
    body.m_hSurfaceMesh = lods[0].m_hSurfaceMesh;
    body.m_hVolumeMesh = lods[0].m_hVolumeMesh;
    body.m_WorldBounds = plBoundingBox::MakeInvalid();
    for (const plWaterGeometryVertex& vertex : body.m_Vertices)
      body.m_WorldBounds.ExpandToInclude(vertex.m_vPosition);
    body.m_WorldBounds.Grow(plVec3(0.1f, 0.1f, body.m_Descriptor.m_fDefaultDepth + body.m_Profile.m_fWaveAmplitude * 2.0f));
    body.m_bGeometryValid = true;
  }

  // What each junction came to.
  for (plUInt32 uiJunction : networkJunctions)
  {
    JunctionSlot& junction = m_Junctions[uiJunction];
    const plUInt32 uiRevision = junction.m_RenderData.m_uiRevision + 1;
    junction.m_RenderData = plWaterJunctionRenderSnapshot();
    junction.m_RenderData.m_Descriptor = junction.m_Data;
    junction.m_RenderData.m_uiRevision = uiRevision;
  }
  for (plUInt32 uiJoin = 0; uiJoin < joins.GetCount(); ++uiJoin)
  {
    const JoinSource& source = joinSources[uiJoin];
    const plWaterNetworkJoin& join = joins[uiJoin];
    const plWaterNetworkJoinResult& result = meshes[uiFirstLod].m_Joins[uiJoin];
    plWaterJunctionRenderSnapshot& render = m_Junctions[source.m_uiJunction].m_RenderData;
    const plWaterBodySnapshot& receiver = m_Bodies[source.m_uiReceiverBody].m_Data;

    render.m_PrimaryBody = m_Bodies[source.m_uiRiverBody].m_Data.m_BodyId;
    render.m_SecondaryBody = receiver.m_BodyId;
    render.m_SecondaryType = receiver.m_Descriptor.m_Type;
    render.m_bRiverEnd = join.m_bRiverEnd;
    render.m_bValid = result.m_bValid && m_Bodies[source.m_uiRiverBody].m_Data.m_bGeometryValid && receiver.m_bGeometryValid;
    render.m_sProblem = result.m_sProblem;
    if (!result.m_bValid)
    {
      plLog::Warning("Water junction between bodies {} and {} was left out: {}", source.m_uiRiverBody, source.m_uiReceiverBody, result.m_sProblem);
      continue;
    }

    render.m_vMouthLeft = result.m_vMouthLeft;
    render.m_vMouthRight = result.m_vMouthRight;
    render.m_vInward = result.m_vInward;
    render.m_fMixLengthRiver = join.m_fMixLengthRiver;
    render.m_fMixLengthReceiver = join.m_fMixLengthReceiver;
    render.m_fMouthWeight = join.m_fMouthWeight;
    for (plUInt32 uiLod = uiFirstLod; uiLod < uiLodCount; ++uiLod)
    {
      const plWaterNetworkJoinResult& lodResult = meshes[uiLod].m_Joins[uiJoin];
      render.m_uiSharedVertexCount[uiLod] = lodResult.m_bValid ? lodResult.m_uiSharedVertexCount : 0;
      if (lodResult.m_bValid)
        render.m_fMaximumSeamError = plMath::Max(render.m_fMaximumSeamError, lodResult.m_fMaximumSeamError);
    }
    render.m_vCutoutCenter = result.m_vCutoutCenter;
    render.m_vCutoutDirection = result.m_vCutoutDirection;
    render.m_fCutoutHalfLength = result.m_fCutoutHalfLength;
    render.m_fStartHalfWidth = result.m_fCutoutStartHalfWidth;
    render.m_fEndHalfWidth = result.m_fCutoutEndHalfWidth;
    render.m_fCutoutHoldFraction = result.m_fCutoutHoldFraction;

    // The current that queries see in the receiver: a plume from the middle of the mouth line.
    const float fHalfWidth = (result.m_vMouthLeft - result.m_vMouthRight).GetLength() * 0.5f;
    render.m_vFlowFieldOrigin = ((result.m_vMouthLeft + result.m_vMouthRight) * 0.5f).GetAsVec2();
    render.m_vFlowFieldDirection = result.m_vInward;
    render.m_fFlowFieldLength = plMath::Clamp(plMath::Max(join.m_fMixLengthReceiver * 1.5f, fHalfWidth * 4.0f), 3.0f, 24.0f);
    render.m_fFlowFieldHalfWidth = plMath::Clamp(fHalfWidth * 1.35f, 0.75f, 12.0f);
    render.m_fFlowFieldSpeed = source.m_fRiverPush;
    render.m_fFlowFieldDirectionSign = source.m_fDirectionSign;
  }
}


bool plWaterWorldModule::TrySampleSurface(const plWaterSurfaceQuery& query, plWaterSurfaceResult& out_result) const
{
  return TrySampleSurfaceAtTick(query, GetSimulationTick(), out_result);
}

bool plWaterWorldModule::TrySampleSurfaceAtTime(const plWaterSurfaceQuery& query, plTime simulationTime, plWaterSurfaceResult& out_result) const
{
  const double fSeconds = plMath::Max(simulationTime.GetSeconds(), 0.0);
  const plUInt64 uiTick = static_cast<plUInt64>(plMath::Floor(fSeconds / s_fFixedStepSeconds));
  return TrySampleSurfaceAtTick(query, uiTick, out_result);
}

bool plWaterWorldModule::TrySampleSurfaceAtTick(const plWaterSurfaceQuery& query, plUInt64 uiSimulationTick, plWaterSurfaceResult& out_result) const
{
  PL_LOCK(m_Mutex);

  if (!query.m_vPosition.IsValid())
    return false;

  plInt16 iBestPriority = plMath::MinValue<plInt16>();
  plHybridArray<plWaterSurfaceResult, 4> candidates;

  for (const BodySlot& slot : m_Bodies)
  {
    const plInt16 iPriority = slot.m_Data.m_Descriptor.m_iPriority;
    if (iPriority < iBestPriority)
      continue;

    plWaterSurfaceResult candidate;
    if (!SampleBody(slot, query, uiSimulationTick, candidate))
      continue;

    if (iPriority > iBestPriority)
    {
      candidates.Clear();
      iBestPriority = iPriority;
    }
    candidates.PushBack(candidate);
  }

  const plUInt32 uiWinner = plWaterQueryPolicy::SelectSurface(candidates);
  if (uiWinner == plInvalidIndex)
    return false;

  plWaterSurfaceResult best = candidates[uiWinner];
  if (query.m_Flags.IsSet(plWaterQueryFlags::IncludeJunctions))
    ApplyJunctions(query, uiSimulationTick, best);

  best.m_uiNetworkId = ResolveConnectedNetworkId(best.m_BodyId);
  if (best.m_SecondaryBodyId.IsValid())
    best.m_uiSecondaryNetworkId = best.m_uiNetworkId;
  out_result = best;
  return true;
}

bool plWaterWorldModule::RaycastSurface(const plVec3& vStart, const plVec3& vDirection, float fDistance,
  plWaterSurfaceResult& out_result, float& out_fDistance) const
{
  if (!vStart.IsValid() || !vDirection.IsValid() || !vDirection.IsNormalized(0.001f) ||
      !plMath::IsFinite(fDistance) || fDistance <= 0.0f)
    return false;

  PL_LOCK(m_Mutex);
  bool bHit = false;
  float fClosest = fDistance;
  for (const BodySlot& slot : m_Bodies)
  {
    if (!slot.m_bInUse || !slot.m_Data.m_bGeometryValid || !slot.m_Data.m_WorldBounds.IsValid())
      continue;

    // Clip the search to this body's bounds without copying meshes or querying unrelated bodies at each step.
    plBoundingBox bounds = slot.m_Data.m_WorldBounds;
    if (m_bWindWaveQueries && slot.m_uiWindWaveKey != 0)
      bounds.Grow(plVec3(0.0f, 0.0f, plWaterSpectrum::GetCosmeticHeightBound(slot.m_Data.m_Profile)));
    float fBegin = 0.0f;
    float fEnd = fClosest;
    for (plUInt32 axis = 0; axis < 3; ++axis)
    {
      if (plMath::Abs(vDirection.GetData()[axis]) < 0.000001f)
      {
        if (vStart.GetData()[axis] < bounds.m_vMin.GetData()[axis] || vStart.GetData()[axis] > bounds.m_vMax.GetData()[axis])
          fEnd = -1.0f;
        continue;
      }
      const float a = (bounds.m_vMin.GetData()[axis] - vStart.GetData()[axis]) / vDirection.GetData()[axis];
      const float b = (bounds.m_vMax.GetData()[axis] - vStart.GetData()[axis]) / vDirection.GetData()[axis];
      fBegin = plMath::Max(fBegin, plMath::Min(a, b));
      fEnd = plMath::Min(fEnd, plMath::Max(a, b));
    }
    if (fBegin > fEnd)
      continue;

    plWaterSurfaceQuery query;
    auto Sample = [&](float t, plWaterSurfaceResult& result)
    {
      query.m_vPosition = vStart + vDirection * t;
      if (!SampleBody(slot, query, m_uiSimulationTick, result))
        return false;
      ApplyJunctions(query, m_uiSimulationTick, result);
      return true;
    };

    const plUInt32 steps = plMath::Max(1u, static_cast<plUInt32>(plMath::Ceil((fEnd - fBegin) / 0.1f)));
    plWaterSurfaceResult previous;
    bool bPreviousValid = false;
    float fPrevious = fBegin;
    for (plUInt32 i = 0; i <= steps; ++i)
    {
      float t = plMath::Lerp(fBegin, fEnd, static_cast<float>(i) / steps);
      plWaterSurfaceResult current;
      const bool bValid = Sample(t, current);
      if (bValid && bPreviousValid && (previous.m_fDepth < 0.0f) != (current.m_fDepth < 0.0f))
      {
        float a = fPrevious;
        float b = t;
        for (plUInt32 refine = 0; refine < 16 && b - a > 0.001f; ++refine)
        {
          const float mid = (a + b) * 0.5f;
          plWaterSurfaceResult middle;
          if (!Sample(mid, middle))
            break;
          if ((middle.m_fDepth < 0.0f) == (previous.m_fDepth < 0.0f))
            a = mid;
          else
            b = mid;
        }
        t = (a + b) * 0.5f;
        if (Sample(t, current))
        {
          out_result = current;
          fClosest = t;
          bHit = true;
          break;
        }
      }
      if (bValid && plMath::Abs(current.m_fDepth) <= 0.0001f)
      {
        out_result = current;
        fClosest = t;
        bHit = true;
        break;
      }
      previous = current;
      bPreviousValid = bValid;
      fPrevious = t;
    }
  }
  if (bHit)
  {
    out_fDistance = fClosest;
    out_result.m_uiNetworkId = ResolveConnectedNetworkId(out_result.m_BodyId);
    if (out_result.m_SecondaryBodyId.IsValid())
      out_result.m_uiSecondaryNetworkId = out_result.m_uiNetworkId;
  }
  return bHit;
}

bool plWaterWorldModule::SampleBody(const BodySlot& slot, const plWaterSurfaceQuery& query, plUInt64 uiSimulationTick,
  plWaterSurfaceResult& out_result, float* out_pColumnDepth, bool* out_pOutsideFootprint) const
{
  if (out_pOutsideFootprint)
    *out_pOutsideFootprint = false;
  const plWaterBodyDescriptor& body = slot.m_Data.m_Descriptor;
  if (!slot.m_bInUse || !slot.m_Data.m_bGeometryValid || !IsTypeEnabled(query, body.m_Type))
    return false;
  if (query.m_Flags.IsSet(plWaterQueryFlags::IncludeExclusionVolumes) && IsExcluded(slot, query))
    return false;

  float fSurfaceHeight = body.m_fBaseHeight;
  float fBodyDepth = body.m_fDefaultDepth;
  float fWaveAttenuation = 1.0f;
  plVec3 flow = plVec3::MakeZero();

  if (body.m_Type == plWaterBodyType::River)
  {
    plWaterRiverLocation location;
    if (!plWaterGeometry::FindClosestPointOnRiver(body.m_ControlPoints, query.m_vPosition.GetAsVec2(), location))
      return false;
    const float fBankWidth = location.m_fSignedLateralDistance >= 0.0f ? location.m_fLeftWidth : location.m_fRightWidth;
    if (location.m_fDistanceSquared > plMath::Square(plMath::Max(fBankWidth, 0.01f)))
    {
      if (out_pOutsideFootprint)
        *out_pOutsideFootprint = true;
      return false;
    }

    fSurfaceHeight = location.m_vCenter.z;
    fBodyDepth = plMath::Max(location.m_fDepth, 0.01f);
    flow = location.m_vTangent * (body.m_fFlowSpeed * location.m_fFlowScale);
    const float fDistanceToShore = location.m_fSignedLateralDistance >= 0.0f
                                     ? location.m_fLeftWidth - location.m_fSignedLateralDistance
                                     : location.m_fRightWidth + location.m_fSignedLateralDistance;
    fWaveAttenuation = plMath::SmoothStep(plMath::Max(fDistanceToShore, 0.0f), 0.0f,
      plMath::Max(slot.m_Data.m_Profile.m_fShoreWaveFadeDistance, 0.01f));
  }
  else if (body.m_Type == plWaterBodyType::Lake)
  {
    if (body.m_ControlPoints.GetCount() < 3)
      return false;

    plHybridArray<plVec3, 32> polygon;
    polygon.Reserve(body.m_ControlPoints.GetCount());
    fSurfaceHeight = 0.0f;
    for (const plWaterControlPoint& point : body.m_ControlPoints)
    {
      polygon.PushBack(point.m_vPosition);
      fSurfaceHeight += point.m_vPosition.z;
    }
    fSurfaceHeight /= static_cast<float>(body.m_ControlPoints.GetCount());
    if (!plWaterGeometry::IsPointInPolygonXY(polygon, query.m_vPosition.GetAsVec2()))
    {
      if (out_pOutsideFootprint)
        *out_pOutsideFootprint = true;
      return false;
    }

    float fDistanceToShoreSquared = plMath::HighValue<float>();
    for (plUInt32 i = 0; i < polygon.GetCount(); ++i)
    {
      const plVec2 a = polygon[i].GetAsVec2();
      const plVec2 b = polygon[(i + 1) % polygon.GetCount()].GetAsVec2();
      const plVec2 edge = b - a;
      const float fEdgeLengthSquared = edge.GetLengthSquared();
      const float t = fEdgeLengthSquared > plMath::SmallEpsilon<float>()
                        ? plMath::Clamp((query.m_vPosition.GetAsVec2() - a).Dot(edge) / fEdgeLengthSquared, 0.0f, 1.0f)
                        : 0.0f;
      fDistanceToShoreSquared = plMath::Min(fDistanceToShoreSquared,
        (query.m_vPosition.GetAsVec2() - (a + edge * t)).GetLengthSquared());
    }
    fWaveAttenuation = plMath::SmoothStep(plMath::Sqrt(fDistanceToShoreSquared), 0.0f,
      plMath::Max(slot.m_Data.m_Profile.m_fShoreWaveFadeDistance, 0.01f));
  }

  float fWaveHeight = 0.0f;
  plVec3 waveNormal = plVec3::MakeAxisZ();
  plVec3 waveVelocity = plVec3::MakeZero();
  if (query.m_Flags.IsSet(plWaterQueryFlags::IncludeWaves))
  {
    const plVec2 primaryDirection = body.m_Type == plWaterBodyType::River ? NormalizeOr(flow.GetAsVec2(), slot.m_Data.m_Profile.m_vWindDirection)
                                                                          : slot.m_Data.m_Profile.m_vWindDirection;
    plVec2 vStillPosition = query.m_vPosition.GetAsVec2();
    plWaterWindWaves* pWindWaves = slot.m_uiWindWaveKey != 0 && fWaveAttenuation > 0.0f && IncludesWindWaves(query) ? &AcquireWindWaves(slot) : nullptr;
    // The wind sea also moves the surface sideways. The swell is drawn at the point the water came from.
    if (pWindWaves != nullptr)
      vStillPosition = pWindWaves->FindStillPosition(vStillPosition, fWaveAttenuation, uiSimulationTick);

    EvaluateWaves(slot, vStillPosition, primaryDirection, fWaveAttenuation, uiSimulationTick, fWaveHeight, waveNormal, waveVelocity);

    if (pWindWaves != nullptr)
    {
      const plWaterWindWaves::Sample wind = pWindWaves->Evaluate(vStillPosition, uiSimulationTick);
      fWaveHeight += wind.m_vDisplacement.z * fWaveAttenuation;
      waveVelocity.z += wind.m_fVerticalVelocity * fWaveAttenuation;
      const plVec2 vGradient = waveNormal.GetAsVec2() / -waveNormal.z + wind.m_vGradient * fWaveAttenuation;
      waveNormal = plVec3(-vGradient.x, -vGradient.y, 1.0f).GetNormalized();
    }
  }

  fSurfaceHeight += fWaveHeight;
  const bool bOcean = body.m_Type == plWaterBodyType::Ocean;
  const float fColumnDepth = bOcean ? 100.0f : fBodyDepth;
  if (out_pColumnDepth)
    *out_pColumnDepth = fColumnDepth;

  out_result = plWaterSurfaceResult();
  out_result.m_BodyId = slot.m_Data.m_BodyId;
  out_result.m_hBodyObject = body.m_hOwnerObject;
  out_result.m_Type = body.m_Type;
  out_result.m_uiNetworkId = body.m_uiNetworkId;
  out_result.m_vSurfacePosition = plVec3(query.m_vPosition.x, query.m_vPosition.y, fSurfaceHeight);
  out_result.m_vSurfaceNormal = waveNormal;
  out_result.m_vFlowVelocity = flow * slot.m_Data.m_Profile.m_fFlowScale + waveVelocity;
  if (!plWaterQueryPolicy::SetDepth(query, fColumnDepth, bOcean, out_result))
    return false;
  out_result.m_fDensity = slot.m_Data.m_Profile.m_fDensity;
  out_result.m_fLinearDrag = slot.m_Data.m_Profile.m_fLinearDrag;
  out_result.m_fAngularDrag = slot.m_Data.m_Profile.m_fAngularDrag;
  out_result.m_uiSimulationTick = uiSimulationTick;
  return true;
}

bool plWaterWorldModule::IncludesWindWaves(const plWaterSurfaceQuery& query) const
{
  return m_bWindWaveQueries || query.m_Flags.IsSet(plWaterQueryFlags::IncludeWindWaves);
}

plWaterWindWaves& plWaterWorldModule::AcquireWindWaves(const BodySlot& slot) const
{
  ++m_uiWindWaveUses;
  for (WindWaveEntry& entry : m_WindWaves)
  {
    if (entry.m_pWaves->GetKey() == slot.m_uiWindWaveKey)
    {
      entry.m_uiLastUse = m_uiWindWaveUses;
      return *entry.m_pWaves;
    }
  }

  if (m_WindWaves.GetCount() == s_uiMaxWindWaves)
  {
    plUInt32 uiOldest = 0;
    for (plUInt32 i = 1; i < m_WindWaves.GetCount(); ++i)
    {
      if (m_WindWaves[i].m_uiLastUse < m_WindWaves[uiOldest].m_uiLastUse)
        uiOldest = i;
    }
    m_WindWaves.RemoveAtAndSwap(uiOldest);
  }

  WindWaveEntry& entry = m_WindWaves.ExpandAndGetRef();
  entry.m_pWaves = PL_DEFAULT_NEW(plWaterWindWaves, slot.m_Data.m_Profile);
  entry.m_uiLastUse = m_uiWindWaveUses;
  return *entry.m_pWaves;
}

void plWaterWorldModule::ReleaseUnusedWindWaves()
{
  for (plUInt32 i = m_WindWaves.GetCount(); i-- > 0;)
  {
    bool bUsed = false;
    for (const BodySlot& slot : m_Bodies)
      bUsed |= slot.m_bInUse && slot.m_uiWindWaveKey == m_WindWaves[i].m_pWaves->GetKey();
    if (!bUsed)
      m_WindWaves.RemoveAtAndSwap(i);
  }
}

void plWaterWorldModule::SetWindWaveQueries(bool bEnable)
{
  PL_LOCK(m_Mutex);
  m_bWindWaveQueries = bEnable;
}

float plWaterWorldModule::GetWindWaveResidual(plWaterBodyId bodyId) const
{
  PL_LOCK(m_Mutex);
  if (!IsBodyIdValid(bodyId) || m_Bodies[bodyId.m_uiIndex].m_uiWindWaveKey == 0)
    return 0.0f;
  return AcquireWindWaves(m_Bodies[bodyId.m_uiIndex]).GetResidualDeviation();
}

bool plWaterWorldModule::IsExcluded(const BodySlot& slot, const plWaterSurfaceQuery& query) const
{
  for (const ExclusionSlot& exclusion : m_Exclusions)
  {
    if (!exclusion.m_bInUse)
      continue;
    if (exclusion.m_Data.m_TargetBody.IsValid() && exclusion.m_Data.m_TargetBody != slot.m_Data.m_BodyId)
      continue;

    const plVec3 localPosition = exclusion.m_Data.m_GlobalTransform.GetInverse().TransformPosition(query.m_vPosition);
    const plVec3 halfExtents = exclusion.m_Data.m_vExtents * 0.5f;
    if (plMath::Abs(localPosition.x) <= halfExtents.x && plMath::Abs(localPosition.y) <= halfExtents.y && plMath::Abs(localPosition.z) <= halfExtents.z)
      return true;
  }
  return false;
}

void plWaterWorldModule::ApplyJunctions(const plWaterSurfaceQuery& query, plUInt64 uiSimulationTick, plWaterSurfaceResult& inout_result) const
{
  bool bFound = false;
  plWaterQueryPolicy::JunctionRank bestRank;
  plWaterSurfaceResult best;

  // Only a horizontal footprint miss can project to an attachment. An exclusion, invalid body,
  // type filter, finite bottom or vertical search limit at the query position is final.
  auto SampleMember = [&](const BodySlot& slot, const plVec3& anchor, plWaterSurfaceResult& result, float& column)
  {
    bool bOutside = false;
    if (SampleBody(slot, query, uiSimulationTick, result, &column, &bOutside))
      return true;
    if (!bOutside)
      return false;

    plWaterSurfaceQuery attachment = query;
    attachment.m_vPosition.x = anchor.x;
    attachment.m_vPosition.y = anchor.y;
    if (!SampleBody(slot, attachment, uiSimulationTick, result, &column))
      return false;
    result.m_vSurfacePosition.x = query.m_vPosition.x;
    result.m_vSurfacePosition.y = query.m_vPosition.y;
    return true;
  };

  for (const JunctionSlot& junction : m_Junctions)
  {
    const auto& desc = junction.m_Data;
    const bool bPrimaryA = inout_result.m_BodyId == desc.m_BodyA;
    if (!junction.m_bInUse || (!bPrimaryA && inout_result.m_BodyId != desc.m_BodyB) ||
        !IsBodyIdValid(desc.m_BodyA) || !IsBodyIdValid(desc.m_BodyB) || desc.m_BodyA == desc.m_BodyB)
      continue;

    const BodySlot& slotA = m_Bodies[desc.m_BodyA.m_uiIndex];
    const BodySlot& slotB = m_Bodies[desc.m_BodyB.m_uiIndex];
    const BodySlot& other = bPrimaryA ? slotB : slotA;
    const plVec2 delta = (query.m_vPosition - desc.m_vCenter).GetAsVec2();
    const float fBlendDistance = plMath::Max(desc.m_fBlendDistance, 0.01f);
    const float fRelativeDistance = delta.GetLengthSquared() / plMath::Square(fBlendDistance);
    const float fFlowInfluence = EvaluateJunctionFlowInfluence(junction.m_RenderData, query.m_vPosition.GetAsVec2());
    const bool bPlumeOnly = fRelativeDistance > 1.0f;
    if (bPlumeOnly && (inout_result.m_BodyId != junction.m_RenderData.m_SecondaryBody || fFlowInfluence <= 0.0f))
      continue;

    const plWaterQueryPolicy::JunctionRank rank{bPlumeOnly, bPlumeOnly ? -fFlowInfluence : fRelativeDistance, other.m_Data.m_Descriptor.m_uiNetworkId};
    if (bFound && !rank.Beats(bestRank))
      continue;

    plWaterSurfaceResult blend = inout_result;
    if (bPlumeOnly)
    {
      // A distant plume affects velocity only. Its source still has to be enabled at the original position.
      if (!other.m_Data.m_bGeometryValid || !IsTypeEnabled(query, other.m_Data.m_Descriptor.m_Type) ||
          (query.m_Flags.IsSet(plWaterQueryFlags::IncludeExclusionVolumes) && IsExcluded(other, query)))
        continue;
    }
    else
    {
      plWaterSurfaceResult a, b;
      float fColumnA = 0.0f, fColumnB = 0.0f;
      if (!SampleMember(slotA, desc.m_vAnchorA, a, fColumnA) || !SampleMember(slotB, desc.m_vAnchorB, b, fColumnB) ||
          plMath::Abs(a.m_vSurfacePosition.z - b.m_vSurfacePosition.z) > desc.m_fHeightTolerance)
        continue;

      const plVec2 direction = NormalizeOr(desc.m_vBlendDirection.GetAsVec2(), plVec2(1.0f, 0.0f));
      float t = plMath::Saturate(0.5f + delta.Dot(direction) / (2.0f * fBlendDistance));
      t = t * t * (3.0f - 2.0f * t);

      // Preserve the body selected by priority and height, even if it was authored as side B.
      blend.m_SecondaryBodyId = bPrimaryA ? b.m_BodyId : a.m_BodyId;
      blend.m_fProfileBlend = bPrimaryA ? t : 1.0f - t;
      blend.m_vSurfacePosition = plMath::Lerp(a.m_vSurfacePosition, b.m_vSurfacePosition, t);
      blend.m_vSurfaceNormal = plMath::Lerp(a.m_vSurfaceNormal, b.m_vSurfaceNormal, t);
      blend.m_vSurfaceNormal.NormalizeIfNotZero(plVec3::MakeAxisZ()).IgnoreResult();
      blend.m_vFlowVelocity = plMath::Lerp(a.m_vFlowVelocity, b.m_vFlowVelocity, t);
      blend.m_fDensity = plMath::Lerp(a.m_fDensity, b.m_fDensity, t);
      blend.m_fLinearDrag = plMath::Lerp(a.m_fLinearDrag, b.m_fLinearDrag, t);
      blend.m_fAngularDrag = plMath::Lerp(a.m_fAngularDrag, b.m_fAngularDrag, t);

      const bool bUnbounded = (a.m_Type == plWaterBodyType::Ocean && t < 1.0f) || (b.m_Type == plWaterBodyType::Ocean && t > 0.0f);
      if (!plWaterQueryPolicy::SetDepth(query, plMath::Lerp(fColumnA, fColumnB, t), bUnbounded, blend))
        continue;
    }

    if (fFlowInfluence > 0.0f)
    {
      const plVec2 inward = NormalizeOr(junction.m_RenderData.m_vFlowFieldDirection, plVec2(1.0f, 0.0f));
      const plVec2 fieldVelocity = inward * (junction.m_RenderData.m_fFlowFieldSpeed * junction.m_RenderData.m_fFlowFieldDirectionSign);
      const plVec2 velocity = blend.m_vFlowVelocity.GetAsVec2() * (1.0f - fFlowInfluence) + fieldVelocity * fFlowInfluence;
      blend.m_vFlowVelocity.x = velocity.x;
      blend.m_vFlowVelocity.y = velocity.y;
    }

    best = blend;
    bestRank = rank;
    bFound = true;
  }

  if (bFound)
    inout_result = best;
}

plUInt64 plWaterWorldModule::ResolveConnectedNetworkId(plWaterBodyId bodyId) const
{
  if (!IsBodyIdValid(bodyId))
    return 0;

  if (m_Junctions.IsEmpty())
    return m_Bodies[bodyId.m_uiIndex].m_Data.m_Descriptor.m_uiNetworkId;
  plHybridArray<plUInt8, 64> visited;
  visited.SetCount(m_Bodies.GetCount(), 0);
  plHybridArray<plWaterBodyId, 16> stack;
  stack.PushBack(bodyId);
  plUInt64 uiNetworkId = plMath::MaxValue<plUInt64>();

  while (!stack.IsEmpty())
  {
    const plWaterBodyId current = stack.PeekBack();
    stack.PopBack();
    if (!IsBodyIdValid(current) || visited[current.m_uiIndex] != 0)
      continue;

    visited[current.m_uiIndex] = 1;
    uiNetworkId = plMath::Min(uiNetworkId, m_Bodies[current.m_uiIndex].m_Data.m_Descriptor.m_uiNetworkId);
    for (const JunctionSlot& junction : m_Junctions)
    {
      if (!junction.m_bInUse)
        continue;
      if (junction.m_Data.m_BodyA == current && IsBodyIdValid(junction.m_Data.m_BodyB))
        stack.PushBack(junction.m_Data.m_BodyB);
      else if (junction.m_Data.m_BodyB == current && IsBodyIdValid(junction.m_Data.m_BodyA))
        stack.PushBack(junction.m_Data.m_BodyA);
    }
  }

  return uiNetworkId == plMath::MaxValue<plUInt64>() ? 0 : uiNetworkId;
}

void plWaterWorldModule::EvaluateWaves(const BodySlot& slot, const plVec2& position,
  const plVec2& primaryDirection, float fAmplitudeScale, plUInt64 uiSimulationTick,
  float& out_fHeight, plVec3& out_normal, plVec3& out_velocity)
{
  out_fHeight = 0.0f;
  out_normal = plVec3::MakeAxisZ();
  out_velocity = plVec3::MakeZero();

  const auto& profile = slot.m_Data.m_Profile;
  const plUInt32 uiWaveCount = plMath::Clamp<plUInt32>(profile.m_uiCpuWaveCount, 1, 16);
  const plVec2 wind = NormalizeOr(primaryDirection, NormalizeOr(profile.m_vWindDirection, plVec2(1.0f, 0.0f)));
  const plAngle baseAngle = plMath::ATan2(wind.y, wind.x);
  float fWeightSum = 0.0f;
  plVec2 derivative = plVec2::MakeZero();
  float fVerticalVelocity = 0.0f;

  for (plUInt32 i = 0; i < uiWaveCount; ++i)
  {
    const plVec4& component = slot.m_Swell[i];
    const float fWeight = component.w;
    fWeightSum += fWeight;
    const float fAngle = baseAngle.GetRadian() + component.x;
    const plVec2 direction(plMath::Cos(plAngle::MakeFromRadian(fAngle)), plMath::Sin(plAngle::MakeFromRadian(fAngle)));
    const float k = component.y;
    const float omega = plMath::Sqrt(9.81f * k);
    const float phase = k * direction.Dot(position) - plWaterSpectrum::ComputePhase(slot.m_uiSwellSteps[i], uiSimulationTick) + component.z;
    const float fAmplitude = profile.m_fWaveAmplitude * plMath::Saturate(fAmplitudeScale) * fWeight;
    const float fSin = plMath::Sin(plAngle::MakeFromRadian(phase));
    const float fCos = plMath::Cos(plAngle::MakeFromRadian(phase));

    out_fHeight += fAmplitude * fSin;
    derivative += direction * (fAmplitude * k * fCos * profile.m_fWaveSteepness);
    fVerticalVelocity += -fAmplitude * omega * fCos;
  }

  if (fWeightSum > 0.0f)
  {
    out_fHeight /= fWeightSum;
    derivative /= fWeightSum;
    fVerticalVelocity /= fWeightSum;
  }

  out_normal = plVec3(-derivative.x, -derivative.y, 1.0f);
  out_normal.NormalizeIfNotZero(plVec3::MakeAxisZ()).IgnoreResult();
  out_velocity.z = fVerticalVelocity;
}

plUInt64 plWaterWorldModule::GetSimulationTick() const
{
  PL_LOCK(m_Mutex);
  return m_uiSimulationTick;
}

plTime plWaterWorldModule::GetFixedSimulationStep() const
{
  return plTime::MakeFromSeconds(s_fFixedStepSeconds);
}

void plWaterWorldModule::AddInteraction(plWaterInteraction interaction)
{
  PL_LOCK(m_Mutex);
  if (interaction.m_uiSimulationTick == 0)
    interaction.m_uiSimulationTick = m_uiSimulationTick;
  interaction.m_uiSequence = 0;
  m_PendingInteractions.PushBack(interaction);
}

void plWaterWorldModule::FlushPendingInteractions()
{
  plDynamicArray<plWaterInteraction> finalized;
  {
    PL_LOCK(m_Mutex);
    if (m_PendingInteractions.IsEmpty())
      return;

    m_PendingInteractions.Sort([](const plWaterInteraction& a, const plWaterInteraction& b)
      {
        if (a.m_uiSimulationTick != b.m_uiSimulationTick) return a.m_uiSimulationTick < b.m_uiSimulationTick;
        if (a.m_uiSourceStableId != b.m_uiSourceStableId) return a.m_uiSourceStableId < b.m_uiSourceStableId;
        return a.m_uiSourceSequence < b.m_uiSourceSequence;
      });

    finalized = std::move(m_PendingInteractions);
    m_PendingInteractions.Clear();
    for (plWaterInteraction& interaction : finalized)
    {
      interaction.m_uiSequence = m_uiNextInteractionSequence++;
      m_Interactions.PushBack(interaction);
    }
    while (m_Interactions.GetCount() > 1024)
      m_Interactions.RemoveAtAndCopy(0);
  }

  for (const plWaterInteraction& interaction : finalized)
    m_InteractionEvents.Broadcast(interaction);
}

plUInt64 plWaterWorldModule::CopyInteractionsSince(plUInt64 uiAfterSequence, plDynamicArray<plWaterInteraction>& out_interactions) const
{
  PL_LOCK(m_Mutex);
  out_interactions.Clear();
  for (const plWaterInteraction& interaction : m_Interactions)
  {
    if (interaction.m_uiSequence > uiAfterSequence)
      out_interactions.PushBack(interaction);
  }
  return m_Interactions.IsEmpty() ? uiAfterSequence : m_Interactions.PeekBack().m_uiSequence;
}

bool plWaterWorldModule::IsBodyIdValid(plWaterBodyId bodyId) const
{
  return bodyId.IsValid() && bodyId.m_uiIndex < m_Bodies.GetCount() && m_Bodies[bodyId.m_uiIndex].m_bInUse &&
         m_Bodies[bodyId.m_uiIndex].m_uiGeneration == bodyId.m_uiGeneration;
}

PL_STATICLINK_FILE(WaterPlugin, WaterPlugin_World_Implementation_WaterWorldModule);
