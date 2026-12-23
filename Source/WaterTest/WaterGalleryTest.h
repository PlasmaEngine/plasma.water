#pragma once

#include <WaterTest/WaterRenderingTest.h>

/// \brief Scenes for looking at water, and for the checks that need a whole frame.
///
/// Every scene is built in code and rendered through the project's main render pipeline, which no test touches: the
/// water passes are in it only because the plugin registered them with the engine. Each shot is saved as a PNG under
/// the test output folder (Gallery/), so a change to waves, shading or stitching can be looked at, not only measured.
class plWaterGalleryApplication : public plWaterTestApplication
{
public:
  plWaterGalleryApplication();

  enum class Scene
  {
    OpenOcean,   ///< Deep water to the horizon with a few rocks, at three wind strengths.
    RollingStorm, ///< Large swells seen head-on and across the wind.
    Beach,       ///< A sand slope running into the sea: shore fade, shore foam and depth tint.
    ShadedCove,  ///< A cliff between a low sun and the water: what water does in shadow.
    RiverNetwork, ///< A lake, a river that leaves it and reaches the sea: junctions at both ends of one river.
    RiverBend,   ///< A river through two bends: flow direction, detail and foam advection.
    Bay,         ///< An island, a boat with a bow wake and buoys that float on the swell or on the drawn sea.
  };

  struct Shot
  {
    const char* m_szName;
    plVec3 m_vPosition;
    plVec3 m_vTarget;
    plInt32 m_iDebugMode = 0; ///< Water.Debug.JunctionPatches while the shot is taken: a shading term instead of the picture.
    bool m_bWireframe = false; ///< The view's wireframe mode, for looking at the mesh itself.
    float m_fClockSeconds = -1.0f; ///< Sets the water's clock to this before the shot settles. Negative: leave it running.
    bool m_bFollowBoat = false;    ///< Position and target are relative to the boat of the bay.
    plInt32 m_iSettleFrames = 0;   ///< Zero for the usual number.
    plInt32 m_iTier = -1;          ///< Water.Quality from this shot on. Negative: leave it.
  };

  plResult SetupScene(Scene scene, plUInt32 uiVariant, bool bCapture);
  plArrayPtr<const Shot> GetShots(Scene scene) const;
  void SetShot(const Shot& shot);

  /// False if a body of the scene has no geometry or a junction did not resolve. Logs which.
  bool CheckSceneIsValid();
  void CheckSwellAgainstQueries();
  void UpdateMarker();
  /// Moves the boat one frame along its course and puts it and the buoys on the water.
  void UpdateBay();

  /// Saves the last screenshot as <output>/Gallery/<name>.png.
  plResult SaveShot(plStringView sName);

protected:
  virtual plUniquePtr<plGameStateBase> CreateGameState() override;
  virtual void BeforeHighLevelSystemsShutdown() override;

private:
  plGameObject* AddBox(const char* szName, const plVec3& vCenter, const plVec3& vSize, const plColor& color, const plQuat& qRotation = plQuat::MakeIdentity());
  /// A height field over a rectangle, as sand below 0.6 m and grass above. Gives water real banks and a real bed.
  void AddTerrain(const char* szName, const plVec2& vMin, const plVec2& vMax, float fCellSize, const plDelegate<float(const plVec2&)>& height);
  plGameObject* AddWaterBody(const char* szName, plWaterBodyType::Enum type, const plWaterProfileResourceHandle& hProfile, plArrayPtr<const plVec3> spline, bool bClosed, float fHeight = 0.0f, float fOceanPatchSize = 32.0f);
  void AddJunction(plGameObject* pRiver, plGameObject* pOther, const plVec3& vPosition, bool bRiverEnd);
  void AddBoat();
  void AddBuoy(const plVec2& vPosition, bool bDrawnSea);
  /// The surface at a position for the next world update.
  bool SampleSurface(const plVec2& vPosition, bool bDrawnSea, plWaterSurfaceResult& out_result) const;
  void AddSunAndSky(const plVec3& vToSun, float fLux, bool bOvercast = false);

  struct Buoy
  {
    plGameObjectHandle m_hObject;
    plVec2 m_vPosition;
    bool m_bDrawnSea = false;
  };

  plMeshResourceHandle m_hBoxMesh;
  plGameObjectHandle m_hBoat;
  plDynamicArray<Buoy> m_Buoys;
  plUInt32 m_uiBoatFrame = 0;
  plGameObjectHandle m_hMarker;
  plDynamicArray<plMeshResourceHandle> m_TerrainMeshes;
  plUInt32 m_uiTerrainCounter = 0;
  plUInt32 m_uiProfileCounter = 0;
};

class plGameEngineTestWaterGallery : public plGameEngineTest
{
  using SUPER = plGameEngineTest;

public:
  virtual const char* GetTestName() const override;
  virtual plGameEngineTestApplication* CreateApplication() override;

protected:
  enum SubTests
  {
    MainPipelineDrawsWater,
    OpenOceanCalm,
    OpenOceanBreeze,
    OpenOceanStorm,
    Beach,
    ShadedCove,
    RiverNetwork,
    RiverBend,
    TierTiming,
    RollingStorm,
    Bay,
  };

  virtual void SetupSubTests() override;
  virtual plResult InitializeSubTest(plInt32 iIdentifier) override;
  virtual plTestAppRun RunSubTest(plInt32 iIdentifier, plUInt32 uiInvocationCount) override;

private:
  plTestAppRun RunShots(plStringView sPrefix);
  plTestAppRun RunMainPipelineDrawsWater();
  plTestAppRun RunTierTiming();

  plWaterGalleryApplication* m_pOwnApplication = nullptr;
  plWaterGalleryApplication::Scene m_Scene = plWaterGalleryApplication::Scene::OpenOcean;
  plInt32 m_iFrame = -1;
  plUInt32 m_uiShot = 0;
  plInt32 m_iShotFrame = 0;
  plInt32 m_iPhase = 0;
  plStringBuilder m_Timing;
  plDynamicArray<float> m_TimingSamples;
  plDynamicArray<float> m_GpuTimingSamples;
  plImage m_WithWater;
  plImage m_WithoutInjections;
};
