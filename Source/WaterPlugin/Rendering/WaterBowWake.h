#pragma once

#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Math/Float16.h>
#include <Foundation/Math/Vec2.h>
#include <Foundation/Math/Vec4.h>
#include <WaterPlugin/WaterPluginDLL.h>

#include <Shaders/Water/WaterSimulationConstants.h>

/// \brief The wake of a moving hull as a sum of dispersive wave rings.
///
/// Each event is the response of deep water to one round push: long waves run ahead of short ones, so the events that a
/// hull leaves along its path add up to the V behind it, with an angle that follows from its speed. One table of that
/// response serves every size of hull, because the response only depends on distance over the width of the push and on
/// time over the square root of that width.
namespace plWaterBowWake
{
  constexpr plUInt32 s_uiRadii = WATER_BOW_WAKE_RADII;
  constexpr plUInt32 s_uiTimes = WATER_BOW_WAKE_TIMES;
  constexpr float s_fRange = WATER_BOW_WAKE_RANGE; ///< Largest radius and time of the table, in its own units.
  constexpr float s_fDecaySeconds = 4.0f;
  constexpr float s_fLongestLifetime = 10.0f;
  /// Metres of height per metre of hull radius for an event of strength one.
  constexpr float s_fHeightPerRadius = 0.4f;
  /// A hull starts to leave foam at the first speed and leaves all of it from the second one on (m/s).
  constexpr float s_fFoamSpeeds[2] = {2.0f, 7.0f};

  struct Table
  {
    plVec2 m_Entries[s_uiTimes][s_uiRadii]; ///< Height, and its derivative along the radius. The height at the origin is one.
    float m_fReach[s_uiTimes];              ///< Radius beyond which the height stays below 0.2 %.
  };

  /// Built by the first call, which takes a few milliseconds.
  PL_WATER_DLL const Table& GetTable();

  /// The table in the layout of the texture that the shader reads.
  PL_WATER_DLL void GetTexels(plDynamicArray<plFloat16Vec2>& out_texels);

  /// Width in metres of the push, at least what the interaction atlas can show.
  PL_WATER_DLL float GetWidth(float fRadius, plUInt32 uiAtlasSize);
  PL_WATER_DLL float GetLifetime(float fWidth);

  /// Distance in metres that a hull covers between two events.
  PL_WATER_DLL float GetSpacing(float fRadius);

  /// \brief An event at one moment. Strength is a hull's strength times the distance to its last event over its radius.
  /// Speed is the hull's, in metres per second, and only decides how much foam it leaves.
  ///
  /// The event is over when out_event has no amplitude.
  PL_WATER_DLL void MakeEvent(const plVec2& vPosition, float fRadius, float fStrength, float fSpeed, float fAge, plUInt32 uiAtlasSize, plWaterGpuBowWake& out_event);

  /// Distance in metres that an event reaches.
  PL_WATER_DLL float GetReach(const plWaterGpuBowWake& event);

  /// Height (x) and height gradient (yz) that an event adds at a point, as the shader computes them.
  PL_WATER_DLL plVec3 Evaluate(const plWaterGpuBowWake& event, const plVec2& vPosition);

  /// \brief Lists the events that reach each tile of the atlas window around vAnchor.
  ///
  /// One entry per tile holds the first index times 64 plus the count, the indices follow. Where too many events overlap,
  /// the last ones in the list win, so it has to be ordered from old to new.
  PL_WATER_DLL void BuildTiles(plArrayPtr<const plWaterGpuBowWake> events, const plVec2& vAnchor, plDynamicArray<plUInt32>& out_tiles);
} // namespace plWaterBowWake
