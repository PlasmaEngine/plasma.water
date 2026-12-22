#pragma once

#include <Shaders/Common/ConstantBufferMacros.h>

#define WATER_SIMULATION_THREAD_GROUP_SIZE 8
#define WATER_MAX_SPECTRUM_PROFILES 4
// Matched waves turn by a whole number of steps per simulation tick, this many to a full turn. A power of two.
#define WATER_PHASE_PERIOD 1048576
#define WATER_INTERACTION_TILE_COUNT 32
#define WATER_MAX_INTERACTIONS_PER_TILE 16
#define WATER_INTERACTION_TILE_EVENT_RECORDS ((WATER_MAX_INTERACTIONS_PER_TILE + 3) / 4)
#define WATER_INTERACTION_TILE_RECORDS (1 + WATER_INTERACTION_TILE_EVENT_RECORDS)

// Table of the bow wake's ring: columns are radii, rows are times, both from zero to WATER_BOW_WAKE_RANGE in units of the event's own width.
#define WATER_BOW_WAKE_RADII 256
#define WATER_BOW_WAKE_TIMES 128
#define WATER_BOW_WAKE_RANGE 56.0
#define WATER_BOW_WAKE_EVENTS_PER_TILE 48

struct PL_SHADER_STRUCT plWaterGpuSpectrumProfile
{
  FLOAT4(WindDirectionSpeedAmplitude); // xy: wind direction, z: reserved, w: wave amplitude (m)
  FLOAT4(WaveParams);                  // x: dominant wavelength (m), y: steepness (how far crests are pushed together), z: foam crest threshold, w: amplitude scale that normalises the spectrum
  UINT4(ProfileParams);                // x: seed, y: spectrum mode, z: cascades, w: 1 when the slot is in use
  FLOAT4(BandParams);                  // x: cutoff in metres (zero for legacy), y: discard previous foam
};

struct PL_SHADER_STRUCT plWaterGpuInteraction
{
  FLOAT4(PositionRadius);   // xyz world position, w contact radius (m)
  FLOAT4(DirectionStrength); // xyz direction, w strength with gain applied
  UINT4(InteractionParams);  // x unused, y plWaterInteractionType, z age in seconds as float bits, w unused
};

struct PL_SHADER_STRUCT plWaterGpuBowWake
{
  FLOAT4(PositionWidthTime); // xy: world position, z: width of the push (m), w: age as a share of the table's times
  FLOAT4(AmplitudeContact);  // x: height at the origin of the table (m), y: hull radius (m), z: strength of the contact spot, w: foam it leaves
};

CONSTANT_BUFFER(plWaterSimulationConstants, 5)
{
  UINT4(WaterSimulationSize);  // xy: texels of a cascade, z: layers (profiles x cascades), w: profile slots
  FLOAT4(WaterSimulationTime); // x: time (s), y: elapsed (s), z: reset foam, w: 0 stationary, +/-1 selects drift history bank
  UINT4(WaterSimulationTick);  // x: simulation tick modulo WATER_PHASE_PERIOD, yzw: unused
};
