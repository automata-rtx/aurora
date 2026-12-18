#include "backend.hpp"
#include "../gfx/texture_convert.hpp"
#include "../gx/texture.hpp"

#include <atomic>
#include <unordered_map>

namespace aurora::d3d9 {
namespace {
// Only the FIFO consumer mutates these entries. Frame retirement happens after drain.
// A game texture object's ID is a cache locator, never a Remix asset identity.
struct Revision {
  const void* source{};
  const void* palette{};
  uint32_t version{}, width{}, height{}, format{}, paletteId{}, paletteVersion{}, paletteEntries{}, paletteFormat{};
  bool operator==(const Revision&) const = default;
};
struct Entry {
  Revision key;
  std::shared_ptr<const Texture> image;
  uint64_t lastFrame{};
};
std::unordered_map<uint32_t, Entry> s_cache;
uint64_t s_frame{};
size_t s_bytes{};
std::atomic_bool s_invalidate{};

void reset_cache() {
  s_cache.clear();
  s_bytes = 0;
}

bool bind_stage(TextureStage& stage, uint32_t map) noexcept {
  const auto& state = gx::g_gxState;
  if (map >= state.loadedTextures.size()) {
    return false;
  }
  const auto& obj = state.loadedTextures[map];
  if (!obj.has_data() || state.copyTextures.contains(obj.data)) {
    return false;
  }
  const auto width = obj.width(), height = obj.height(), format = obj.format();
  if (!width || !height || width > 16384 || height > 16384 || size_t(width) * height > 16384ull * 4096) {
    return false;
  }
  const GXTlutObj_* tlut = nullptr;
  Revision key{obj.data, nullptr, obj.texDataVersion, width, height, format};
  if (gx::is_palette_format(format)) {
    const auto slot = static_cast<size_t>(obj.tlut);
    if (slot >= state.loadedTluts.size()) {
      return false;
    }
    tlut = &state.loadedTluts[slot];
    if (!tlut->data || !tlut->numEntries) {
      return false;
    }
    key.palette = tlut->data;
    key.paletteId = tlut->tlutObjId;
    key.paletteVersion = tlut->tlutDataVersion;
    key.paletteEntries = tlut->numEntries;
    key.paletteFormat = tlut->format;
  }
  stage.wrapS = obj.wrap_s();
  stage.wrapT = obj.wrap_t();
  stage.linear = obj.mag_filter() == GX_LINEAR;
  const bool reusable = obj.texObjId && !obj.no_cache() && (!tlut || (tlut->tlutObjId && !tlut->no_cache()));
  if (reusable) {
    auto found = s_cache.find(obj.texObjId);
    if (found != s_cache.end() && found->second.key == key) {
      found->second.lastFrame = s_frame;
      stage.texture = found->second.image;
      return true;
    }
  }

  const size_t bytes = gx::texture::texture_source_size(format, width, height, 1);
  if (!bytes) {
    return false;
  }
  const auto* source = static_cast<const uint8_t*>(obj.data);
  auto image = std::make_shared<Texture>();
  image->width = width;
  image->height = height;
  const size_t rgbaSize = size_t(width) * height * 4;
  if (format == GX_TF_RGBA8_PC) {
    image->rgba.assign(source, source + rgbaSize);
  } else {
    // Decode only the base mip. Never retain an unowned pointer into the game's arrays.
    auto pixels = tlut ? gfx::convert_texture_palette(format, width, height, 1, {source, bytes}, tlut->format,
                                                       tlut->numEntries, {static_cast<const u8*>(tlut->data),
                                                                         gx::texture::tlut_source_size(tlut->numEntries)})
                       : gfx::convert_texture(format, width, height, 1, {source, bytes});
    if (pixels.format != wgpu::TextureFormat::RGBA8Unorm || pixels.data.size() < rgbaSize) {
      return false;
    }
    image->rgba.assign(pixels.data.data(), pixels.data.data() + rgbaSize);
  }
  stage.texture = image;
  if (reusable) {
    auto& entry = s_cache[obj.texObjId];
    if (entry.image) {
      s_bytes -= entry.image->rgba.size();
    }
    entry = {key, std::move(image), s_frame};
    s_bytes += rgbaSize;
  }
  return true;
}

} // namespace

bool bind_texture(Draw& draw, uint32_t map) noexcept {
  if (s_invalidate.exchange(false, std::memory_order_acq_rel)) {
    reset_cache();
  }
  if (!bind_stage(draw.base, map)) {
    return false;
  }
  if (draw.particle) {
    for (auto* aux : {draw.particle->mask.get(), draw.particle->indirect.get()}) {
      if (aux && !bind_stage(aux->stage, aux->map)) {
        aux->stage.texture.reset();
      }
    }
  }
  // A missing secondary image must never hide the base or reuse an old highlight.
  if (draw.secondary && draw.secondary->shade) {
    auto& shade = *draw.secondary->shade;
    if (!bind_stage(shade.stage, shade.map)) {
      shade.stage.texture.reset();
    }
  }
  if (draw.secondary && !bind_stage(draw.secondary->stage, draw.secondary->map)) {
    draw.secondary->stage.texture.reset();
  }
  return true;
}

void trim_textures() noexcept {
  ++s_frame;
  if (s_bytes <= gx::texture::ContentCacheBudgetBytes && s_frame % 60 != 0) {
    return;
  }
  std::erase_if(s_cache, [](const auto& pair) {
    const auto& entry = pair.second;
    const auto age = s_frame - entry.lastFrame;
    if (age > gx::texture::ObjectCacheIdleFrames || (age > 1 && s_bytes > gx::texture::ContentCacheBudgetBytes)) {
      s_bytes -= entry.image->rgba.size();
      return true;
    }
    return false;
  });
}

void invalidate_textures() noexcept { s_invalidate.store(true, std::memory_order_release); }

void clear_textures() noexcept {
  reset_cache();
  s_frame = 0;
  gx::g_gxState.copyTextures.clear();
}
} // namespace aurora::d3d9
