#include "d3d9_decode.hpp"

#include "gx.hpp"

#include <aurora/dl.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace aurora::gx {
namespace {
using Vec = Vec3<float>;
using Matrix = Mat3x4<float>;
using Bytes = std::span<const u8>;

struct Attribute {
  GXAttr attr;
  GXAttrType mode;
  GXCompType type;
  u32 offset, count, size;
  bool nbt3;
  float scale;
};

// FIFO scalars and attribute indices are big endian. Indexed arrays can have
// independent byte order and padding, including little-endian J3D skin data.
struct Layout {
  std::array<Attribute, GX_VA_TEX7 + 1> attrs;
  u32 active = 0;
  u32 stride = 0;

  bool build(const GXState& state, GXVtxFmt fmt) {
    if (fmt >= GX_MAX_VTXFMT || state.vtxDesc[GX_VA_POS] == GX_NONE) {
      return false;
    }
    for (u32 i = GX_VA_PNMTXIDX; i <= GX_VA_TEX7; ++i) {
      const auto mode = state.vtxDesc[i];
      if (mode == GX_NONE) {
        continue;
      }
      const auto attr = static_cast<GXAttr>(i);
      const auto& f = state.vtxFmts[fmt].attrs[i];
      if (mode > GX_INDEX16 || (i < GX_VA_POS && mode != GX_DIRECT) || f.frac > 31) {
        return false;
      }
      const bool color = i == GX_VA_CLR0 || i == GX_VA_CLR1;
      if ((color && f.type > GX_RGBA8) ||
          (!color && i >= GX_VA_POS && (f.type > GX_F32 || f.cnt > (i == GX_VA_NRM ? GX_NRM_NBT3 : GX_POS_XYZ)))) {
        return false;
      }
      const auto count = comp_cnt_count(attr, f.cnt);
      const u32 size = count * comp_type_size(attr, f.type);
      const bool nbt3 = i == GX_VA_NRM && f.cnt == GX_NRM_NBT3 && mode != GX_DIRECT;
      attrs[active++] = {attr, mode, f.type, stride, count, size, nbt3, 1.f / static_cast<float>(1u << f.frac)};
      stride += mode == GX_DIRECT ? size : (mode == GX_INDEX8 ? 1 : 2) * (nbt3 ? 3 : 1);
    }
    return true;
  }
};

Vec read_vector(const Attribute& a, const u8* src, std::endian order) {
  auto at = [&](u32 component) -> float {
    switch (a.type) {
    case GX_U8:
      return src[component] * a.scale;
    case GX_S8:
      return read_bits<s8>(src + component) * a.scale;
    case GX_U16:
      return read_bits<u16>(src + component * 2, order) * a.scale;
    case GX_S16:
      return read_bits<s16>(src + component * 2, order) * a.scale;
    case GX_F32:
      return read_bits<float>(src + component * 4, order);
    default:
      return 0.f;
    }
  };
  return {at(0), a.count >= 2 ? at(1) : 0.f, a.count >= 3 ? at(2) : 0.f};
}

u32 argb(u32 r, u32 g, u32 b, u32 a = 255) { return (a << 24) | (r << 16) | (g << 8) | b; }

u32 read_color(GXCompType type, const u8* src, std::endian order) {
  auto expand = [](u32 value, u32 mask) { return ((value & mask) * 255 + mask / 2) / mask; };
  switch (type) {
  case GX_RGB565: {
    const u32 v = read_bits<u16>(src, order);
    return argb(expand(v >> 11, 31), expand(v >> 5, 63), expand(v, 31));
  }
  case GX_RGBA4: {
    const u32 v = read_bits<u16>(src, order);
    return argb(expand(v >> 12, 15), expand(v >> 8, 15), expand(v >> 4, 15), expand(v, 15));
  }
  case GX_RGBA6: {
    const u32 v = order == std::endian::little ? src[0] | (src[1] << 8) | (src[2] << 16)
                                               : src[2] | (src[1] << 8) | (src[0] << 16);
    return argb(expand(v >> 18, 63), expand(v >> 12, 63), expand(v >> 6, 63), expand(v, 63));
  }
  default: // RGB8, RGBX8 and RGBA8 are byte streams in both orders.
    return argb(src[0], src[1], src[2], type == GX_RGBA8 ? src[3] : 255);
  }
}

struct Inputs {
  Vec pos, nrm{1.f, 0.f, 0.f}, binrm, tangent;
  u32 color[2]{0xffffffff, 0xffffffff};
  Vec uv[MaxTexCoord];

  bool load(const GXState& state, const Layout& layout, const u8* vertex) {
    for (u32 i = 0; i < layout.active; ++i) {
      const auto& a = layout.attrs[i];
      if (a.attr < GX_VA_POS) {
        continue; // Direct matrix selectors are read separately.
      }
      const u8* data = vertex + a.offset;
      auto order = std::endian::big;
      const bool nbt = a.attr == GX_VA_NRM && a.count == 9;
      const u32 step = nbt ? a.size / 3 : a.size;
      for (u32 slice = 0; slice < (nbt ? 3u : 1u); ++slice) {
        const u8* src;
        if (a.mode == GX_DIRECT) {
          src = data + slice * step;
        } else {
          const auto& array = state.arrays[a.attr];
          const u32 indexNum = a.nbt3 ? slice : 0;
          const u32 index = a.mode == GX_INDEX8 ? data[indexNum] : read_bits<u16>(data + indexNum * 2);
          const u32 offset = index * array.stride + slice * step;
          if (array.data == nullptr || offset > array.size || step > array.size - offset) {
            return false;
          }
          src = static_cast<const u8*>(array.data) + offset;
          order = array.le ? std::endian::little : std::endian::big;
        }
        if (a.attr == GX_VA_POS) {
          pos = read_vector(a, src, order);
        } else if (a.attr == GX_VA_NRM) {
          (slice == 0 ? nrm : slice == 1 ? binrm : tangent) = read_vector(a, src, order);
        } else if (a.attr == GX_VA_CLR0 || a.attr == GX_VA_CLR1) {
          color[a.attr - GX_VA_CLR0] = read_color(a.type, src, order);
        } else {
          uv[a.attr - GX_VA_TEX0] = read_vector(a, src, order);
        }
      }
    }
    return true;
  }
};

Vec transform(const Matrix& matrix, Vec xyz, float w) {
  auto dot = [&](const Vec4<float>& row) { return xyz.x * row[0] + xyz.y * row[1] + xyz.z * row[2] + w * row[3]; };
  return {dot(matrix.m0), dot(matrix.m1), dot(matrix.m2)};
}

Vec normalize(Vec v) {
  const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
  return len > 0.f ? Vec{v.x / len, v.y / len, v.z / len} : v;
}

template <class Pass, class Arg>
bool uses(const Pass& pass, Arg arg) {
  return pass.a == arg || pass.b == arg || pass.c == arg || pass.d == arg;
}

u32 material_color(const Vec4<float>& c) {
  auto byte = [](float v) { return static_cast<u32>(std::clamp(v, 0.f, 1.f) * 255.f + 0.5f); };
  return argb(byte(c.x()), byte(c.y()), byte(c.z()), byte(c.w()));
}

using ColorPass = TevPass<GXTevColorArg, GX_CC_ZERO>;
using AlphaPass = TevPass<GXTevAlphaArg, GX_CA_ZERO>;

bool simple_add(const TevOp& op) {
  return op.op == GX_TEV_ADD && op.bias == GX_TB_ZERO && op.outReg == GX_TEVPREV;
}

std::optional<u32> constant_rgb(const GXState& state, const TevStage& stage, GXTevColorArg arg) {
  if (arg == GX_CC_ZERO) {
    return 0;
  }
  if (arg <= GX_CC_C2 && arg % 2 == 0) {
    // TEV register inputs A/B/C wrap rather than saturate.
    const auto& reg = state.colorRegs[arg / 2];
    auto byte = [](float v) { return static_cast<u8>(std::lround(v * 255.f)); };
    return argb(byte(reg.x()), byte(reg.y()), byte(reg.z()), 0);
  }
  if (arg == GX_CC_KONST && stage.kcSel >= GX_TEV_KCSEL_K0 && stage.kcSel <= GX_TEV_KCSEL_K3) {
    return material_color(state.kcolors[stage.kcSel - GX_TEV_KCSEL_K0]) & 0xffffff;
  }
  return std::nullopt;
}

// PREV + texture * factor. Either operand order is valid. The RGB factor
// must be independent of PREV, which stage 0 has already overwritten.
std::optional<GXTevColorArg> additive_factor(const TevStage& stage) {
  const auto& c = stage.colorPass;
  if (!simple_add(stage.colorOp) || stage.colorOp.scale != GX_CS_SCALE_1 ||
      stage.texMapId >= GX_MAX_TEXMAP || stage.texCoordId >= GX_MAX_TEXCOORD ||
      c.a != GX_CC_ZERO || c.d != GX_CC_CPREV || (c.b != GX_CC_TEXC && c.c != GX_CC_TEXC)) {
    return std::nullopt;
  }
  const auto factor = c.b == GX_CC_TEXC ? c.c : c.b;
  switch (factor) {
  case GX_CC_KONST:
  case GX_CC_ONE:
  case GX_CC_C0:
  case GX_CC_C1:
  case GX_CC_C2:
    return factor;
  default:
    return std::nullopt;
  }
}

// Recognize D + mix(A, B, TEXC). Keep both endpoints in draw state so
// colour animation and item variants share the original texture and mesh.
std::optional<d3d9::TextureTint> texture_tint(const GXState& state, GXTexMapID map) {
  if (map == GX_TEXMAP_NULL || state.numTevStages == 0 || state.numTevStages > 2) {
    return std::nullopt;
  }
  const auto& first = state.tevStages[0];
  if (first.texMapId != map || first.tevSwapTex >= MaxTevSwap || state.tevSwapTable[first.tevSwapTex] ||
      !simple_add(first.colorOp)) {
    return std::nullopt;
  }
  const auto& next = state.tevStages[1];
  const bool two = state.numTevStages == 2;
  // A destination-colour multiply must stay between the comparison's
  // constant D and saturated D + 1. Approximate the indirect comparison
  // with a continuous mask. Black edge vertices drive the threshold, not RGB.
  if (two && state.blendMode == GX_BM_BLEND && state.blendFacSrc == GX_BL_DSTCLR &&
      state.blendFacDst == GX_BL_ZERO && first.colorOp.scale == GX_CS_DIVIDE_2 &&
      first.colorPass == ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_KONST} &&
      next.texMapId < GX_MAX_TEXMAP && next.texCoordId < GX_MAX_TEXCOORD &&
      next.colorOp.op == GX_TEV_COMP_R8_GT && next.colorOp.outReg == GX_TEVPREV && next.colorOp.clamp &&
      next.colorPass == ColorPass{GX_CC_TEXC, GX_CC_CPREV, GX_CC_ONE, GX_CC_KONST}) {
    if (auto floor = constant_rgb(state, next, GX_CC_KONST)) {
      return d3d9::TextureTint{*floor, 0xffffff, 0};
    }
  }
  if (first.colorOp.scale != GX_CS_SCALE_1) {
    return std::nullopt;
  }

  const TevStage* ramp = &first;
  auto mask = GX_CC_TEXC;
  u8 diffuseScale = 0;
  auto input = d3d9::TintInput::Texture;
  if (two) {
    const auto& c = next.colorPass;
    if (!simple_add(next.colorOp)) {
      return std::nullopt;
    }
    if (first.colorPass == ColorPass{GX_CC_ZERO, GX_CC_RASA, GX_CC_ONE, GX_CC_ZERO} &&
        first.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO} &&
        first.tevSwapRas < MaxTevSwap && state.tevSwapTable[first.tevSwapRas].alpha == GX_CH_ALPHA &&
        (first.channelId == GX_COLOR0A0 || first.channelId == GX_COLOR0) &&
        c.a == GX_CC_ZERO && c.c == GX_CC_CPREV && next.colorOp.scale == GX_CS_SCALE_1) {
      // Some additive layers use raster alpha for RGB and the texture
      // only for coverage. Sampling its grey mask as RGB creates white seams.
      ramp = &next;
      mask = GX_CC_CPREV;
      input = d3d9::TintInput::RasterAlpha;
    } else if (first.colorPass == ColorPass{GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO} &&
        next.colorOp.scale == GX_CS_SCALE_1) {
      // J2D can sample first and recolour PREV in a second stage.
      ramp = &next;
      mask = GX_CC_CPREV;
    } else if ((c == ColorPass{GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO} ||
                c == ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_CPREV, GX_CC_ZERO}) &&
               next.colorOp.scale <= GX_CS_SCALE_4 && next.tevSwapRas < MaxTevSwap &&
               !state.tevSwapTable[next.tevSwapRas]) {
      diffuseScale = static_cast<u8>(1u << next.colorOp.scale);
    } else if (!additive_factor(next)) {
      return std::nullopt;
    }
  }
  auto c = ramp->colorPass;
  if (c.a == GX_CC_ZERO && c.b == mask) {
    std::swap(c.b, c.c);
  }
  if (c.c != mask || (c.a == GX_CC_ZERO && c.b == GX_CC_ZERO)) {
    return std::nullopt;
  }
  // A negative D must be subtracted *after* interpolation. Clamping the
  // endpoints first washes out dark parts of the mask. Share stage 1 with
  // the alternative diffuse multiply, never silently discard either.
  u32 subtract = 0;
  if (c.d != GX_CC_ZERO) {
    if (c.d > GX_CC_C2 || c.d % 2 != 0) {
      return std::nullopt;
    }
    const auto& offset = state.colorRegs[c.d / 2];
    if (offset.x() > 0 || offset.y() > 0 || offset.z() > 0) {
      return std::nullopt;
    }
    subtract = material_color({-offset.x(), -offset.y(), -offset.z(), 0});
    if (subtract && diffuseScale) {
      return std::nullopt;
    }
  }
  const auto low = constant_rgb(state, *ramp, c.a);
  const auto high = constant_rgb(state, *ramp, c.b);
  if (!low || !high) {
    return std::nullopt;
  }
  return d3d9::TextureTint{*low, *high, diffuseScale, subtract, input};
}

bool plain_sample(const GXState& state, const TevStage& stage) {
  return stage.texMapId < GX_MAX_TEXMAP && stage.texCoordId < GX_MAX_TEXCOORD &&
         stage.tevSwapTex < MaxTevSwap && !state.tevSwapTable[stage.tevSwapTex] &&
         stage.indTexMtxId == GX_ITM_OFF && !stage.indTexAddPrev &&
         stage.indTexWrapS == GX_ITW_OFF && stage.indTexWrapT == GX_ITW_OFF;
}

std::optional<u32> highlight_rgb(const GXState& state, GXTexMapID map, bool hasRamp) {
  if (state.numTevStages != 2 || map == GX_TEXMAP_NULL) {
    return std::nullopt;
  }
  const auto& base = state.tevStages[0];
  const auto& add = state.tevStages[1];
  const auto factor = additive_factor(add);
  if (!factor || base.texMapId != map || !simple_add(base.colorOp) || base.colorOp.scale != GX_CS_SCALE_1 ||
      !base.colorOp.clamp || !add.colorOp.clamp) {
    return std::nullopt;
  }
  const auto& c = base.colorPass;
  if (!hasRamp && c != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO} &&
      c != ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO} &&
      c != ColorPass{GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO} &&
      c != ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC}) {
    return std::nullopt;
  }
  if (!plain_sample(state, base) || !plain_sample(state, add)) {
    return std::nullopt;
  }
  const auto type = state.tcgs[add.texCoordId].type;
  if (type != GX_TG_MTX2x4 && type != GX_TG_MTX3x4) {
    return std::nullopt;
  }
  if (*factor == GX_CC_ONE) {
    return 0xffffff;
  }
  if (*factor == GX_CC_KONST && add.kcSel <= GX_TEV_KCSEL_1_8) {
    const auto byte = static_cast<u32>(std::lround((8 - add.kcSel) * (255.f / 8.f)));
    return byte * 0x010101;
  }
  return constant_rgb(state, add, *factor);
}

std::optional<u8> konst_alpha(const GXState& state, const TevStage& stage) {
  if (stage.kaSel <= GX_TEV_KASEL_1_8) {
    return static_cast<u8>(std::lround((8 - stage.kaSel) * (255.f / 8.f)));
  }
  if (stage.kaSel >= GX_TEV_KASEL_K0_R && stage.kaSel <= GX_TEV_KASEL_K3_A) {
    const u32 selector = stage.kaSel - GX_TEV_KASEL_K0_R;
    return static_cast<u8>(std::lround(state.kcolors[selector % 4][selector / 4] * 255.f));
  }
  return std::nullopt;
}

// GX alpha = D + mix(A, B, C). With A and D zero we can implement a
// register * texture fade exactly as a stage state, without animating vertices.
std::optional<u8> texture_alpha_factor(const GXState& state, GXTexMapID map) {
  if (state.numTevStages == 0 || state.numTevStages > 2 || map == GX_TEXMAP_NULL) {
    return std::nullopt;
  }
  if (state.numTevStages == 2) {
    const auto& tail = state.tevStages[1];
    if (!simple_add(tail.alphaOp) || tail.alphaOp.scale != GX_CS_SCALE_1 ||
        tail.alphaPass != AlphaPass{GX_CA_APREV, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO}) {
      return std::nullopt;
    }
  }
  const auto& stage = state.tevStages[0];
  const auto& op = stage.alphaOp;
  const auto& a = stage.alphaPass;
  if (!simple_add(op) || op.scale != GX_CS_SCALE_1 || stage.texMapId != map ||
      a.a != GX_CA_ZERO || a.d != GX_CA_ZERO || (a.b != GX_CA_TEXA && a.c != GX_CA_TEXA) ||
      stage.tevSwapTex >= MaxTevSwap || state.tevSwapTable[stage.tevSwapTex].alpha != GX_CH_ALPHA) {
    return std::nullopt;
  }
  const auto factor = a.b == GX_CA_TEXA ? a.c : a.b;
  if (factor <= GX_CA_A2) {
    // Signed TEV register inputs to A/B/C wrap to a byte (shader.cpp tev_overflow_f32).
    return static_cast<u8>(std::lround(state.colorRegs[factor].w() * 255.f));
  }
  if (factor == GX_CA_KONST) {
    return konst_alpha(state, stage);
  }
  return std::nullopt;
}

// The first fixed-function pass is texture * diffuse. Prefer the first RGB
// sampler over alpha-only inputs. Ignore enabled maps unused by the combiner.
struct Material {
  u32 coord = 0;
  u32 channel = 0;
  u32 vertexMask = 0;
  u32 constant = 0xffffffff;
  bool rasterAlpha = false;

  void select(const GXState& state, GXTexMapID& map) {
    map = GX_TEXMAP_NULL;
    bool sampledRGB = false;
    bool rasterRGB = state.numTevStages == 0;
    rasterAlpha = rasterRGB;
    for (u32 i = 0; i < state.numTevStages; ++i) {
      const auto& stage = state.tevStages[i];
      const auto& c = stage.colorPass;
      const auto& a = stage.alphaPass;
      const bool rgb = uses(c, GX_CC_TEXC);
      if (stage.texMapId < GX_MAX_TEXMAP && stage.texCoordId < GX_MAX_TEXCOORD && !sampledRGB &&
          (rgb || (map == GX_TEXMAP_NULL && (uses(c, GX_CC_TEXA) || uses(a, GX_CA_TEXA))))) {
        map = stage.texMapId;
        coord = stage.texCoordId;
        sampledRGB = rgb;
      }
      if (!rasterRGB && uses(c, GX_CC_RASC)) {
        channel = stage.channelId == GX_COLOR1A1 || stage.channelId == GX_COLOR1 ? 1 : 0;
        rasterRGB = true;
      }
      rasterAlpha |= uses(a, GX_CA_RASA);
    }
    auto choose = [&](u32 idx, u32 mask) {
      constant &= ~mask;
      if (state.numChans <= channel || state.colorChannelConfig[idx].matSrc == GX_SRC_VTX) {
        vertexMask |= mask;
      } else {
        constant |= material_color(state.colorChannelState[idx].matColor) & mask;
      }
    };
    if (rasterRGB) {
      choose(channel, 0x00ffffff);
    }
    if (rasterAlpha) {
      choose(GX_ALPHA0 + channel, 0xff000000);
    }
    // Simple flat overlays pass a constant TEV register through D. Resolve
    // RGB and alpha independently so a fade can tint a sampled image.
    if (state.numTevStages == 1) {
      const auto& c = state.tevStages[0].colorPass;
      const auto& a = state.tevStages[0].alphaPass;
      if (c.a == GX_CC_ZERO && c.b == GX_CC_ZERO && c.d <= GX_CC_A2) {
        const auto& reg = state.colorRegs[c.d / 2];
        const auto rgb = c.d % 2 == 0 ? material_color(reg) : material_color(reg.shuffle<3, 3, 3, 3>());
        constant = (constant & 0xff000000) | (rgb & 0x00ffffff);
      }
      if (a.a == GX_CA_ZERO && a.b == GX_CA_ZERO && a.d <= GX_CA_A2) {
        constant = (constant & 0x00ffffff) | (material_color(state.colorRegs[a.d]) & 0xff000000);
      }
    }
  }
};

struct TexGen {
  TcgConfig config;
  u32 selector = GX_VA_NULL;
  bool separate = false;

  Vec generate(const GXState& state, Vec src, float w, u32 mtx) const {
    if (config.type != GX_TG_SRTG && mtx < GX_IDENTITY) {
      const u32 slot = mtx / 3;
      const auto& matrix = slot < MaxPnMtx ? state.pnMtx[slot].pos : state.texMtxs[slot - MaxPnMtx];
      src = transform(matrix, src, w);
    }
    if (config.type != GX_TG_MTX3x4) {
      src.z = w;
    }
    if (config.normalize) {
      src = normalize(src);
    }
    if (config.postMtx >= GX_PTTEXMTX0 && config.postMtx <= GX_PTTEXMTX19) {
      src = transform(state.ptTexMtxs[(config.postMtx - GX_PTTEXMTX0) / 3], src, w);
    }
    return src;
  }

  void setup(d3d9::TextureStage& stage, const GXState& state, const Layout& layout, u32 coord) {
    config = state.tcgs[coord];
    if (config.src == GX_MAX_TEXGENSRC) {
      config.src = static_cast<GXTexGenSrc>(GX_TG_TEX0 + coord);
    }
    for (u32 i = 0; i < layout.active; ++i) {
      if (layout.attrs[i].attr == GX_VA_TEX0MTXIDX + coord) {
        selector = layout.attrs[i].offset;
        break;
      }
    }
    separate = selector == GX_VA_NULL && !config.normalize && config.src >= GX_TG_TEX0 && config.src <= GX_TG_TEX7;
    if (separate) {
      // Compose the GX pre/post transforms on the homogeneous basis. The
      // input [s,t,1,1] keeps scrolling offsets out of the vertex stream.
      const auto s = generate(state, {1, 0, 0}, 0.f, config.mtx);
      const auto t = generate(state, {0, 1, 0}, 0.f, config.mtx);
      const auto b = generate(state, {0, 0, 1}, 1.f, config.mtx);
      stage.uvTransform = {s.x, t.x, b.x, 0, s.y, t.y, b.y, 0, s.z, t.z, b.z, 0, 0, 0, 0, 1};
      stage.projectedUV = config.type == GX_TG_MTX3x4;
    }
  }

  Vec uv(const GXState& state, const Inputs& inputs, const u8* vertex) const {
    Vec src = inputs.uv[0];
    if (config.src >= GX_TG_TEX0 && config.src <= GX_TG_TEX7) {
      src = inputs.uv[config.src - GX_TG_TEX0];
    }
    if (separate) {
      return src;
    }
    src.z = 1.f;
    switch (config.src) {
    case GX_TG_POS:
      src = inputs.pos;
      break;
    case GX_TG_NRM:
      src = inputs.nrm;
      break;
    case GX_TG_BINRM:
      src = inputs.binrm;
      break;
    case GX_TG_TANGENT:
      src = inputs.tangent;
      break;
    case GX_TG_COLOR0:
    case GX_TG_COLOR1: {
      const auto c = inputs.color[config.src - GX_TG_COLOR0];
      src = {float((c >> 16) & 255) / 255.f, float((c >> 8) & 255) / 255.f, 1.f};
      break;
    }
    default:
      break;
    }
    // For varying selectors and nonlinear texgen the two-component FVF
    // approximates projective coordinates by dividing at the vertex.
    auto tc = generate(state, src, 1.f, selector == GX_VA_NULL ? u32(config.mtx) : vertex[selector]);
    if (config.type == GX_TG_MTX3x4 && tc.z != 0.f) {
      tc.x /= tc.z;
      tc.y /= tc.z;
    }
    return tc;
  }
};

bool unit_add(const TevStage& stage) {
  return simple_add(stage.colorOp) && stage.colorOp.scale == GX_CS_SCALE_1 &&
         simple_add(stage.alphaOp) && stage.alphaOp.scale == GX_CS_SCALE_1;
}

// J2D intensity textures can supply RGB alone. Keep the pane fade even
// when TEV takes opacity from a register instead of the texture.
u32 ui_opacity(d3d9::Draw& draw, const GXState& state) {
  const auto& first = state.tevStages[0];
  auto raster = [&](const TevStage& stage) {
    return stage.tevSwapRas < MaxTevSwap && state.tevSwapTable[stage.tevSwapRas].alpha == GX_CH_ALPHA;
  };
  if (state.numTevStages == 1 && unit_add(first) && raster(first) &&
      first.alphaPass == AlphaPass{GX_CA_RASA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO}) {
    draw.rasterAlphaOnly = true;
  } else if (state.numTevStages == 2 && unit_add(first) && first.alphaOp.clamp &&
             first.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A1}) {
    const auto& tail = state.tevStages[1];
    if (unit_add(tail) && raster(tail) &&
        tail.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_RASA, GX_CA_APREV, GX_CA_ZERO}) {
      draw.rasterAlphaOnly = true;
      return material_color(state.colorRegs[GX_TEVREG1]) >> 24;
    }
  }
  return 255;
}

// Match the combiner, independent of asset identity or menu location.
void ui_layers(d3d9::Draw& draw, const GXState& state, const Layout& layout, const TexGen& baseGen, TexGen& secondGen) {
  const auto& a = state.tevStages[0];
  if (!unit_add(a) || !plain_sample(state, a)) return;
  if (state.numTevStages == 1 && a.tevSwapRas < MaxTevSwap && state.tevSwapTable[a.tevSwapRas].alpha == GX_CH_ALPHA &&
      a.colorPass == ColorPass{GX_CC_C0, GX_CC_C0, GX_CC_C0, GX_CC_ZERO} &&
      a.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO}) {
    draw.tint = d3d9::TextureTint{0, *constant_rgb(state, a, GX_CC_C0), 0, 0, d3d9::TintInput::Constant};
    return;
  }
  if (state.numTevStages != 2 && state.numTevStages != 4) return;
  const auto& b = state.tevStages[1];
  if (!unit_add(b) || b.tevSwapRas >= MaxTevSwap || state.tevSwapTable[b.tevSwapRas]) return;
  if (state.numTevStages == 2 && !state.numIndStages &&
      a.colorPass == ColorPass{GX_CC_C0, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO} &&
      a.alphaPass == AlphaPass{GX_CA_A0, GX_CA_TEXA, GX_CA_TEXA, GX_CA_ZERO} &&
      state.colorRegs[GX_TEVREG0].w() == 0.f &&
      b.colorPass == ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_C0, GX_CC_ZERO} &&
      b.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO} &&
      b.texMapId < GX_MAX_TEXMAP && b.texCoordId < GX_MAX_TEXCOORD &&
      b.tevSwapTex < MaxTevSwap && state.tevSwapTable[b.tevSwapTex].alpha == GX_CH_ALPHA) {
    // The second stage discards PREV.rgb. Only the squared alpha survives.
    draw.tint = d3d9::TextureTint{0, *constant_rgb(state, b, GX_CC_C0), 0, 0, d3d9::TintInput::RasterColor};
    draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
    draw.secondary->uiMask = true;
    draw.secondary->map = b.texMapId;
    secondGen.setup(draw.secondary->stage, state, layout, b.texCoordId);
    return;
  }
  if (state.numTevStages != 4 || !plain_sample(state, b)) return;
  const auto& mask = state.tevStages[2];
  const auto& tint = state.tevStages[3];
  constexpr AlphaPass keep{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
  if (!unit_add(mask) || !unit_add(tint) ||
      a.colorPass != ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_TEXC} ||
      b.colorPass != ColorPass{GX_CC_CPREV, GX_CC_TEXC, GX_CC_A0, GX_CC_ZERO} ||
      mask.colorPass != ColorPass{GX_CC_CPREV, GX_CC_TEXC, GX_CC_A1, GX_CC_ZERO} ||
      mask.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO} ||
      tint.colorPass != ColorPass{GX_CC_ZERO, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO} || tint.alphaPass != keep ||
      mask.texMapId >= GX_MAX_TEXMAP || mask.texCoordId >= GX_MAX_TEXCOORD ||
      mask.tevSwapTex >= MaxTevSwap || state.tevSwapTable[mask.tevSwapTex] ||
      mask.tevSwapRas >= MaxTevSwap || state.tevSwapTable[mask.tevSwapRas]) return;
  // The scrolling layers share raw UVs but have separate matrices. Use
  // the mask's direct UVs, omitting its indirect distortion on DX9.
  const auto rgb = constant_rgb(state, tint, GX_CC_KONST);
  TexGen layerGen;
  d3d9::TextureStage layer;
  layerGen.setup(layer, state, layout, b.texCoordId);
  if (!rgb || !baseGen.separate || !layerGen.separate || baseGen.config.src != layerGen.config.src) return;
  auto weight = [&](GXTevRegID reg) { return static_cast<u8>(std::lround(state.colorRegs[reg].w() * 255.f)); };
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  auto& layers = *draw.secondary;
  layers.uiGlow = d3d9::UiGlow{*rgb, weight(GX_TEVREG0), weight(GX_TEVREG1)};
  layers.shade = std::make_unique<d3d9::ShadeMask>();
  layers.shade->stage = std::move(layer);
  layers.shade->map = b.texMapId;
  layers.map = mask.texMapId;
  secondGen.setup(layers.stage, state, layout, mask.texCoordId);
}

// Outdoor ground combines TEX0 * RASA + TEX2 * (1 - RASA) in PREV.
// TEX1 only supplies a moving cloud shadow in C2. Leave that and the
// subsequent lighting out of the albedo passed to the path tracer.
bool ground_blend(d3d9::Draw& draw, const GXState& state, const Layout& layout,
                  const TexGen& baseGen, TexGen& secondGen) {
  const auto& test = state.alphaCompare;
  if (!draw.perspective || draw.sky || !draw.colorWrite || !draw.depthWrite || draw.depthFunc != GX_LEQUAL ||
      draw.blendMode != GX_BM_NONE || draw.cull != GX_CULL_BACK || draw.alphaFunc != GX_ALWAYS ||
      test.comp0 != GX_ALWAYS || test.comp1 != GX_ALWAYS || (test.op != GX_AOP_OR && test.op != GX_AOP_AND) ||
      !state.numChans || state.colorChannelConfig[GX_ALPHA0].matSrc != GX_SRC_VTX ||
      state.colorChannelConfig[GX_ALPHA0].lightingEnabled ||
      state.vtxDesc[GX_VA_CLR0] == GX_NONE || state.vtxDesc[GX_VA_NRM] == GX_NONE ||
      state.vtxDesc[GX_VA_TEX0] == GX_NONE) return false;

  const auto& base = state.tevStages[0];
  const auto& cloud = state.tevStages[1];
  const auto& other = state.tevStages[2];
  const auto& lit = state.tevStages[3];
  const auto& finish = state.tevStages[4];
  for (const auto* stage : {&base, &other}) {
    if (!plain_sample(state, *stage) || stage->channelId != GX_COLOR0A0 ||
        stage->tevSwapRas >= MaxTevSwap || state.tevSwapTable[stage->tevSwapRas] ||
        stage->colorOp != TevOp{}) return false;
  }
  if (base.texMapId != GX_TEXMAP0 || base.texCoordId != GX_TEXCOORD0 ||
      base.colorPass != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASA, GX_CC_ZERO} ||
      base.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO} ||
      cloud.texMapId != GX_TEXMAP1 || cloud.texCoordId != GX_TEXCOORD1 ||
      cloud.colorOp != TevOp{GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TEVREG2} ||
      cloud.colorPass != ColorPass{GX_CC_ZERO, GX_CC_ONE, GX_CC_KONST, GX_CC_TEXC} ||
      other.texMapId != GX_TEXMAP2 || other.texCoordId != GX_TEXCOORD2 ||
      other.colorPass != ColorPass{GX_CC_TEXC, GX_CC_ZERO, GX_CC_RASA, GX_CC_CPREV} ||
      lit.channelId != GX_COLOR0A0 || lit.colorOp != TevOp{GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_4} ||
      lit.colorPass != ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_CPREV, GX_CC_ZERO} ||
      finish.colorOp != TevOp{} || finish.colorPass != ColorPass{GX_CC_KONST, GX_CC_C2, GX_CC_CPREV, GX_CC_C0})
    return false;

  // GX coord 2 normally consumes TEX1, but can reuse TEX0 (F_SP122).
  // Always submit the two resolved streams, even when they coincide.
  d3d9::TextureStage second;
  secondGen.setup(second, state, layout, other.texCoordId);
  if (!baseGen.separate || baseGen.config.src != GX_TG_TEX0 || draw.base.projectedUV ||
      draw.base.uvTransform != d3d9::Identity || !secondGen.separate ||
      (secondGen.config.src != GX_TG_TEX0 &&
       (secondGen.config.src != GX_TG_TEX1 || state.vtxDesc[GX_VA_TEX1] == GX_NONE)) ||
      second.projectedUV || second.uvTransform != d3d9::Identity) return false;
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  draw.secondary->groundBlend = true;
  draw.secondary->map = other.texMapId;
  draw.secondary->stage = std::move(second);
  return true;
}

// Match the TEV recipes, never a room, texture name or size. In particular
// the same intensity image drives both additive detail and the multiply.
bool water_material(d3d9::Draw& draw, const GXState& state, GXTexMapID map, const Layout& layout,
                    const TexGen& baseGen, TexGen& secondGen) {
  using d3d9::WaterRole;
  using d3d9::WaterVariant;
  if (draw.sky || !draw.perspective || !draw.depthTest || draw.depthWrite || !draw.colorWrite ||
      state.blendMode != GX_BM_BLEND || !state.numTevStages || state.numTevStages > 3) return false;
  const auto& first = state.tevStages[0];
  const auto& second = state.tevStages[1];
  const auto& last = state.tevStages[state.numTevStages - 1];
  if (first.channelId != GX_COLOR0A0 || state.tevSwapTable[0]) return false;
  for (u32 i = 0; i < state.numTevStages; ++i) {
    const auto& stage = state.tevStages[i];
    if (stage.tevSwapRas != GX_TEV_SWAP0 || stage.tevSwapTex != GX_TEV_SWAP0 ||
        !simple_add(stage.alphaOp) || stage.alphaOp.scale != GX_CS_SCALE_1) return false;
  }
  const bool sourceAlpha = state.blendFacSrc == GX_BL_SRCALPHA;
  if (state.numTevStages == 1) {
    // River multiply has no mask. The vertex alpha darkens the centre.
    if (map != GX_TEXMAP_NULL || state.blendFacSrc != GX_BL_ZERO || state.blendFacDst != GX_BL_SRCCLR ||
        first.texMapId != GX_TEXMAP_NULL || !unit_add(first) || first.kcSel != GX_TEV_KCSEL_K1 ||
        first.colorPass != ColorPass{GX_CC_ONE, GX_CC_ZERO, GX_CC_RASA, GX_CC_KONST} ||
        first.alphaPass != AlphaPass{GX_CA_RASA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO}) return false;
    draw.water = WaterRole::Shimmer;
    draw.waterColor = material_color(state.kcolors[1]);
    return true;
  }
  if (map != GX_TEXMAP0 || first.texMapId != map || first.texCoordId != GX_TEXCOORD0 ||
      state.loadedTextures[0].format() != GX_TF_I4 || !baseGen.separate || baseGen.config.src != GX_TG_TEX0)
    return false;
  if (sourceAlpha && state.blendFacDst == GX_BL_INVSRCALPHA) {
    // The texture is an inverted opacity mask. The pond variant also
    // weights the A1 term by vertex alpha before the intermediate clamp.
    const bool pond = state.numTevStages == 3;
    if (state.numIndStages || !plain_sample(state, first) || !unit_add(first) || !unit_add(second) ||
        !unit_add(last) || !first.alphaOp.clamp || !second.colorOp.clamp ||
        first.colorPass != ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_C1, GX_CC_ZERO} ||
        second.colorPass != ColorPass{GX_CC_KONST, GX_CC_ONE, GX_CC_CPREV, GX_CC_C0} ||
        second.kcSel != GX_TEV_KCSEL_K0 || last.texMapId != GX_TEXMAP_NULL ||
        last.kaSel != GX_TEV_KASEL_K3_A ||
        last.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_KONST, GX_CA_APREV, GX_CA_ZERO} ||
        (material_color(state.kcolors[0]) & 0xffffff) || constant_rgb(state, second, GX_CC_C0) != 0u) return false;
    if (pond) {
      if (first.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_RASA, GX_CA_A1, GX_CA_ZERO} ||
          !second.alphaOp.clamp || !plain_sample(state, second) || second.texMapId != map ||
          second.texCoordId != first.texCoordId ||
          second.alphaPass != AlphaPass{GX_CA_RASA, GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV} ||
          last.colorPass != ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV}) return false;
    } else if (first.alphaPass != AlphaPass{GX_CA_RASA, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A1}) return false;
    draw.water = WaterRole::Murk;
    draw.waterVariant = pond ? WaterVariant::VertexMurk : WaterVariant::Default;
    draw.waterColor = material_color(state.colorRegs[GX_TEVREG1]);
    draw.waterOpacity = static_cast<u8>(material_color(state.kcolors[3]) >> 24);
    return true;
  }
  if (state.numTevStages != 2 || second.texMapId != GX_TEXMAP1 || second.texCoordId != GX_TEXCOORD1 ||
      state.loadedTextures[1].format() != GX_TF_I4) return false;
  d3d9::TextureStage stage;
  secondGen.setup(stage, state, layout, second.texCoordId);
  if (!secondGen.separate || secondGen.config.src != GX_TG_TEX0) return false;
  if (state.blendFacSrc == GX_BL_DSTCLR && state.blendFacDst == GX_BL_ZERO) {
    // The one-mask fallback has already validated the R8 comparison,
    // scale, colour arguments and floor. Preserve it if upload fails.
    if (!draw.tint || second.colorOp.op != GX_TEV_COMP_R8_GT || first.kcSel != GX_TEV_KCSEL_7_8 ||
        second.kcSel != GX_TEV_KCSEL_K1 || first.kaSel != GX_TEV_KASEL_K3_A ||
        first.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_KONST, GX_CA_RASA, GX_CA_ZERO} ||
        second.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV}) return false;
    draw.water = WaterRole::Shimmer;
    draw.waterColor = material_color(state.kcolors[1]);
    draw.waterOpacity = static_cast<u8>(material_color(state.kcolors[3]) >> 24);
  } else if (sourceAlpha && state.blendFacDst == GX_BL_ONE) {
    if (!simple_add(first.colorOp) || !simple_add(second.colorOp) || second.alphaOp.clamp ||
        first.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO} ||
        second.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_APREV, GX_CA_TEXA, GX_CA_KONST} ||
        (second.kaSel != GX_TEV_KASEL_7_8 && second.kaSel != GX_TEV_KASEL_6_8)) return false;
    if (first.colorPass == ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO} &&
        first.colorOp.scale == GX_CS_SCALE_2 && first.colorOp.clamp && second.colorOp.scale == GX_CS_SCALE_4 &&
        second.colorOp.clamp && second.colorPass == ColorPass{GX_CC_ZERO, GX_CC_C1, GX_CC_CPREV, GX_CC_ZERO}) {
      draw.waterVariant = WaterVariant::ScaledRaster;
    } else {
      const auto& c = first.colorPass;
      if (!unit_add(first) || !unit_add(second) || c.a != GX_CC_ZERO || c.c != GX_CC_ONE || c.d != GX_CC_ZERO ||
          (c.b != GX_CC_RASC && c.b != GX_CC_RASA) || constant_rgb(state, second, GX_CC_C0) != 0u ||
          second.colorPass != ColorPass{GX_CC_ZERO, GX_CC_C1, GX_CC_CPREV, GX_CC_C0}) return false;
      if (c.b == GX_CC_RASA) draw.waterVariant = WaterVariant::RasterAlpha;
    }
    draw.water = WaterRole::Additive;
    draw.waterColor = material_color(state.colorRegs[GX_TEVREG1]);
    draw.waterOpacity = second.kaSel == GX_TEV_KASEL_7_8 ? 223 : 191;
  } else return false;
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  draw.secondary->map = second.texMapId;
  draw.secondary->stage = std::move(stage);
  return true;
}

// Large translucent shells can colour their two sides independently of the
// textures used for coverage. Keep that colour in TFACTOR so even black
// survives Remix's normalization of vertex RGB. Never change the mesh or UVs.
std::optional<d3d9::TextureTint> blended_tint(const GXState& state, GXTexMapID map) {
  using Input = d3d9::TintInput;
  using Tint = d3d9::TextureTint;
  if (state.blendMode != GX_BM_BLEND || state.numTevStages == 0) return std::nullopt;
  const auto& first = state.tevStages[0];
  const auto& c = first.colorPass;
  if (state.numTevStages == 1 && map == GX_TEXMAP_NULL && unit_add(first)) {
    if (c == ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO}) {
      return Tint{0, 0, 0, 0, Input::Constant};
    }
    if (c.a == GX_CC_ZERO && c.d == GX_CC_ZERO && (c.b == GX_CC_RASC || c.c == GX_CC_RASC) &&
        first.tevSwapRas < MaxTevSwap && !state.tevSwapTable[first.tevSwapRas]) {
      if (auto rgb = constant_rgb(state, first, c.b == GX_CC_RASC ? c.c : c.b)) {
        return Tint{0, *rgb, 0, 0, Input::RasterColor};
      }
    }
  }
  if (map == GX_TEXMAP_NULL || first.texMapId != map || !plain_sample(state, first)) return std::nullopt;
  if (state.numTevStages == 3) {
    const auto& last = state.tevStages[2];
    // mix(C0, K, PREV) is constant for equal endpoints. The intervening
    // stages may still animate opacity. Retain the base coverage sample.
    if (simple_add(last.colorOp) && last.colorOp.scale == GX_CS_SCALE_1 &&
        last.colorPass == ColorPass{GX_CC_C0, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO}) {
      auto rgb = constant_rgb(state, last, GX_CC_KONST);
      if (rgb && rgb == constant_rgb(state, last, GX_CC_C0)) {
        return Tint{0, *rgb, 0, 0, Input::Constant};
      }
    }
  } else if (state.numTevStages == 2 && unit_add(first) && unit_add(state.tevStages[1])) {
    const auto& next = state.tevStages[1];
    if (c == ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C1} &&
        next.colorPass == ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_CPREV}) {
      return Tint{0, material_color(state.colorRegs[2]) & 0xffffff, 0, 0, Input::Constant};
    }
    // Approximate an additive two-mask glint with the first scrolling
    // texture and its lit endpoint. Remix reads the first stage.
    if (state.blendFacSrc == GX_BL_SRCALPHA && state.blendFacDst == GX_BL_ONE &&
        c == ColorPass{GX_CC_C0, GX_CC_KONST, GX_CC_TEXC, GX_CC_ZERO} &&
        next.colorPass == ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO} &&
        plain_sample(state, next)) {
      if (auto rgb = constant_rgb(state, first, GX_CC_KONST)) return Tint{0, *rgb, 0};
    }
  }
  return std::nullopt;
}

// JPA mode 3. The batched path splits the register LERP across two stages,
// moving both colours to the vertices. Only the first sample can be indirect.
bool particle_ramp(d3d9::Draw& draw, const GXState& state, GXTexMapID map, const TexGen& texgen) {
  if (draw.sky || !draw.perspective || !draw.depthTest || draw.depthWrite || !draw.colorWrite ||
      draw.blendMode != GX_BM_BLEND || draw.srcBlend != GX_BL_SRCALPHA ||
      (draw.dstBlend != GX_BL_INVSRCALPHA && draw.dstBlend != GX_BL_ONE) ||
      map != GX_TEXMAP0 || !state.numTevStages || state.numTevStages > 3 || state.numIndStages > 1 ||
      state.vtxDesc[GX_VA_PNMTXIDX] != GX_NONE || state.vtxDesc[GX_VA_NRM] != GX_NONE ||
      state.vtxDesc[GX_VA_TEX0] == GX_NONE || !texgen.separate || texgen.config.src != GX_TG_TEX0 ||
      texgen.config.type != GX_TG_MTX2x4) return false;

  const auto& first = state.tevStages[0];
  if (first.texMapId != map || first.texCoordId != GX_TEXCOORD0) return false;
  for (u32 i = 0; i < state.numTevStages; ++i) {
    const auto& stage = state.tevStages[i];
    if (stage.colorOp != TevOp{} || stage.alphaOp != TevOp{} ||
        stage.tevSwapTex >= MaxTevSwap || state.tevSwapTable[stage.tevSwapTex] ||
        stage.tevSwapRas >= MaxTevSwap || state.tevSwapTable[stage.tevSwapRas] ||
        ((i || !state.numIndStages) && !plain_sample(state, stage))) return false;
  }

  const bool batched = first.colorPass == ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO};
  if (batched) {
    const auto& second = state.tevStages[1];
    if (state.numTevStages < 2 || first.channelId != GX_COLOR0A0 || second.channelId != GX_COLOR1A1 ||
        second.texMapId != map || second.texCoordId != GX_TEXCOORD0 ||
        second.colorPass != ColorPass{GX_CC_RASC, GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV} ||
        second.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV} ||
        state.numChans != 2 || state.vtxDesc[GX_VA_CLR0] != GX_DIRECT || state.vtxDesc[GX_VA_CLR1] != GX_DIRECT)
      return false;
    for (auto channel : {GX_COLOR0, GX_COLOR1, GX_ALPHA0}) {
      const auto& cfg = state.colorChannelConfig[channel];
      if (cfg.lightingEnabled || cfg.matSrc != GX_SRC_VTX) return false;
    }
  } else if (first.colorPass != ColorPass{GX_CC_C1, GX_CC_C0, GX_CC_TEXC, GX_CC_ZERO} ||
             state.vtxDesc[GX_VA_CLR0] != GX_NONE || state.vtxDesc[GX_VA_CLR1] != GX_NONE) {
    return false;
  }
  const auto alpha = batched ? GX_CA_RASA : GX_CA_A0;
  const bool primaryOnly = first.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, alpha};
  if (!primaryOnly && first.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_TEXA, alpha, GX_CA_ZERO}) return false;

  // JPA uses untransformed TEX0 for the auxiliary maps. The primary
  // animation is either already in TEX0 or retained in D3DTS_TEXTURE0.
  const auto auxiliary = [&](GXTexCoordID coord) {
    const auto& gen = state.tcgs[coord];
    return gen.src == GX_TG_TEX0 && gen.type == GX_TG_MTX2x4 && !gen.normalize && gen.mtx == GX_IDENTITY &&
           gen.postMtx == GX_PTIDENTITY && state.vtxDesc[GX_VA_TEX0MTXIDX + coord] == GX_NONE;
  };
  const u32 maskIndex = batched ? 2 : 1;
  if (state.numTevStages > maskIndex + 1) return false;
  const bool hasMask = state.numTevStages > maskIndex;
  if (hasMask) {
    const auto& mask = state.tevStages[maskIndex];
    if (mask.texMapId != GX_TEXMAP3 || mask.texCoordId != (state.numIndStages ? GX_TEXCOORD2 : GX_TEXCOORD1) ||
        !auxiliary(mask.texCoordId) ||
        mask.colorPass != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO} ||
        mask.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO}) return false;
  }
  if (state.numIndStages) {
    const auto& ind = state.indStages[0];
    const auto& mtx = state.indTexMtxs[0].mtx;
    if (ind.texMapId != GX_TEXMAP2 || ind.texCoordId != GX_TEXCOORD1 || !auxiliary(ind.texCoordId) ||
        ind.scaleS != GX_ITS_1 || ind.scaleT != GX_ITS_1 || first.indTexStage != GX_INDTEXSTAGE0 ||
        first.indTexMtxId != GX_ITM_0 || first.indTexFormat != GX_ITF_8 || first.indTexBiasSel != GX_ITB_STU ||
        first.indTexAlphaSel != GX_ITBA_OFF || first.indTexWrapS != GX_ITW_OFF || first.indTexWrapT != GX_ITW_OFF ||
        first.indTexAddPrev || first.indTexUseOrigLOD || mtx.m0.y || mtx.m1.x || mtx.m2.x || mtx.m2.y ||
        (batched && draw.base.uvTransform != d3d9::Identity)) return false;
  }

  draw.particle = std::make_unique<d3d9::ParticleRamp>();
  auto& ramp = *draw.particle;
  ramp.batched = batched;
  if (hasMask) {
    ramp.mask = std::make_unique<d3d9::ShadeMask>();
    ramp.mask->map = GX_TEXMAP3;
  }
  if (state.numIndStages) {
    ramp.indirect = std::make_unique<d3d9::ShadeMask>();
    ramp.indirect->map = GX_TEXMAP2;
    const auto& mtx = state.indTexMtxs[0];
    ramp.scaleS = std::ldexp(mtx.mtx.m0.x, mtx.scaleExp);
    ramp.scaleT = std::ldexp(mtx.mtx.m1.y, mtx.scaleExp);
  }
  draw.tint.reset();
  draw.textureAlphaFactor.reset();
  draw.rasterAlphaOnly = primaryOnly;
  return true;
}

// JPA colour mode 5 uses the texture for coverage alone. The immediate path
// supplies RGBA through REG0 and the batched path moves it to COLOR0.
void coverage_mask(d3d9::Draw& draw, const GXState& state, GXTexMapID map) {
  if (state.numTevStages != 1 || map != GX_TEXMAP0 || !draw.perspective || !draw.depthTest || draw.depthWrite ||
      draw.blendMode != GX_BM_BLEND || draw.srcBlend != GX_BL_SRCALPHA ||
      (draw.dstBlend != GX_BL_INVSRCALPHA && draw.dstBlend != GX_BL_ONE) || state.numIndStages) return;
  const auto& stage = state.tevStages[0];
  if (stage.texCoordId != GX_TEXCOORD0 || !plain_sample(state, stage) ||
      stage.colorOp != TevOp{} || stage.alphaOp != TevOp{}) return;
  if (stage.colorPass == ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0} &&
      stage.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO}) {
    const u32 rgb = material_color(state.colorRegs[GX_TEVREG0]) & 0xffffff;
    draw.tint = d3d9::TextureTint{0, rgb, 0, 0, d3d9::TintInput::Constant};
  } else if (stage.colorPass == ColorPass{GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC} &&
             stage.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO} &&
             stage.channelId == GX_COLOR0A0 && state.numChans == 1 && state.vtxDesc[GX_VA_CLR0] == GX_DIRECT &&
             stage.tevSwapRas < MaxTevSwap && !state.tevSwapTable[stage.tevSwapRas]) {
    const auto& rgb = state.colorChannelConfig[GX_COLOR0];
    const auto& alpha = state.colorChannelConfig[GX_ALPHA0];
    draw.rasterColorOnly = !rgb.lightingEnabled && !alpha.lightingEnabled &&
                           rgb.matSrc == GX_SRC_VTX && alpha.matSrc == GX_SRC_VTX;
  }
}

// The dome and outer haze pass C0 through A. Haze coverage is A0 times
// raster alpha, even on the inner layer where the texture modulates RGB.
u32 sky_material(d3d9::Draw& draw, Material& material, const GXState& state) {
  const auto& stage = state.tevStages[0];
  if (!unit_add(stage)) return 255;
  const auto c0 = material_color(state.colorRegs[1]);
  if (stage.colorPass == ColorPass{GX_CC_C0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO}) {
    material.constant = (material.constant & 0xff000000) | (c0 & 0xffffff);
  }
  if (stage.alphaPass == AlphaPass{GX_CA_A0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO}) {
    material.constant = (material.constant & 0xffffff) | (c0 & 0xff000000);
    draw.rasterAlphaOnly = true;
  } else if (stage.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_A0, GX_CA_RASA, GX_CA_ZERO}) {
    draw.rasterAlphaOnly = true;
    return c0 >> 24;
  }
  return 255;
}

bool sky_clouds(d3d9::Draw& draw, const GXState& state, const Layout& layout, TexGen& secondGen) {
  const auto& first = state.tevStages[0];
  const auto& second = state.tevStages[1];
  const auto& mix = state.tevStages[2];
  if (!unit_add(first) || !unit_add(second) || !unit_add(mix) ||
      !plain_sample(state, first) || !plain_sample(state, second) ||
      first.colorPass != ColorPass{GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO} ||
      second.colorPass != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO} ||
      mix.colorPass != ColorPass{GX_CC_C0, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO} ||
      mix.kcSel != GX_TEV_KCSEL_K0 ||
      mix.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_A0, GX_CA_APREV, GX_CA_ZERO}) {
    return false;
  }
  u8 weight = 255;
  if (first.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_A1, GX_CA_TEXA, GX_CA_ZERO} &&
      second.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_A1, GX_CA_TEXA, GX_CA_APREV}) {
    weight = static_cast<u8>(material_color(state.colorRegs[2]) >> 24);
  } else if (first.alphaPass != AlphaPass{GX_CA_TEXA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO} ||
             second.alphaPass != AlphaPass{GX_CA_TEXA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV}) {
    return false;
  }
  const u32 c0 = material_color(state.colorRegs[1]);
  const u32 k0 = material_color(state.kcolors[0]);
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  draw.secondary->cloud = d3d9::CloudBlend{c0 & 0xffffff, (k0 & 0xffffff) | (c0 & 0xff000000), weight};
  draw.secondary->map = second.texMapId;
  secondGen.setup(draw.secondary->stage, state, layout, second.texCoordId);
  draw.tint.reset();
  draw.textureAlphaFactor.reset();
  return true;
}

// The moon uses the first image for RGB, a disc mask and a phase mask.
// The first two generators share UVs, so the existing two-UV stream suffices.
bool sky_masks(d3d9::Draw& draw, const GXState& state, const Layout& layout, const TexGen& baseGen, TexGen& secondGen) {
  const auto& base = state.tevStages[0];
  const auto& mask = state.tevStages[1];
  const auto& phase = state.tevStages[2];
  constexpr ColorPass pass{GX_CC_CPREV, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO};
  if (!unit_add(base) || !unit_add(mask) || !unit_add(phase) ||
      !plain_sample(state, base) || !plain_sample(state, mask) || !plain_sample(state, phase) ||
      base.colorPass != ColorPass{GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0} ||
      base.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO} ||
      mask.colorPass != pass || phase.colorPass != pass ||
      mask.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_A0, GX_CA_TEXA, GX_CA_ZERO} ||
      phase.alphaPass != AlphaPass{GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO}) {
    return false;
  }
  TexGen maskGen;
  d3d9::TextureStage maskStage;
  maskGen.setup(maskStage, state, layout, mask.texCoordId);
  if (!baseGen.separate || !maskGen.separate || baseGen.config.src != maskGen.config.src) return false;
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  auto& layers = *draw.secondary;
  layers.coverageMasks = true;
  layers.shade = std::make_unique<d3d9::ShadeMask>();
  layers.shade->stage = std::move(maskStage);
  layers.shade->map = mask.texMapId;
  layers.map = phase.texMapId;
  secondGen.setup(layers.stage, state, layout, phase.texCoordId);
  const u32 c0 = material_color(state.colorRegs[1]);
  layers.rgb = c0 & 0xffffff;
  draw.textureAlphaFactor = static_cast<u8>(c0 >> 24);
  draw.tint.reset();
  return true;
}

// Shaded albedo with a moving glint (e.g. eye materials). GX starts with
// lighting * shade + register, multiplies by albedo, then adds a lit glint.
// For unlit DX9 retain the three images and their independent UV transforms.
// Skip the lighting offset and compensating 4x gain. Keep albedo in slot 0.
bool shaded_highlight(d3d9::Draw& draw, GXTexMapID& map, const GXState& state, const Layout& layout,
                      TexGen& baseGen, TexGen& secondGen) {
  const auto& shade = state.tevStages[0];
  const auto& base = state.tevStages[1];
  const auto& add = state.tevStages[2];
  if (shade.colorPass != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_C1} ||
      base.colorPass != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO} ||
      add.colorPass != ColorPass{GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_CPREV} ||
      shade.colorOp.scale != GX_CS_SCALE_1 || base.colorOp.scale != GX_CS_SCALE_1 ||
      add.colorOp.scale != GX_CS_SCALE_4 || !simple_add(add.alphaOp) || add.alphaOp.scale != GX_CS_SCALE_1 ||
      add.alphaPass != AlphaPass{GX_CA_KONST, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO}) {
    return false;
  }
  for (const auto* stage : {&shade, &base, &add}) {
    if (!simple_add(stage->colorOp) || !plain_sample(state, *stage) ||
        state.tcgs[stage->texCoordId].type != GX_TG_MTX2x4) {
      return false;
    }
  }
  const auto alpha = konst_alpha(state, add);
  TexGen candidate;
  d3d9::TextureStage albedo;
  candidate.setup(albedo, state, layout, base.texCoordId);
  // The third sampler reuses UV0. A different source or a baked transform
  // would require another vertex coordinate.
  if (!alpha || !baseGen.separate || !candidate.separate || candidate.config.src != baseGen.config.src) {
    return false;
  }
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  auto& highlight = *draw.secondary;
  highlight.shade = std::make_unique<d3d9::ShadeMask>();
  highlight.shade->map = shade.texMapId;
  highlight.shade->stage = std::move(draw.base);
  highlight.map = add.texMapId;
  highlight.rgb = 0xffffff;
  secondGen.setup(highlight.stage, state, layout, add.texCoordId);
  draw.base = std::move(albedo);
  draw.textureAlphaFactor = *alpha;
  map = base.texMapId;
  baseGen = candidate;
  return true;
}

bool compare(GXCompare op, u32 v, u32 ref) {
  switch (op) {
  case GX_NEVER:
    return false;
  case GX_LESS:
    return v < ref;
  case GX_EQUAL:
    return v == ref;
  case GX_LEQUAL:
    return v <= ref;
  case GX_GREATER:
    return v > ref;
  case GX_NEQUAL:
    return v != ref;
  case GX_GEQUAL:
    return v >= ref;
  case GX_ALWAYS:
    return true;
  default:
    return false;
  }
}

void alpha_test(d3d9::Draw& draw, const AlphaCompare& test) {
  if (test.op == GX_AOP_AND && (test.comp1 == GX_ALWAYS || test.comp0 == GX_ALWAYS)) {
    draw.alphaFunc = test.comp1 == GX_ALWAYS ? test.comp0 : test.comp1;
    draw.alphaRef = test.comp1 == GX_ALWAYS ? test.ref0 : test.ref1;
    return;
  }

  // Prefix counts let us find an exact single comparison or, for disjoint
  // tests, the one disagreeing on the fewest of the 256 possible byte values.
  int count[257]{};
  for (u32 i = 0; i < 256; ++i) {
    const bool a = compare(test.comp0, i, test.ref0);
    const bool b = compare(test.comp1, i, test.ref1);
    const bool pass = test.op == GX_AOP_AND   ? a && b
                      : test.op == GX_AOP_OR  ? a || b
                      : test.op == GX_AOP_XOR ? a != b
                                              : a == b;
    count[i + 1] = count[i] + int(pass);
  }
  int best = 257;
  auto consider = [&](GXCompare op, u32 ref, int error) {
    if (error < best) {
      draw.alphaFunc = op;
      draw.alphaRef = ref;
      best = error;
    }
  };
  const int total = count[256];
  consider(GX_ALWAYS, 0, 256 - total);
  consider(GX_NEVER, 0, total);
  for (int i = 0; i < 256 && best != 0; ++i) {
    const int less = i + total - 2 * count[i];
    const int equal = 1 + total - 2 * (count[i + 1] - count[i]);
    consider(GX_LESS, i, less);
    consider(GX_GEQUAL, i, 256 - less);
    consider(GX_EQUAL, i, equal);
    consider(GX_NEQUAL, i, 256 - equal);
  }
}

} // namespace

void set_d3d9_projection(d3d9::Draw& draw, const GXState& state) noexcept {
  std::memcpy(draw.projection.data(), &state.proj, sizeof(state.proj));
  // GX clip depth is [-w,0]. Match shader_info.cpp's forward-Z branch.
  for (u32 i = 0; i < 4; ++i) {
    draw.projection[8 + i] += draw.projection[12 + i];
  }
  draw.perspective = state.projType == GX_PERSPECTIVE;
  const auto& vp = state.renderViewport;
  draw.x = vp.left;
  draw.y = vp.top;
  draw.width = vp.width;
  draw.height = vp.height;
  draw.minZ = vp.znear;
  draw.maxZ = vp.zfar;
}

namespace {
void raster_state(d3d9::Draw& draw, const GXState& state) {
  set_d3d9_projection(draw, state);
  const auto& sc = state.renderScissor;
  draw.scissorX = sc.x;
  draw.scissorY = sc.y;
  draw.scissorWidth = std::max(sc.width, 0);
  draw.scissorHeight = std::max(sc.height, 0);
  draw.cull = state.cullMode;
  draw.blendMode = state.blendMode;
  const bool hasAlpha = efb_has_alpha(state.pixelFmt);
  auto factor = [hasAlpha](GXBlendFactor f) {
    if (!hasAlpha && f == GX_BL_DSTALPHA) {
      return GX_BL_ONE;
    }
    if (!hasAlpha && f == GX_BL_INVDSTALPHA) {
      return GX_BL_ZERO;
    }
    return f;
  };
  draw.srcBlend = factor(state.blendFacSrc);
  draw.dstBlend = factor(state.blendFacDst);
  draw.depthFunc = state.depthFunc;
  draw.depthTest = state.depthCompare;
  draw.depthWrite = state.depthCompare && state.depthUpdate;
  draw.colorWrite = state.colorUpdate;
  draw.alphaWrite = hasAlpha && state.alphaUpdate;
  alpha_test(draw, state.alphaCompare);
}

// GX exposes ten slots. Cut only between triangles, in source order, when
// adding another triangle would exceed the hardware palette. Preserve vertex
// sharing inside a batch and duplicate only vertices reused across the cut.
void split_palette(d3d9::MatrixPalette& palette, std::vector<u16>& indices) {
  static_assert(MaxPnMtx == std::tuple_size_v<decltype(palette.modelView)>);
  auto source = std::move(palette.vertices);
  palette.vertices.clear();
  palette.vertices.reserve(source.size());
  std::vector<int> emitted(source.size(), -1);
  std::array<u8, MaxPnMtx> local{};
  unsigned mask = 0;
  for (unsigned i = 0; i < indices.size(); i += 3) {
    unsigned triangle = 0;
    for (unsigned k = i; k < i + 3; ++k) triangle |= 1u << source[indices[k]].indices[0];
    if (!mask || std::popcount(mask | triangle) > d3d9::BlendBatch::Capacity) {
      auto& batch = palette.batches.emplace_back();
      batch.firstVertex = static_cast<unsigned>(palette.vertices.size());
      batch.firstIndex = i;
      mask = 0;
    }
    auto& batch = palette.batches.back();
    for (unsigned k = i; k < i + 3; ++k) {
      const u16 original = indices[k];
      auto& output = emitted[original];
      if (output < static_cast<int>(batch.firstVertex)) {
        auto v = source[original];
        const u8 slot = v.indices[0];
        if (!(mask & (1u << slot))) {
          mask |= 1u << slot;
          local[slot] = static_cast<u8>(batch.count);
          batch.slots[batch.count++] = slot;
        }
        v.indices[0] = v.indices[1] = local[slot];
        output = static_cast<int>(palette.vertices.size());
        palette.vertices.push_back(v);
        ++batch.vertexCount;
      }
      indices[k] = static_cast<u16>(output - batch.firstVertex);
    }
    batch.indexCount += 3;
  }
}

bool build_indices(std::vector<u16>& result, GXPrimitive prim, u16 count, Bytes indices) {
  if (indices.empty()) {
    result.reserve(prim == GX_TRIANGLES ? count : count * 3u);
    return dl::expand_triangles(prim, count, [&](u16 a, u16 b, u16 c) {
      result.push_back(a);
      result.push_back(b);
      result.push_back(c);
    });
  }
  if (prim != GX_TRIANGLES || indices.size() % (3 * sizeof(u16)) != 0) {
    return false;
  }
  result.resize(indices.size() / sizeof(u16));
  std::memcpy(result.data(), indices.data(), indices.size());
  return std::all_of(result.begin(), result.end(), [&](u16 i) { return i < count; });
}
} // namespace

void apply_ground_color(d3d9::Draw& draw, const GXState& state, AuroraTerrainRole role) noexcept {
  if (!draw.secondary || !draw.secondary->groundBlend || state.colorChannelConfig[GX_COLOR0].matSrc != GX_SRC_VTX)
    return;

  u32 floor;
  switch (role) {
  case AURORA_TERRAIN_PAINTED_BASE:
    draw.secondary->paintedBase = true;
    return;
  case AURORA_TERRAIN_SOFT_SHADING: floor = 153; break; // 60% rock and sand
  case AURORA_TERRAIN_TINT: floor = 230; break; // ~90% rock and gravel
  default: return;
  }

  // Remix multiplies before gamma conversion. Lift the peak channel on a quadratic
  // curve, scaling RGB together to keep the tint. Alpha still selects the two layers.
  draw.secondary->paintedBase = true;
  for (auto& vertex : draw.secondary->vertices) {
    auto& color = vertex.base.color;
    const u32 r = (color >> 16) & 255, g = (color >> 8) & 255, b = color & 255;
    const u32 peak = std::max({r, g, b});
    if (peak == 255) continue;
    const u32 target = floor + ((255 - floor) * peak * peak + 32512) / 65025;
    const auto scale = [=](u32 channel) { return peak ? (channel * target + peak / 2) / peak : target; };
    color = (color & 0xff000000u) | (scale(r) << 16) | (scale(g) << 8) | scale(b);
  }
}

std::optional<u32> solid_emission_rgb(AuroraEmission kind, const d3d9::Draw& draw, const GXState& state) noexcept {
  if (!draw.perspective || draw.sky || draw.waterGroup || draw.waterLayer != AURORA_WATER_NONE ||
      draw.water != d3d9::WaterRole::None || draw.terrainOverlay || draw.authoredVertexColor || draw.secondary ||
      !draw.base.texture || !draw.colorWrite || !draw.depthTest || !draw.depthWrite || draw.depthFunc != GX_LEQUAL ||
      draw.blendMode != GX_BM_NONE ||
      state.numTevStages != (kind == AURORA_EMISSION_EMBERS ? 2 : 1)) return std::nullopt;

  const auto& test = state.alphaCompare;
  if (kind == AURORA_EMISSION_MARK) {
    // Only the original shadow markings' coverage. Never change or disable the alpha test.
    if (test.comp0 != GX_GEQUAL || test.ref0 != 128 || test.op != GX_AOP_AND || test.comp1 != GX_LEQUAL ||
        test.ref1 != 255 || draw.alphaFunc != GX_GEQUAL || draw.alphaRef != 128) return std::nullopt;
  } else if (draw.alphaFunc != GX_ALWAYS || test.comp0 != GX_ALWAYS || test.comp1 != GX_ALWAYS ||
             (test.op != GX_AOP_OR && test.op != GX_AOP_AND)) return std::nullopt;

  const auto& stage = state.tevStages[0];
  if (stage.texMapId != GX_TEXMAP0 || stage.texCoordId != GX_TEXCOORD0 ||
      stage.tevSwapTex >= MaxTevSwap || state.tevSwapTable[stage.tevSwapTex] ||
      (kind != AURORA_EMISSION_LAVA && !plain_sample(state, stage))) return std::nullopt;
  const auto& c = stage.colorPass;
  const auto scale = stage.colorOp.scale;
  if (stage.colorOp != TevOp{GX_TEV_ADD, GX_TB_ZERO, scale}) return std::nullopt;
  const auto reg = [&](GXTevRegID id) -> std::optional<u32> {
    return material_color(state.colorRegs[id]) & 0xffffffu;
  };

  // GX scales compensate for the original lighting. Keep the live colour ratios and
  // tune radiance separately. For two-colour ramps only the bright end emits.
  switch (kind) {
  case AURORA_EMISSION_EMBERS: {
    // m_maki00 adds C1 * (1 - TEXA) to the lit wood. BRK animates red.
    const auto& add = state.tevStages[1];
    if (scale != GX_CS_SCALE_4 || c != ColorPass{GX_CC_KONST, GX_CC_TEXC, GX_CC_RASC, GX_CC_C0} ||
        !plain_sample(state, add) || add.texMapId != stage.texMapId || add.texCoordId != stage.texCoordId ||
        add.colorOp != TevOp{GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1} ||
        add.colorPass != ColorPass{GX_CC_C1, GX_CC_ZERO, GX_CC_TEXA, GX_CC_CPREV}) return std::nullopt;
    return reg(GX_TEVREG1);
  }
  case AURORA_EMISSION_SWITCH:
  case AURORA_EMISSION_SOL:
  case AURORA_EMISSION_LARGE_SOL:
    if (scale != (kind == AURORA_EMISSION_LARGE_SOL ? GX_CS_SCALE_4 : GX_CS_SCALE_1) ||
        c != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO} ||
        stage.kcSel != (kind == AURORA_EMISSION_SWITCH ? GX_TEV_KCSEL_K0 : GX_TEV_KCSEL_K1)) return std::nullopt;
    return material_color(state.kcolors[stage.kcSel - GX_TEV_KCSEL_K0]) & 0xffffffu;
  case AURORA_EMISSION_BEAMOS:
  case AURORA_EMISSION_EYE:
  case AURORA_EMISSION_MARK:
    if (kind == AURORA_EMISSION_BEAMOS ? scale != GX_CS_SCALE_4 :
        (scale != GX_CS_SCALE_1 && scale != GX_CS_SCALE_2)) return std::nullopt;
    return c == ColorPass{GX_CC_ZERO, GX_CC_C2, GX_CC_TEXC, GX_CC_ZERO} ? reg(GX_TEVREG2) : std::nullopt;
  case AURORA_EMISSION_BEAMOS_RAMP:
    return scale == GX_CS_SCALE_2 && c == ColorPass{GX_CC_C1, GX_CC_C2, GX_CC_TEXC, GX_CC_ZERO}
               ? reg(GX_TEVREG2) : std::nullopt;
  case AURORA_EMISSION_HEART:
    return scale == GX_CS_SCALE_4 && stage.kcSel == GX_TEV_KCSEL_K1 &&
           c == ColorPass{GX_CC_KONST, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO} ? reg(GX_TEVREG1) : std::nullopt;
  case AURORA_EMISSION_WINDOW:
  case AURORA_EMISSION_SKYLIGHT:
    if (scale != GX_CS_SCALE_4 || stage.kcSel != GX_TEV_KCSEL_K0 || !state.numChans ||
        state.colorChannelConfig[0].lightingEnabled || state.colorChannelConfig[0].matSrc != GX_SRC_VTX ||
        state.vtxDesc[GX_VA_CLR0] == GX_NONE || (stage.channelId != GX_COLOR0A0 && stage.channelId != GX_COLOR0) ||
        stage.tevSwapRas >= MaxTevSwap || state.tevSwapTable[stage.tevSwapRas] || draw.tint ||
        c != ColorPass{GX_CC_KONST, GX_CC_TEXC, GX_CC_RASC, GX_CC_C0}) return std::nullopt;
    return 0xffffffu; // The vertices supply the actual colour.
  case AURORA_EMISSION_LAVA:
    // The indirect map distorts UVs on GX. Sample only the original intensity mask.
    return scale == GX_CS_SCALE_2 && c == ColorPass{GX_CC_C2, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO}
               ? reg(GX_TEVREG1) : std::nullopt;
  default: return std::nullopt;
  }
}

bool is_twilight_room_color(const d3d9::Draw& draw, const GXState& state) noexcept {
  const auto& test = state.alphaCompare;
  if (!draw.perspective || draw.sky || draw.waterGroup || draw.waterLayer != AURORA_WATER_NONE ||
      draw.water != d3d9::WaterRole::None || draw.terrainOverlay || draw.palette || draw.secondary || draw.tint ||
      !draw.base.texture || !draw.colorWrite || !draw.depthTest || !draw.depthWrite || draw.blendMode != GX_BM_NONE ||
      draw.alphaFunc != GX_ALWAYS || test.comp0 != GX_ALWAYS || test.comp1 != GX_ALWAYS ||
      (test.op != GX_AOP_OR && test.op != GX_AOP_AND) || state.vtxDesc[GX_VA_PNMTXIDX] != GX_NONE ||
      state.vtxDesc[GX_VA_NRM] == GX_NONE || state.vtxDesc[GX_VA_CLR0] == GX_NONE || !state.numChans ||
      state.colorChannelConfig[0].matSrc != GX_SRC_VTX || !state.colorChannelConfig[0].lightingEnabled ||
      (state.numTevStages != 3 && state.numTevStages != 4)) {
    return false;
  }
  // The shared outdoor recipe multiplies base RGB by lit vertex RGB, builds
  // the cloud term in C2, then combines them at 4x. MA16 optionally adds
  // a final alpha-weighted tint. Leave unrelated lit and masked surfaces alone.
  const auto& base = state.tevStages[0];
  const auto& cloud = state.tevStages[1];
  const auto& mix = state.tevStages[2];
  if ((base.channelId != GX_COLOR0A0 && base.channelId != GX_COLOR0) ||
      base.tevSwapRas >= MaxTevSwap || state.tevSwapTable[base.tevSwapRas] ||
      !plain_sample(state, base) || !plain_sample(state, cloud) ||
      base.colorOp != TevOp{} || base.colorPass != ColorPass{GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO} ||
      cloud.colorOp != TevOp{GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TEVREG2} ||
      cloud.colorPass != ColorPass{GX_CC_ZERO, GX_CC_ONE, GX_CC_KONST, GX_CC_TEXC} ||
      mix.colorOp != TevOp{GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_4} ||
      mix.colorPass != ColorPass{GX_CC_KONST, GX_CC_C2, GX_CC_CPREV, GX_CC_C0}) {
    return false;
  }
  const auto& tint = state.tevStages[3];
  return state.numTevStages == 3 ||
         (tint.colorOp == TevOp{} && tint.colorPass == ColorPass{GX_CC_C1, GX_CC_CPREV, GX_CC_APREV, GX_CC_ZERO});
}

bool accepts_surface_family(const d3d9::Draw& draw, const GXState& state) noexcept {
  const auto& base = state.tevStages[0];
  if (draw.authoredVertexColor || draw.rasterColorOnly || draw.rasterAlphaOnly || draw.particle ||
      draw.emission != AURORA_EMISSION_NONE || base.texMapId != GX_TEXMAP0 || base.texCoordId != GX_TEXCOORD0)
    return false;

  // The outdoor cloud or canopy layer uses the same lit base recipe in daylight.
  if (state.numTevStages == 3)
    return state.tevStages[1].texMapId == GX_TEXMAP1 && state.tevStages[1].texCoordId == GX_TEXCOORD1 &&
           is_twilight_room_color(draw, state);

  const auto& test = state.alphaCompare;
  return state.numTevStages == 1 && plain_sample(state, base) && draw.base.texture && draw.perspective &&
         !draw.sky && !draw.terrainOverlay && !draw.waterGroup && draw.waterLayer == AURORA_WATER_NONE &&
         draw.water == d3d9::WaterRole::None && !draw.secondary && !draw.palette && !draw.tint &&
         draw.depthTest && draw.depthWrite && draw.colorWrite && draw.blendMode == GX_BM_NONE &&
         draw.alphaFunc == GX_ALWAYS && test.comp0 == GX_ALWAYS && test.comp1 == GX_ALWAYS &&
         (test.op == GX_AOP_OR || test.op == GX_AOP_AND) && state.vtxDesc[GX_VA_PNMTXIDX] == GX_NONE;
}

bool is_terrain_overlay(const d3d9::Draw& draw, const GXState& state) noexcept {
  const auto& test = state.alphaCompare;
  // MAT3 stores ALWAYS OR ALWAYS. J3DPEBlockXlu emits the equivalent AND.
  if (!draw.perspective || draw.sky || draw.palette || draw.particle || draw.water != d3d9::WaterRole::None ||
      draw.waterLayer != AURORA_WATER_NONE || !draw.base.texture || !draw.colorWrite ||
      draw.cull != GX_CULL_BACK || !draw.depthTest || draw.depthFunc != GX_LEQUAL || draw.depthWrite ||
      draw.blendMode != GX_BM_BLEND || draw.srcBlend != GX_BL_SRCALPHA || draw.dstBlend != GX_BL_INVSRCALPHA ||
      draw.alphaFunc != GX_ALWAYS || test.comp0 != GX_ALWAYS || test.comp1 != GX_ALWAYS ||
      (test.op != GX_AOP_OR && test.op != GX_AOP_AND) || draw.indices.empty()) {
    return false;
  }
  // Use only referenced vertices from the validated GX index list. Some
  // transitions vary only from 229 to 255, with no transparent endpoint.
  const auto alpha = [&](u16 i) {
    return (draw.secondary ? draw.secondary->vertices[i].base : draw.vertices[i]).color >> 24;
  };
  const auto first = alpha(draw.indices.front());
  return std::any_of(draw.indices.begin(), draw.indices.end(), [&](u16 i) { return alpha(i) != first; });
}

bool decode_d3d9_draw(d3d9::Draw& draw, GXTexMapID& map, const GXState& state, GXPrimitive prim, GXVtxFmt fmt,
                      u16 vertexCount, Bytes vertices, Bytes indices, d3d9::BlendPalette indexedBlend,
                      bool sky) noexcept {
  Layout layout;
  if (!vertexCount || state.numTevStages > MaxTevStages || !layout.build(state, fmt) ||
      vertices.size() != vertexCount * layout.stride) {
    return false;
  }
  draw = {};
  draw.sky = sky;
  if (!build_indices(draw.indices, prim, vertexCount, indices)) {
    return false;
  }
  raster_state(draw, state);
  Material material;
  material.select(state, map);
  // The orthographic trim pass writes literal zero with blending disabled.
  // No texture or vertex colour contributes, so the white modulation default is wrong.
  if (!draw.perspective && state.blendMode == GX_BM_NONE && state.numTevStages == 1 &&
      map == GX_TEXMAP_NULL && unit_add(state.tevStages[0]) &&
      state.tevStages[0].colorPass == ColorPass{} && state.tevStages[0].alphaPass == AlphaPass{}) {
    material.constant = 0;
  }
  draw.tint = texture_tint(state, map);
  if (!sky && !draw.tint) draw.tint = blended_tint(state, map);
  if (!sky && !draw.tint) coverage_mask(draw, state, map);
  draw.textureAlphaFactor = texture_alpha_factor(state, map);
  const bool texturedUi = !draw.perspective && !sky && map != GX_TEXMAP_NULL;
  u32 alphaScale = 255;
  if (sky && state.numTevStages == 1) alphaScale = sky_material(draw, material, state);
  if (texturedUi) alphaScale = ui_opacity(draw, state);
  if (draw.rasterAlphaOnly) draw.textureAlphaFactor.reset();
  TexGen texgen;
  texgen.setup(draw.base, state, layout, material.coord);

  // The PN selector, when present, is always the first FIFO byte. The CP/XF
  // fallback was already divided by three when the register was loaded.
  const bool direct = state.vtxDesc[GX_VA_PNMTXIDX] == GX_DIRECT;
  const u32 slot = direct ? vertices[0] / 3 : state.currentPnMtx;
  if (slot >= MaxPnMtx) {
    return false;
  }
  // Compact by first reference, independent of slot numbers and matrix
  // values. Two joints can coincide for a frame and diverge again later.
  std::array<u8, MaxPnMtx> remap{};
  unsigned used = 1;
  if (direct) {
    remap.fill(0xff);
    remap[slot] = 0;
    for (u32 i = 1; i < vertexCount; ++i) {
      const auto pn = vertices[i * layout.stride] / 3u;
      if (pn >= MaxPnMtx) return false;
      if (remap[pn] == 0xff) remap[pn] = static_cast<u8>(used++);
    }
  }
  const bool mixed = used > 1;
  if (!mixed) {
    std::memcpy(draw.modelView.data(), &state.pnMtx[slot].pos, sizeof(Matrix));
  } else if (indexedBlend != d3d9::BlendPalette::Disabled && draw.perspective) {
    draw.palette = std::make_unique<d3d9::MatrixPalette>();
    draw.palette->count = used;
    for (u32 pn = 0; pn < MaxPnMtx; ++pn) {
      if (remap[pn] == 0xff) continue;
      auto& matrix = draw.palette->modelView[remap[pn]];
      matrix = d3d9::Identity;
      std::memcpy(matrix.data(), &state.pnMtx[pn].pos, sizeof(Matrix));
    }
  }

  TexGen secondGen;
  if (texturedUi) ui_layers(draw, state, layout, texgen, secondGen);
  if (particle_ramp(draw, state, map, texgen)) {
    draw.particle->vertices.reserve(vertexCount);
  } else if (water_material(draw, state, map, layout, texgen, secondGen)) {
    draw.textureAlphaFactor.reset();
  } else if (state.numTevStages == 5 && !mixed && ground_blend(draw, state, layout, texgen, secondGen)) {
    draw.textureAlphaFactor.reset();
  } else if (state.numTevStages == 3) {
    if (!sky || (!sky_clouds(draw, state, layout, secondGen) &&
                 !sky_masks(draw, state, layout, texgen, secondGen))) {
      shaded_highlight(draw, map, state, layout, texgen, secondGen);
    }
  } else if (const auto rgb = highlight_rgb(state, map, draw.tint.has_value())) {
    const auto& add = state.tevStages[1];
    draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
    draw.secondary->map = add.texMapId;
    draw.secondary->rgb = *rgb;
    secondGen.setup(draw.secondary->stage, state, layout, add.texCoordId);
  }
  // TEV can use raster alpha as an intermediate for RGB (e.g. blade shine).
  // Like shader.cpp, take final alpha from the last stage's output, even when
  // it overwrites a signed register other than PREV. Keep vertex data intact.
  if (material.rasterAlpha && state.numTevStages > 1 && !sky && !draw.particle && !draw.secondary &&
      draw.water == d3d9::WaterRole::None && !draw.rasterAlphaOnly && !draw.textureAlphaFactor) {
    const auto& last = state.tevStages[state.numTevStages - 1];
    const auto& op = last.alphaOp;
    draw.textureAlphaOnly =
        last.texMapId == map && last.texCoordId == material.coord && plain_sample(state, last) &&
        op.op == GX_TEV_ADD && op.bias == GX_TB_ZERO && op.scale == GX_CS_SCALE_1 &&
        (last.alphaPass == AlphaPass{GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA} ||
         last.alphaPass == AlphaPass{GX_CA_TEXA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO});
  }
  if (draw.palette) {
    draw.palette->vertices.reserve(vertexCount);
  } else if (draw.secondary) {
    draw.secondary->vertices.reserve(vertexCount);
  } else if (!draw.particle) {
    draw.vertices.reserve(vertexCount);
  }
  std::array<u32, 2> endpoints{};
  if (draw.particle && !draw.particle->batched) {
    endpoints = {material_color(state.colorRegs[GX_TEVREG0]), material_color(state.colorRegs[GX_TEVREG1])};
  }
  for (u32 i = 0; i < vertexCount; ++i) {
    const u8* vertex = vertices.data() + i * layout.stride;
    Inputs inputs;
    if (!inputs.load(state, layout, vertex)) {
      return false;
    }
    const auto uv = texgen.uv(state, inputs, vertex);
    if (draw.particle) {
      const auto* colors = draw.particle->batched ? inputs.color : endpoints.data();
      draw.particle->vertices.push_back({inputs.pos.x, inputs.pos.y, inputs.pos.z, inputs.nrm.x, inputs.nrm.y,
                                         inputs.nrm.z, colors[0], colors[1], uv.x, uv.y});
      continue;
    }
    // Generate both sets from the original GX inputs, before mixed PN
    // matrices can change the position or normal used by the second map.
    const auto secondary = draw.secondary ? secondGen.uv(state, inputs, vertex) : Vec{};
    u32 color = (inputs.color[material.channel] & material.vertexMask) | material.constant;
    if (alphaScale != 255) {
      color = (color & 0xffffff) | ((((color >> 24) * alphaScale + 127) / 255) << 24);
    }
    if (draw.palette) {
      const u8 index = remap[vertex[0] / 3];
      // The implicit weight is zero. Both reads address a valid matrix.
      draw.palette->vertices.push_back({inputs.pos.x, inputs.pos.y, inputs.pos.z, 1.f, {index, index, 0, 0},
                                        inputs.nrm.x, inputs.nrm.y, inputs.nrm.z, color, uv.x, uv.y,
                                        secondary.x, secondary.y});
      continue;
    }
    if (mixed) {
      // CPU fallback for native devices and orthographic draws.
      const u32 pn = vertex[0] / 3;
      inputs.pos = transform(state.pnMtx[pn].pos, inputs.pos, 1.f);
      inputs.nrm = normalize(transform(state.pnMtx[pn].nrm, inputs.nrm, 0.f));
    }
    const d3d9::Vertex base{inputs.pos.x, inputs.pos.y, inputs.pos.z, inputs.nrm.x, inputs.nrm.y, inputs.nrm.z,
                            color, uv.x, uv.y};
    if (draw.secondary) {
      draw.secondary->vertices.push_back({base, secondary.x, secondary.y});
    } else {
      draw.vertices.push_back(base);
    }
  }
  if (draw.palette && indexedBlend == d3d9::BlendPalette::Split8 && used > d3d9::BlendBatch::Capacity) {
    split_palette(*draw.palette, draw.indices);
  }
  return true;
}
} // namespace aurora::gx
