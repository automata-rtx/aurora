#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Delimit the game's sky lists in FIFO order, including replayed display lists.
#define GX_AURORA_SET_SKY 0x003B
void aurora_d3d9_set_sky(int enabled);

// Optional association between surface and companion draws in one frame.
// The opaque instance token is never dereferenced or used as a replacement key.
#define GX_AURORA_WATER_GROUP 0x003C
enum AuroraWaterLayer {
  AURORA_WATER_NONE,
  AURORA_WATER_SURFACE,
  AURORA_WATER_MURK,
  AURORA_WATER_GLINT,
  AURORA_WATER_WAVES
};
void aurora_d3d9_water_group(const void* instance, enum AuroraWaterLayer layer);

// Scope a candidate ground overlay to the following GX shape commands.
#define GX_AURORA_TERRAIN_OVERLAY 0x003D
void aurora_d3d9_terrain_overlay(int enabled);

// Window thread. Percentages relative to the original ripple conversion (100, 100, 0).
int aurora_d3d9_has_water_materials(void);
void aurora_d3d9_set_water_ripples(int strength, int size, int smoothing);
// Optical density relative to palette-driven attenuation. Zero clears absorption.
int aurora_d3d9_has_water_density(void);
void aurora_d3d9_set_water_density(int percent);
// Switch the registered Remix runtime between MA09 normals and wind waves.
int aurora_d3d9_has_procedural_water(void);
void aurora_d3d9_set_procedural_water(int enabled);

// One frame of legacy directional light metadata for D3D9 translation.
// Unit world-space direction of travel, RGB before the runtime intensity scale.
// Slots 0 and 1 are independent. Omit a slot to clear it next replay.
// Native raster lighting stays disabled.
void aurora_d3d9_set_directional_light(unsigned slot, float x, float y, float z, float r, float g, float b);

#ifdef __cplusplus
}
#endif
