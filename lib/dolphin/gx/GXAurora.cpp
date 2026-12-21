#include "dolphin/gx/GXAurora.h"
#include <aurora/d3d9.h>

#include <limits>

#include "__gx.h"
#include "gx.hpp"
#include "../../window.hpp"

#include "../../gx/fifo.hpp"
#ifdef AURORA_D3D9
#include "../../d3d9/fog.hpp"
#endif

static void GXWriteString(const char* label) {
  auto length = strlen(label);

  if (length > std::numeric_limits<u16>::max()) {
    Log.warn("Debug marker size over u16 max, truncating");
    length = std::numeric_limits<u16>::max();
  }

  GX_WRITE_U16(length);
  GX_WRITE_DATA(label, length);
}

void GXPushDebugGroup(const char* label) {
  GX_WRITE_AURORA(GX_AURORA_DEBUG_GROUP_PUSH);
  GXWriteString(label);
}

void GXPopDebugGroup() { GX_WRITE_AURORA(GX_AURORA_DEBUG_GROUP_POP); }

void GXInsertDebugMarker(const char* label) {
  GX_WRITE_AURORA(GX_AURORA_DEBUG_MARKER_INSERT);
  GXWriteString(label);
}

void AuroraSetViewportPolicy(AuroraViewportPolicy policy) {
  aurora::gx::set_viewport_policy(policy);
}

void AuroraGetRenderSize(u32* width, u32* height) {
  const auto windowSize = aurora::window::get_window_size();
  if (width != nullptr) {
    *width = windowSize.fb_width;
  }
  if (height != nullptr) {
    *height = windowSize.fb_height;
  }
}

void AuroraGXSync() {
  GXFlush();
  aurora::gx::fifo::drain();
}

void GXSetViewportRender(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
  GX_WRITE_AURORA(GX_AURORA_LOAD_VIEWPORT_RENDER);
  GX_WRITE_F32(left);
  GX_WRITE_F32(top);
  GX_WRITE_F32(wd);
  GX_WRITE_F32(ht);
  GX_WRITE_F32(nearz);
  GX_WRITE_F32(farz);
}

void GXSetScissorRender(u32 left, u32 top, u32 wd, u32 ht) {
  GX_WRITE_AURORA(GX_AURORA_LOAD_SCISSOR_RENDER);
  GX_WRITE_U32(left);
  GX_WRITE_U32(top);
  GX_WRITE_U32(wd);
  GX_WRITE_U32(ht);
}

void GXSetProjectionFull(const void* mtx) {
  const f32* values = reinterpret_cast<const f32*>(mtx);
  GX_WRITE_AURORA(GX_AURORA_LOAD_PROJECTION_FULL);
  for (int i = 0; i < 16; ++i) {
    GX_WRITE_F32(values[i]);
  }
}

void GX2SetPolygonOffset(f32 mFrontOffset, f32 mFrontScale, f32 mBackOffset, f32 mBackScale, f32 mClamp) {
  GX_WRITE_AURORA(GX2_SET_POLYGON_OFFSET);
  GX_WRITE_F32(mFrontOffset);
  GX_WRITE_F32(mFrontScale);
  GX_WRITE_F32(mBackOffset);
  GX_WRITE_F32(mBackScale);
  GX_WRITE_F32(mClamp);
}

void aurora_d3d9_set_sky(AuroraSkyList list) {
  GX_WRITE_AURORA(GX_AURORA_SET_SKY);
  GX_WRITE_U8(static_cast<u8>(list));
}

void aurora_d3d9_terrain_role(AuroraTerrainRole role) {
  GX_WRITE_AURORA(GX_AURORA_TERRAIN_ROLE);
  GX_WRITE_U8(static_cast<u8>(role));
}

void aurora_d3d9_terrain_overlay(int enabled) {
  aurora_d3d9_terrain_role(enabled ? AURORA_TERRAIN_OVERLAY : AURORA_TERRAIN_NONE);
}

void aurora_d3d9_wall_group(int enabled) {
  GX_WRITE_AURORA(GX_AURORA_WALL_GROUP);
  GX_WRITE_U8(enabled != 0);
}

void aurora_d3d9_surface_family(uint8_t family) {
  GX_WRITE_AURORA(GX_AURORA_SURFACE_FAMILY);
  GX_WRITE_U8(family);
}

void aurora_d3d9_emission(AuroraEmission kind) {
  GX_WRITE_AURORA(GX_AURORA_EMISSION);
  GX_WRITE_U8(static_cast<u8>(kind));
}

void aurora_d3d9_character_pose(unsigned actor, unsigned slot, const float* matrices) {
  GX_WRITE_AURORA(GX_AURORA_CHARACTER_POSE);
  const bool begin = matrices && slot < 4;
  GX_WRITE_U8(begin ? slot + 1 : 0);
  if (begin) {
    GX_WRITE_U32(actor);
    // Opaque host-native block. The FIFO owns its copy before J3D can reuse the matrices.
    GX_WRITE_DATA(matrices, AURORA_BULBLIN_JOINTS * 12 * sizeof(float));
  }
}

void aurora_d3d9_twilight_room(int enabled) {
  GX_WRITE_AURORA(GX_AURORA_TWILIGHT_ROOM);
  GX_WRITE_U8(enabled != 0);
}

static u32 write_sdk_fog(const AuroraEnvironmentFog* environment) {
  // Producer thread only. Do not use a pointer into the pending transform list.
  static u32 ticket = 0;
  if (++ticket == 0) ++ticket;
  GX_WRITE_AURORA(GX_AURORA_SDK_FOG);
  GX_WRITE_U32(ticket);
  GX_WRITE_U8(environment != nullptr);
  if (environment) GX_WRITE_DATA(environment, sizeof(*environment));
  return ticket;
}

uint32_t aurora_d3d9_capture_sdk_fog(void) { return write_sdk_fog(nullptr); }

uint32_t aurora_d3d9_capture_environment_fog(const AuroraEnvironmentFog* environment) {
  return environment ? write_sdk_fog(environment) : 0;
}

void aurora_d3d9_fog_label(const char* name) {
  GX_WRITE_AURORA(GX_AURORA_FOG_LABEL);
  GXWriteString(name ? name : "");
}

#ifdef AURORA_D3D9
int aurora_d3d9_fog_trace_enabled(void) { return aurora::d3d9::fog_tracing(); }
#else
int aurora_d3d9_fog_trace_enabled(void) { return 0; }
#endif

void aurora_d3d9_set_bloom(const AuroraBloom* bloom) {
  GX_WRITE_AURORA(GX_AURORA_BLOOM);
  GX_WRITE_U8(bloom->mode);
  GX_WRITE_U8(bloom->threshold);
  GX_WRITE_U8(bloom->size);
  GX_WRITE_U8(bloom->density);
  GX_WRITE_U8(bloom->soft);
  GX_WRITE_U8(bloom->glowEnabled);
  GX_WRITE_U32(bloom->blendRGBA);
  GX_WRITE_U32(bloom->monoRGBA);
  GX_WRITE_F32(bloom->multiplier);
}

void aurora_d3d9_water_group(const void* instance, AuroraWaterLayer layer) {
  GX_WRITE_AURORA(GX_AURORA_WATER_GROUP);
  GX_WRITE_U64(reinterpret_cast<u64>(instance));
  GX_WRITE_U8(layer);
}

void GXCreateFrameBuffer(u32 width, u32 height) {
  GX_WRITE_AURORA(GX_AURORA_BEGIN_OFFSCREEN);
  GX_WRITE_U32(width);
  GX_WRITE_U32(height);
  aurora::gx::fifo::publish();
}

void GXRestoreFrameBuffer() {
  GX_WRITE_AURORA(GX_AURORA_END_OFFSCREEN);
  aurora::gx::fifo::publish();
}
