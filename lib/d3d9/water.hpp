#pragma once

#include "backend.hpp"
#include <algorithm>
#include <span>
#include <dolphin/gx/GXEnum.h>

namespace aurora::d3d9 {
// A flat I4 mip chain can encode increasing opacity at distance. Accept only
// uniform levels and a darkening ramp. Never treat patterned masks as constants.
inline uint8_t murk_ramp_alpha(std::span<const uint8_t> bytes, std::span<const size_t> ends,
                              uint8_t floor, uint8_t opacity) {
  size_t start = 0;
  uint8_t value = 255;
  for (auto end : ends) {
    if (end <= start || end > bytes.size()) return 0;
    const auto sample = bytes[start];
    if ((sample >> 4) != (sample & 15) || sample > value || (!start && sample != 255)) return 0;
    for (auto b : bytes.subspan(start, end - start)) {
      if (b != sample) return 0;
    }
    value = sample;
    start = end;
  }
  if (value == 255) return 0;
  // The merged draw has the shimmer UVs, not the murk footprint. Approximate
  // the two-stage TEV chain at its distant, full-vertex-alpha endpoint.
  return uint8_t((opacity * std::min(255, floor + 255 - value) + 127) / 255);
}

struct WaterSurface {
  const Draw* draw;
  const Draw* murk;
  bool skip{};

  uint32_t fog_index() const { return murk ? murk->fogIndex : 0; }
  uint32_t display_tint(uint32_t density) const {
    if (!murk || !murk->waterTintAlpha) return 0;
    // The far endpoint overstates coverage along the banks and the traced
    // medium already provides some colour. Retain 80% at the default 25%
    // density and above. Density zero must still give clear water.
    constexpr float coverageScale = 0.8f;
    const auto alpha = uint32_t(murk->waterTintAlpha * coverageScale * std::min(25u, density) / 25.f + 0.5f);
    return (alpha << 24) | (murk->waterColor & 0xffffffu);
  }
};

// Keep one owner per water model. Pair roles only after GX decoding and
// successful binding. A culled or unsupported owner cannot hide other layers.
inline std::vector<WaterSurface> water_surfaces(std::span<const Draw> draws) {
  std::vector<WaterSurface> result;
  for (const auto& draw : draws) {
    if (!draw.waterGroup || draw.palette || !draw.perspective || !draw.colorWrite ||
        !draw.vertex_count() || draw.indices.empty()) continue;
    if (draw.waterLayer == AURORA_WATER_SURFACE && draw.water == WaterRole::Shimmer) {
      result.push_back({&draw, nullptr});
    } else if (draw.waterLayer == AURORA_WATER_MURK && draw.water == WaterRole::Murk) {
      result.push_back({&draw, &draw});
    } else if ((draw.waterLayer == AURORA_WATER_GLINT && draw.water == WaterRole::Additive &&
                draw.waterVariant != WaterVariant::ScaledRaster) ||
               (draw.waterLayer == AURORA_WATER_WAVES && draw.base.texture && draw.blendMode == GX_BM_BLEND &&
                draw.srcBlend == GX_BL_SRCALPHA && draw.dstBlend == GX_BL_ONE)) {
      result.push_back({&draw, nullptr});
    }
  }
  for (auto& layer : result) {
    const auto group = layer.draw->waterGroup;
    const Draw* ripple = nullptr;
    const Draw* murk = nullptr;
    for (const auto& candidate : result) {
      if (candidate.draw->waterGroup != group || !candidate.draw->base.texture) continue;
      if (candidate.draw->waterLayer == AURORA_WATER_SURFACE) ripple = candidate.draw;
      if (candidate.draw->waterLayer == AURORA_WATER_MURK) murk = candidate.draw;
    }
    if (layer.draw->waterLayer == AURORA_WATER_SURFACE && layer.draw->base.texture) {
      layer.murk = murk;
    } else if (layer.draw->waterLayer == AURORA_WATER_MURK) {
      layer.skip = ripple != nullptr;
    } else {
      layer.skip = ripple || murk;
    }
  }
  return result;
}
} // namespace aurora::d3d9
