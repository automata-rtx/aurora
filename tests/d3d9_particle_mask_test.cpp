#include "d3d9/particle_mask.hpp"

#include <gtest/gtest.h>

namespace aurora::d3d9 {
namespace {
using Pixel = std::array<uint8_t, 4>;

TextureStage stage_with(Pixel pixel, bool clearEdges = false) {
  auto image = std::make_shared<Texture>();
  image->width = image->height = 3;
  for (int i = 0; i < 9; ++i) {
    const Pixel value = clearEdges && i != 4 ? Pixel{} : pixel;
    image->rgba.insert(image->rgba.end(), value.begin(), value.end());
  }
  return TextureStage{image};
}

class ParticleMask : public testing::Test {
protected:
  ParticleMaskCache cache;
  TextureStage base = stage_with({91, 91, 91, 91});
  TextureStage mask = stage_with({53, 53, 53, 53}, true);
  TextureStage offset = stage_with({149, 149, 149, 214});
};

TEST_F(ParticleMask, PacksUnmodifiedDirectMaskAndIndirectAlphaIntensity) {
  offset.wrapS = offset.wrapT = GX_REPEAT;
  const auto original = base.texture->rgba;
  auto packed = cache.get(base, &mask, &offset);
  ASSERT_TRUE(packed);
  EXPECT_EQ(packed->width, 3u);
  EXPECT_EQ(packed->height, 3u);
  ASSERT_EQ(packed->rgba.size(), 36u);
  for (size_t i = 0; i < 9; ++i) {
    EXPECT_EQ(packed->rgba[i * 4], 91);
    EXPECT_EQ(packed->rgba[i * 4 + 1], i == 4 ? 53 : 0);
    EXPECT_EQ(packed->rgba[i * 4 + 2], 214);
    EXPECT_EQ(packed->rgba[i * 4 + 3], 149);
  }
  EXPECT_EQ(base.texture->rgba, original);
  EXPECT_NE(base.texture, packed);
  EXPECT_FALSE(cache.get(base, nullptr, &offset)); // Nonzero border without a mask.
  offset.wrapS = offset.wrapT = GX_CLAMP;
  auto unmasked = cache.get(base, nullptr, &offset);
  ASSERT_TRUE(unmasked);
  EXPECT_EQ(unmasked->rgba[1], 255);
}

TEST_F(ParticleMask, ValidatesSamplerOnHitsAndRejectsUnsafeCompression) {
  mask = stage_with({53, 53, 53, 53});
  auto packed = cache.get(base, &mask, &offset);
  ASSERT_TRUE(packed);
  offset.wrapT = GX_REPEAT;
  EXPECT_FALSE(cache.get(base, &mask, &offset));
  offset.wrapT = GX_CLAMP;
  mask.wrapS = GX_REPEAT;
  EXPECT_FALSE(cache.get(base, &mask, &offset));
  mask.wrapS = GX_CLAMP;
  offset.linear = false;
  EXPECT_FALSE(cache.get(base, &mask, &offset));
  offset.linear = true;
  EXPECT_EQ(cache.get(base, &mask, &offset), packed);

  auto nonIntensity = stage_with({91, 91, 91, 255});
  EXPECT_FALSE(cache.get(nonIntensity, &mask, &offset));
  EXPECT_FALSE(cache.get(base, &nonIntensity, &offset));
  auto coloured = stage_with({1, 2, 3, 4});
  EXPECT_FALSE(cache.get(base, &mask, &coloured));
  TextureStage smaller{std::make_shared<Texture>(Texture{1, 1, {1, 1, 1, 1}})};
  EXPECT_FALSE(cache.get(base, &smaller, &offset));
  TextureStage missing;
  EXPECT_FALSE(cache.get(base, &missing, &offset));
  EXPECT_FALSE(cache.get(base, &mask, &missing));
}

TEST_F(ParticleMask, MaskAloneKeepsOwnRgbaAndDimensions) {
  base = stage_with({219, 151, 45, 99});
  mask.texture = std::make_shared<Texture>(Texture{1, 1, {1, 2, 3, 4}});
  mask.wrapS = GX_REPEAT;
  EXPECT_FALSE(cache.get(base, &mask, nullptr));
  mask.wrapS = base.wrapS;
  mask.linear = false;
  EXPECT_FALSE(cache.get(base, &mask, nullptr));
  mask.linear = base.linear;
  EXPECT_EQ(cache.get(base, &mask, nullptr), mask.texture);
  mask.projectedUV = true;
  EXPECT_FALSE(cache.get(base, &mask, nullptr));
  EXPECT_FALSE(cache.get(base, nullptr, nullptr));
}

TEST_F(ParticleMask, SharesImmutableRevisionsAndRetiresOldHelpers) {
  auto packed = cache.get(base, &mask, &offset);
  ASSERT_TRUE(packed);
  auto copy = base;
  EXPECT_EQ(cache.get(copy, &mask, &offset), packed);
  base = stage_with({130, 130, 130, 130});
  auto changed = cache.get(base, &mask, &offset);
  ASSERT_TRUE(changed);
  EXPECT_NE(changed, packed);
  EXPECT_EQ(changed->rgba[0], 130);
  EXPECT_EQ(packed->rgba[0], 91);
  std::weak_ptr<const Texture> old = packed;
  packed.reset();
  for (uint8_t i = 0; i < 32; ++i) {
    EXPECT_TRUE(cache.get(stage_with({i, i, i, i}), &mask, &offset));
  }
  EXPECT_TRUE(old.expired());
  auto beforeClear = cache.get(base, &mask, &offset);
  ASSERT_TRUE(beforeClear);
  cache.clear();
  EXPECT_NE(beforeClear, cache.get(base, &mask, &offset));
}
} // namespace
} // namespace aurora::d3d9
