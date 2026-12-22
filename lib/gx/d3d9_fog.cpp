#include "../d3d9/fog.hpp"
#include "d3d9_decode.hpp"
#include "gx.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace aurora::d3d9 {
namespace {
constexpr Module Log{"d3d9.fog"};
std::vector<FogV1> states;
struct SdkPacket {
  uint32_t ticket, index;
};
std::vector<SdkPacket> sdkPackets;
uint32_t previous{};
bool hasRuntime{};

uint32_t trace_number(const char* key) {
  const char* text = std::getenv(key);
  if (!text) return 1;
  const auto end = text + std::strlen(text);
  uint32_t result{};
  const auto [ptr, error] = std::from_chars(text, end, result);
  return error == std::errc{} && ptr == end && result ? result : 1;
}

struct FogTrace {
  uint32_t frame{}, draw{}, first{}, remaining{};
  std::string label;
  FILE* file{};
  void begin() {
    if (++frame == 1) {
      if (!std::getenv("AURORA_D3D9_FOG_TRACE")) return;
      first = trace_number("AURORA_D3D9_FOG_FIRST");
      remaining = trace_number("AURORA_D3D9_FOG_COUNT");
    }
    if (frame != first) return;
    const auto* path = _wgetenv(L"AURORA_D3D9_FOG_TRACE");
    if (!path || !*path || _wfopen_s(&file, path, L"wbx") != 0) {
      Log.warn("Fog trace requires a new writable CSV path");
      return;
    }
    std::fputs("frame,draw,material,route,index,mode,rgb,a,b,c,range,center,k0,k1,k2,k3,k4,k5,k6,k7,k8,k9,"
               "targetWidth,logicalX,logicalWidth,x,width,minZ,maxZ,p22,p23,perspective,sky,water,overlay,"
               "blend,src,dst,alphaTest,depthTest,depthWrite,vertices,indices\n", file);
  }
  void finish() {
    if (!file) return;
    draw = 0;
    label.clear();
    if (std::fflush(file) || !--remaining) {
      std::fclose(file);
      file = nullptr;
    }
  }
} trace;

uint32_t pack_rgb(const gx::FogState& fog) {
  auto byte = [](float v) { return static_cast<uint32_t>(v * 255.f + 0.5f); };
  return (byte(fog.color.x()) << 16) | (byte(fog.color.y()) << 8) | byte(fog.color.z());
}

// The list is usually a single room palette and a few material overrides.
// Keep the most recent index hot, and never store pointers across reallocations.
uint32_t intern(const FogV1& data) {
  if (previous && states[previous - 1] == data) return previous;
  const auto it = std::find(states.begin(), states.end(), data);
  previous = static_cast<uint32_t>(it - states.begin()) + 1;
  if (it == states.end()) states.push_back(data);
  return previous;
}

const char* resolve(Draw& d, const gx::GXState& state, uint32_t width,
                    const AuroraEnvironmentFog* environment = nullptr) {
  const auto& f = state.fog;
  if (d.sky) return "sky";
  if (!d.perspective) return "ortho";
  // MA06 carries atmospheric colour. MA09's neutral multiply fog is not a surface tint.
  const bool murk = d.waterGroup && d.waterLayer == AURORA_WATER_MURK && d.water == WaterRole::Murk;
  if (!murk && (d.water != WaterRole::None || d.waterLayer != AURORA_WATER_NONE)) return "water";
  if (!environment) {
    if (f.type == GX_FOG_NONE) return "off";
    if (f.type != GX_FOG_PERSP_LIN && (f.type < GX_FOG_PERSP_EXP || f.type > GX_FOG_PERSP_REVEXP2)) return "mode";
    if (f.a == 0.f) return "degenerate";
  }
  const auto& m = d.projection;
  if (m[8] || m[9] || m[12] || m[13] || m[14] != -1.f || m[15]) return "projection";

  FogV1 data{};
  if (environment) {
    // Source-less geometry has no quantized BP registers. The shader already
    // knows linear view depth, so encode (range * D - start) / (end - start).
    const float span = environment->endZ - environment->startZ;
    if (!std::isfinite(span) || span <= 0.f || environment->rgb > 0xffffffu) return "invalid";
    data = {GX_FOG_PERSP_LIN, environment->rgb, 1.f / span, 0.f, 1.f, environment->startZ / span};
  } else {
    // Use the original GX coefficient before the DX9 conversion rounds GX22-1.
    // Forward depth at eye Z = -D is maxZ + (maxZ-minZ)*(-GX22 + GX23/D).
    const double span = double(d.maxZ) - d.minZ;
    data = {static_cast<uint32_t>(f.type), pack_rgb(f), f.a,
            float(double(f.b) - d.maxZ + span * state.proj.m2[2]), float(-span * m[11]), f.c};
  }
  if (!std::isfinite(data.a) || !std::isfinite(data.bMinusP) || !std::isfinite(data.negQ) ||
      !std::isfinite(data.c) || data.negQ <= 0.f) return "invalid";
  if (environment ? environment->rangeEnabled : f.rangeEnabled) {
    // Same normalized offset and pair ordering as build_fog_range_lut.
    const auto& lv = state.logicalViewport;
    const float rw = std::max(d.width, 1.f);
    data.xScale = 2.f * width / rw;
    const int center = environment ? ((environment->center + 342) & 1023) - 342 : f.rangeCenter;
    data.xBias = -2.f * ((center - lv.left) / std::max(lv.width, 1.f) + d.x / rw);
    if (!width || !std::isfinite(data.xScale) || !std::isfinite(data.xBias)) return "invalid";
    for (unsigned i = 0; i < data.k.size(); ++i)
      data.k[i] = (environment ? environment->k[i ^ 1u] & 0xfff : f.rangeK[i ^ 1u]) / 64.f;
  }
  d.fogIndex = intern(data);
  return murk ? "murk" : "world";
}
} // namespace

void begin_fog_frame(bool runtime) noexcept {
  hasRuntime = runtime;
  previous = 0;
  states.clear();
  sdkPackets.clear();
  trace.begin();
}
void finish_fog_trace() noexcept { trace.finish(); }
void delay_linear_fog(float fraction) noexcept {
  if (!(fraction > 0.f && fraction < 1.f)) return;
  // f' = saturate((f - fraction) / (1 - fraction)). Keep full coverage at
  // the original far endpoint, including GX range correction and SDK packets.
  for (auto& fog : states) {
    // A short material-specific range can coexist with broad room fog.
    // negQ/a is the uncorrected axial span before the GX depth residual.
    if (fog.type != GX_FOG_PERSP_LIN || fog.a <= 0.f || fog.c < 0.f || fog.negQ <= 60000.f * fog.a) continue;
    fog.a /= 1.f - fraction;
    fog.c = (fog.c + fraction) / (1.f - fraction);
  }
}
bool fog_tracing() noexcept { return trace.file != nullptr; }
void fog_label(std::string name) noexcept {
  for (auto& ch : name) {
    if (ch == '"' || ch == '\r' || ch == '\n') ch = '_';
  }
  trace.label = std::move(name);
}

void capture_fog(Draw& d, const gx::GXState& state, uint32_t width) noexcept {
  d.fogIndex = 0;
  if (!hasRuntime && !trace.file) return;
  const auto* route = resolve(d, state, width);
  if (!trace.file) return;
  const auto& f = state.fog;
  const auto& lv = state.logicalViewport;
  fmt::print(trace.file, "{},{},\"{}\",{},{},{},{:06x},{},{},{},{},{}", trace.frame, ++trace.draw, trace.label, route,
             d.fogIndex, unsigned(f.type), pack_rgb(f), f.a, f.b, f.c, f.rangeEnabled, f.rangeCenter);
  for (auto k : f.rangeK) fmt::print(trace.file, ",{}", k);
  fmt::print(trace.file, ",{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", width, lv.left,
             lv.width, d.x, d.width, d.minZ, d.maxZ, state.proj.m2[2], state.proj.m2[3], d.perspective, d.sky,
             unsigned(d.waterLayer), d.terrainOverlay, d.blendMode, d.srcBlend, d.dstBlend, d.alphaFunc, d.depthTest,
             d.depthWrite, d.vertex_count(), d.indices.size());
}

void capture_sdk_fog(uint32_t ticket, const gx::GXState& state, uint32_t width,
                     const AuroraEnvironmentFog* environment) noexcept {
  if (!hasRuntime || !ticket) return;
  Draw draw{};
  gx::set_d3d9_projection(draw, state);
  resolve(draw, state, width, environment);
  sdkPackets.push_back({ticket, draw.fogIndex});
}

const FogV1* sdk_fog_data(uint32_t ticket) noexcept {
  // Only a handful of packets per visible room. Resolve once per range after
  // the FIFO drain, so a skipped command can never shift later assignments.
  const auto it = std::find_if(sdkPackets.begin(), sdkPackets.end(),
                               [ticket](SdkPacket p) { return p.ticket == ticket; });
  return it == sdkPackets.end() ? nullptr : fog_data(it->index);
}

const FogV1* fog_data(uint32_t index) noexcept {
  return index && index <= states.size() ? &states[index - 1] : nullptr;
}
} // namespace aurora::d3d9
