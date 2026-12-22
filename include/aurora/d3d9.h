#pragma once

#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Delimit the game's sky lists in FIFO order, including replayed display lists.
#define GX_AURORA_SET_SKY 0x003B
enum AuroraSkyList { AURORA_SKY_END, AURORA_SKY_NORMAL, AURORA_SKY_TWILIGHT };
void aurora_d3d9_set_sky(enum AuroraSkyList list);
int aurora_d3d9_has_sky_probe(void);

// Before replay, each frame. Both values are normalized and independent of sky selection.
void aurora_d3d9_set_weather(float rain, float cloudShadowStrength);

// Optional per-frame adjustments for the accepted physical sky. Zero is neutral.
// Boost is additive to the sun's multiplier. The remaining fields are fractions.
typedef struct AuroraDaylight {
    float sunBoost, vertexShading, fogDelay, bloomReduction;
} AuroraDaylight;
void aurora_d3d9_set_daylight(AuroraDaylight daylight);

// Window thread, before replay. Colours are normalized game RGBA. sky.a is 1.
// Skip the original sky only when the receiver accepts this frame's snapshot.
typedef struct AuroraPhysicalSkyV1 {
  float sky[4], inner[4], outer[4], top[4], bottom[4], shadow[4];
  float sun[4], moon[4]; // unit direction toward the body, visibility
  float weather[4]; // cloud coverage, wind offset X/Z, moon phase
  float controls[4]; // palette match, intensity, cloud strength, Twilight
} AuroraPhysicalSkyV1;
bool aurora_d3d9_has_physical_sky(void);
bool aurora_d3d9_set_physical_sky(const AuroraPhysicalSkyV1* sky);

// V2 pairs the same sky with the game's current cloud placement. Only the
// first count quads are read. Empty packet clears the weather cards.
// V2 weather.xyz holds the separate horizon model flag and two UV offsets.
// V2 bottom.a carries normalized haze falloff (0..1 maps to 0..200%).
// Inputs can be reused as soon as we return.
typedef struct AuroraCloudQuad {
  float corners[4][3]; // eye-relative rays in UV order 00, 10, 01, 11
  float color[4]; // normalized sRGB and opacity
  uint32_t texture; // mask index 0..2
} AuroraCloudQuad;
typedef struct AuroraSkyClouds {
  uint32_t count;
  float heightOffset; // 0.09 * (eyeY - seaLevel), required even when count is zero
  uint8_t masks[3][32][64];
  AuroraCloudQuad quads[600]; // up to 300 placements and their mirrors
} AuroraSkyClouds;
bool aurora_d3d9_has_sky_clouds(void);
bool aurora_d3d9_set_physical_sky_v2(const AuroraPhysicalSkyV1* sky, const AuroraSkyClouds* clouds);

// Request a frame-local SDK fog ticket in FIFO order. Capture GX state for
// game geometry (including GX_FOG_NONE). Only source-less world geometry
// may explicitly request the environment instead. Ticket zero leaves fog off.
#define GX_AURORA_SDK_FOG 0x0047
typedef struct AuroraEnvironmentFog {
  float startZ, endZ;
  uint32_t rgb; // 0x00RRGGBB
  uint16_t rangeEnabled, center, k[10];
} AuroraEnvironmentFog;
uint32_t aurora_d3d9_capture_sdk_fog(void);
uint32_t aurora_d3d9_capture_environment_fog(const AuroraEnvironmentFog* environment);

// Kusa templates are immutable per quality (1 original, 2 medium, 3 high),
// cut state and variant. Supply the shared 32x32 RGB5A3 texture and one
// interpolated row-major 3x4 world transform per clump. Zero means draw via GX.
typedef struct AuroraGrassVertex {
  float x, y, z, nx, ny, nz, u, v;
} AuroraGrassVertex;
typedef struct AuroraGrassMesh {
  const AuroraGrassVertex* vertices;
  unsigned vertexCount;
  const unsigned* indices;
  unsigned indexCount;
} AuroraGrassMesh;
int aurora_d3d9_has_grass(void);
int aurora_d3d9_queue_grass(const unsigned char* rgb5a3, unsigned quality, int scattering, int cut,
                            const AuroraGrassMesh* meshes, unsigned variants, const float* world, unsigned count);

// Optional association between surface and companion draws in one frame.
// The opaque instance token is never dereferenced or used as a replacement key.
#define GX_AURORA_WATER_GROUP 0x003C
enum AuroraWaterLayer {
  AURORA_WATER_NONE,
  AURORA_WATER_SURFACE,
  AURORA_WATER_MURK,
  AURORA_WATER_GLINT,
  AURORA_WATER_WAVES,
  AURORA_WATER_TWILIGHT_MURK
};
void aurora_d3d9_water_group(const void* instance, enum AuroraWaterLayer layer);

// Per-shape hint only. The receiver still validates the GX recipe.
#define GX_AURORA_TERRAIN_ROLE 0x003D
enum AuroraTerrainRole {
    AURORA_TERRAIN_NONE, AURORA_TERRAIN_OVERLAY, AURORA_TERRAIN_PAINTED_BASE,
    AURORA_TERRAIN_SOFT_SHADING, AURORA_TERRAIN_TINT, AURORA_TERRAIN_ROOM_SHADE
};
void aurora_d3d9_terrain_role(enum AuroraTerrainRole role);
void aurora_d3d9_terrain_overlay(int enabled);

// Bracket one rigid architectural shape, including all of its GX strips.
#define GX_AURORA_WALL_GROUP 0x003E
void aurora_d3d9_wall_group(int enabled);

// Scope authored Twilight vertex colour to the following room shape.
#define GX_AURORA_TWILIGHT_ROOM 0x0043
void aurora_d3d9_twilight_room(int enabled);

// Bracket a candidate emitter. Aurora validates the actual TEV state at each draw.
#define GX_AURORA_EMISSION 0x0044
enum AuroraEmission {
    AURORA_EMISSION_NONE, AURORA_EMISSION_SWITCH, AURORA_EMISSION_SOL, AURORA_EMISSION_LARGE_SOL,
    AURORA_EMISSION_BEAMOS, AURORA_EMISSION_BEAMOS_RAMP, AURORA_EMISSION_HEART, AURORA_EMISSION_MARK,
    AURORA_EMISSION_LAVA, AURORA_EMISSION_WINDOW, AURORA_EMISSION_EYE,
    AURORA_EMISSION_SKYLIGHT, AURORA_EMISSION_TORCH, AURORA_EMISSION_EMBERS, AURORA_EMISSION_COUNT
};
void aurora_d3d9_emission(enum AuroraEmission kind);

// Bracket a reviewed room material. Zero clears the per-shape hint.
#define GX_AURORA_SURFACE_FAMILY 0x0046
enum AuroraSurfaceFamily {
  AURORA_SURFACE_NONE = 0, AURORA_SURFACE_GROUND = 1, AURORA_SURFACE_BARK = 2, AURORA_SURFACE_STONE = 3
};
void aurora_d3d9_surface_family(uint8_t family);

// Bracket one ordinary Bulblin body material (eye, skin, suso, bow = 0..3).
// Copy 26 row-major 3x4 world * inverse-bind matrices. Null ends the scope.
#define GX_AURORA_CHARACTER_POSE 0x0045
#define AURORA_BULBLIN_JOINTS 26
int aurora_d3d9_has_character_pose(void);
void aurora_d3d9_character_pose(unsigned actor, unsigned slot, const float* matrices);

// Optional fog trace only. Labels are copied into the FIFO and never used for classification.
#define GX_AURORA_FOG_LABEL 0x0042
int aurora_d3d9_fog_trace_enabled(void);
void aurora_d3d9_fog_label(const char* name);

// One resolved snapshot per GX frame. Omission releases control to Remix.
#define GX_AURORA_BLOOM 0x003F
enum AuroraBloomMode {
  AURORA_BLOOM_UNSET = 0,
  AURORA_BLOOM_OFF = 1,
  AURORA_BLOOM_CLASSIC = 2,
  AURORA_BLOOM_DUSK = 3
};
typedef struct AuroraBloom {
  enum AuroraBloomMode mode;
  unsigned char threshold, size, density, soft, glowEnabled;
  unsigned blendRGBA, monoRGBA; // 0xRRGGBBAA, independent mono even without glow
  float multiplier; // 0..1, controls reconstruction, distinct from Off
} AuroraBloom;
void aurora_d3d9_set_bloom(const AuroraBloom* bloom);

// Window thread. Percentages relative to the original ripple conversion (100, 100, 0).
int aurora_d3d9_has_water_materials(void);
void aurora_d3d9_set_water_ripples(int strength, int size, int smoothing);
// Optical density relative to palette-driven attenuation. Zero clears absorption.
int aurora_d3d9_has_water_density(void);
void aurora_d3d9_set_water_density(int percent);
int aurora_d3d9_has_water_scattering(void);
void aurora_d3d9_set_water_scattering(int enabled);
// Switch the registered Remix runtime between MA09 normals and wind waves.
int aurora_d3d9_has_procedural_water(void);
void aurora_d3d9_set_procedural_water(int enabled);
// Stock uses Remix defaults. Tuned uses the requested peak wavelength in cm.
void aurora_d3d9_set_water_waves(int tuned, int wavelength_cm);

// One frame of legacy directional light metadata for D3D9 translation.
// Unit world-space direction of travel, RGB before the runtime intensity scale.
// Slots 0 and 1 are independent. Omit a slot to clear it next replay.
// Native raster lighting stays disabled.
void aurora_d3d9_set_directional_light(unsigned slot, float x, float y, float z, float r, float g, float b);

// One retained light per GX room palette slot. Omit a slot to retire it on replay.
#define AURORA_TWILIGHT_LIGHTS 6
// Direction of travel and linear radiance use world space and SDK units.
// A positive attenuation radius selects a positional source for surface lighting.
// A zero visibility distance preserves normal distant shadow rays.
typedef struct AuroraTwilightLight {
  float direction[3], radiance[3], diameterDegrees;
  float position[3], attenuationRadius, visibilityDistance;
  // Positive spotRadius selects a standard SDK sphere with cone shaping.
  float spotRadius, cutoffDegrees, coneSoftness;
} AuroraTwilightLight;
int aurora_d3d9_has_twilight_lights(void);
void aurora_d3d9_set_twilight_light(unsigned slot, const AuroraTwilightLight* light);

// Window thread, before replay. One complete snapshot of retained sphere lights.
// Positions and radii are in world units. RGB is linear emitted radiance.
// Skipping submission keeps the previous snapshot. A zero count clears it.
typedef struct AuroraLocalLight {
  unsigned scene, actor, role;
  float x, y, z, radius, r, g, b;
} AuroraLocalLight;
int aurora_d3d9_has_local_lights(void);
void aurora_d3d9_set_local_lights(const AuroraLocalLight* lights, unsigned count);

#ifdef __cplusplus
}
#endif
