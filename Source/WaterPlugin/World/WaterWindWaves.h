#pragma once

#include <Foundation/Containers/DynamicArray.h>
#include <Foundation/Containers/StaticArray.h>
#include <Foundation/Math/Vec2.h>
#include <Foundation/Math/Vec3.h>
#include <Foundation/Math/Vec4.h>
#include <Foundation/SimdMath/SimdVec4f.h>
#include <WaterPlugin/Resources/WaterProfileResource.h>
#include <WaterPlugin/WaterPluginDLL.h>

/// \brief The long part of a matched wind sea on the CPU, for surface queries that have to agree with the drawn surface.
///
/// Holds the two largest cascades of the spectrum that the GPU draws, built from the same amplitudes and the same phase
/// steps, on the same grid as the High tier. What it leaves out are the shorter waves, see GetResidualDeviation.
///
/// A field depends on the profile and the tick alone, so any tick can be asked for in any order. The fields of the last
/// few ticks are kept. The class is not thread safe.
class PL_WATER_DLL plWaterWindWaves
{
public:
  static constexpr plUInt32 Resolution = 128;
  static constexpr plUInt32 MaxCascades = 2;
  static constexpr plUInt32 TickCapacity = 4;

  struct Sample
  {
    plVec3 m_vDisplacement = plVec3::MakeZero(); ///< Where a point of the still surface is moved to.
    plVec2 m_vGradient = plVec2::MakeZero();     ///< Height gradient at that point of the still surface.
    float m_fVerticalVelocity = 0.0f;
  };

  explicit plWaterWindWaves(const plWaterProfileResourceDescriptor& profile);

  /// Identifies the wind sea of a profile. Profiles with equal keys share one. Zero for a profile without a matched wind sea.
  static plUInt64 ComputeKey(const plWaterProfileResourceDescriptor& profile);

  plUInt64 GetKey() const { return m_uiKey; }

  /// The waves at a point of the still surface.
  Sample Evaluate(const plVec2& vStillPosition, plUInt64 uiTick);

  /// The point of the still surface that the waves, scaled by fAttenuation, move to vPosition.
  plVec2 FindStillPosition(const plVec2& vPosition, float fAttenuation, plUInt64 uiTick);

  /// Standard deviation in metres of the drawn waves that these fields leave out.
  float GetResidualDeviation() const { return m_fResidualDeviation; }

  /// Fields computed so far, for tests and profiling.
  plUInt32 GetTransformCount() const { return m_uiTransformCount; }
  plUInt64 GetMemoryUsage() const;

private:
  static constexpr plUInt32 s_uiSpectrumRows = 64; ///< Rows of the lattice that can hold a wave.

  /// One wave of the lattice together with its opposite.
  struct Mode
  {
    PL_DECLARE_POD_TYPE();

    float m_fRe;         ///< h0(k)
    float m_fIm;
    float m_fOppositeRe; ///< conj(h0(-k))
    float m_fOppositeIm;
    float m_fDirectionX; ///< Unit wave direction times the choppiness.
    float m_fDirectionY;
    float m_fOmega;
    plUInt32 m_uiSteps;
    plUInt32 m_uiTarget; ///< Index into the row transform's input.
  };

  struct Cascade
  {
    double m_fInverseLength = 0.0;
    float m_fTexelSize = 0.0f;
    plDynamicArray<Mode> m_Modes;
  };

  /// Displacement in xyz and vertical velocity in w, per texel.
  struct Field
  {
    plUInt64 m_uiTick = plMath::MaxValue<plUInt64>();
    plUInt64 m_uiLastUse = 0;
    plDynamicArray<plVec4> m_Texels[MaxCascades];
  };

  void BuildCascade(const plWaterProfileResourceDescriptor& profile, float fAmplitudeScale, plUInt32 uiCascade, plUInt32 uiCascadeCount, Cascade& out_cascade);
  const Field& AcquireField(plUInt64 uiTick);
  void Transform(const Cascade& cascade, plUInt64 uiTick, plDynamicArray<plVec4>& out_texels);
  plVec4 SampleField(const Field& field, plUInt32 uiCascade, const plVec2& vPosition) const;

  plUInt64 m_uiKey = 0;
  plStaticArray<Cascade, MaxCascades> m_Cascades;
  Field m_Fields[TickCapacity];
  plDynamicArray<plSimdVec4f> m_Work; ///< Real and imaginary parts of the two complex fields between their row and column transforms.
  plUInt64 m_uiUseCounter = 0;
  plUInt32 m_uiTransformCount = 0;
  float m_fResidualDeviation = 0.0f;
};
