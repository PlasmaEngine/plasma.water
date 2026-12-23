#include <WaterTest/WaterTestPCH.h>

#include <Core/Graphics/Geometry.h>
#include <Core/ResourceManager/ResourceManager.h>
#include <Foundation/Configuration/CVar.h>
#include <Foundation/IO/FileSystem/FileSystem.h>
#include <Foundation/IO/FileSystem/FileWriter.h>
#include <Foundation/System/EnvironmentVariableUtils.h>
#include <Foundation/Types/TagRegistry.h>
#include <RendererCore/Components/FogComponent.h>
#include <RendererCore/Components/SplineComponent.h>
#include <RendererCore/Lights/AmbientLightComponent.h>
#include <RendererCore/Lights/DirectionalLightComponent.h>
#include <RendererCore/Lights/PointLightComponent.h>
#include <RendererCore/Lights/SkyAtmosphereComponent.h>
#include <RendererCore/Lights/SkyLightComponent.h>
#include <RendererCore/Meshes/MeshComponent.h>
#include <RendererCore/Meshes/MeshResource.h>
#include <RendererCore/Pipeline/RenderPipeline.h>
#include <RendererCore/Pipeline/RenderPipelineInjection.h>
#include <RendererCore/Pipeline/View.h>
#include <RendererCore/RenderContext/BindGroupBuilder.h>
#include <RendererCore/RenderContext/RenderContext.h>
#include <RendererCore/RenderWorld/RenderWorld.h>
#include <RendererFoundation/CommandEncoder/CommandEncoder.h>
#include <RendererFoundation/Device/Device.h>
#include <RendererFoundation/Profiling/Profiling.h>
#include <RendererFoundation/Resources/ReadbackHelper.h>
#include <Texture/Image/ImageConversion.h>
#include <WaterPlugin/Components/WaterBodyComponent.h>
#include <WaterPlugin/Components/WaterInteractorComponent.h>
#include <WaterPlugin/Components/WaterJunctionComponent.h>
#include <WaterPlugin/Rendering/WaterFrameData.h>
#include <WaterPlugin/Rendering/WaterQuality.h>
#include <WaterPlugin/Rendering/WaterSpectrum.h>
#include <WaterPlugin/Rendering/WaterSurfacePass.h>
#include <WaterPlugin/Resources/WaterProfileResource.h>
#include <WaterPlugin/World/WaterWorldModule.h>
#include <WaterTest/WaterGalleryTest.h>

static plGameEngineTestWaterGallery s_GameEngineTestWaterGallery;

namespace
{
  const plVec3 s_vUp(0.0f, 0.0f, 1.0f);

  /// The boat of the bay goes along +y.
  constexpr float s_fBoatSpeed = 8.0f;
  const plVec2 s_vBoatStart(22.0f, -90.0f);

  // The three presets of the package (Assets/Water/DefaultProfiles), written out because profile assets are not
  // transformed for this test project. Values that are not set here are the descriptor's defaults, as in the assets.
  plWaterProfileResourceDescriptor MakeOceanProfile(float fAmplitude, float fWindSpeed, float fWavelength)
  {
    plWaterProfileResourceDescriptor profile;
    profile.m_SpectrumMode = plWaterWaveSpectrumMode::JONSWAP;
    profile.m_uiGpuCascadeCount = 3;
    profile.m_fWaveAmplitude = fAmplitude;
    profile.m_fWindSpeed = fWindSpeed;
    profile.m_fBaseWavelength = fWavelength;
    profile.m_fWaveSteepness = 0.24f;
    profile.m_vWindDirection = plVec2(0.8f, 0.6f);
    profile.m_fFiniteMeshCellSize = 1.0f;
    profile.m_ShallowColor = plColor(0.10f, 0.55f, 0.52f, 0.55f);
    profile.m_DeepColor = plColor(0.01f, 0.16f, 0.18f, 0.90f);
    profile.m_vAbsorption = plVec3(0.12f, 0.04f, 0.02f);
    profile.m_vScattering = plVec3(0.02f, 0.08f, 0.09f);
    profile.m_fRefractionDepth = 4.0f;
    profile.m_fFoamStrength = 0.4f;
    profile.m_fSunGlitterStrength = 0.5f;
    profile.m_fReflectedCaustics = 0.0f;
    return profile;
  }

  /// The Ocean preset as shipped: amplitude 0.14 m, wind 0.7, wavelength 12 m.
  plWaterProfileResourceDescriptor MakeOceanProfile()
  {
    return MakeOceanProfile(0.14f, 0.7f, 12.0f);
  }

  plWaterProfileResourceDescriptor MakeLakeProfile()
  {
    plWaterProfileResourceDescriptor profile;
    profile.m_SpectrumMode = plWaterWaveSpectrumMode::Analytic;
    profile.m_uiGpuCascadeCount = 2;
    profile.m_fWaveAmplitude = 0.11f;
    profile.m_fBaseWavelength = 8.0f;
    profile.m_fWindSpeed = 1.2f;
    profile.m_fWaveSteepness = 0.16f;
    profile.m_fShoreWaveFadeDistance = 1.5f;
    profile.m_ShallowColor = plColor(0.055f, 0.39f, 0.48f, 0.58f);
    profile.m_DeepColor = plColor(0.008f, 0.065f, 0.12f, 0.96f);
    profile.m_vAbsorption = plVec3(0.24f, 0.055f, 0.018f);
    profile.m_vScattering = plVec3(0.015f, 0.045f, 0.065f);
    profile.m_fRoughness = 0.065f;
    profile.m_fEnvironmentReflectionWeight = 1.15f;
    profile.m_fRefractionDepth = 6.0f;
    profile.m_fFoamStrength = 0.18f;
    profile.m_fSunGlitterStrength = 0.48f;
    return profile;
  }

  plWaterProfileResourceDescriptor MakeRiverProfile()
  {
    plWaterProfileResourceDescriptor profile;
    profile.m_SpectrumMode = plWaterWaveSpectrumMode::Analytic;
    profile.m_uiGpuCascadeCount = 1;
    profile.m_fWaveAmplitude = 0.07f;
    profile.m_fBaseWavelength = 4.5f;
    profile.m_fWindSpeed = 2.0f;
    profile.m_fWaveSteepness = 0.18f;
    profile.m_fFlowScale = 1.35f;
    profile.m_fShoreWaveFadeDistance = 0.75f;
    profile.m_ShallowColor = plColor(0.07f, 0.43f, 0.39f, 0.48f);
    profile.m_DeepColor = plColor(0.012f, 0.12f, 0.13f, 0.88f);
    profile.m_vAbsorption = plVec3(0.18f, 0.045f, 0.025f);
    profile.m_vScattering = plVec3(0.015f, 0.045f, 0.065f);
    profile.m_fEnvironmentReflectionWeight = 0.8f;
    profile.m_fRefractionDepth = 2.5f;
    profile.m_fFoamStrength = 0.28f;
    profile.m_fSunGlitterStrength = 0.12f;
    return profile;
  }

  /// Mean absolute difference of two screenshots, 0..1, and the fraction of pixels that differ by more than 4/255.
  bool CompareImages(const plImage& a, const plImage& b, float& out_fMean, float& out_fChangedFraction)
  {
    plImage ia, ib;
    if (plImageConversion::Convert(a, ia, plImageFormat::R8G8B8A8_UNORM).Failed() || plImageConversion::Convert(b, ib, plImageFormat::R8G8B8A8_UNORM).Failed())
      return false;
    if (ia.GetWidth() != ib.GetWidth() || ia.GetHeight() != ib.GetHeight() || ia.GetWidth() == 0)
      return false;

    plUInt64 uiSum = 0;
    plUInt64 uiChanged = 0;
    const plUInt64 uiPixels = static_cast<plUInt64>(ia.GetWidth()) * ia.GetHeight();
    for (plUInt32 y = 0; y < ia.GetHeight(); ++y)
    {
      const plUInt8* pa = ia.GetPixelPointer<plUInt8>(0, 0, 0, 0, y);
      const plUInt8* pb = ib.GetPixelPointer<plUInt8>(0, 0, 0, 0, y);
      for (plUInt32 x = 0; x < ia.GetWidth(); ++x)
      {
        plUInt32 uiPixel = 0;
        for (plUInt32 c = 0; c < 3; ++c)
        {
          uiPixel += static_cast<plUInt32>(plMath::Abs(static_cast<plInt32>(pa[x * 4 + c]) - static_cast<plInt32>(pb[x * 4 + c])));
        }
        uiSum += uiPixel;
        uiChanged += uiPixel > 12 ? 1 : 0;
      }
    }

    out_fMean = static_cast<float>(static_cast<double>(uiSum) / (static_cast<double>(uiPixels) * 3.0 * 255.0));
    out_fChangedFraction = static_cast<float>(static_cast<double>(uiChanged) / static_cast<double>(uiPixels));
    return true;
  }

  /// Distance from a point to a polyline in the XY plane, and how far along the line (0..1 by length) the closest point is.
  float DistanceToPolyline(plArrayPtr<const plVec3> line, const plVec2& vPoint, float& out_fAlong)
  {
    float fTotal = 0.0f;
    for (plUInt32 i = 0; i + 1 < line.GetCount(); ++i)
      fTotal += (line[i + 1].GetAsVec2() - line[i].GetAsVec2()).GetLength();

    float fBest = plMath::HighValue<float>();
    float fWalked = 0.0f;
    out_fAlong = 0.0f;
    for (plUInt32 i = 0; i + 1 < line.GetCount(); ++i)
    {
      const plVec2 a = line[i].GetAsVec2();
      const plVec2 ab = line[i + 1].GetAsVec2() - a;
      const float fLength = ab.GetLength();
      const float t = plMath::Saturate((vPoint - a).Dot(ab) / plMath::Max(fLength * fLength, 0.0001f));
      const float fDistance = (vPoint - (a + ab * t)).GetLength();
      if (fDistance < fBest)
      {
        fBest = fDistance;
        out_fAlong = (fWalked + fLength * t) / plMath::Max(fTotal, 0.0001f);
      }
      fWalked += fLength;
    }
    return fBest;
  }

  /// The z of a polyline at a position given as a fraction of its XY length.
  float HeightAlongPolyline(plArrayPtr<const plVec3> line, float fAlong)
  {
    float fTotal = 0.0f;
    for (plUInt32 i = 0; i + 1 < line.GetCount(); ++i)
      fTotal += (line[i + 1].GetAsVec2() - line[i].GetAsVec2()).GetLength();

    float fTarget = fAlong * fTotal;
    for (plUInt32 i = 0; i + 1 < line.GetCount(); ++i)
    {
      const float fLength = (line[i + 1].GetAsVec2() - line[i].GetAsVec2()).GetLength();
      if (fTarget <= fLength || i + 2 == line.GetCount())
        return plMath::Lerp(line[i].z, line[i + 1].z, plMath::Saturate(fTarget / plMath::Max(fLength, 0.0001f)));
      fTarget -= fLength;
    }
    return line[line.GetCount() - 1].z;
  }

  /// Rounds the corners of an open polyline by cutting each one three times (Chaikin). The end points stay.
  void RoundCorners(plArrayPtr<const plVec3> line, plDynamicArray<plVec3>& out_line)
  {
    out_line = line;
    for (plUInt32 uiPass = 0; uiPass < 3; ++uiPass)
    {
      plDynamicArray<plVec3> next;
      next.PushBack(out_line[0]);
      for (plUInt32 i = 0; i + 1 < out_line.GetCount(); ++i)
      {
        if (i > 0)
          next.PushBack(plMath::Lerp(out_line[i], out_line[i + 1], 0.25f));
        if (i + 2 < out_line.GetCount())
          next.PushBack(plMath::Lerp(out_line[i], out_line[i + 1], 0.75f));
      }
      next.PushBack(out_line.PeekBack());
      out_line = next;
    }
  }

  /// Signed distance to an axis aligned rectangle in the XY plane: negative inside.
  float DistanceToRect(const plVec2& vMin, const plVec2& vMax, const plVec2& vPoint)
  {
    const plVec2 vCenter = (vMin + vMax) * 0.5f;
    const plVec2 vHalf = (vMax - vMin) * 0.5f;
    const plVec2 d(plMath::Abs(vPoint.x - vCenter.x) - vHalf.x, plMath::Abs(vPoint.y - vCenter.y) - vHalf.y);
    const float fOutside = plVec2(plMath::Max(d.x, 0.0f), plMath::Max(d.y, 0.0f)).GetLength();
    return fOutside + plMath::Min(plMath::Max(d.x, d.y), 0.0f);
  }

  void SetCVarBool(const char* szName, bool bValue)
  {
    if (auto* pCVar = static_cast<plCVarBool*>(plCVar::FindCVarByName(szName)))
    {
      *pCVar = bValue;
    }
    else
    {
      PL_TEST_FAILURE("CVar not found", "%s", szName);
    }
  }
} // namespace

//////////////////////////////////////////////////////////////////////////

plWaterGalleryApplication::plWaterGalleryApplication()
  : plWaterTestApplication("WaterGallery")
{
}

plUniquePtr<plGameStateBase> plWaterGalleryApplication::CreateGameState()
{
  // The plain test game state plus access to the camera and the view mode. It keeps the project's main pipeline.
  return PL_DEFAULT_NEW(plWaterRenderingTestGameState);
}

void plWaterGalleryApplication::BeforeHighLevelSystemsShutdown()
{
  m_hBoxMesh.Invalidate();
  m_TerrainMeshes.Clear();
  plWaterTestApplication::BeforeHighLevelSystemsShutdown();
}

plGameObject* plWaterGalleryApplication::AddBox(const char* szName, const plVec3& vCenter, const plVec3& vSize, const plColor& color, const plQuat& qRotation)
{
  if (!m_hBoxMesh.IsValid())
  {
    plGeometry geometry;
    geometry.AddBox(plVec3(1.0f), true);
    geometry.ComputeTangents();

    plMeshResourceDescriptor descriptor;
    plMeshBufferResourceDescriptor& meshBuffer = descriptor.MeshBufferDesc();
    meshBuffer.AddCommonStreams();
    meshBuffer.AllocateStreamsFromGeometry(geometry, plGALPrimitiveTopology::Triangles);
    descriptor.AddSubMesh(meshBuffer.GetPrimitiveCount(), 0, 0);
    descriptor.SetMaterial(0, "{ 7c71fc2d-2a1a-4938-9305-f3a0f26d73cc }"); // LitStandard
    descriptor.ComputeBounds();
    m_hBoxMesh = plResourceManager::GetOrCreateResource<plMeshResource>("GameEngineTest/WaterGallery/Box", std::move(descriptor), "Water gallery box");
  }

  plGameObjectDesc desc;
  desc.m_sName.Assign(szName);
  desc.m_LocalPosition = vCenter;
  desc.m_LocalScaling = vSize;
  desc.m_LocalRotation = qRotation;
  desc.m_Tags.Set(plTagRegistry::GetGlobalRegistry().RegisterTag("CastShadow"));
  plGameObject* pObject = nullptr;
  m_pWorld->CreateObject(desc, pObject);

  plMeshComponent* pMesh = nullptr;
  m_pWorld->GetOrCreateComponentManager<plMeshComponentManager>()->CreateComponent(pObject, pMesh);
  pMesh->SetMesh(m_hBoxMesh);
  pMesh->SetColor(color);
  return pObject;
}

void plWaterGalleryApplication::AddBoat()
{
  // The hull is an outline at deck height that narrows towards the keel, with its bow at +y.
  const plVec2 outline[] = {plVec2(-1.0f, -3.4f), plVec2(1.0f, -3.4f), plVec2(1.2f, 0.2f), plVec2(0.75f, 2.4f), plVec2(0.0f, 4.0f), plVec2(-0.75f, 2.4f), plVec2(-1.2f, 0.2f)};
  constexpr plUInt32 uiCorners = PL_ARRAY_SIZE(outline);

  plGeometry geometry;
  auto addFace = [&geometry](plArrayPtr<const plVec3> corners)
  {
    const plVec3 vNormal = (corners[1] - corners[0]).CrossRH(corners[2] - corners[0]).GetNormalized();
    plHybridArray<plUInt32, 8> indices;
    for (const plVec3& vCorner : corners)
      indices.PushBack(geometry.AddVertex(vCorner, vNormal, plVec2(vCorner.x, vCorner.y)));
    geometry.AddPolygon(indices, false);
  };

  plHybridArray<plVec3, 8> deck;
  for (plUInt32 i = 0; i < uiCorners; ++i)
  {
    const plVec2 a = outline[i];
    const plVec2 b = outline[(i + 1) % uiCorners];
    deck.PushBack(a.GetAsVec3(0.75f));
    const plVec3 side[] = {(a * 0.65f).GetAsVec3(-0.55f), (b * 0.65f).GetAsVec3(-0.55f), b.GetAsVec3(0.75f), a.GetAsVec3(0.75f)};
    addFace(side);
  }
  addFace(deck);
  geometry.TriangulatePolygons();
  geometry.ComputeTangents();

  plMeshResourceDescriptor descriptor;
  plMeshBufferResourceDescriptor& meshBuffer = descriptor.MeshBufferDesc();
  meshBuffer.AddCommonStreams();
  meshBuffer.AllocateStreamsFromGeometry(geometry, plGALPrimitiveTopology::Triangles);
  descriptor.AddSubMesh(meshBuffer.GetPrimitiveCount(), 0, 0);
  descriptor.SetMaterial(0, "{ 7c71fc2d-2a1a-4938-9305-f3a0f26d73cc }"); // LitStandard
  descriptor.ComputeBounds();

  plStringBuilder sResource;
  sResource.SetFormat("GameEngineTest/WaterGallery/Hull{}", m_uiTerrainCounter++);
  plMeshResourceHandle hMesh = plResourceManager::CreateResource<plMeshResource>(sResource, std::move(descriptor), "Water gallery hull");
  m_TerrainMeshes.PushBack(hMesh);

  plGameObjectDesc desc;
  desc.m_sName.Assign("Boat");
  desc.m_bDynamic = true;
  desc.m_LocalPosition = s_vBoatStart.GetAsVec3(0.0f);
  desc.m_Tags.Set(plTagRegistry::GetGlobalRegistry().RegisterTag("CastShadow"));
  plGameObject* pBoat = nullptr;
  m_hBoat = m_pWorld->CreateObject(desc, pBoat);

  plMeshComponent* pMesh = nullptr;
  m_pWorld->GetOrCreateComponentManager<plMeshComponentManager>()->CreateComponent(pBoat, pMesh);
  pMesh->SetMesh(hMesh);
  pMesh->SetColor(plColor(0.75f, 0.76f, 0.74f));

  plWaterInteractorComponent* pInteractor = nullptr;
  m_pWorld->GetOrCreateComponentManager<plWaterInteractorComponentManager>()->CreateComponent(pBoat, pInteractor);
  pInteractor->SetRadius(1.2f);
  pInteractor->SetInteractionType(plWaterInteractionType::BowWake);

  plGameObject* parts[] = {
    AddBox("Cabin", plVec3(0.0f, -0.6f, 1.35f), plVec3(1.5f, 2.2f, 1.2f), plColor(0.55f, 0.09f, 0.05f)),
    AddBox("Roof", plVec3(0.0f, -0.6f, 2.0f), plVec3(1.8f, 2.6f, 0.12f), plColor(0.75f, 0.76f, 0.74f)),
    AddBox("Engine", plVec3(0.0f, -3.5f, 0.6f), plVec3(0.5f, 0.45f, 1.1f), plColor(0.03f, 0.03f, 0.035f)),
  };
  for (plGameObject* pPart : parts)
  {
    pPart->MakeDynamic();
    pBoat->AddChild(pPart->GetHandle(), plTransformPreservation::PreserveLocal);
  }
}

void plWaterGalleryApplication::AddBuoy(const plVec2& vPosition, bool bDrawnSea)
{
  const plColor color = bDrawnSea ? plColor(0.7f, 0.1f, 0.01f) : plColor(0.55f, 0.55f, 0.55f);
  plGameObjectDesc desc;
  desc.m_sName.Assign("Buoy");
  desc.m_bDynamic = true;
  desc.m_LocalPosition = vPosition.GetAsVec3(0.0f);
  plGameObject* pBuoy = nullptr;
  Buoy& buoy = m_Buoys.ExpandAndGetRef();
  buoy.m_hObject = m_pWorld->CreateObject(desc, pBuoy);
  buoy.m_vPosition = vPosition;
  buoy.m_bDrawnSea = bDrawnSea;

  // The dark band marks the waterline.
  plGameObject* parts[] = {
    AddBox("Float", plVec3(0.0f, 0.0f, 0.0f), plVec3(0.9f, 0.9f, 0.7f), color),
    AddBox("Waterline", plVec3(0.0f, 0.0f, 0.0f), plVec3(0.94f, 0.94f, 0.08f), plColor(0.01f, 0.01f, 0.01f)),
    AddBox("Mast", plVec3(0.0f, 0.0f, 0.9f), plVec3(0.12f, 0.12f, 1.2f), color),
  };
  for (plGameObject* pPart : parts)
  {
    pPart->MakeDynamic();
    pBuoy->AddChild(pPart->GetHandle(), plTransformPreservation::PreserveLocal);
  }
}

bool plWaterGalleryApplication::SampleSurface(const plVec2& vPosition, bool bDrawnSea, plWaterSurfaceResult& out_result) const
{
  const auto* pModule = m_pWorld->GetModuleReadOnly<plWaterWorldModule>();
  plWaterSurfaceQuery query;
  query.m_vPosition = vPosition.GetAsVec3(0.0f);
  query.m_Flags.AddOrRemove(plWaterQueryFlags::IncludeWindWaves, bDrawnSea);
  return pModule != nullptr && pModule->TrySampleSurfaceAtTick(query, pModule->GetSimulationTick() + 1, out_result);
}

void plWaterGalleryApplication::UpdateBay()
{
  if (m_hBoat.IsInvalidated())
    return;

  PL_LOCK(m_pWorld->GetWriteMarker());
  ++m_uiBoatFrame;

  plWaterSurfaceResult sample;
  for (const Buoy& buoy : m_Buoys)
  {
    plGameObject* pObject = nullptr;
    if (m_pWorld->TryGetObject(buoy.m_hObject, pObject) && SampleSurface(buoy.m_vPosition, buoy.m_bDrawnSea, sample))
      pObject->SetGlobalPosition(buoy.m_vPosition.GetAsVec3(sample.m_vSurfacePosition.z));
  }

  plGameObject* pBoat = nullptr;
  if (!m_pWorld->TryGetObject(m_hBoat, pBoat))
    return;

  // The hull rests on four points of the drawn sea.
  const plVec2 vCenter = s_vBoatStart + plVec2(0.0f, s_fBoatSpeed * m_uiBoatFrame / 60.0f);
  const plVec2 offsets[] = {plVec2(0.0f, 2.8f), plVec2(0.0f, -2.8f), plVec2(1.0f, 0.0f), plVec2(-1.0f, 0.0f)};
  float fHeights[4] = {};
  for (plUInt32 i = 0; i < 4; ++i)
  {
    if (SampleSurface(vCenter + offsets[i], true, sample))
      fHeights[i] = sample.m_vSurfacePosition.z;
  }
  const plVec3 vUp = plVec3((fHeights[3] - fHeights[2]) / 2.0f, (fHeights[1] - fHeights[0]) / 5.6f, 1.0f).GetNormalized();
  pBoat->SetGlobalPosition(vCenter.GetAsVec3(0.25f * (fHeights[0] + fHeights[1] + fHeights[2] + fHeights[3])));
  pBoat->SetGlobalRotation(plQuat::MakeShortestRotation(s_vUp, vUp));
}

void plWaterGalleryApplication::AddTerrain(const char* szName, const plVec2& vMin, const plVec2& vMax, float fCellSize, const plDelegate<float(const plVec2&)>& height)
{
  // Two meshes, so that what is near or under the waterline is sand and the rest is grass, without a material of its own.
  const plUInt32 uiCellsX = plMath::Max<plUInt32>(1, static_cast<plUInt32>(plMath::Ceil((vMax.x - vMin.x) / fCellSize)));
  const plUInt32 uiCellsY = plMath::Max<plUInt32>(1, static_cast<plUInt32>(plMath::Ceil((vMax.y - vMin.y) / fCellSize)));

  plDynamicArray<float> heights;
  heights.SetCountUninitialized((uiCellsX + 1) * (uiCellsY + 1));
  for (plUInt32 y = 0; y <= uiCellsY; ++y)
  {
    for (plUInt32 x = 0; x <= uiCellsX; ++x)
    {
      heights[y * (uiCellsX + 1) + x] = height(plVec2(vMin.x + x * fCellSize, vMin.y + y * fCellSize));
    }
  }

  auto heightAt = [&](plInt32 x, plInt32 y)
  {
    x = plMath::Clamp<plInt32>(x, 0, uiCellsX);
    y = plMath::Clamp<plInt32>(y, 0, uiCellsY);
    return heights[y * (uiCellsX + 1) + x];
  };

  plGeometry geometry[2];
  for (plUInt32 y = 0; y < uiCellsY; ++y)
  {
    for (plUInt32 x = 0; x < uiCellsX; ++x)
    {
      const float fMean = 0.25f * (heightAt(x, y) + heightAt(x + 1, y) + heightAt(x, y + 1) + heightAt(x + 1, y + 1));
      plGeometry& geo = geometry[fMean > 0.6f ? 1 : 0];

      plUInt32 quad[4];
      const plInt32 corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
      for (plUInt32 c = 0; c < 4; ++c)
      {
        const plInt32 cx = x + corners[c][0];
        const plInt32 cy = y + corners[c][1];
        const plVec3 vNormal = plVec3(heightAt(cx - 1, cy) - heightAt(cx + 1, cy), heightAt(cx, cy - 1) - heightAt(cx, cy + 1), 2.0f * fCellSize).GetNormalized();
        const plVec3 vPosition(vMin.x + cx * fCellSize, vMin.y + cy * fCellSize, heightAt(cx, cy));
        quad[c] = geo.AddVertex(vPosition, vNormal, plVec2(vPosition.x, vPosition.y) * 0.25f);
      }
      geo.AddPolygon(quad, false);
    }
  }

  const plColor colors[2] = {plColor(0.62f, 0.54f, 0.40f), plColor(0.16f, 0.28f, 0.10f)};
  for (plUInt32 i = 0; i < 2; ++i)
  {
    if (geometry[i].GetPolygons().IsEmpty())
      continue;

    geometry[i].TriangulatePolygons();
    geometry[i].ComputeTangents();

    plMeshResourceDescriptor descriptor;
    plMeshBufferResourceDescriptor& meshBuffer = descriptor.MeshBufferDesc();
    meshBuffer.AddCommonStreams();
    meshBuffer.AllocateStreamsFromGeometry(geometry[i], plGALPrimitiveTopology::Triangles);
    descriptor.AddSubMesh(meshBuffer.GetPrimitiveCount(), 0, 0);
    descriptor.SetMaterial(0, "{ 7c71fc2d-2a1a-4938-9305-f3a0f26d73cc }"); // LitStandard
    descriptor.ComputeBounds();

    plStringBuilder sResource;
    sResource.SetFormat("GameEngineTest/WaterGallery/Terrain{}", m_uiTerrainCounter++);
    plMeshResourceHandle hMesh = plResourceManager::CreateResource<plMeshResource>(sResource, std::move(descriptor), "Water gallery terrain");
    m_TerrainMeshes.PushBack(hMesh);

    plGameObjectDesc desc;
    desc.m_sName.Assign(szName);
    desc.m_Tags.Set(plTagRegistry::GetGlobalRegistry().RegisterTag("CastShadow"));
    plGameObject* pObject = nullptr;
    m_pWorld->CreateObject(desc, pObject);
    plMeshComponent* pMesh = nullptr;
    m_pWorld->GetOrCreateComponentManager<plMeshComponentManager>()->CreateComponent(pObject, pMesh);
    pMesh->SetMesh(hMesh);
    pMesh->SetColor(colors[i]);
  }
}

plGameObject* plWaterGalleryApplication::AddWaterBody(const char* szName, plWaterBodyType::Enum type, const plWaterProfileResourceHandle& hProfile, plArrayPtr<const plVec3> splinePoints, bool bClosed, float fHeight, float fOceanPatchSize)
{
  // The spline points are local to the object. A lake takes its water level from the object, so it is the object that is raised.
  plGameObjectDesc desc;
  desc.m_sName.Assign(szName);
  desc.m_LocalPosition = plVec3(0.0f, 0.0f, fHeight);
  plGameObject* pObject = nullptr;
  m_pWorld->CreateObject(desc, pObject);

  if (!splinePoints.IsEmpty())
  {
    plSpline spline;
    spline.m_bClosed = bClosed;
    for (const plVec3& position : splinePoints)
    {
      auto& point = spline.m_ControlPoints.ExpandAndGetRef();
      point.SetPosition(plSimdVec4f(position.x, position.y, position.z, 1.0f));
      point.SetTangentModeIn(plSplineTangentMode::Linear);
      point.SetTangentModeOut(plSplineTangentMode::Linear);
    }
    spline.CalculateUpDirAndAutoTangents();
    ++spline.m_uiChangeCounter;
    plSplineComponent* pSpline = nullptr;
    plSplineComponent::CreateComponent(pObject, pSpline);
    pSpline->SetSpline(std::move(spline));
  }

  plWaterBodyComponent* pWater = nullptr;
  m_pWorld->GetOrCreateComponentManager<plWaterBodyComponentManager>()->CreateComponent(pObject, pWater);
  pWater->SetBodyType(type);
  pWater->SetProfile(hProfile);
  if (type == plWaterBodyType::Ocean)
  {
    pWater->SetDefaultDepth(40.0f);
    pWater->SetOceanExtent(fOceanPatchSize * 64.0f);
    pWater->SetOceanPatchSize(fOceanPatchSize);
    pWater->SetOceanRingCount(6);
    pWater->SetPatchResolution(64);
  }
  else if (type == plWaterBodyType::River)
  {
    pWater->SetDefaultWidth(4.0f);
    pWater->SetDefaultDepth(2.5f);
    pWater->SetFlowSpeed(1.5f);
  }
  else
  {
    pWater->SetDefaultDepth(6.0f);
  }
  return pObject;
}

void plWaterGalleryApplication::AddJunction(plGameObject* pRiver, plGameObject* pOther, const plVec3& vPosition, bool bRiverEnd)
{
  plGameObjectDesc desc;
  desc.m_sName.Assign("Junction");
  desc.m_LocalPosition = vPosition;
  plGameObject* pObject = nullptr;
  m_pWorld->CreateObject(desc, pObject);

  plWaterJunctionComponent* pJunction = nullptr;
  m_pWorld->GetOrCreateComponentManager<plWaterJunctionComponentManager>()->CreateComponent(pObject, pJunction);
  pJunction->SetBodyA(pRiver->GetHandle());
  pJunction->SetBodyB(pOther->GetHandle());
  pJunction->SetAnchorA(bRiverEnd ? plWaterAttachmentAnchor::RiverEnd : plWaterAttachmentAnchor::RiverStart);
}

void plWaterGalleryApplication::AddSunAndSky(const plVec3& vToSun, float fLux, bool bOvercast)
{
  plGameObjectDesc sunDesc;
  sunDesc.m_sName.Assign("Sun");
  sunDesc.m_LocalRotation = plQuat::MakeShortestRotation(plVec3(-1.0f, 0.0f, 0.0f), vToSun.GetNormalized());
  plGameObject* pSunObject = nullptr;
  m_pWorld->CreateObject(sunDesc, pSunObject);
  plDirectionalLightComponent* pSun = nullptr;
  plDirectionalLightComponent::CreateComponent(pSunObject, pSun);
  pSun->SetIntensity(fLux);
  pSun->SetCastShadows(true);

  plGameObjectDesc skyDesc;
  skyDesc.m_sName.Assign("Sky");
  plGameObject* pSkyObject = nullptr;
  m_pWorld->CreateObject(skyDesc, pSkyObject);
  plSkyAtmosphereComponent* pAtmosphere = nullptr;
  plSkyAtmosphereComponent::CreateComponent(pSkyObject, pAtmosphere);
  if (bOvercast)
  {
    pSun->SetLightColor(plColorGammaUB(228, 237, 245));
    plFogComponent* pMist = nullptr;
    plFogComponent::CreateComponent(pSkyObject, pMist);
    pMist->SetPhysical(false);
    pMist->SetHeightFalloff(0.0f);
    pMist->SetExtinction(0.0025f);
    pMist->SetAlbedo(plColor(0.48f, 0.56f, 0.67f));
    pAtmosphere->SetMieScattering(plVec3(0.065f, 0.068f, 0.072f));
    pAtmosphere->SetMieAbsorption(plVec3(0.012f, 0.012f, 0.012f));
    pAtmosphere->SetMieScaleHeight(3.0f);
    pAtmosphere->SetMieAnisotropy(0.55f);
  }
  plSkyLightComponent* pSkyLight = nullptr;
  plSkyLightComponent::CreateComponent(pSkyObject, pSkyLight);
}

plResult plWaterGalleryApplication::SetupScene(Scene scene, plUInt32 uiVariant, bool bCapture)
{
  plWaterRenderingTestGameState* pGameState = plDynamicCast<plWaterRenderingTestGameState*>(GetActiveGameState());
  if (pGameState == nullptr)
    return PL_FAILURE;

  auto makeProfile = [this](plWaterProfileResourceDescriptor&& profile)
  {
    profile.m_bMatchGameplayWaves = !plEnvironmentVariableUtils::IsVariableSet("PL_WATER_LEGACY_WAVES");
    profile.m_bSharedScattering = profile.m_bSharedExtinction;
    profile.Sanitize();
    plStringBuilder sName;
    sName.SetFormat("GameEngineTest/WaterGallery/Profile{}", m_uiProfileCounter++);
    return plResourceManager::CreateResource<plWaterProfileResource>(sName, std::move(profile), "Water gallery profile");
  };

  PL_LOCK(m_pWorld->GetWriteMarker());
  m_pWorld->Clear();
  m_pWorld->GetRandomNumberGenerator().Initialize(0x57415445u);
  m_pWorld->GetClock().Reset(false);
  m_pWorld->GetClock().SetFixedTimeStep(bCapture ? plTime::MakeFromSeconds(1.0 / 60.0) : plTime::MakeZero());
  m_hMarker.Invalidate();
  m_hBoat.Invalidate();
  m_Buoys.Clear();
  m_uiBoatFrame = 0;
  // Waves are a function of the water's own clock. Starting it again makes a scene look the same whatever ran before it.
  m_pWorld->GetOrCreateModule<plWaterWorldModule>()->ResetSimulationClock();

  // The engine's bloom is taken from the opaque scene, so the bay's sunlit bed would glow through any depth of water.
  if (auto* pCVar = static_cast<plCVarFloat*>(plCVar::FindCVarByName("Rendering.Bloom.Intensity")))
    *pCVar = scene == Scene::Bay ? 0.0f : pCVar->GetValue(plCVarValue::Default);

  const plColor rock(0.22f, 0.21f, 0.20f);
  const plColor sand(0.62f, 0.54f, 0.40f);
  const plColor grass(0.16f, 0.28f, 0.10f);

  switch (scene)
  {
    case Scene::RollingStorm:
    case Scene::OpenOcean:
    {
      const bool bRolling = scene == Scene::RollingStorm;
      if (bRolling)
        AddSunAndSky(plVec3(-0.7f, -0.6f, 0.72f), 6.0f, true);
      else
        AddSunAndSky(plVec3(0.55f, 0.35f, 0.42f), 10.0f);
      // Calm is the Ocean preset as shipped. Breeze and Storm raise its waves; nothing else changes.
      const float fAmplitude[] = {0.14f, 0.45f, 1.4f};
      // Wind Speed is the pace of the deterministic swells, not metres per second: the storm's waves are taller and
      // longer, and only a little faster.
      const float fWind[] = {0.7f, 1.0f, 1.2f};
      const float fWavelength[] = {12.0f, 22.0f, 48.0f};
      const plUInt32 v = plMath::Min<plUInt32>(uiVariant, 2);
      plWaterProfileResourceDescriptor oceanProfile = MakeOceanProfile(fAmplitude[v], fWind[v], fWavelength[v]);
      // A storm's waves are steeper as well as taller: crests are pushed together until they break.
      const float fSteepness[] = {0.24f, 0.4f, 0.62f};
      oceanProfile.m_fWaveSteepness = fSteepness[v];
      if (bRolling)
      {
        oceanProfile.m_fWaveAmplitude = 5.0f;
        oceanProfile.m_fBaseWavelength = 80.0f;
        oceanProfile.m_ShallowColor = plColor(0.065f, 0.17f, 0.22f, 0.7f);
        oceanProfile.m_DeepColor = plColor(0.013f, 0.026f, 0.042f, 0.96f);
        oceanProfile.m_vScattering = plVec3(0.009f, 0.022f, 0.038f);
        oceanProfile.m_fRoughness = 0.15f;
        oceanProfile.m_fMicroNormalScale = 4.0f;
        oceanProfile.m_fMicroNormalStrength = 0.58f;
        oceanProfile.m_fFoamStrength = 1.0f;
        oceanProfile.m_fFoamCrestThreshold = 0.74f;
        oceanProfile.m_fFoamBreakupScale = 0.42f;
        oceanProfile.m_fWaveSteepness = 0.55f;
        oceanProfile.m_fSunGlitterStrength = 0.07f;
      }
      // At deck height the default 2 km mesh stops short of the atmospheric horizon.
      AddWaterBody("Ocean", plWaterBodyType::Ocean, makeProfile(std::move(oceanProfile)), {}, false, 0.0f, bRolling ? 96.0f : 32.0f);
      if (bCapture && plEnvironmentVariableUtils::IsVariableSet("PL_WATER_MARKER"))
      {
        auto* pMarker = AddBox("Gameplay waterline", plVec3(6.0f, 0.6f, 0.0f), plVec3(0.55f, 0.55f, 0.4f), plColor(1.0f, 0.12f, 0.01f));
        pMarker->MakeDynamic();
        m_hMarker = pMarker->GetHandle();
      }
      AddBox("Seabed", plVec3(0.0f, 0.0f, -41.0f), plVec3(4000.0f, 4000.0f, 2.0f), bRolling ? plColor(0.03f, 0.04f, 0.05f) : sand);
      if (bRolling)
        break;
      AddBox("RockA", plVec3(34.0f, 6.0f, 0.5f), plVec3(7.0f, 5.0f, 9.0f), rock, plQuat::MakeFromAxisAndAngle(s_vUp, plAngle::MakeFromDegree(25.0f)));
      AddBox("RockB", plVec3(60.0f, -22.0f, 0.0f), plVec3(5.0f, 8.0f, 5.0f), rock, plQuat::MakeFromAxisAndAngle(s_vUp, plAngle::MakeFromDegree(-12.0f)));
      break;
    }

    case Scene::Beach:
    {
      AddSunAndSky(plVec3(0.35f, 0.45f, 0.82f), 10.0f);
      auto beachProfile = MakeOceanProfile();
      if (plEnvironmentVariableUtils::IsVariableSet("PL_WATER_SHARED_EXTINCTION"))
        PL_TEST_BOOL(beachProfile.FitSharedExtinction());
      AddWaterBody("Ocean", plWaterBodyType::Ocean, makeProfile(std::move(beachProfile)), {}, false);
      // The waterline is x = 0 and the bed falls towards +x: 6% for y < 0 (the gentle beach), 25% for y > 0 (the steep one).
      AddTerrain("Beach", plVec2(-40.0f, -80.0f), plVec2(160.0f, 80.0f), 1.0f, [](const plVec2& p)
        {
          const float fSlope = plMath::Lerp(0.06f, 0.25f, plMath::SmoothStep(p.y, -4.0f, 4.0f));
          return plMath::Max(-p.x * fSlope, -30.0f); });
      // A neutral wedge above the steep bed, spanning the 0.5, 2 and 8 metre reference depths.
      AddBox("Neutral wedge", plVec3(25.0f, 16.0f, -5.1f), plVec3(48.0f, 8.0f, 0.2f), plColor(0.5f, 0.5f, 0.5f),
        plQuat::MakeFromAxisAndAngle(plVec3::MakeAxisY(), plAngle::MakeFromRadian(0.19739556f)));
      // Posts every 5 m across each waterline, to read distances in the picture. The red one stands on the waterline.
      for (plInt32 i = 0; i < 6; ++i)
      {
        const plColor color = i == 0 ? plColor(0.8f, 0.1f, 0.1f) : plColor(0.9f, 0.9f, 0.9f);
        AddBox("Post", plVec3(i * 5.0f, -30.0f, 0.0f), plVec3(0.25f, 0.25f, 3.0f), color);
        AddBox("Post", plVec3(i * 5.0f, 30.0f, 0.0f), plVec3(0.25f, 0.25f, 3.0f), color);
      }
      break;
    }

    case Scene::ShadedCove:
    {
      // Low sun behind a cliff. The cliff's shadow covers the water between it and the camera.
      AddSunAndSky(plVec3(0.9f, 0.0f, 0.38f), 10.0f);
      AddWaterBody("Ocean", plWaterBodyType::Ocean, makeProfile(MakeOceanProfile()), {}, false);
      AddBox("Seabed", plVec3(0.0f, 0.0f, -6.0f), plVec3(600.0f, 600.0f, 2.0f), sand);
      AddBox("Cliff", plVec3(30.0f, -30.0f, 9.0f), plVec3(8.0f, 60.0f, 30.0f), rock);
      plGameObjectDesc lamp;
      lamp.m_LocalPosition = plVec3(6.0f, -20.0f, 2.0f);
      plGameObject* pLamp = nullptr;
      m_pWorld->CreateObject(lamp, pLamp);
      plPointLightComponent* pFill = nullptr;
      plPointLightComponent::CreateComponent(pLamp, pFill);
      pFill->SetIntensity(100.0f);
      pFill->SetRange(12.0f);
      // A floating crate half in shadow, to show where the shadow edge is on an opaque surface.
      AddBox("CrateInShadow", plVec3(12.0f, -20.0f, 0.4f), plVec3(2.0f, 2.0f, 2.0f), plColor(0.7f, 0.5f, 0.2f));
      AddBox("CrateInSun", plVec3(12.0f, 14.0f, 0.4f), plVec3(2.0f, 2.0f, 2.0f), plColor(0.7f, 0.5f, 0.2f));
      break;
    }

    case Scene::RiverNetwork:
    {
      // A lake 3 m above the sea, a river that leaves it, bends once and falls to the coast at x = 40.
      AddSunAndSky(plVec3(0.35f, 0.45f, 0.82f), 10.0f);

      // The river builder rejects a ribbon that folds over itself, and a 4 m river folds in a sharp corner. So the
      // corners are rounded here, and the terrain is carved along the same rounded line.
      const plVec3 riverCorners[] = {plVec3(-28.0f, 0.0f, 3.0f), plVec3(-10.0f, 0.0f, 2.2f), plVec3(10.0f, 10.0f, 1.2f), plVec3(40.0f, 10.0f, 0.0f)};
      plDynamicArray<plVec3> riverLine;
      RoundCorners(riverCorners, riverLine);
      const plVec2 lakeMin(-60.0f, -18.0f);
      const plVec2 lakeMax(-28.0f, 18.0f);

      AddTerrain("Land", plVec2(-90.0f, -60.0f), plVec2(120.0f, 70.0f), 0.5f, [&](const plVec2& p)
        {
          // The land falls from 4.4 m behind the lake to 1 m at the coast, then runs out under the sea.
          float fHeight = plMath::Lerp(4.4f, 1.0f, plMath::Saturate((p.x + 28.0f) / 68.0f));
          fHeight = plMath::Min(fHeight, plMath::Max((40.0f - p.x) * 0.15f, -12.0f));

          // The lake basin: the bed crosses the water level 1 m inside the outline and falls to 6 m.
          const float fLake = DistanceToRect(lakeMin, lakeMax, p);
          fHeight = plMath::Min(fHeight, 3.0f + plMath::Max((fLake + 1.0f) * 0.8f, -6.0f));

          // The river channel: 4 m of water between banks, 2.5 m deep, following the river's own fall.
          float fAlong = 0.0f;
          const float fRiver = DistanceToPolyline(riverLine, p, fAlong);
          const float fSurface = HeightAlongPolyline(riverLine, fAlong);
          fHeight = plMath::Min(fHeight, fSurface + plMath::Max((fRiver - 1.5f) * 1.2f, -2.5f));
          return fHeight; });

      const plVec3 lakeOutline[] = {plVec3(lakeMin.x, lakeMin.y, 0.0f), plVec3(lakeMax.x, lakeMin.y, 0.0f), plVec3(lakeMax.x, lakeMax.y, 0.0f), plVec3(lakeMin.x, lakeMax.y, 0.0f)};
      plGameObject* pLake = AddWaterBody("Lake", plWaterBodyType::Lake, makeProfile(MakeLakeProfile()), lakeOutline, true, 3.0f);
      plGameObject* pRiver = AddWaterBody("River", plWaterBodyType::River, makeProfile(MakeRiverProfile()), riverLine, false);
      plGameObject* pOcean = AddWaterBody("Ocean", plWaterBodyType::Ocean, makeProfile(MakeOceanProfile()), {}, false);

      AddJunction(pRiver, pLake, riverLine[0], false);
      AddJunction(pRiver, pOcean, riverLine.PeekBack(), true);
      break;
    }

    case Scene::RiverBend:
    {
      AddSunAndSky(plVec3(0.35f, 0.45f, 0.82f), 10.0f);
      const plVec3 riverCorners[] = {plVec3(-40.0f, -12.0f, 0.0f), plVec3(-14.0f, -12.0f, 0.0f), plVec3(0.0f, 0.0f, 0.0f), plVec3(14.0f, 12.0f, 0.0f), plVec3(40.0f, 12.0f, 0.0f)};
      plDynamicArray<plVec3> riverLine;
      RoundCorners(riverCorners, riverLine);
      AddTerrain("Land", plVec2(-60.0f, -50.0f), plVec2(60.0f, 50.0f), 0.5f, [&](const plVec2& p)
        {
          float fAlong = 0.0f;
          const float fRiver = DistanceToPolyline(riverLine, p, fAlong);
          return plMath::Min(1.0f, plMath::Max((fRiver - 1.5f) * 1.2f, -2.5f)); });
      AddWaterBody("River", plWaterBodyType::River, makeProfile(MakeRiverProfile()), riverLine, false);
      break;
    }

    case Scene::Bay:
    {
      if (auto* pCVar = static_cast<plCVarFloat*>(plCVar::FindCVarByName("Water.Interaction.BowWakeGain")))
        *pCVar = static_cast<float>(plEnvironmentVariableUtils::GetValueInt("PL_WATER_WAKE_GAIN", 1));
      AddSunAndSky(plVec3(-0.8f, 0.3f, 0.5f), 10.0f);
      plWaterProfileResourceDescriptor profile = MakeOceanProfile(0.6f, 1.0f, 26.0f);
      profile.m_fWaveSteepness = 0.42f;
      profile.m_ShallowColor = plColor(0.05f, 0.40f, 0.42f, 0.55f);
      profile.m_DeepColor = plColor(0.006f, 0.05f, 0.085f, 0.93f);
      profile.m_vScattering = plVec3(0.008f, 0.03f, 0.04f);
      AddWaterBody("Ocean", plWaterBodyType::Ocean, makeProfile(std::move(profile)), {}, false);
      AddBox("Seabed", plVec3(0.0f, 0.0f, -41.0f), plVec3(4000.0f, 4000.0f, 2.0f), plColor(0.03f, 0.045f, 0.05f));

      // The bed falls away from the island until it meets the deep one.
      const plVec2 vIsland(78.0f, 45.0f);
      AddTerrain("Island", vIsland - plVec2(110.0f), vIsland + plVec2(110.0f), 1.0f, [vIsland](const plVec2& p)
        {
          const plVec2 d = p - vIsland;
          const float fRadius = 30.0f + 5.0f * plMath::Sin(plAngle::MakeFromRadian(d.x * 0.09f)) + 4.0f * plMath::Sin(plAngle::MakeFromRadian(d.y * 0.13f));
          const float fShore = fRadius - d.GetLength();
          return fShore > 0.0f ? 7.0f * plMath::SmoothStep(fShore, 0.0f, 40.0f) + 0.08f * fShore : plMath::Max(0.2f * fShore - 0.006f * fShore * fShore, -41.0f); });
      AddBox("RockA", plVec3(47.0f, 24.0f, 0.0f), plVec3(5.0f, 4.0f, 5.0f), rock, plQuat::MakeFromAxisAndAngle(s_vUp, plAngle::MakeFromDegree(25.0f)));
      AddBox("RockB", plVec3(41.0f, 31.0f, -0.5f), plVec3(3.0f, 4.0f, 4.0f), rock, plQuat::MakeFromAxisAndAngle(s_vUp, plAngle::MakeFromDegree(-12.0f)));

      for (plInt32 i = 0; i < 5; ++i)
      {
        AddBuoy(plVec2(-20.0f + 6.0f * i, 30.0f), false);
        AddBuoy(plVec2(-18.0f + 6.0f * i, 30.0f), true);
      }
      AddBoat();
      break;
    }
  }

  pGameState->SetViewRenderMode(plViewRenderMode::None);
  pGameState->GetMainCamera()->SetCameraMode(plCameraMode::PerspectiveFixedFovY, 55.0f, 0.1f, scene == Scene::RollingStorm ? 12000.0f : 4000.0f);
  SetShot(GetShots(scene)[0]);
  return PL_SUCCESS;
}

plArrayPtr<const plWaterGalleryApplication::Shot> plWaterGalleryApplication::GetShots(Scene scene) const
{
  static const Shot s_RollingStorm[] = {
    {"Low", plVec3(0.0f, 0.0f, 3.8f), plVec3(-38.0f, -15.0f, 0.0f)},
    {"Across", plVec3(-12.0f, 16.0f, 12.0f), plVec3(12.0f, -25.0f, 0.0f)},
    {"Horizon", plVec3(0.0f, 0.0f, 2.0f), plVec3(-38.0f, -15.0f, 2.0f), 0, false, 50.0f / 60.0f},
  };
  static const Shot s_Ocean[] = {
    {"Low", plVec3(0.0f, 0.0f, 1.7f), plVec3(40.0f, 4.0f, 0.5f)},
    {"Deck", plVec3(-6.0f, -4.0f, 12.0f), plVec3(40.0f, 4.0f, 0.0f)},
    {"BaseHeight", plVec3(-6.0f, -4.0f, 12.0f), plVec3(40.0f, 4.0f, 0.0f), 22, false, 2.0f},
    {"Residual", plVec3(-6.0f, -4.0f, 12.0f), plVec3(40.0f, 4.0f, 0.0f), 23, false, 2.0f},
    {"FoamSources", plVec3(-6.0f, -4.0f, 12.0f), plVec3(40.0f, 4.0f, 0.0f), 24, false, 2.0f},
    {"SpectrumSlot", plVec3(-6.0f, -4.0f, 12.0f), plVec3(40.0f, 4.0f, 0.0f), 25, false, 2.0f},
    {"High", plVec3(-40.0f, -30.0f, 120.0f), plVec3(40.0f, 4.0f, 0.0f)},
    // Where the innermost ring (cells of 0.5 m) meets the next (2 m), 64 m from the camera's patch: as drawn, and as wireframe.
    {"RingSeam", plVec3(40.0f, 0.0f, 9.0f), plVec3(66.0f, 6.0f, 0.0f)},
    {"RingSeam_Wireframe", plVec3(40.0f, 0.0f, 9.0f), plVec3(66.0f, 6.0f, 0.0f), 0, true},
  };
  static const Shot s_Beach[] = {
    {"WedgeTransmission", plVec3(22.0f, 16.0f, 40.0f), plVec3(22.1f, 16.0f, 0.0f), 26, false, 2.0f},
    // The same waterline at three camera pitches (gentle beach), then the steep beach.
    {"GentleGrazing", plVec3(-6.0f, -28.0f, 1.2f), plVec3(20.0f, -30.0f, 0.0f)},
    {"GentleStanding", plVec3(-4.0f, -28.0f, 3.0f), plVec3(10.0f, -30.0f, 0.0f)},
    {"GentleFromAbove", plVec3(6.0f, -29.0f, 22.0f), plVec3(8.0f, -30.0f, 0.0f)},
    {"SteepStanding", plVec3(-4.0f, 32.0f, 3.0f), plVec3(10.0f, 30.0f, 0.0f)},
    {"BothFromAbove", plVec3(6.0f, 0.0f, 70.0f), plVec3(10.0f, 0.5f, 0.0f)},
  };
  static const Shot s_Cove[] = {
    {"FromShade", plVec3(-10.0f, -22.0f, 3.0f), plVec3(20.0f, -18.0f, 0.0f)},
    {"Across", plVec3(-14.0f, -2.0f, 10.0f), plVec3(16.0f, -6.0f, 0.0f)},
    // Water.Debug.JunctionPatches 16: the sun's shadow map looked up at the water surface. White is lit.
    {"Across_SunShadowAtSurface", plVec3(-14.0f, -2.0f, 10.0f), plVec3(16.0f, -6.0f, 0.0f), 16},
    // 17: green where the shadow map covers the surface point, red where it has no page for it.
    {"Across_ShadowMapCoverage", plVec3(-14.0f, -2.0f, 10.0f), plVec3(16.0f, -6.0f, 0.0f), 17},
  };
  static const Shot s_Network[] = {
    {"Overview", plVec3(-10.0f, -75.0f, 60.0f), plVec3(-4.0f, 4.0f, 0.0f)},
    {"LakeMouth", plVec3(-18.0f, -10.0f, 10.0f), plVec3(-28.0f, 0.0f, 3.0f)},
    {"LakeMouthFromLake", plVec3(-42.0f, 6.0f, 7.0f), plVec3(-26.0f, 0.0f, 3.0f)},
    {"LakeFar", plVec3(60.0f, -60.0f, 70.0f), plVec3(-44.0f, 0.0f, 3.0f)},
    {"SeaMouth", plVec3(28.0f, -4.0f, 9.0f), plVec3(42.0f, 10.0f, 0.0f)},
    {"SeaMouthFromSea", plVec3(64.0f, 26.0f, 9.0f), plVec3(40.0f, 10.0f, 0.0f)},
    {"SeaMouthFromAbove", plVec3(40.0f, 9.0f, 40.0f), plVec3(41.0f, 10.0f, 0.0f)},
    // Water.Debug.JunctionPatches 1, the stitch view: a body's own water is dark blue, and where two waters mix the
    // first of the pair is magenta and the second green.
    {"LakeMouth_Stitch", plVec3(-18.0f, -10.0f, 10.0f), plVec3(-28.0f, 0.0f, 3.0f), 1},
    {"SeaMouthFromAbove_Stitch", plVec3(40.0f, 9.0f, 40.0f), plVec3(41.0f, 10.0f, 0.0f), 1},
    {"Overview_Stitch", plVec3(-10.0f, -75.0f, 60.0f), plVec3(-4.0f, 4.0f, 0.0f), 1},
  };
  static const Shot s_Bend[] = {
    {"Overview", plVec3(0.0f, -34.0f, 26.0f), plVec3(0.0f, 0.0f, 0.0f)},
    {"InBend", plVec3(-16.0f, -16.0f, 3.0f), plVec3(0.0f, 0.0f, 0.0f)},
    {"FromAbove", plVec3(0.0f, -1.0f, 30.0f), plVec3(0.0f, 0.0f, 0.0f)},
    // The same view after ten minutes of running water. Detail that is slid along the current tears apart in a bend
    // over time; flow mapped detail looks as it did at the start.
    {"InBend_After10Minutes", plVec3(-16.0f, -16.0f, 3.0f), plVec3(0.0f, 0.0f, 0.0f), 0, false, 600.0f},
    {"FromAbove_After10Minutes", plVec3(0.0f, -1.0f, 30.0f), plVec3(0.0f, 0.0f, 0.0f), 0, false, 600.0f},
  };

  // The boat has made eight seconds of wake when the first picture is taken.
  static const Shot s_Bay[] = {
    {"Overview", plVec3(-10.0f, -50.0f, 9.0f), plVec3(30.0f, 5.0f, 0.0f), 0, false, -1.0f, false, 480},
    {"WakeBehind", plVec3(0.0f, -17.0f, 6.0f), plVec3(0.0f, 6.0f, 0.0f), 0, false, -1.0f, true, 60},
    {"WakeSide", plVec3(-17.0f, 4.0f, 5.0f), plVec3(0.0f, -8.0f, 0.0f), 0, false, -1.0f, true, 60},
    {"WakeAbove", plVec3(0.0f, -16.0f, 36.0f), plVec3(0.0f, -15.5f, 0.0f), 0, false, -1.0f, true, 60},
    {"Buoys", plVec3(-7.0f, 16.0f, 3.0f), plVec3(-7.0f, 30.0f, 0.0f)},
    {"BuoysClose", plVec3(-7.0f, 24.0f, 1.8f), plVec3(-7.0f, 30.0f, 0.2f)},
    {"Shore", plVec3(34.0f, 14.0f, 3.0f), plVec3(56.0f, 34.0f, 0.0f)},
    {"LowSun", plVec3(20.0f, 14.0f, 1.8f), plVec3(-20.0f, 29.0f, 1.0f)},
    // The same moment on every tier.
    {"Tier_Low", plVec3(-60.0f, 0.0f, 12.0f), plVec3(-110.0f, 20.0f, 0.0f), 0, false, 20.0f, false, 120, plWaterQualityTier::Low},
    {"Tier_Balanced", plVec3(-60.0f, 0.0f, 12.0f), plVec3(-110.0f, 20.0f, 0.0f), 0, false, 20.0f, false, 120, plWaterQualityTier::Balanced},
    {"Tier_High", plVec3(-60.0f, 0.0f, 12.0f), plVec3(-110.0f, 20.0f, 0.0f), 0, false, 20.0f, false, 120, plWaterQualityTier::High},
    {"Tier_Ultra", plVec3(-60.0f, 0.0f, 12.0f), plVec3(-110.0f, 20.0f, 0.0f), 0, false, 20.0f, false, 120, plWaterQualityTier::Ultra},
    // From high up, to look for repetition.
    {"Repeat_Ultra", plVec3(-60.0f, 0.0f, 90.0f), plVec3(-260.0f, 60.0f, 0.0f), 0, false, 20.0f, false, 120, plWaterQualityTier::Ultra},
    {"Repeat_High", plVec3(-60.0f, 0.0f, 90.0f), plVec3(-260.0f, 60.0f, 0.0f), 0, false, 20.0f, false, 120, plWaterQualityTier::High},
  };

  switch (scene)
  {
    case Scene::Bay:
      return s_Bay;
    case Scene::OpenOcean:
      return s_Ocean;
    case Scene::RollingStorm:
      return s_RollingStorm;
    case Scene::Beach:
      return s_Beach;
    case Scene::ShadedCove:
      return s_Cove;
    case Scene::RiverNetwork:
      return s_Network;
    case Scene::RiverBend:
      return s_Bend;
  }
  return {};
}

void plWaterGalleryApplication::SetShot(const Shot& shot)
{
  if (plWaterRenderingTestGameState* pGameState = plDynamicCast<plWaterRenderingTestGameState*>(GetActiveGameState()))
  {
    pGameState->SetViewRenderMode(shot.m_bWireframe ? plViewRenderMode::WireframeMonochrome : plViewRenderMode::None);
  }
  if (shot.m_fClockSeconds >= 0.0f)
  {
    PL_LOCK(m_pWorld->GetWriteMarker());
    m_pWorld->GetOrCreateModule<plWaterWorldModule>()->ResetSimulationClock(plTime::MakeFromSeconds(shot.m_fClockSeconds));
  }

  if (auto* pCVar = static_cast<plCVarInt*>(plCVar::FindCVarByName("Water.Debug.JunctionPatches")))
  {
    *pCVar = shot.m_iDebugMode;
  }

  if (plWaterRenderingTestGameState* pGameState = plDynamicCast<plWaterRenderingTestGameState*>(GetActiveGameState()))
  {
    const plVec3 vOrigin = shot.m_bFollowBoat ? (s_vBoatStart + plVec2(0.0f, s_fBoatSpeed * m_uiBoatFrame / 60.0f)).GetAsVec3(0.0f) : plVec3::MakeZero();
    pGameState->GetMainCamera()->LookAt(vOrigin + shot.m_vPosition, vOrigin + shot.m_vTarget, s_vUp);
  }
}

void plWaterGalleryApplication::UpdateMarker()
{
  if (m_hMarker.IsInvalidated())
    return;
  PL_LOCK(m_pWorld->GetWriteMarker());
  plGameObject* pMarker = nullptr;
  if (!m_pWorld->TryGetObject(m_hMarker, pMarker))
    return;
  auto* pModule = m_pWorld->GetOrCreateModule<plWaterWorldModule>();
  plWaterSurfaceQuery query;
  query.m_vPosition = plVec3(6.0f, 0.6f, 0.0f);
  plWaterSurfaceResult sample;
  // The next world update advances one fixed tick before extraction.
  if (pModule->TrySampleSurfaceAtTick(query, pModule->GetSimulationTick() + 1, sample))
    pMarker->SetGlobalPosition(sample.m_vSurfacePosition);
}

void plWaterGalleryApplication::CheckSwellAgainstQueries()
{
  PL_LOCK(m_pWorld->GetReadMarker());
  const auto* pModule = m_pWorld->GetModuleReadOnly<plWaterWorldModule>();
  if (!PL_TEST_BOOL(pModule != nullptr))
    return;

  plWaterGpuProfile table[WATER_MAX_PROFILES];
  const plUInt32 count = pModule->FillGpuProfileTable(table);
  plWaterSurfaceQuery query;
  plWaterSurfaceResult sample;
  if (!PL_TEST_BOOL(count > 0 && pModule->TrySampleSurfaceAtTick(query, 0, sample) && sample.m_BodyId.m_uiIndex < count))
    return;
  const auto& profile = table[sample.m_BodyId.m_uiIndex];
  if (profile.SwellParams.x < 0.5f)
    return; // Legacy comparison run.

  // Use an initialized graphics device for the simulation's resource lifetime, but no extra FFT allocations.
  {
    plWaterGpuSimulation slots;
    auto spectrum = MakeOceanProfile();
    spectrum.m_bMatchGameplayWaves = true;
    PL_TEST_INT(slots.RegisterSpectrumProfile(spectrum), 0);
    spectrum.m_fRoughness += 0.1f;
    PL_TEST_INT(slots.RegisterSpectrumProfile(spectrum), 0);
    spectrum.m_fSmallestGpuWavelength = 2.0f;
    PL_TEST_INT(slots.RegisterSpectrumProfile(spectrum), 1);
    spectrum.m_uiCpuWaveCount = 6;
    PL_TEST_INT(slots.RegisterSpectrumProfile(spectrum), 2);
    ++spectrum.m_uiWaveSeed;
    PL_TEST_INT(slots.RegisterSpectrumProfile(spectrum), 3);
    ++spectrum.m_uiWaveSeed;
    {
      PL_LOG_BLOCK_MUTE();
      PL_TEST_BOOL(slots.RegisterSpectrumProfile(spectrum) == plInvalidIndex);
    }
    slots.UnregisterSpectrumProfile(1);
    PL_TEST_INT(slots.RegisterSpectrumProfile(spectrum), 1);
  }

  constexpr plUInt32 ticks = 120;
  constexpr plUInt32 points = 1024;
  plGALDevice* pDevice = plGALDevice::GetDefaultDevice();
  plGALBufferCreationDescription desc;
  desc.m_BufferFlags = plGALBufferUsageFlags::StructuredBuffer | plGALBufferUsageFlags::ShaderResource;
  // One table entry per tick: the phases of an entry hold its tick.
  plDynamicArray<plWaterGpuProfile> profiles;
  profiles.SetCount(ticks);
  for (plUInt32 uiTick = 0; uiTick < ticks; ++uiTick)
  {
    pModule->FillGpuProfileTableAtTick(table, uiTick);
    profiles[uiTick] = table[sample.m_BodyId.m_uiIndex];
  }
  desc.m_uiStructSize = sizeof(profile);
  desc.m_uiTotalSize = profiles.GetCount() * sizeof(profile);
  auto hProfile = pDevice->CreateBuffer(desc, profiles.GetByteArrayPtr());
  desc.m_BufferFlags |= plGALBufferUsageFlags::UnorderedAccess;
  desc.m_ResourceAccess.m_bImmutable = false;
  desc.m_uiStructSize = sizeof(plVec4);
  desc.m_uiTotalSize = ticks * points * sizeof(plVec4);
  auto hSamples = pDevice->CreateBuffer(desc);
  auto hCheck = plResourceManager::LoadResource<plShaderResource>("Shaders/Water/WaterSwellCheck.plShader");
  pDevice->BeginFrame();
  auto* pEncoder = pDevice->BeginCommands("Water query parity");
  auto* pContext = plRenderContext::GetDefaultInstance();
  const bool async = pContext->GetAllowAsyncShaderLoading();
  pContext->SetAllowAsyncShaderLoading(false);
  pContext->BeginCompute("Sample seeded swell");
  pContext->BindShader(hCheck);
  auto& bindings = pContext->GetBindGroup(PL_GAL_BIND_GROUP_RENDER_PASS);
  bindings.BindBuffer("WaterProfiles", hProfile);
  bindings.BindBuffer("WaterSwellSamples", hSamples);
  const bool dispatched = pContext->Dispatch(points / 64, ticks, 1).Succeeded();
  pContext->EndCompute();
  pContext->SetAllowAsyncShaderLoading(async);
  if (PL_TEST_BOOL(dispatched))
  {
    plGALReadbackBufferHelper readback;
    pEncoder->BufferBarrier(hSamples, plGALResourceState::UnorderedAccessWrite, plGALResourceState::CopySource);
    readback.ReadbackBuffer(*pEncoder, hSamples);
    if (PL_TEST_BOOL(readback.GetReadbackResult(plTime::MakeFromSeconds(10)) == plGALAsyncResult::Ready))
    {
      plArrayPtr<const plUInt8> bytes;
      plReadbackBufferLock lock = readback.LockBuffer(bytes);
      if (PL_TEST_BOOL(lock && bytes.GetCount() >= desc.m_uiTotalSize))
      {
        const auto* gpu = reinterpret_cast<const plVec4*>(bytes.GetPtr());
        plFileWriter samples;
        if (plEnvironmentVariableUtils::IsVariableSet("PL_WATER_CAPTURE"))
        {
          plStringBuilder path;
          path.SetFormat(":imgout/Gallery/Swell_{}.csv", m_uiProfileCounter);
          PL_TEST_BOOL(samples.Open(path).Succeeded());
        }
        plStringBuilder csv("tick,x,y,cpuHeight,gpuHeight,cpuVelocity,gpuVelocity\n");
        double power[2] = {};
        plVec2 maxError = plVec2::MakeZero();
        for (plUInt32 i = 0; i < ticks * points; ++i)
        {
          const plUInt32 j = i % points;
          query.m_vPosition = plVec3((j % 32 - 16.0f) * 1.5f, (j / 32 - 16.0f) * 1.5f, 0.0f);
          if (!PL_TEST_BOOL(gpu[i].IsValid() && pModule->TrySampleSurfaceAtTick(query, i / points, sample)))
            break;
          if (i < 3 * 128 * 128)
          {
            power[0] += gpu[i].z;
            power[1] += gpu[i].w;
          }
          maxError.x = plMath::Max(maxError.x, plMath::Abs(gpu[i].x - sample.m_vSurfacePosition.z));
          maxError.y = plMath::Max(maxError.y, plMath::Abs(gpu[i].y - sample.m_vFlowVelocity.z));
          if (samples.IsOpen())
          {
            csv.AppendFormat("{},{},{},{},{},{},{}\n", i / points, query.m_vPosition.x, query.m_vPosition.y,
              sample.m_vSurfacePosition.z, gpu[i].x, sample.m_vFlowVelocity.z, gpu[i].y);
            if ((i + 1) % points == 0)
            {
              PL_TEST_BOOL(samples.WriteBytes(csv.GetData(), csv.GetElementCount()).Succeeded());
              csv.Clear();
            }
          }
        }
        constexpr plUInt32 probes = 3 * 128 * 128;
        const float distances[] = {0.5f, 2.0f, 8.0f};
        const float extinction[] = {profile.AbsorptionAndRoughness.x, profile.AbsorptionAndRoughness.y, profile.AbsorptionAndRoughness.z};
        for (plUInt32 i = 0; i < 3; ++i)
        {
          for (plUInt32 channel = 0; channel < 3; ++channel)
          {
            const float expected = plMath::Exp(-extinction[channel] * distances[i]);
            PL_TEST_FLOAT(gpu[probes + 3 * i + channel].z, expected, 0.00001f);
          }
          PL_TEST_FLOAT(gpu[probes + 3 * i].w, plMath::Exp(-5.0f / 4.5f), 0.0001f);
        }
        PL_TEST_FLOAT(gpu[probes + 9].z, 1.0f, 0.00001f);
        PL_TEST_FLOAT(gpu[probes + 9].w, -1.0f, 0.00001f);
        auto ocean = MakeOceanProfile(profile.WaveParams.x, profile.WaveParams.z, profile.WaveParams.y);
        ocean.m_bMatchGameplayWaves = true;
        for (plUInt32 cutoff = 0; cutoff < 2; ++cutoff)
        {
          ocean.m_fSmallestGpuWavelength = cutoff == 0 ? 0.5f : 2.0f;
          // High leaves out the shortest waves of the full spectrum, and their share of the height with them.
          const double target = plMath::Sqrt(plWaterSpectrum::ComputeUnscaledVariance(ocean, 128, 3)) * plWaterSpectrum::ComputeAmplitudeScale(ocean, 128, 3);
          const double measured = plMath::Sqrt(power[cutoff]) * plWaterSpectrum::ComputeAmplitudeScale(ocean, 128, 3);
          plLog::Info("Water High JONSWAP RMS over 8 seeds at {} m cutoff = {} m, target {} m", ocean.m_fSmallestGpuWavelength, measured, target);
          PL_TEST_DOUBLE(measured, target, target * 0.05);
        }
        plLog::Info("Water swell maximum error over {} samples: {} m, {} m/s", ticks * points, maxError.x, maxError.y);
        PL_TEST_BOOL(maxError.x <= 0.001f && maxError.y <= 0.01f);
      }
    }
  }
  pDevice->EndCommands(pEncoder);
  pDevice->EndFrame();
  pDevice->DestroyBuffer(hSamples);
  pDevice->DestroyBuffer(hProfile);
}

bool plWaterGalleryApplication::CheckSceneIsValid()
{
  PL_LOCK(m_pWorld->GetReadMarker());
  const plWaterWorldModule* pModule = m_pWorld->GetModuleReadOnly<plWaterWorldModule>();
  if (pModule == nullptr)
    return false;

  bool bValid = true;
  plDynamicArray<plWaterBodySnapshot> bodies;
  pModule->CopyBodySnapshots(bodies);
  for (const plWaterBodySnapshot& body : bodies)
  {
    if (!body.m_bGeometryValid)
    {
      plLog::Error("Water gallery: body {} (type {}) has no valid geometry ({} control points)", body.m_BodyId.m_uiIndex, body.m_Descriptor.m_Type.GetValue(), body.m_Descriptor.m_ControlPoints.GetCount());
      bValid = false;
    }
  }

  plDynamicArray<plWaterJunctionRenderSnapshot> junctions;
  pModule->CopyJunctionRenderSnapshots(junctions);
  for (const plWaterJunctionRenderSnapshot& junction : junctions)
  {
    if (!junction.m_bValid)
    {
      plLog::Error("Water gallery: the junction at ({}, {}, {}) was left out of the mesh: {}", junction.m_Descriptor.m_vCenter.x, junction.m_Descriptor.m_vCenter.y, junction.m_Descriptor.m_vCenter.z, junction.m_sProblem);
      bValid = false;
    }
    else if (junction.m_fMaximumSeamError > 0.0f)
    {
      plLog::Error("Water gallery: the junction at ({}, {}, {}) has a seam: the two meshes differ by {} on the mouth line", junction.m_Descriptor.m_vCenter.x, junction.m_Descriptor.m_vCenter.y, junction.m_Descriptor.m_vCenter.z, junction.m_fMaximumSeamError);
      bValid = false;
    }
  }
  return bValid && !bodies.IsEmpty();
}

plResult plWaterGalleryApplication::SaveShot(plStringView sName)
{
  plStringBuilder sPath;
  sPath.SetFormat(":imgout/Gallery/{}.png", sName);
  return GetLastScreenshot().SaveTo(sPath);
}

//////////////////////////////////////////////////////////////////////////

const char* plGameEngineTestWaterGallery::GetTestName() const
{
  return "Water Gallery";
}

plGameEngineTestApplication* plGameEngineTestWaterGallery::CreateApplication()
{
  m_pOwnApplication = PL_DEFAULT_NEW(plWaterGalleryApplication);
  return m_pOwnApplication;
}

void plGameEngineTestWaterGallery::SetupSubTests()
{
  AddSubTest("Main Pipeline Draws Water", SubTests::MainPipelineDrawsWater);
  AddSubTest("Open Ocean Calm", SubTests::OpenOceanCalm);
  AddSubTest("Open Ocean Breeze", SubTests::OpenOceanBreeze);
  AddSubTest("Open Ocean Storm", SubTests::OpenOceanStorm);
  AddSubTest("Rolling Storm", SubTests::RollingStorm);
  AddSubTest("Beach", SubTests::Beach);
  AddSubTest("Shaded Cove", SubTests::ShadedCove);
  AddSubTest("River Network", SubTests::RiverNetwork);
  AddSubTest("River Bend", SubTests::RiverBend);
  AddSubTest("Tier Timing", SubTests::TierTiming);
  AddSubTest("Bay", SubTests::Bay);
}

plResult plGameEngineTestWaterGallery::InitializeSubTest(plInt32 iIdentifier)
{
  PL_SUCCEED_OR_RETURN(SUPER::InitializeSubTest(iIdentifier));
  if (auto* pDrift = static_cast<plCVarBool*>(plCVar::FindCVarByName("Water.FoamDrift")))
    *pDrift = plEnvironmentVariableUtils::IsVariableSet("PL_WATER_DRIFT");

  m_iFrame = -1;
  m_uiShot = 0;
  m_iShotFrame = 0;
  m_iPhase = 0;

  using Scene = plWaterGalleryApplication::Scene;
  plUInt32 uiVariant = 0;
  switch (iIdentifier)
  {
    case SubTests::MainPipelineDrawsWater:
      m_Scene = Scene::OpenOcean;
      uiVariant = 1;
      break;
    case SubTests::OpenOceanCalm:
      m_Scene = Scene::OpenOcean;
      uiVariant = 0;
      break;
    case SubTests::OpenOceanBreeze:
      m_Scene = Scene::OpenOcean;
      uiVariant = 1;
      break;
    case SubTests::OpenOceanStorm:
      m_Scene = Scene::OpenOcean;
      uiVariant = 2;
      break;
    case SubTests::RollingStorm:
      m_Scene = Scene::RollingStorm;
      uiVariant = 2;
      break;
    case SubTests::Beach:
      m_Scene = Scene::Beach;
      break;
    case SubTests::ShadedCove:
      m_Scene = Scene::ShadedCove;
      break;
    case SubTests::RiverNetwork:
      m_Scene = Scene::RiverNetwork;
      break;
    case SubTests::RiverBend:
      m_Scene = Scene::RiverBend;
      break;
    case SubTests::Bay:
      m_Scene = Scene::Bay;
      break;
    case SubTests::TierTiming:
      m_Scene = Scene::RiverNetwork;
      m_Timing.Clear();
      break;
    default:
      return PL_FAILURE;
  }
  return m_pOwnApplication->SetupScene(m_Scene, uiVariant, iIdentifier != SubTests::MainPipelineDrawsWater && iIdentifier != SubTests::TierTiming);
}

plTestAppRun plGameEngineTestWaterGallery::RunSubTest(plInt32 iIdentifier, plUInt32 uiInvocationCount)
{
  ++m_iFrame;

  switch (iIdentifier)
  {
    case SubTests::MainPipelineDrawsWater:
      return RunMainPipelineDrawsWater();
    case SubTests::OpenOceanCalm:
      return RunShots("OceanCalm");
    case SubTests::OpenOceanBreeze:
      return RunShots("OceanBreeze");
    case SubTests::OpenOceanStorm:
      return RunShots("OceanStorm");
    case SubTests::RollingStorm:
      return RunShots("RollingStorm");
    case SubTests::Beach:
      if (plEnvironmentVariableUtils::IsVariableSet("PL_WATER_REPLAY"))
      {
        // Reuse exactly the same pan for the beauty, SSR validity, roughness and reflected light views.
        // Reset simulated time every frame so wave animation does not contribute to the difference.
        const plInt32 mode = plEnvironmentVariableUtils::GetValueInt("PL_WATER_REPLAY", 0);
        const plInt32 frame = plMath::Max(0, m_iFrame - 60);
        const float t = plMath::Min(frame, 59) / 59.0f;
        const float height = mode == 0 ? 1.2f - 3.0f * plMath::Saturate((frame - 60) / 40.0f) : 1.2f;
        m_pOwnApplication->SetShot({"Shore", plVec3(32.0f, 26.0f, height), plVec3(5.0f, 23.0f + t * 14.0f, 0.0f), mode, false, 1.0f});
        m_pOwnApplication->Run();
        if (m_iFrame >= 60)
        {
          plStringBuilder name;
          name.SetFormat("Shore_{}_{}", mode, frame);
          PL_TEST_BOOL(m_pOwnApplication->SaveShot(name).Succeeded());
        }
        if (frame < (mode == 0 ? 119 : 59))
          return plTestAppRun::Continue;
        m_pOwnApplication->SetShot(m_pOwnApplication->GetShots(m_Scene)[0]);
        return plTestAppRun::Quit;
      }
      return RunShots("Beach");
    case SubTests::ShadedCove:
      return RunShots("Cove");
    case SubTests::RiverNetwork:
      return RunShots("Network");
    case SubTests::RiverBend:
      return RunShots("Bend");
    case SubTests::Bay:
      return RunShots("Bay");
    case SubTests::TierTiming:
      return RunTierTiming();
  }
  return plTestAppRun::Quit;
}

plTestAppRun plGameEngineTestWaterGallery::RunShots(plStringView sPrefix)
{
  const auto shots = m_pOwnApplication->GetShots(m_Scene);
  m_pOwnApplication->UpdateMarker();
  m_pOwnApplication->UpdateBay();
  if (shots[m_uiShot].m_iTier >= 0 && m_iShotFrame == 0)
  {
    if (auto* pCVar = static_cast<plCVarInt*>(plCVar::FindCVarByName("Water.Quality")))
      *pCVar = shots[m_uiShot].m_iTier;
  }
  if (shots[m_uiShot].m_bFollowBoat)
  {
    m_pOwnApplication->SetShot(shots[m_uiShot]);
  }
  m_pOwnApplication->Run();
  if (m_pOwnApplication->WasQuitRequested())
    return plTestAppRun::Quit;

  // The first shot waits for shaders, the sky probe and auto exposure. Later shots only for exposure and TAA.
  const plInt32 iSettleFrames = shots[m_uiShot].m_iSettleFrames > 0 ? shots[m_uiShot].m_iSettleFrames : (m_uiShot == 0 ? 90 : 40);
  ++m_iShotFrame;
  const bool bRolling = m_Scene == plWaterGalleryApplication::Scene::RollingStorm;
  const bool bBay = m_Scene == plWaterGalleryApplication::Scene::Bay;
  if (((bRolling && m_uiShot < 2) || (bBay && (m_uiShot == 2 || m_uiShot == 4)) || (m_Scene == plWaterGalleryApplication::Scene::OpenOcean && m_uiShot == 0)) && plEnvironmentVariableUtils::IsVariableSet("PL_WATER_CLIP"))
  {
    if (m_iShotFrame >= iSettleFrames)
    {
      plStringBuilder name;
      if (bRolling || bBay)
        name.SetFormat("{}_{}_Frame_{}", sPrefix, shots[m_uiShot].m_szName, m_iShotFrame - iSettleFrames);
      else
        name.SetFormat("{}_Frame_{}", sPrefix, m_iShotFrame - iSettleFrames);
      PL_TEST_BOOL(m_pOwnApplication->SaveShot(name).Succeeded());
    }
    if (m_iShotFrame < iSettleFrames + (bBay ? 239 : 599))
      return plTestAppRun::Continue;
  }
  if (m_iShotFrame < iSettleFrames)
    return plTestAppRun::Continue;

  if (m_uiShot == 0)
  {
    // A scene that silently lost a body or a junction would still produce pictures.
    PL_TEST_BOOL(m_pOwnApplication->CheckSceneIsValid());
    if (m_Scene == plWaterGalleryApplication::Scene::OpenOcean || bRolling)
      m_pOwnApplication->CheckSwellAgainstQueries();
  }

  plStringBuilder sName(sPrefix, "_", shots[m_uiShot].m_szName);
  PL_TEST_BOOL(m_pOwnApplication->SaveShot(sName).Succeeded());

  if (bRolling && m_uiShot == 2 && !plEnvironmentVariableUtils::IsVariableSet("PL_WATER_LEGACY_WAVES"))
  {
    // This camera is level. At the fixed time a crest must obscure some of the bright
    // sky above the centre row. A shoreline fade on upward rays erases the silhouette.
    plImage image;
    if (PL_TEST_BOOL(plImageConversion::Convert(m_pOwnApplication->GetLastScreenshot(), image, plImageFormat::R8G8B8A8_UNORM).Succeeded()))
    {
      const plUInt32 y = image.GetHeight() / 2;
      const auto* sky = image.GetPixelPointer<plUInt8>(0, 0, 0, 0, y / 2);
      const auto* horizon = image.GetPixelPointer<plUInt8>(0, 0, 0, 0, y - y / 20);
      plUInt32 covered = 0;
      for (plUInt32 x = 0; x < image.GetWidth(); ++x)
      {
        if (horizon[4 * x + 1] + 32 < sky[4 * x + 1])
          ++covered;
      }
      plLog::Info("Rolling storm crest covers {} of {} columns above the horizon", covered, image.GetWidth());
      PL_TEST_BOOL(covered > image.GetWidth() / 20);
    }
  }

  if (++m_uiShot >= shots.GetCount())
  {
    if (auto* pCVar = static_cast<plCVarInt*>(plCVar::FindCVarByName("Water.Debug.JunctionPatches")))
    {
      *pCVar = 0;
    }
    return plTestAppRun::Quit;
  }

  m_pOwnApplication->SetShot(shots[m_uiShot]);
  m_iShotFrame = 0;
  return plTestAppRun::Continue;
}

plTestAppRun plGameEngineTestWaterGallery::RunTierTiming()
{
  // GPU time of a whole frame for two views per quality tier, written to Gallery/TierTiming.csv, at this project's
  // 960 x 540. The numbers compare tiers with each other on this machine; they are not a budget for another one.
  // The wall clock column is there for reference only: it moves by several milliseconds from run to run.
  // The first row is the same frame without the water passes (injections off). The rows under High take one feature
  // out each, which is how the cost of that feature is read off.
  struct Row
  {
    const char* m_szName;
    bool m_bWaterPasses;
    plInt32 m_iTier;
    bool m_bNoTessellation;
    bool m_bNoCaustics;
    bool m_bNoSpectrum;
  };
  static const Row s_Rows[] = {
    {"NoWaterPasses", false, plWaterQualityTier::High, false, false, false},
    {"Low", true, plWaterQualityTier::Low, false, false, false},
    {"Balanced", true, plWaterQualityTier::Balanced, false, false, false},
    {"High", true, plWaterQualityTier::High, false, false, false},
    {"High without tessellation", true, plWaterQualityTier::High, true, false, false},
    {"High without caustics", true, plWaterQualityTier::High, false, true, false},
    {"High without spectrum and ripples", true, plWaterQualityTier::High, false, false, true},
    {"High without all three", true, plWaterQualityTier::High, true, true, true},
    {"Ultra", true, plWaterQualityTier::Ultra, false, false, false},
  };
  static const plWaterGalleryApplication::Shot s_Views[] = {
    {"RiverNetworkOverview", plVec3(-10.0f, -75.0f, 60.0f), plVec3(-4.0f, 4.0f, 0.0f)},
    {"SeaAtEyeLevel", plVec3(70.0f, -20.0f, 1.7f), plVec3(140.0f, 10.0f, 0.5f)},
  };
  const bool bLong = plEnvironmentVariableUtils::IsVariableSet("PL_WATER_LONG_TIMING");
  const plInt32 iWarmUpFrames = bLong ? 120 : 60;
  const plInt32 iMeasuredFrames = bLong ? 600 : 180;

  const plUInt32 uiStep = static_cast<plUInt32>(m_iPhase); // row * views + view
  const plUInt32 uiTier = uiStep / PL_ARRAY_SIZE(s_Views);
  const plUInt32 uiView = uiStep % PL_ARRAY_SIZE(s_Views);

  auto setRow = [](const Row& row)
  {
    SetCVarBool("Rendering.Pipeline.Injections", row.m_bWaterPasses);
    SetCVarBool("Water.Debug.NoTessellation", row.m_bNoTessellation);
    SetCVarBool("Water.Debug.NoCaustics", row.m_bNoCaustics);
    SetCVarBool("Water.Debug.NoSpectrum", row.m_bNoSpectrum);
    if (auto* pCVar = static_cast<plCVarInt*>(plCVar::FindCVarByName("Water.Quality")))
    {
      *pCVar = row.m_iTier;
    }
  };

  if (m_iShotFrame == 0)
  {
    setRow(s_Rows[uiTier]);
    m_pOwnApplication->SetShot(s_Views[uiView]);
  }

  const plTime start = plTime::Now();
  {
    // Without its pass, water in view makes the component warn once. That row is here on purpose.
    PL_LOG_BLOCK_MUTE();
    m_pOwnApplication->Run();
  }
  const plTime frameTime = plTime::Now() - start;
  if (m_pOwnApplication->WasQuitRequested())
    return plTestAppRun::Quit;

  ++m_iShotFrame;
  if (m_iShotFrame > iWarmUpFrames)
  {
    m_TimingSamples.PushBack(static_cast<float>(frameTime.GetMilliseconds()));
    // The GPU's own time for a whole frame, read back a few frames late. Zero where the backend has no timestamps.
    m_GpuTimingSamples.PushBack(static_cast<float>(plProfilingScopeAndMarker::GetLastFrameGpuTime().GetMilliseconds()));
  }
  if (m_iShotFrame < iWarmUpFrames + iMeasuredFrames)
    return plTestAppRun::Continue;

  // The median, so that a frame that compiled a shader or loaded a texture does not count.
  m_TimingSamples.Sort();
  m_GpuTimingSamples.Sort();
  const float fMedian = m_TimingSamples[m_TimingSamples.GetCount() / 2];
  const float fGpuMedian = m_GpuTimingSamples[m_GpuTimingSamples.GetCount() / 2];
  const float fGpuP90 = m_GpuTimingSamples[(m_GpuTimingSamples.GetCount() * 9) / 10];
  const float fGpuP95 = m_GpuTimingSamples[(m_GpuTimingSamples.GetCount() * 95) / 100];
  m_Timing.AppendFormat("{},{},{},{},{},{}\n", s_Rows[uiTier].m_szName, s_Views[uiView].m_szName, plArgF(fGpuMedian, 2), plArgF(fGpuP90, 2), plArgF(fGpuP95, 2), plArgF(fMedian, 2));
  PL_TEST_BOOL(fMedian > 0.0f);

  m_TimingSamples.Clear();
  m_GpuTimingSamples.Clear();
  m_iShotFrame = 0;
  ++m_iPhase;
  if (static_cast<plUInt32>(m_iPhase) < PL_ARRAY_SIZE(s_Rows) * PL_ARRAY_SIZE(s_Views))
    return plTestAppRun::Continue;

  setRow(s_Rows[3]);

  plFileWriter file;
  if (PL_TEST_BOOL(file.Open(":imgout/Gallery/TierTiming.csv").Succeeded()))
  {
    plStringBuilder sText("Tier,View,GpuFrameMedianMs,GpuFrameP90Ms,GpuFrameP95Ms,WallClockFrameMedianMs\n");
    sText.Append(m_Timing.GetView());
    file.WriteBytes(sText.GetData(), sText.GetElementCount()).IgnoreResult();
  }
  return plTestAppRun::Quit;
}

plTestAppRun plGameEngineTestWaterGallery::RunMainPipelineDrawsWater()
{
  // Nothing in this test touches a render pipeline. Water has to be in the frame because the plugin registered its
  // passes; it has to leave the frame when injections are switched off; and when the surface pass fails, the frame
  // has to be the frame without water, not a black one.
  const plInt32 iSettleFrames = m_iPhase == 0 ? 90 : 45;

  if (m_iPhase == 2)
  {
    // The engine logs the bypass of the failing pass. That is what this phase is for.
    PL_LOG_BLOCK_MUTE();
    m_pOwnApplication->Run();
  }
  else
  {
    m_pOwnApplication->Run();
  }
  if (m_pOwnApplication->WasQuitRequested())
    return plTestAppRun::Quit;

  if (++m_iShotFrame < iSettleFrames)
    return plTestAppRun::Continue;
  m_iShotFrame = 0;

  auto restore = []()
  {
    SetCVarBool("Rendering.Pipeline.Injections", true);
    SetCVarBool("Water.Debug.FailSurfacePass", false);
  };

  if (m_iPhase == 0)
  {
    // The view's pipeline holds a water surface pass that the engine placed.
    {
      plView* pView = nullptr;
      const plViewHandle hView = plRenderWorld::GetMainViews().IsEmpty() ? plViewHandle() : plRenderWorld::GetMainViews()[0];
      bool bInjected = false;
      if (plRenderWorld::TryGetView(hView, pView) && pView->GetRenderPipeline() != nullptr)
      {
        plHybridArray<plRenderPipelinePass*, 64> passes;
        pView->GetRenderPipeline()->GetPasses(passes);
        for (plRenderPipelinePass* pPass : passes)
        {
          bInjected |= pPass->IsInstanceOf<plWaterSurfacePass>() && pView->GetRenderPipeline()->IsPassInjected(pPass);
        }
      }
      PL_TEST_BOOL_MSG(bInjected, "The main view's pipeline has no injected water surface pass");
    }

    // What the engine did with the package's registrations over every pipeline it has built so far (the main view's,
    // and those of the sky light's reflection probe).
    {
      plDynamicArray<plRenderPipelineInjectionReport> reports;
      plRenderPipelineInjections::GetReports(reports);
      for (const plRenderPipelineInjectionReport& report : reports)
      {
        plLog::Info("Injection '{}' at {}: applied to {} pipelines, stood down in {}, point not found in {}, rejected in {}, switched off in {}. {}", report.m_sName, report.m_sPoint,
          report.m_uiApplied, report.m_uiStoodDown, report.m_uiPointNotFound, report.m_uiRejected, report.m_uiSwitchedOff, report.m_sLastProblem);
      }
    }

    m_WithWater.ResetAndCopy(m_pOwnApplication->GetLastScreenshot());
    PL_TEST_BOOL(m_pOwnApplication->SaveShot("MainPipeline_Water").Succeeded());
    SetCVarBool("Rendering.Pipeline.Injections", false);
    m_iPhase = 1;
    return plTestAppRun::Continue;
  }

  if (m_iPhase == 1)
  {
    m_WithoutInjections.ResetAndCopy(m_pOwnApplication->GetLastScreenshot());
    PL_TEST_BOOL(m_pOwnApplication->SaveShot("MainPipeline_InjectionsOff").Succeeded());

    float fMean = 0.0f, fChanged = 0.0f;
    if (PL_TEST_BOOL(CompareImages(m_WithWater, m_WithoutInjections, fMean, fChanged)))
    {
      PL_TEST_BOOL_MSG(fChanged > 0.2f, "Water must be visible through the main pipeline: only %.1f%% of the pixels differ from the frame without injections (mean difference %.4f)", fChanged * 100.0f, fMean);
    }

    SetCVarBool("Rendering.Pipeline.Injections", true);
    SetCVarBool("Water.Debug.FailSurfacePass", true);
    m_iPhase = 2;
    return plTestAppRun::Continue;
  }

  PL_TEST_BOOL(m_pOwnApplication->SaveShot("MainPipeline_SurfacePassFails").Succeeded());

  float fMean = 0.0f, fChanged = 0.0f;
  if (PL_TEST_BOOL(CompareImages(m_pOwnApplication->GetLastScreenshot(), m_WithoutInjections, fMean, fChanged)))
  {
    // Clouds and exposure drift a little between the two captures; a lost frame would differ everywhere.
    PL_TEST_BOOL_MSG(fChanged < 0.05f, "With a failing surface pass the frame must be the frame without water: %.1f%% of the pixels differ (mean difference %.4f)", fChanged * 100.0f, fMean);
  }
  if (PL_TEST_BOOL(CompareImages(m_pOwnApplication->GetLastScreenshot(), m_WithWater, fMean, fChanged)))
  {
    PL_TEST_BOOL_MSG(fChanged > 0.2f, "The failing surface pass still drew water (%.1f%% of the pixels differ from the frame with water)", fChanged * 100.0f);
  }

  restore();
  return plTestAppRun::Quit;
}
