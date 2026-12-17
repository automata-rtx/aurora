#pragma once

#include "local_lights.hpp"

#include <cstdint>

namespace aurora::d3d9 {

// Private trailing pNext node understood by the paired Dusklight runtime.
// Keep the out-of-range tag in uint32_t rather than remixapi_StructType.
struct TwilightLightExt {
  uint32_t sType = 0x44534c31u;
  const void* pNext{};
  float position[3]{};
  float attenuationRadius{};
  float visibilityDistance{};
};

class TwilightLights {
  struct Slot {
    remixapi_SceneLightHandle handle{};
    AuroraTwilightLight light{};
  };
  std::array<Slot, AURORA_TWILIGHT_LIGHTS> slots{};

public:
  void begin_frame() {
    for (auto& slot : slots) slot.light = {};
  }

  void submit(unsigned slot, const AuroraTwilightLight& light) {
    if (slot >= slots.size()) return;
    for (int i = 0; i < 3; ++i) {
      if (!std::isfinite(light.direction[i]) || !std::isfinite(light.position[i]) ||
          !std::isfinite(light.radiance[i]) || light.radiance[i] < 0.f) return;
    }
    if (!std::isfinite(light.spotRadius) || light.spotRadius < 0.f) return;
    if (light.spotRadius > 0.f) {
      if (!(light.cutoffDegrees > 0.f && light.cutoffDegrees <= 90.f) ||
          !(light.coneSoftness > 0.f && light.coneSoftness <= 1.f)) return;
    } else if (!(light.diameterDegrees > 0.f && light.diameterDegrees <= 180.f)) return;
    if (!std::isfinite(light.attenuationRadius) || light.attenuationRadius < 0.f ||
        !std::isfinite(light.visibilityDistance) || light.visibilityDistance < 0.f) return;
    slots[slot].light = light;
  }

  remixapi_ErrorCode replay(const remixapi_Interface& sdk) {
    auto result = REMIXAPI_ERROR_CODE_SUCCESS;
    if (!LocalLights::supported(sdk)) return result;
    for (auto& slot : slots) {
      const auto& v = slot.light;
      if (!v.diameterDegrees && !v.spotRadius) {
        if (!slot.handle) continue;
        const auto status = sdk.SceneLightRemove(slot.handle);
        if (status == REMIXAPI_ERROR_CODE_SUCCESS || status == REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS) {
          slot.handle = nullptr;
        } else {
          result = status;
        }
        continue;
      }
      TwilightLightExt extra{};
      for (int i = 0; i < 3; ++i) extra.position[i] = v.position[i];
      extra.attenuationRadius = v.attenuationRadius;
      extra.visibilityDistance = v.visibilityDistance;
      remixapi_LightInfoDistantEXT distant{};
      distant.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISTANT_EXT;
      distant.pNext = &extra;
      distant.direction = {v.direction[0], v.direction[1], v.direction[2]};
      distant.angularDiameterDegrees = v.diameterDegrees;
      remixapi_LightInfo info{};
      info.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
      info.pNext = &distant;
      remixapi_LightInfoSphereEXT sphere{};
      if (v.spotRadius > 0.f) {
        sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
        sphere.position = {v.position[0], v.position[1], v.position[2]};
        sphere.radius = v.spotRadius;
        sphere.shaping_hasvalue = true;
        sphere.shaping_value = {distant.direction, v.cutoffDegrees, v.coneSoftness, 0.f};
        info.pNext = &sphere;
      }
      info.radiance = {v.radiance[0], v.radiance[1], v.radiance[2]};
      auto handle = slot.handle;
      const auto status = handle ? sdk.SceneLightUpdate(handle, &info) : sdk.SceneLightAdd(&info, &handle);
      if (status == REMIXAPI_ERROR_CODE_SUCCESS && handle) {
        slot.handle = handle;
      } else {
        if (status == REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS && slot.handle) {
          // The SDK reports both stale handles and rejected payloads this way.
          // Retire the previous light before trying to allocate another.
          const auto removed = sdk.SceneLightRemove(slot.handle);
          if (removed == REMIXAPI_ERROR_CODE_SUCCESS || removed == REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS)
            slot.handle = nullptr;
        }
        result = status == REMIXAPI_ERROR_CODE_SUCCESS ? REMIXAPI_ERROR_CODE_GENERAL_FAILURE : status;
      }
    }
    return result;
  }

  remixapi_ErrorCode shutdown(const remixapi_Interface& sdk) {
    begin_frame();
    const auto result = replay(sdk);
    slots = {};
    return result;
  }
};
} // namespace aurora::d3d9
