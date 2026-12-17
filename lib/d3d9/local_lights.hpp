#pragma once

#include <aurora/d3d9.h>
#include <remix/remix_c.h>

#include <array>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

namespace aurora::d3d9 {

// One set per SDK registration. ResetEx keeps the device and its retained handles.
class LocalLights {
  using Key = std::array<unsigned, 3>;
  struct Entry {
    remixapi_SceneLightHandle handle{};
    AuroraLocalLight sent{};
    bool seen{};
  };
  std::map<Key, Entry> retained;
  std::vector<AuroraLocalLight> snapshot;
  bool pending{};

  static auto properties(const AuroraLocalLight& v) {
    return std::tie(v.x, v.y, v.z, v.radius, v.r, v.g, v.b);
  }

  static bool valid(const AuroraLocalLight& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) &&
           std::isfinite(v.radius) && v.radius > 0 &&
           std::isfinite(v.r) && std::isfinite(v.g) && std::isfinite(v.b) &&
           v.r >= 0 && v.g >= 0 && v.b >= 0 && (v.r > 0 || v.g > 0 || v.b > 0);
  }

public:
  static bool supported(const remixapi_Interface& sdk) {
    return sdk.SceneLightAdd && sdk.SceneLightUpdate && sdk.SceneLightRemove;
  }

  void submit(const AuroraLocalLight* lights, unsigned count) {
    snapshot.clear();
    if (count) snapshot.assign(lights, lights + count);
    pending = true;
  }

  // Only called from replay on the window thread. A missed paint (e.g. pause)
  // differs from a complete snapshot containing no fixtures.
  remixapi_ErrorCode replay(const remixapi_Interface& sdk) {
    if (!pending || !supported(sdk)) return REMIXAPI_ERROR_CODE_SUCCESS;
    remixapi_ErrorCode result = REMIXAPI_ERROR_CODE_SUCCESS;
    for (const auto& v : snapshot) {
      if (!valid(v)) continue;
      auto& entry = retained[{v.scene, v.actor, v.role}];
      entry.seen = true;
      if (entry.handle && properties(entry.sent) == properties(v)) continue;

      remixapi_LightInfoSphereEXT sphere{};
      sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
      sphere.position = {v.x, v.y, v.z};
      sphere.radius = v.radius;
      remixapi_LightInfo light{};
      light.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
      light.pNext = &sphere;
      light.radiance = {v.r, v.g, v.b};
      auto handle = entry.handle;
      const auto status = handle ? sdk.SceneLightUpdate(handle, &light) : sdk.SceneLightAdd(&light, &handle);
      if (status == REMIXAPI_ERROR_CODE_SUCCESS && handle) {
        entry.handle = handle;
        entry.sent = v;
      } else {
        result = status == REMIXAPI_ERROR_CODE_SUCCESS ? REMIXAPI_ERROR_CODE_GENERAL_FAILURE : status;
      }
    }
    for (auto it = retained.begin(); it != retained.end();) {
      auto& entry = it->second;
      if (entry.seen) {
        entry.seen = false;
      } else {
        const auto status = entry.handle ? sdk.SceneLightRemove(entry.handle) : REMIXAPI_ERROR_CODE_SUCCESS;
        if (status == REMIXAPI_ERROR_CODE_SUCCESS || status == REMIXAPI_ERROR_CODE_INVALID_ARGUMENTS) {
          it = retained.erase(it);
          continue;
        }
        result = status;
      }
      ++it;
    }
    // Retry failed operations even if the next paint skips collection.
    pending = result != REMIXAPI_ERROR_CODE_SUCCESS;
    return result;
  }

  remixapi_ErrorCode shutdown(const remixapi_Interface& sdk) {
    submit(nullptr, 0);
    const auto result = replay(sdk);
    retained.clear();
    pending = false;
    return result;
  }
};
} // namespace aurora::d3d9
