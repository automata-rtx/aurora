#include <gtest/gtest.h>

#include "d3d9/backend.hpp"
#include "gx/gx.hpp"

namespace aurora::d3d9 {
namespace {
class D3D9Texture : public ::testing::Test {
protected:
  void SetUp() override {
    clear_textures();
    obj = {};
    obj.data = pixels.data();
    obj.mWidth = obj.mHeight = 1;
    obj.mFormat = GX_TF_RGBA8_PC;
    obj.texObjId = 1;
    obj.texDataVersion = 1;
  }
  void TearDown() override {
    clear_textures();
    obj = {};
    gx::g_gxState.loadedTluts[0] = {};
    gx::g_gxState.loadedTextures[3] = {};
  }
  GXTexObj_& obj = gx::g_gxState.loadedTextures[0];
  std::array<uint8_t, 32> pixels{};
};

TEST_F(D3D9Texture, SnapshotsBytesAndReusesOnlyTheSameRevision) {
  Draw a, b, c;
  pixels[0] = 42;
  ASSERT_TRUE(bind_texture(a, 0));
  ASSERT_TRUE(bind_texture(b, 0));
  EXPECT_EQ(a.base.texture, b.base.texture);
  pixels[0] = 17;
  ++obj.texDataVersion;
  ASSERT_TRUE(bind_texture(c, 0));
  EXPECT_NE(c.base.texture, a.base.texture);
  EXPECT_EQ(a.base.texture->rgba[0], 42);
  EXPECT_EQ(c.base.texture->rgba[0], 17);
  invalidate_textures();
  ASSERT_TRUE(bind_texture(b, 0));
  EXPECT_NE(c.base.texture, b.base.texture);
}

TEST_F(D3D9Texture, HighlightRevisionsAndUnavailableSecondaryKeepBase) {
  Draw draw;
  draw.secondary = std::make_unique<SecondaryTexture>();
  draw.secondary->map = 3;
  auto& other = gx::g_gxState.loadedTextures[3];
  auto secondaryPixels = pixels;
  other = obj;
  other.texObjId = 2;
  other.data = secondaryPixels.data();
  secondaryPixels[0] = 99;
  ASSERT_TRUE(bind_texture(draw, 0));
  auto base = draw.base.texture;
  auto highlight = draw.secondary->stage.texture;
  ASSERT_TRUE(highlight);
  EXPECT_NE(base, highlight);
  EXPECT_EQ(highlight->rgba[0], 99);
  ++other.texDataVersion;
  secondaryPixels[0] = 17;
  ASSERT_TRUE(bind_texture(draw, 0));
  EXPECT_EQ(base, draw.base.texture);
  ASSERT_TRUE(draw.secondary->stage.texture);
  EXPECT_EQ(draw.secondary->stage.texture->rgba[0], 17);
  EXPECT_EQ(highlight->rgba[0], 99);
  gx::g_gxState.copyTextures[other.data].revision++;
  ASSERT_TRUE(bind_texture(draw, 0));
  EXPECT_EQ(base, draw.base.texture);
  EXPECT_FALSE(draw.secondary->stage.texture);
}

TEST_F(D3D9Texture, TlutChangesWithoutChangingTheIndexImage) {
  Draw a, b;
  obj.mWidth = obj.mHeight = 8;
  obj.mFormat = GX_TF_C4;
  std::array<uint8_t, 32> colors{};
  auto& palette = gx::g_gxState.loadedTluts[0];
  palette.data = colors.data();
  palette.format = GX_TL_RGB565;
  palette.numEntries = 16;
  palette.tlutObjId = 2;
  palette.tlutDataVersion = 1;
  ASSERT_TRUE(bind_texture(a, 0));
  colors[0] = colors[1] = 255;
  ++palette.tlutDataVersion;
  ASSERT_TRUE(bind_texture(b, 0));
  EXPECT_NE(a.base.texture, b.base.texture);
  EXPECT_EQ(a.base.texture->rgba[0], 0);
  EXPECT_EQ(b.base.texture->rgba[0], 255);
}

TEST_F(D3D9Texture, NeverReadsAnUnresolvedCopyOrOutOfRangeSlot) {
  Draw draw;
  ASSERT_TRUE(bind_texture(draw, 0));
  gx::g_gxState.copyTextures[obj.data].revision++;
  Draw next;
  EXPECT_FALSE(bind_texture(next, 0));
  EXPECT_FALSE(next.base.texture);
  EXPECT_FALSE(bind_texture(next, 99));
}
} // namespace
} // namespace aurora::d3d9
