#pragma once

#include <Shaders/Water/WaterDrawConstants.h>
#include <Shaders/Water/WaterProfileData.h>

StructuredBuffer<plWaterGpuProfile> WaterProfiles BIND_GROUP(BG_RENDER_PASS);

plWaterGpuProfile LoadWaterProfile(uint index)
{
  const uint count = max(GET_PUSH_CONSTANT(plWaterDrawConstants, ProfileParams).z, 1u);
  return WaterProfiles[min(index, count - 1u)];
}

// The same table, phase sign and weight normalization as plWaterWorldModule::EvaluateWaves. The phase offsets of the
// table already hold the simulation tick.
// xy are the query normal's gradient, z is height and w is vertical velocity.
float4 EvaluateWaterSwell(plWaterGpuProfile profile, float2 xy, float2 flow)
{
  float2 axis = profile.WindAndFlow.xy;
  if (profile.SpectrumParams.w > 0.5 && abs(profile.WindAndFlow.z) > 1.0e-6 && dot(flow, flow) > 1.0e-6)
    axis = flow * sign(profile.WindAndFlow.z);
  const float heading = atan2(axis.y, axis.x);
  float4 result = 0.0;
  float weight = 0.0;
  [loop]
  for (uint i = 0u; i < min((uint)profile.SwellParams.x, 16u); ++i)
  {
    const float4 wave = profile.Swell[i];
    float2 direction;
    sincos(heading + wave.x, direction.y, direction.x);
    const float omega = sqrt(9.81 * wave.y);
    float s, c;
    sincos(wave.y * dot(direction, xy) + wave.z, s, c);
    result += float4(direction * (wave.y * c * profile.WaveParams.w), s, -omega * c) * wave.w;
    weight += wave.w;
  }
  return result * (profile.WaveParams.x / max(weight, 1.0e-6));
}

// The two profiles of the draw itself. Procedural ocean patches have no vertices to carry a pair.
void GetWaterDrawProfilePair(out uint profileA, out uint profileB)
{
  const uint4 params = GET_PUSH_CONSTANT(plWaterDrawConstants, ProfileParams);
  profileA = params.x;
  profileB = params.y;
}

// A finite mesh carries its profile pair per vertex: Color0 is (weight of B, index of A, index of B) with the indices
// stored as n / 255. All three vertices of a triangle hold the same pair, so the interpolated indices only need rounding.
void DecodeWaterProfilePair(float4 vertexColor, out uint profileA, out uint profileB, out float weightB)
{
  uint drawA;
  uint drawB;
  GetWaterDrawProfilePair(drawA, drawB);
  const uint encodedA = (uint)(saturate(vertexColor.g) * 255.0 + 0.5);
  const uint encodedB = (uint)(saturate(vertexColor.b) * 255.0 + 0.5);
  profileA = encodedA >= WATER_PROFILE_FROM_DRAW ? drawA : encodedA;
  profileB = encodedB >= WATER_PROFILE_FROM_DRAW ? drawB : encodedB;
  weightB = saturate(vertexColor.r);
}
