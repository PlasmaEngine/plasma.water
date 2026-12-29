#pragma once

#include <Shaders/Common/ConstantBufferMacros.h>
#include <Shaders/Common/Platforms.h>

// How many cross-sections of rivers one ocean patch can hold, see plWaterRenderData::MaxRiverSections.
#define WATER_MAX_RIVER_SECTIONS 32

// What the draws of one water pass share besides the profile table, plus what an ocean patch leaves out: two aprons
// and the rivers that run over it.
// Slot 7: must not collide with any constant buffer of the include set of WaterSurfaceModern.plShader -
// notably plClusteredDataConstants on slot 3 (via Lighting.h). A collision makes the pixel shader read
// per-frame cluster lighting data instead of these constants (flickering garbage water).
CONSTANT_BUFFER2(plWaterJunctionConstants, 7, BG_DRAW_CALL)
{
  FLOAT4(JunctionCutout0);      // first cutout: center.xy, direction.xy
  FLOAT4(JunctionCutout1);      // first cutout: halfLength (0: none), startHalfWidth, endHalfWidth, share of the length that keeps the start width
  FLOAT4(JunctionCutout2);      // second cutout: center.xy, direction.xy
  FLOAT4(JunctionCutout3);      // second cutout: halfLength (0: none), startHalfWidth, endHalfWidth, share of the length that keeps the start width
  FLOAT4(MainLightDirection);   // xyz: direction from the surface towards the light, w: unused
  FLOAT4(MainLightColorIntensity); // rgb: light color * intensity (physical units), w: unused
  FLOAT4(InteractionWindowParams); // xy: world-space center of the valid interaction window (camera anchor), z: inner half extent in meters, w: 0 without live data in the atlas, 1 with it, 2 when gameplay also queries the wind sea
  FLOAT4(WaterQualityParams);      // x: maximum inline SSR steps, yzw: normalized sunlight shared with underwater
  FLOAT4(TessellationParams);      // x: max factor, y: target edge pixels, z: interaction factor, w: interaction bounds valid
  FLOAT4(ActiveInteractionBounds); // world-space min.xy / max.xy of live interaction annuli
  UINT4(RiverSectionParams);       // x: number of river sections an ocean patch leaves out (0: none), y: bit i: the ground between section i and the next is left out
  FLOAT4(RiverSectionBounds);      // world-space min.xy / max.xy of all of them
  FLOAT4(RiverSections[WATER_MAX_RIVER_SECTIONS]); // left bank xy, right bank xy
};
