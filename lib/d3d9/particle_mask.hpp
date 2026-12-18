#pragma once

#include "backend.hpp"

#include <dolphin/gx/GXEnum.h>
#include <cstddef>
#include <utility>

namespace aurora::d3d9 {
// The FIFO consumer creates a distinct immutable Texture for each decoded
// revision. Keep only weak references to those revisions on the replay side.
// Neither the live vertex colours nor the animated UVs belong in this cache.
class ParticleMaskCache {
  using Image = std::shared_ptr<const Texture>;
  struct Entry {
    std::weak_ptr<const Texture> base, mask, indirect;
    Image packed;
    bool zeroEdgesS{}, zeroEdgesT{};
  };
  // At most 8 MiB of CPU helpers. A 32 x 32 torch uses 4 KiB.
  std::array<Entry, 32> entries{};
  size_t cursor{};

  static bool same(const std::weak_ptr<const Texture>& cached, const Image& image) noexcept {
    return !cached.owner_before(image) && !image.owner_before(cached);
  }

  static bool valid(const TextureStage& stage) noexcept {
    const auto& image = stage.texture;
    return image && image->width && image->height && image->rgba.size() % 4 == 0 &&
           image->rgba.size() / 4 == uint64_t(image->width) * image->height &&
           stage.wrapS < GX_MAX_TEXWRAPMODE && stage.wrapT < GX_MAX_TEXWRAPMODE && !stage.projectedUV;
  }

  static void pack(Entry& entry, const Texture& base, const Image& mask, const Texture& indirect) {
    auto result = std::make_shared<Texture>();
    result->width = base.width;
    result->height = base.height;
    result->rgba.resize(base.rgba.size());
    entry.zeroEdgesS = entry.zeroEdgesT = true;
    for (size_t i = 0; i < base.rgba.size(); i += 4) {
      const auto* t = base.rgba.data() + i;
      const auto* m = mask ? mask->rgba.data() + i : nullptr;
      const auto* d = indirect.rgba.data() + i;
      // Only losslessly pack I and IA samples. A coloured replacement or
      // independent opacity channel requires a different material.
      if (t[0] != t[1] || t[0] != t[2] || t[0] != t[3] ||
          (m && (m[0] != m[1] || m[0] != m[2] || m[0] != m[3])) ||
          d[0] != d[1] || d[0] != d[2]) {
        return;
      }
      auto* out = result->rgba.data() + i;
      out[0] = t[0]; // unwarped sample used by the batched secondary colour
      out[1] = m ? m[0] : 255;
      out[2] = d[3]; // GX indirect .abg, the last two components are equal
      out[3] = d[2];
      if (out[1]) {
        const size_t x = i / 4 % base.width, y = i / 4 / base.width;
        if (!x || x + 1 == base.width) entry.zeroEdgesS = false;
        if (!y || y + 1 == base.height) entry.zeroEdgesT = false;
      }
    }
    entry.packed = std::move(result);
  }

public:
  // The caller validates the TEV operations, matrix and coordinate domains.
  // Remix uses the primary sampler for both maps, in linear UNORM space.
  Image get(const TextureStage& base, const TextureStage* mask, const TextureStage* indirect) {
    if (!valid(base) || (mask && !valid(*mask))) return {};
    if (!indirect) {
      if (!mask || mask->linear != base.linear || mask->wrapS != base.wrapS || mask->wrapT != base.wrapT) return {};
      return mask->texture;
    }
    const auto compatible = [&](const TextureStage& stage) {
      return stage.texture->width == base.texture->width && stage.texture->height == base.texture->height &&
             stage.linear == base.linear;
    };
    if (base.texture->rgba.size() > 256 * 256 * 4 || !valid(*indirect) || !compatible(*indirect) ||
        (mask && (!compatible(*mask) || mask->wrapS != base.wrapS || mask->wrapT != base.wrapT))) {
      return {};
    }

    const Image secondary = mask ? mask->texture : nullptr;
    Entry* found = nullptr;
    for (auto& entry : entries) {
      if (same(entry.base, base.texture) && same(entry.mask, secondary) && same(entry.indirect, indirect->texture)) {
        found = &entry;
        break;
      }
    }
    if (!found) {
      found = &entries[cursor];
      cursor = (cursor + 1) % entries.size();
      *found = Entry{base.texture, secondary, indirect->texture, {}};
      pack(*found, *base.texture, secondary, *indirect->texture);
    }
    // With a zero outer mask the wrap disagreement is invisible everywhere
    // nearest/bilinear sampling could reach across the boundary. Check per
    // draw because the same source revision can change its sampler.
    if ((indirect->wrapS != base.wrapS && !(base.wrapS == GX_CLAMP && found->zeroEdgesS)) ||
        (indirect->wrapT != base.wrapT && !(base.wrapT == GX_CLAMP && found->zeroEdgesT))) {
      return {};
    }
    return found->packed;
  }

  void clear() noexcept {
    entries = {};
    cursor = 0;
  }
};
} // namespace aurora::d3d9
