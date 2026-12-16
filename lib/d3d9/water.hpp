#pragma once

#include "backend.hpp"
#include <span>
#include <dolphin/gx/GXEnum.h>

namespace aurora::d3d9 {
struct WaterSurface {
  const Draw* draw;
  const Draw* murk;
  bool skip{};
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
