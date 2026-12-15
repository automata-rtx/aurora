#pragma once

#include "../lib/logging.hpp"

#include <d3d9.h>
#include <remix/remix_c.h>
#include <wrl/client.h>

#include <array>
#include <cmath>

namespace aurora::d3d9 {

// Diagnostic builds only. Start directly in Ordon with the fixed-exposure test settings.
// Match receivers by world position so window size and small camera shifts don't move the sample.
class RemixLightTest {
  static constexpr Module Log{"remix-light-test"};
  static constexpr std::array<remixapi_Float3D, 2> Ground{{{-1810, 725, 7715}, {-1495, 705, 7750}}};
  static constexpr unsigned Interval = 90;
  struct Reading {
    double sum{};
    unsigned count{};
    double mean() const { return sum / count; }
  };
  using Pair = std::array<Reading, 2>;
  std::array<Pair, 5> readings{};
  remixapi_SceneLightHandle handle{};
  unsigned frame{};
  unsigned addAt{210};
  bool stopped{};

  void remove(const remixapi_Interface& sdk) {
    if (handle) {
      const auto result = sdk.SceneLightRemove(handle);
      if (result != REMIXAPI_ERROR_CODE_SUCCESS) {
        Log.error("FAIL removal at frame {} (SDK {})", frame, static_cast<unsigned>(result));
        stopped = true;
        return;
      }
      handle = nullptr;
      Log.info("Removed at frame {}", frame);
    }
  }

  // Read the same frame's raw world positions and final SDR backbuffer before PresentEx.
  static bool sample(const remixapi_Interface& sdk, IDirect3DDevice9Ex* device, Pair& readings) {
    using Surface = Microsoft::WRL::ComPtr<IDirect3DSurface9>;
    Surface back, positions, positionCopy, colorCopy;
    D3DSURFACE_DESC desc{};
    if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) || FAILED(back->GetDesc(&desc)) ||
        (desc.Format != D3DFMT_A8R8G8B8 && desc.Format != D3DFMT_X8R8G8B8)) {
      return false;
    }
    const auto w = desc.Width, h = desc.Height;
    constexpr auto format = D3DFMT_A32B32G32R32F;
    if (FAILED(device->CreateRenderTarget(w, h, format, D3DMULTISAMPLE_NONE, 0, FALSE, &positions, nullptr)) ||
        FAILED(device->CreateOffscreenPlainSurface(w, h, format, D3DPOOL_SYSTEMMEM, &positionCopy, nullptr)) ||
        FAILED(device->CreateOffscreenPlainSurface(w, h, desc.Format, D3DPOOL_SYSTEMMEM, &colorCopy, nullptr)) ||
        sdk.dxvk_CopyRenderingOutput(positions.Get(), REMIXAPI_DXVK_COPY_RENDERING_OUTPUT_TYPE_WORLD_POSITION_RAW) !=
            REMIXAPI_ERROR_CODE_SUCCESS ||
        FAILED(device->GetRenderTargetData(positions.Get(), positionCopy.Get())) ||
        FAILED(device->GetRenderTargetData(back.Get(), colorCopy.Get()))) {
      return false;
    }

    D3DLOCKED_RECT pos{}, color{};
    if (FAILED(positionCopy->LockRect(&pos, nullptr, D3DLOCK_READONLY))) {
      return false;
    }
    if (FAILED(colorCopy->LockRect(&color, nullptr, D3DLOCK_READONLY))) {
      positionCopy->UnlockRect();
      return false;
    }
    Pair current{};
    for (UINT y = 0; y < h; ++y) {
      const auto* xyz = reinterpret_cast<const float*>(static_cast<const BYTE*>(pos.pBits) + y * pos.Pitch);
      const auto* bgra = static_cast<const BYTE*>(color.pBits) + y * color.Pitch;
      for (UINT x = 0; x < w; ++x, xyz += 4, bgra += 4) {
        for (size_t i = 0; i < Ground.size(); ++i) {
          const float dx = xyz[0] - Ground[i].x, dz = xyz[2] - Ground[i].z;
          if (dx * dx + dz * dz < 28 * 28 && std::abs(xyz[1] - Ground[i].y) < 15) {
            // Invert linearToGamma in Remix utility/color.slangh before averaging red.
            current[i].sum += std::pow(bgra[2] / 255.0, 2.2);
            ++current[i].count;
          }
        }
      }
    }
    colorCopy->UnlockRect();
    positionCopy->UnlockRect();
    if (current[0].count < 256 || current[1].count < 256) {
      return false;
    }
    for (size_t i = 0; i < current.size(); ++i) {
      readings[i].sum += current[i].mean();
      ++readings[i].count;
    }
    return true;
  }

  void report() {
    stopped = true;
    for (const auto& pair : readings) {
      if (pair[0].count != 3 || pair[1].count != 3) {
        Log.error("FAIL incomplete sample window");
        return;
      }
    }
    const auto& [off, low, high, moved, removed] = readings;
    const double gain = (high[0].mean() - off[0].mean()) / (low[0].mean() - off[0].mean());
    const bool pass = low[0].mean() > 0.0001 && gain > 3.5 && gain < 4.5 &&
                      low[0].mean() > 4 * low[1].mean() && high[0].mean() > 4 * high[1].mean() &&
                      moved[1].mean() > 4 * moved[0].mean() && moved[1].mean() > 0.5 * high[0].mean() &&
                      off[0].mean() < low[0].mean() * 0.01 && off[1].mean() < low[0].mean() * 0.01 &&
                      removed[0].mean() < low[0].mean() * 0.01 && removed[1].mean() < low[0].mean() * 0.01;
    Log.info("{} linear red gain {:.3f}x", pass ? "PASS" : "FAIL", gain);
  }

public:
  void begin(const remixapi_Interface& sdk) {
    if (stopped) {
      return;
    }
    ++frame;
    if (!sdk.SceneLightAdd || !sdk.SceneLightUpdate || !sdk.SceneLightRemove || !sdk.dxvk_CopyRenderingOutput) {
      Log.error("FAIL required SDK functions unavailable");
      stopped = true;
      return;
    }
    if (frame == addAt + 3 * Interval) {
      remove(sdk);
      return;
    }
    if (frame != addAt && frame != addAt + Interval && frame != addAt + 2 * Interval) {
      return;
    }
    remixapi_LightInfoSphereEXT sphere{};
    sphere.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT;
    sphere.position = Ground[frame == addAt + 2 * Interval ? 1 : 0];
    sphere.position.y += 65;
    sphere.radius = 10;
    remixapi_LightInfo light{};
    light.sType = REMIXAPI_STRUCT_TYPE_LIGHT_INFO;
    light.pNext = &sphere;
    const float power = frame == addAt ? 1.f : 4.f;
    light.radiance = {power, power * 0.25f, power * 0.125f};
    const auto result = frame == addAt ? sdk.SceneLightAdd(&light, &handle) : sdk.SceneLightUpdate(handle, &light);
    if (result != REMIXAPI_ERROR_CODE_SUCCESS || !handle) {
      Log.error("FAIL submission at frame {} (SDK {})", frame, static_cast<unsigned>(result));
      stopped = true;
      remove(sdk);
      return;
    }
    Log.info("Frame {} at ({}, {}, {}) red {}", frame, sphere.position.x, sphere.position.y, sphere.position.z, power);
  }

  void measure(const remixapi_Interface& sdk, IDirect3DDevice9Ex* device) {
    if (stopped || frame < addAt - 25) {
      return;
    }
    // Sample three settled frames before each change, plus a final removal window.
    const unsigned offset = frame - (addAt - 25);
    const unsigned phase = offset / Interval;
    const unsigned within = offset % Interval;
    if (phase >= readings.size() || (within != 0 && within != 10 && within != 20)) {
      return;
    }
    auto& pair = readings[phase];
    if (!sample(sdk, device, pair)) {
      // Cold loads can still be presenting loading frames. Only retry before the light exists.
      if (phase == 0 && frame < 1080) {
        pair = {};
        addAt = frame + 40;
        return;
      }
      Log.error("FAIL readback or ground coverage at frame {}", frame);
      stopped = true;
      remove(sdk);
    } else if (within == 20) {
      Log.info("Phase {} linear red left {:.8f} right {:.8f}", phase, pair[0].mean(), pair[1].mean());
      if (phase == readings.size() - 1) {
        report();
      }
    }
  }

  void shutdown(const remixapi_Interface& sdk) {
    remove(sdk);
    if (!stopped) {
      Log.warn("Incomplete test at frame {}", frame);
    }
    *this = {};
  }
};
} // namespace aurora::d3d9
