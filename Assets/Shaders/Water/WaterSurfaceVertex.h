#pragma once

#include <Shaders/Water/WaterProfile.h>
#include <Shaders/Water/WaterSpectrumShape.h>

// The wave spectrum's cascades, one layer per profile slot and cascade, with mips (see WaterSpectrumAssemble.plShader).
Texture2DArray WaterSpectrumDisplacement BIND_GROUP(BG_RENDER_PASS);
Texture2DArray WaterSpectrumSlope BIND_GROUP(BG_RENDER_PASS);
Texture2DArray WaterInteractionAtlas BIND_GROUP(BG_RENDER_PASS);

// What one profile's waves do to a point of the undisplaced surface.
struct WaterWaveField
{
  float3 Offset;       // displacement of the point
  float2 Gradient;     // height gradient: the normal is normalize(-Gradient, 1)
  float Foam;          // spectrum fold foam, 0..1
  float RippleCeiling; // largest interaction ripple height this profile allows (m)
  float BaseHeight;
  float2 BaseGradient;
  float Matching;
};

WaterWaveField EvaluateWaterProfileWaves(plWaterGpuProfile profile, float3 baseWorldPosition, float waveAttenuation,
  float2 vertexFlowDirection, float2 ribbonCoordinates, float simulationTime, uint spectrumLayers, float vertexSpacing)
{
  const float4 waveParams = profile.WaveParams;
  // A river's waves live in the river's own coordinates: metres along it and metres across. They run downstream and
  // travel with the current, and because "along" follows the river, their crests stay square to the flow through
  // every bend. (In world space, with the flow direction of each vertex as the wave direction, the waves of a bend
  // all but vanished.) Lakes and oceans run with their wind in world space and do not advect.
  const bool usesVertexFlow = profile.SpectrumParams.w > 0.5;
  const float2 waveDirection = usesVertexFlow ? float2(1.0, 0.0) : profile.WindAndFlow.xy;
  const float2 wavePosition = usesVertexFlow ? float2(ribbonCoordinates.x - profile.WindAndFlow.z * profile.WindAndFlow.w * simulationTime, ribbonCoordinates.y) : baseWorldPosition.xy;

  const uint cascadeSlots = max(spectrumLayers / 4u, 1u);
  const uint cascadeCount = spectrumLayers > 0u ? min(min((uint)profile.SpectrumParams.y, cascadeSlots), 4u) : 0u;
  // The legacy four-component surface changes amplitude with the tier.
  const float baseShare = cascadeCount > 0u ? 0.5 : 1.0;

  WaterWaveField field;
  field.Matching = step(0.5, profile.SwellParams.x);
  [branch]
  if (field.Matching > 0.0)
  {
    const float4 swell = EvaluateWaterSwell(profile, baseWorldPosition.xy, vertexFlowDirection) * waveAttenuation;
    field.Offset = float3(0.0, 0.0, swell.z);
    field.Gradient = swell.xy;
  }
  else
  {
    float3 waveNormal;
    EvaluateWaterGerstner(wavePosition, simulationTime, waveParams.x * baseShare * waveAttenuation,
      waveParams.y, waveParams.z, waveParams.w, waveDirection, field.Offset, waveNormal);
    field.Gradient = -waveNormal.xy / max(waveNormal.z, 0.1);
    if (usesVertexFlow)
    {
      const float2 acrossDirection = float2(-vertexFlowDirection.y, vertexFlowDirection.x);
      field.Offset.xy = vertexFlowDirection * field.Offset.x + acrossDirection * field.Offset.y;
      field.Gradient = vertexFlowDirection * field.Gradient.x + acrossDirection * field.Gradient.y;
    }
  }
  field.BaseHeight = field.Offset.z;
  field.BaseGradient = field.Gradient;
  field.Foam = 0.0;
  field.RippleCeiling = profile.SpectrumParams.z > 0.0 ? profile.SpectrumParams.z : max(waveParams.x * 2.0, 0.5);

  if (waveAttenuation > 0.0 && cascadeCount > 0u)
  {
    const float resolution = max(GET_PUSH_CONSTANT(plWaterDrawConstants, SurfaceParams).z, 2.0);
    const uint firstSpectrumLayer = min((uint)profile.SpectrumParams.x, 3u) * cascadeSlots;
    [unroll]
    for (uint cascade = 0u; cascade < 4u; ++cascade)
    {
      if (cascade >= cascadeCount)
        break;
      const float domainLength = WaterCascadeLength(waveParams.y, float(cascade), float(cascadeCount));
      const float2 spectrumUV = baseWorldPosition.xy / domainLength;
      // A vertex stands for the water between it and its neighbours: it reads the mip whose texels are that far apart.
      // Waves shorter than the mesh can show are left to the pixel shader, which adds them as normals.
      const float lod = max(log2(vertexSpacing * resolution / domainLength), 0.0);
      const float4 displacement = WaterSpectrumDisplacement.SampleLevel(LinearSampler, float3(spectrumUV, firstSpectrumLayer + cascade), lod);
      const float4 slope = WaterSpectrumSlope.SampleLevel(LinearSampler, float3(spectrumUV, firstSpectrumLayer + cascade), lod);
      field.Offset += displacement.xyz * (waveAttenuation * profile.SwellParams.w);
      field.Gradient += slope.xy * (waveAttenuation * profile.SwellParams.w);
      field.Foam = max(field.Foam, displacement.w * profile.SwellParams.w);
    }
  }

  return field;
}

// Evaluates every source of geometric water displacement at an arbitrary base-space point. The fallback
// vertex path calls this once per authored vertex; the tessellated path calls it for every domain point.
// profilePair is the vertex colour of a finite mesh (see DecodeWaterProfilePair); a procedural patch passes
// float4(0, 1, 1, 1), which selects the draw's own profile.
// spacingScale is one, except on the edge an ocean ring shares with the coarser ring outside it: there the vertices
// of both rings have to read the waves at the coarser ring's scale, or the same point would be moved to two places.
VS_OUT EvaluateWaterSurfaceVertex(float3 baseWorldPosition, float2 uv, float waveAttenuation,
  float2 vertexFlowDirection, float4 profilePair, float spacingScale)
{
  const float vertexSpacing = max(GET_PUSH_CONSTANT(plWaterDrawConstants, SurfaceParams).y, 0.01) * max(spacingScale, 1.0);
  const uint spectrumLayers = GET_PUSH_CONSTANT(plWaterDrawConstants, PatchParams).y;
  const float simulationTime = GET_PUSH_CONSTANT(plWaterDrawConstants, SurfaceParams).x;

  uint profileIndexA;
  uint profileIndexB;
  float profileBlend;
  DecodeWaterProfilePair(profilePair, profileIndexA, profileIndexB, profileBlend);

  WaterWaveField field = EvaluateWaterProfileWaves(LoadWaterProfile(profileIndexA), baseWorldPosition, waveAttenuation,
    vertexFlowDirection, uv, simulationTime, spectrumLayers, vertexSpacing);
  [branch]
  if (profileBlend > 0.0 && profileIndexB != profileIndexA)
  {
    const WaterWaveField other = EvaluateWaterProfileWaves(LoadWaterProfile(profileIndexB), baseWorldPosition, waveAttenuation,
      vertexFlowDirection, uv, simulationTime, spectrumLayers, vertexSpacing);
    // Matched queries interpolate heights linearly. Retain legacy equal-power blending otherwise.
    const bool matchedPair = field.Matching * other.Matching > 0.5;
    const float weightA = matchedPair ? 1.0 - profileBlend : sqrt(1.0 - profileBlend);
    const float weightB = matchedPair ? profileBlend : sqrt(profileBlend);
    field.BaseHeight = field.BaseHeight * weightA + other.BaseHeight * weightB;
    field.BaseGradient = field.BaseGradient * weightA + other.BaseGradient * weightB;
    field.Matching = matchedPair ? 1.0 : 0.0;
    field.Offset = field.Offset * weightA + other.Offset * weightB;
    field.Gradient = field.Gradient * weightA + other.Gradient * weightB;
    field.Foam = lerp(field.Foam, other.Foam, profileBlend);
    field.RippleCeiling = lerp(field.RippleCeiling, other.RippleCeiling, profileBlend);
  }

  float3 waveOffset = field.Offset;
  float3 waveNormal = normalize(float3(-field.Gradient, 1.0));
  const uint debugMode = GET_PUSH_CONSTANT(plWaterDrawConstants, PatchParams).z;
  if (debugMode == 22u)
  {
    waveOffset = float3(0.0, 0.0, field.BaseHeight);
    waveNormal = normalize(float3(-field.BaseGradient, 1.0));
  }

  if (waveAttenuation > 0.0 && debugMode != 22u)
  {
    float4 interaction = 0.0;
    if (InteractionWindowParams.w > 0.5)
      interaction = SampleWaterInteraction(WaterInteractionAtlas, baseWorldPosition.xy, InteractionWindowParams);
    if (!all(abs(interaction) < 1024.0))
      interaction = 0.0;

    interaction.x = clamp(interaction.x, -field.RippleCeiling, field.RippleCeiling);
    const float2 interactionGradient = DecodeWaterInteractionGradient(interaction);
    if (field.Matching > 0.5 && interaction.y > 0.0 && InteractionWindowParams.w < 1.5)
    {
      // Suppress cosmetic chop at a fresh contact, keeping the queried wave and the ripple itself.
      const float contact = saturate(interaction.y);
      waveOffset = lerp(waveOffset, float3(0.0, 0.0, field.BaseHeight), contact);
      waveNormal = normalize(float3(-lerp(field.Gradient, field.BaseGradient, contact), 1.0));
    }

    // Interactions remain a height-field deformation. Shifting vertices laterally by opposing ring gradients
    // can invert adjacent triangles; the resulting vertical fans were previously mistaken for tessellation.
    waveOffset.z += interaction.x * waveAttenuation;
    waveNormal = normalize(waveNormal + float3(-interactionGradient, 0.0) * waveAttenuation);
  }

  VS_OUT output = (VS_OUT)0;
  output.WorldPosition = baseWorldPosition + waveOffset;
  output.Normal = waveNormal;
  output.TexCoord0 = uv;
#if WATER_GEOMETRY_SOURCE != WATER_GEOMETRY_SOURCE_FINITE
  // Ocean patches have no ribbon UVs. Carry the sampling footprint and elevation above still water.
  output.TexCoord0 = float2(vertexSpacing, waveOffset.z);
#endif
  output.BaseWorldXY = baseWorldPosition.xy;
  output.SpectrumFoam = saturate(field.Foam) * waveAttenuation;
  if (debugMode == 22u || debugMode == 23u)
    output.SpectrumFoam = debugMode == 22u ? field.BaseHeight : field.Offset.z - field.BaseHeight;
#if WATER_GEOMETRY_SOURCE == WATER_GEOMETRY_SOURCE_FINITE
  output.Tangent = float3(vertexFlowDirection, 0.0);
  output.BiTangent = float3(-vertexFlowDirection.y, vertexFlowDirection.x, 0.0);
  output.TexCoord1 = float2(waveAttenuation, waveOffset.z); // y: elevation above still water
  output.Color0 = profilePair;
#endif
#if WATER_RENDER_PASS == WATER_RENDER_PASS_CAUSTIC_FIELD
  const float2 fieldPosition = (output.WorldPosition.xy - WaterCausticFieldCenterAndExtent.xy) *
                               WaterCausticFieldCenterAndExtent.w;
  output.Position = float4(fieldPosition.x, -fieldPosition.y, 0.5, 1.0);
#else
  output.Position = mul(GetWorldToScreenMatrix(), float4(output.WorldPosition, 1.0));
#endif
#if CAMERA_MODE == CAMERA_MODE_STEREO
  output.RenderTargetArrayIndex = s_ActiveCameraEyeIndex;
#endif
  return output;
}
