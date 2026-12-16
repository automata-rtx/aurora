#pragma once

#include "backend.hpp"

#include <cmath>
#include <cstddef>

namespace aurora::d3d9 {
// Only change the UV basis. Scaling the animated offset would create jumps
// whenever the game's texture animation wraps back to the beginning.
inline Matrix ripple_transform(Matrix matrix, float scale) {
  matrix[0] *= scale;
  matrix[1] *= scale;
  matrix[4] *= scale;
  matrix[5] *= scale;
  return matrix;
}

// Treat a decoded, repeating ripple mask as a height field. Generate once
// per texture revision, leaving the original intensity and UVs untouched.
[[nodiscard]] inline Texture water_normal(const Texture& source, float strength = 0.35f, float smoothing = 0.f) {
  const size_t w = source.width, h = source.height;
  if (!w || !h || w > source.rgba.size() / 4 / h || w * h * 4 != source.rgba.size() ||
      !std::isfinite(strength) || strength < 0.f || !(smoothing >= 0.f && smoothing <= 1.f)) {
    return {};
  }
  Texture normal{source.width, source.height, {}};
  normal.rgba.resize(source.rgba.size());
  auto* out = normal.rgba.data();
  // The dark strokes on MA09 masks form crests. Mix a finer copy into the
  // height field before filtering, so the same smoothing applies at both scales.
  const auto crest = [&](size_t x, size_t y) { return 255.f - source.rgba[4 * (y * w + x)]; };
  const auto height = [&](size_t x, size_t y) {
    if (w < 8 || h < 8) return crest(x, y);
    // Integer UV coefficients keep both seams periodic. On square masks the
    // second pattern is rotated ~27 degrees and repeats sqrt(5) times as fast.
    const size_t u = (2 * x + (w == h ? y : 0) + w / 3) % w;
    const size_t v = (2 * y + (w == h ? h - x : 0) + h / 5) % h;
    // Leave headroom for the second independently moving sample in Remix.
    return 0.56f * crest(x, y) + 0.22f * crest(u, v);
  };
  // Blend towards a periodic separable [1 4 6 4 1] kernel before taking
  // derivatives. Never filter the packed normal or mutate the source image.
  std::vector<float> filtered;
  if (smoothing > 0.f) {
    std::vector<float> rows(w * h);
    filtered.resize(w * h);
    const auto blur = [](auto read, size_t i, size_t n) {
      return (read((i + 2 * n - 2) % n) + 4 * read((i + n - 1) % n) + 6 * read(i) +
              4 * read((i + 1) % n) + read((i + 2) % n)) / 16.f;
    };
    for (size_t y = 0; y < h; ++y) {
      for (size_t x = 0; x < w; ++x) {
        rows[y * w + x] = blur([&](size_t u) { return height(u, y); }, x, w);
      }
    }
    for (size_t y = 0; y < h; ++y) {
      for (size_t x = 0; x < w; ++x) {
        const float smooth = blur([&](size_t v) { return rows[v * w + x]; }, y, h);
        filtered[y * w + x] = std::lerp(height(x, y), smooth, smoothing);
      }
    }
  }
  const auto sample = [&](size_t x, size_t y) { return filtered.empty() ? height(x, y) : filtered[y * w + x]; };
  const auto pack = [](float v) { return static_cast<uint8_t>(v * 127.5f + 128.f); };
  for (size_t y = 0; y < h; ++y) {
    const size_t t = y ? y - 1 : h - 1, b = y + 1 == h ? 0 : y + 1;
    for (size_t x = 0; x < w; ++x, out += 4) {
      const size_t l = x ? x - 1 : w - 1, r = x + 1 == w ? 0 : x + 1;
      // Negative Sobel gradient. Remix builds tangent and bitangent along
      // increasing U and V, including mirrored UV islands.
      const float tl = sample(l, t), tr = sample(r, t), bl = sample(l, b), br = sample(r, b);
      const float nx = (tl - tr + bl - br + 2 * (sample(l, y) - sample(r, y))) * (strength / (8 * 255.f));
      const float ny = (tl + tr - bl - br + 2 * (sample(x, t) - sample(x, b))) * (strength / (8 * 255.f));
      // packing.slangh::hemisphereDirectionToUnsignedOctahedral for (nx, ny, 1).
      // The L1 projection cancels the length. Sample RG as linear UNORM.
      const float length = std::abs(nx) + std::abs(ny) + 1.f;
      out[0] = pack((nx + ny) / length);
      out[1] = pack((nx - ny) / length);
      out[2] = 0;
      out[3] = 255;
    }
  }
  return normal;
}
} // namespace aurora::d3d9
