#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// One frame of legacy directional light metadata for D3D9 translation.
// Unit world-space direction of travel, RGB before the runtime intensity scale.
// Slots 0 and 1 are independent. Omit a slot to clear it next replay.
// Native raster lighting stays disabled.
void aurora_d3d9_set_directional_light(unsigned slot, float x, float y, float z, float r, float g, float b);

#ifdef __cplusplus
}
#endif
