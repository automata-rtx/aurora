#include "gx/d3d9_decode.hpp"
#include "gx/gx.hpp"
#include "gx_test_common.hpp"
#include "d3d9/fog.hpp"
#include "d3d9/water.hpp"
#include "d3d9/water_normal.hpp"

#include <gtest/gtest.h>
#include <algorithm>
#include <cstring>

namespace aurora::gx {
namespace {

TEST(SkyFrame, DistinguishesEmptyTwilightFromNormalAndForgetsLastFrame) {
  using Mode = d3d9::SkyFrame::Mode;
  d3d9::SkyFrame frame{};
  frame.select(AURORA_SKY_TWILIGHT);
  frame.recordColor();
  frame.select(AURORA_SKY_END);
  EXPECT_FALSE(frame.inList);
  EXPECT_EQ(frame.mode, Mode::Twilight);
  frame = {};
  frame.select(AURORA_SKY_TWILIGHT);
  frame.select(AURORA_SKY_END);
  frame.recordColor();
  EXPECT_EQ(frame.mode, Mode::TwilightEmpty);
  EXPECT_EQ(frame.resolve(false), Mode::TwilightEmpty);
  EXPECT_EQ(frame.resolve(true), Mode::Twilight);
  EXPECT_EQ(frame.resolve(false), Mode::TwilightEmpty);
  frame = {};
  EXPECT_EQ(frame.mode, Mode::Normal);
  EXPECT_EQ(frame.resolve(true), Mode::Normal);
  frame.select(AURORA_SKY_NORMAL);
  frame.recordColor();
  EXPECT_EQ(frame.mode, Mode::Normal);
}

class D3D9Decode : public ::testing::Test {
protected:
  GXState state{};
  d3d9::Draw draw;
  GXTexMapID map = GX_TEXMAP_NULL;

  void set(GXAttr attr, GXAttrType mode, GXCompCnt count, GXCompType type, u8 frac = 0) {
    state.vtxDesc[attr] = mode;
    state.vtxFmts[GX_VTXFMT2].attrs[attr] = {count, type, frac};
  }

  void SetUp() override {
    set(GX_VA_POS, GX_DIRECT, GX_POS_XY, GX_U8);
    state.pnMtx[0].pos = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    state.pnMtx[0].nrm = state.pnMtx[0].pos;
  }

  bool decode(const std::vector<u8>& vertices, u16 count = 3, GXPrimitive prim = GX_TRIANGLES,
              std::span<const u8> indices = {}) {
    return decode_d3d9_draw(draw, map, state, prim, GX_VTXFMT2, count, vertices, indices);
  }
};

TEST_F(GXFifoTest, Fog_FinalRegistersSurviveDecodeAndViewportAdjustment) {
  GXFogAdjTable table{{260, 260, 270, 280, 290, 300, 310, 320, 330, 340}};
  GXSetFog(GX_FOG_PERSP_LIN, -3000.f, 60000.f, 10.f, 160000.f, {182, 120, 88, 255});
  GXSetFogRangeAdj(GX_TRUE, 320, &table);
  decode_fifo(capture_fifo());
  auto& state = gxState();
  state.projType = GX_PERSPECTIVE;
  state.proj.m2 = {0, 0, -10.f / 159990.f, -1600000.f / 159990.f};
  state.proj.m3 = {0, 0, -1, 0};
  state.vtxDesc[GX_VA_POS] = GX_DIRECT;
  state.vtxFmts[GX_VTXFMT2].attrs[GX_VA_POS] = {GX_POS_XY, GX_U8, 0};
  state.pnMtx[0].pos = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  state.pnMtx[0].nrm = state.pnMtx[0].pos;
  state.logicalViewport = {0, 0, 640, 480, 0, 1};
  state.renderViewport = {320, 0, 1280, 720, 0, 1};
  d3d9::Draw draw;
  GXTexMapID map{};
  const std::array<u8, 6> triangle{0, 0, 1, 0, 0, 1};
  ASSERT_TRUE(decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 3, triangle));
  d3d9::begin_fog_frame(true);
  d3d9::capture_fog(draw, state, 1920);
  const auto* data = d3d9::fog_data(draw.fogIndex);
  ASSERT_NE(data, nullptr);
  EXPECT_EQ(data->rgb, 0xb67858u);
  EXPECT_EQ(data->type, 2u);
  EXPECT_FLOAT_EQ(data->xScale, 3.f);
  EXPECT_FLOAT_EQ(data->xBias, -1.5f);
  EXPECT_FLOAT_EQ(data->k[2], 280.f / 64.f);
  EXPECT_FLOAT_EQ(data->k[3], 270.f / 64.f);
  EXPECT_LT(data->c, 0.f);
  // Compare against Aurora's original reversed-Z projection, including BP quantization.
  for (double z : {10., 1000., 15000., 60000.}) {
    const double projected = 1. - state.proj.m2[2] + state.proj.m2[3] / z;
    const double expected = state.fog.a / (state.fog.b - projected) - state.fog.c;
    EXPECT_NEAR(data->a * z / (data->bMinusP * z + data->negQ) - data->c, expected, 1e-6);
  }
  d3d9::finish_fog_trace();
}

TEST_F(GXFifoTest, Fog_DaylightPreservesShortRangesAndFullCoverage) {
  auto& state = gxState();
  state.projType = GX_PERSPECTIVE;
  state.proj.m2 = {0, 0, -10.f / 159990.f, -1600000.f / 159990.f};
  state.proj.m3 = {0, 0, -1, 0};
  state.logicalViewport = state.renderViewport = {0, 0, 640, 480, 0, 1};
  d3d9::begin_fog_frame(true);
  AuroraEnvironmentFog profile{500.f, 120500.f, 0xb67858, 0, 320, {}};
  const auto longRange = aurora_d3d9_capture_environment_fog(&profile);
  const auto shared = aurora_d3d9_capture_environment_fog(&profile);
  profile.endZ = 6000.f;
  const auto local = aurora_d3d9_capture_environment_fog(&profile);
  profile.startZ = -3000.f;
  profile.endZ = 120500.f;
  const auto dense = aurora_d3d9_capture_environment_fog(&profile);
  decode_fifo(capture_fifo());
  const auto* fog = d3d9::sdk_fog_data(longRange);
  ASSERT_NE(fog, nullptr);
  ASSERT_NE(d3d9::sdk_fog_data(local), nullptr);
  ASSERT_NE(d3d9::sdk_fog_data(dense), nullptr);
  const auto before = *fog;
  const auto shortFog = *d3d9::sdk_fog_data(local);
  const auto denseFog = *d3d9::sdk_fog_data(dense);
  d3d9::delay_linear_fog(1.f);
  EXPECT_EQ(*fog, before);
  d3d9::delay_linear_fog(0.25f);
  EXPECT_EQ(fog, d3d9::sdk_fog_data(shared));
  EXPECT_EQ(fog->rgb, before.rgb);
  EXPECT_NEAR(fog->a * 30500.f - fog->c, 0.f, 1e-6f);
  EXPECT_NEAR(fog->a * 120500.f - fog->c, 1.f, 1e-6f);
  EXPECT_EQ(*d3d9::sdk_fog_data(local), shortFog);
  EXPECT_EQ(*d3d9::sdk_fog_data(dense), denseFog);
  d3d9::begin_fog_frame(false);
}

TEST_F(GXFifoTest, Fog_SdkTicketsRespectPacketStateAndExplicitEnvironment) {
  auto& state = gxState();
  state.projType = GX_PERSPECTIVE;
  state.proj.m2 = {0, 0, -10.f / 159990.f, -1600000.f / 159990.f};
  state.proj.m3 = {0, 0, -1, 0};
  state.logicalViewport = state.renderViewport = {0, 0, 640, 480, 0, 1};
  d3d9::begin_fog_frame(true);
  GXSetFog(GX_FOG_PERSP_LIN, 3000.f, 6000.f, 10.f, 160000.f, {155, 115, 141, 255});
  const auto first = aurora_d3d9_capture_sdk_fog();
  const auto inherited = aurora_d3d9_capture_sdk_fog();
  GXSetFog(GX_FOG_NONE, 0, 1, 1, 2, {0, 0, 0, 255});
  const auto disabled = aurora_d3d9_capture_sdk_fog();
  AuroraEnvironmentFog profile{-3000.f, 60000.f, 0xb67858, 1, 320, {260,260,270,280,290,300,310,320,330,340}};
  const auto environment = aurora_d3d9_capture_environment_fog(&profile);
  profile.endZ = profile.startZ;
  const auto invalid = aurora_d3d9_capture_environment_fog(&profile);
  const auto stillDisabled = aurora_d3d9_capture_sdk_fog();
  GXSetFog(GX_FOG_PERSP_LIN, 9000.f, 60000.f, 10.f, 160000.f, {158, 120, 160, 255});
  const auto second = aurora_d3d9_capture_sdk_fog();
  EXPECT_EQ(d3d9::sdk_fog_data(first), nullptr);
  decode_fifo(capture_fifo());
  ASSERT_NE(d3d9::sdk_fog_data(first), nullptr);
  EXPECT_EQ(d3d9::sdk_fog_data(first)->rgb, 0x9b738du);
  EXPECT_EQ(d3d9::sdk_fog_data(first), d3d9::sdk_fog_data(inherited));
  EXPECT_EQ(d3d9::sdk_fog_data(disabled), nullptr);
  EXPECT_EQ(d3d9::sdk_fog_data(stillDisabled), nullptr);
  EXPECT_EQ(d3d9::sdk_fog_data(invalid), nullptr);
  EXPECT_EQ(d3d9::sdk_fog_data(0), nullptr);
  const auto* env = d3d9::sdk_fog_data(environment);
  ASSERT_NE(env, nullptr);
  EXPECT_EQ(env->rgb, 0xb67858u);
  EXPECT_FLOAT_EQ(env->xScale, 2.f);
  EXPECT_FLOAT_EQ(env->xBias, -1.f);
  EXPECT_FLOAT_EQ(env->k[2], 280.f / 64.f);
  EXPECT_NEAR(env->a * 28500.f / (env->bMinusP * 28500.f + env->negQ) - env->c, .5f, 1e-6f);
  ASSERT_NE(d3d9::sdk_fog_data(second), nullptr);
  EXPECT_EQ(d3d9::sdk_fog_data(second)->rgb, 0x9e78a0u);
  d3d9::begin_fog_frame(true);
  EXPECT_EQ(d3d9::sdk_fog_data(second), nullptr);
  state.projType = GX_ORTHOGRAPHIC;
  const auto ortho = aurora_d3d9_capture_sdk_fog();
  decode_fifo(capture_fifo());
  EXPECT_EQ(d3d9::sdk_fog_data(ortho), nullptr);
  d3d9::begin_fog_frame(false);
}

TEST_F(D3D9Decode, Fog_SnapshotsAndDeduplicatesOnlyEligibleDrawsWithinFrame) {
  state.projType = GX_PERSPECTIVE;
  state.proj.m2 = {0, 0, -0.01f, -1.f};
  state.proj.m3 = {0, 0, -1, 0};
  state.fog.type = GX_FOG_PERSP_LIN;
  state.fog.a = 0.001f;
  state.fog.b = 1.01f;
  state.fog.color = {1, 0, 0, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  d3d9::begin_fog_frame(true);
  const auto capture = [&] {
    d3d9::capture_fog(draw, state, 640);
    return draw.fogIndex;
  };
  const auto first = capture();
  ASSERT_NE(first, 0u);
  EXPECT_EQ(capture(), first);
  state.fog.color = {0, 1, 0, 1};
  EXPECT_NE(capture(), first);
  ASSERT_NE(d3d9::fog_data(first), nullptr);
  EXPECT_EQ(d3d9::fog_data(first)->rgb, 0xff0000u);
  EXPECT_EQ(d3d9::fog_data(first)->xScale, 0.f);
  state.fog.color = {1, 0, 0, 1};
  EXPECT_EQ(capture(), first);
  draw.sky = true;
  EXPECT_EQ(capture(), 0u);
  draw.sky = false;
  draw.waterLayer = AURORA_WATER_SURFACE;
  EXPECT_EQ(capture(), 0u);
  draw.waterGroup = 1;
  draw.water = d3d9::WaterRole::Shimmer;
  EXPECT_EQ(capture(), 0u);
  draw.waterLayer = AURORA_WATER_MURK;
  EXPECT_EQ(capture(), 0u);
  draw.water = d3d9::WaterRole::Murk;
  EXPECT_EQ(capture(), first);
  draw.waterGroup = 0;
  EXPECT_EQ(capture(), 0u);
  draw.water = d3d9::WaterRole::None;
  draw.waterLayer = AURORA_WATER_NONE;
  draw.perspective = false;
  EXPECT_EQ(capture(), 0u);
  draw.perspective = true;
  state.fog.type = GX_FOG_NONE;
  EXPECT_EQ(capture(), 0u);
  state.fog.type = GX_FOG_PERSP_EXP2;
  state.fog.a = 0.f;
  EXPECT_EQ(capture(), 0u);
  d3d9::finish_fog_trace();
  d3d9::begin_fog_frame(false);
  EXPECT_EQ(d3d9::fog_data(first), nullptr);
  d3d9::finish_fog_trace();
}

TEST_F(D3D9Decode, SkyDomeAndHazeUseRegisterAndIndependentCoverage) {
  const std::vector<u8> triangle{0, 0, 1, 0, 0, 1};
  auto sky = [&](const std::vector<u8>& source) {
    return decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 3, source, {}, d3d9::BlendPalette::Disabled, true);
  };
  state.numTevStages = 1;
  state.colorRegs[1] = {1, 0.5f, 0.25f, 0.5f};
  auto& stage = state.tevStages[0];
  stage.colorPass = {GX_CC_C0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_A0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO};
  ASSERT_TRUE(sky(triangle));
  EXPECT_TRUE(draw.sky);
  EXPECT_EQ(draw.vertices[0].color, 0x80ff8040u);
  EXPECT_EQ(map, GX_TEXMAP_NULL);
  ASSERT_TRUE(decode(triangle));
  EXPECT_FALSE(draw.sky);
  EXPECT_FALSE(draw.rasterAlphaOnly);

  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  const std::vector<u8> haze{0, 0, 0, 0, 0, 64, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 255};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_A0, GX_CA_RASA, GX_CA_ZERO};
  ASSERT_TRUE(sky(haze));
  EXPECT_EQ(draw.vertices[0].color, 0x20ff8040u);
  EXPECT_EQ(draw.vertices[1].color, 0x00ff8040u);
  EXPECT_EQ(draw.vertices[2].color, 0x80ff8040u);
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_C0, GX_CC_ZERO};
  ASSERT_TRUE(sky(haze));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->high, 0xff8040u);
  EXPECT_TRUE(draw.rasterAlphaOnly);
  EXPECT_EQ(draw.vertices[0].color >> 24, 32u);
}

TEST_F(D3D9Decode, SkyCloudsKeepBothScrollsAndPalette) {
  const std::vector<u8> triangle{0, 0, 1, 0, 0, 1};
  auto sky = [&] {
    return decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 3, triangle, {}, d3d9::BlendPalette::Disabled, true);
  };
  state.numTevStages = 3;
  auto& a = state.tevStages[0];
  auto& b = state.tevStages[1];
  auto& mix = state.tevStages[2];
  a.texMapId = GX_TEXMAP0;
  a.texCoordId = GX_TEXCOORD0;
  b.texMapId = GX_TEXMAP1;
  b.texCoordId = GX_TEXCOORD1;
  a.colorPass = {GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO};
  b.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO};
  mix.colorPass = {GX_CC_C0, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO};
  mix.kcSel = GX_TEV_KCSEL_K0;
  a.alphaPass = {GX_CA_ZERO, GX_CA_A1, GX_CA_TEXA, GX_CA_ZERO};
  b.alphaPass = {GX_CA_ZERO, GX_CA_A1, GX_CA_TEXA, GX_CA_APREV};
  mix.alphaPass = {GX_CA_ZERO, GX_CA_A0, GX_CA_APREV, GX_CA_ZERO};
  state.colorRegs[1] = {1, 0, 0.5f, 0.25f};
  state.colorRegs[2] = {0, 0, 0, 0.5f};
  state.kcolors[0] = {0, 1, 0, 1};
  state.tcgs[0] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTTEXMTX0};
  state.tcgs[1] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTTEXMTX1};
  state.ptTexMtxs[0] = {{1, 0, 0, 0.25f}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  state.ptTexMtxs[1] = {{1, 0, 0, 0}, {0, 1, 0, 0.5f}, {0, 0, 1, 0}};
  ASSERT_TRUE(sky());
  ASSERT_TRUE(draw.secondary && draw.secondary->cloud);
  EXPECT_EQ(map, GX_TEXMAP0);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP1);
  EXPECT_NE(draw.base.uvTransform, draw.secondary->stage.uvTransform);
  EXPECT_EQ(draw.secondary->cloud->shadow, 0xff0080u);
  EXPECT_EQ(draw.secondary->cloud->lit, 0x4000ff00u);
  EXPECT_EQ(draw.secondary->cloud->weight, 128);
  a.alphaPass = {GX_CA_TEXA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO};
  b.alphaPass = {GX_CA_TEXA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
  ASSERT_TRUE(sky());
  ASSERT_TRUE(draw.secondary && draw.secondary->cloud);
  EXPECT_EQ(draw.secondary->cloud->weight, 255);
  ASSERT_TRUE(decode(triangle));
  EXPECT_FALSE(draw.secondary);
  mix.colorOp.scale = GX_CS_SCALE_2;
  ASSERT_TRUE(sky());
  EXPECT_FALSE(draw.secondary);
}

TEST_F(D3D9Decode, SkyDiscUsesBothAlphaMasksAndLiveRegister) {
  const std::vector<u8> triangle{0, 0, 1, 0, 0, 1};
  auto sky = [&] {
    return decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 3, triangle, {}, d3d9::BlendPalette::Disabled, true);
  };
  state.numTevStages = 3;
  for (u32 i = 0; i < 3; ++i) {
    state.tevStages[i].texMapId = static_cast<GXTexMapID>(i);
    state.tevStages[i].texCoordId = static_cast<GXTexCoordID>(i);
    state.tcgs[i] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTIDENTITY};
  }
  state.tevStages[0].colorPass = {GX_CC_TEXC, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0};
  state.tevStages[1].colorPass = state.tevStages[2].colorPass = {GX_CC_CPREV, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO};
  state.tevStages[1].alphaPass = {GX_CA_ZERO, GX_CA_A0, GX_CA_TEXA, GX_CA_ZERO};
  state.tevStages[2].alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO};
  state.colorRegs[1] = {0, 0, 0, 0.5f};
  ASSERT_TRUE(sky());
  ASSERT_TRUE(draw.secondary && draw.secondary->coverageMasks && draw.secondary->shade);
  EXPECT_EQ(map, GX_TEXMAP0);
  EXPECT_EQ(draw.secondary->shade->map, GX_TEXMAP1);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP2);
  EXPECT_EQ(draw.textureAlphaFactor, 128);
  state.tcgs[1].src = GX_TG_TEX1;
  ASSERT_TRUE(sky());
  EXPECT_FALSE(draw.secondary);
}

TEST_F(D3D9Decode, DirectBigEndianAndRigidTransform) {
  state.currentPnMtx = 3;
  state.pnMtx[3].pos = {{1, 0, 0, 31}, {0, 1, 0, 8}, {0, 0, 1, -12}};
  set(GX_VA_POS, GX_DIRECT, GX_POS_XYZ, GX_S16, 1);
  set(GX_VA_NRM, GX_DIRECT, GX_NRM_XYZ, GX_S8, 6);
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_F32);
  const std::vector<u8> vertex{0xff, 0xfd, 0, 4, 0, 2, 0, 0xc0, 0, 1, 2, 3, 4, 0x3f, 0, 0, 0, 0xbf, 0x80, 0, 0};
  std::vector<u8> bytes;
  for (int i = 0; i < 3; ++i) {
    bytes.insert(bytes.end(), vertex.begin(), vertex.end());
  }
  ASSERT_TRUE(decode(bytes));
  EXPECT_EQ(map, GX_TEXMAP_NULL);
  EXPECT_EQ(draw.indices, (std::vector<u16>{0, 1, 2}));
  ASSERT_EQ(draw.vertices.size(), 3);
  const auto v = draw.vertices[1];
  EXPECT_EQ(v.x, -1.5f);
  EXPECT_EQ(v.y, 2.f);
  EXPECT_EQ(v.z, 1.f);
  EXPECT_EQ(v.ny, -1.f);
  EXPECT_EQ(v.color, 0x04010203u);
  EXPECT_EQ(v.u, 0.5f);
  EXPECT_EQ(v.v, -1.f);
  EXPECT_EQ(draw.modelView[3], 31.f);
  EXPECT_EQ(draw.modelView[11], -12.f);
  state.pnMtx[3].pos.m0[3] = 99.f;
  ASSERT_TRUE(decode(bytes));
  EXPECT_EQ(draw.vertices[1].x, v.x);
  EXPECT_EQ(draw.modelView[3], 99.f);
}

TEST_F(D3D9Decode, IndexedMixedEndianOwnsUnalignedDataAndChecksBounds) {
  set(GX_VA_POS, GX_INDEX16, GX_POS_XY, GX_S16, 2);
  set(GX_VA_CLR0, GX_INDEX8, GX_CLR_RGBA, GX_RGBA4);
  set(GX_VA_TEX0, GX_INDEX8, GX_TEX_S, GX_U16, 8);
  u8 positions[]{0, 0, 0, 0, 0xaa, 0xf8, 0xff, 4, 0};
  u8 colors[]{0xfe, 0xdc};
  u8 coords[]{1, 0x80};
  state.arrays[GX_VA_POS] = {positions, sizeof(positions), 5, true};
  state.arrays[GX_VA_CLR0] = {colors, sizeof(colors), 2, false};
  state.arrays[GX_VA_TEX0] = {coords, sizeof(coords), 2, false};
  const std::vector<u8> bytes{0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0};
  u16 native[]{2, 1, 0};
  u8 storage[1 + sizeof(native)]{};
  std::memcpy(storage + 1, native, sizeof(native));
  const std::span<const u8> indices{storage + 1, sizeof(native)};
  ASSERT_TRUE(decode(bytes, 3, GX_TRIANGLES, indices));
  positions[5] = 0;
  positions[6] = 0;
  EXPECT_EQ(draw.indices, (std::vector<u16>{2, 1, 0}));
  EXPECT_EQ(draw.vertices[0].x, -2.f);
  EXPECT_EQ(draw.vertices[0].y, 1.f);
  EXPECT_EQ(draw.vertices[0].color, 0xccffeedd);
  EXPECT_EQ(draw.vertices[2].u, 1.5f);
  EXPECT_EQ(draw.vertices[2].v, 0.f);
  ASSERT_TRUE(decode(bytes));
  EXPECT_EQ(draw.vertices[0].x, 0.f);
  EXPECT_FALSE(decode(bytes, 3, GX_TRIANGLES, indices.first(5)));
  native[1] = 3;
  std::memcpy(storage + 1, native, sizeof(native));
  EXPECT_FALSE(decode(bytes, 3, GX_TRIANGLES, indices));
  --state.arrays[GX_VA_POS].size;
  EXPECT_FALSE(decode(bytes));
  state.arrays[GX_VA_POS].data = nullptr;
  EXPECT_FALSE(decode(bytes));
}

TEST_F(D3D9Decode, TrianglesMatchDisplayListExpansion) {
  const std::vector<u8> quad{0, 0, 1, 0, 1, 1, 0, 1};
  ASSERT_TRUE(decode(quad, 4, GX_QUADS));
  EXPECT_EQ(draw.indices, (std::vector<u16>{0, 1, 2, 2, 3, 0}));
  ASSERT_TRUE(decode(quad, 4, GX_TRIANGLESTRIP));
  EXPECT_EQ(draw.indices, (std::vector<u16>{0, 1, 2, 2, 1, 3}));
  ASSERT_TRUE(decode(quad, 4, GX_TRIANGLEFAN));
  EXPECT_EQ(draw.indices, (std::vector<u16>{0, 1, 2, 0, 2, 3}));
  EXPECT_FALSE(decode(quad, 4, GX_LINES));
  EXPECT_FALSE(decode(quad, 4, GX_TRIANGLES));
  EXPECT_FALSE(decode(quad, 3, GX_TRIANGLES));
  EXPECT_FALSE(decode({0, 0, 1, 0, 1}));
  ASSERT_TRUE(decode(std::vector<u8>(65535 * 2), 65535, GX_TRIANGLESTRIP));
  EXPECT_EQ(draw.indices.size(), 65533u * 3);
  EXPECT_EQ(draw.indices.back(), 65534);
}

TEST_F(D3D9Decode, MixedSelectorsUsePerVertexEyeSpace) {
  state.vtxDesc[GX_VA_PNMTXIDX] = GX_DIRECT;
  state.pnMtx[2].pos = {{1, 0, 0, 12}, {0, 1, 0, 5}, {0, 0, 1, -4}};
  state.pnMtx[2].nrm = {{0, -1, 0, 0}, {1, 0, 0, 0}, {0, 0, 1, 0}};
  const std::vector<u8> rigid{6, 1, 2, 6, 2, 3, 6, 0, 0};
  ASSERT_TRUE(decode(rigid));
  EXPECT_EQ(draw.modelView[3], 12.f);
  EXPECT_EQ(draw.vertices[0].x, 1.f);
  auto mixed = rigid;
  mixed[3] = 0;
  ASSERT_TRUE(decode(mixed));
  EXPECT_EQ(draw.modelView, d3d9::Identity);
  EXPECT_EQ(draw.vertices[0].x, 13.f);
  EXPECT_EQ(draw.vertices[0].z, -4.f);
  EXPECT_EQ(draw.vertices[0].ny, 1.f);
  EXPECT_EQ(draw.vertices[1].x, 2.f);
  mixed[6] = 30;
  EXPECT_FALSE(decode(mixed));
}

TEST_F(D3D9Decode, IndexedPaletteKeepsPositionsAcrossPoseAndSlotChanges) {
  state.projType = GX_PERSPECTIVE;
  state.vtxDesc[GX_VA_PNMTXIDX] = GX_DIRECT;
  state.pnMtx[9] = state.pnMtx[0];
  std::vector<u8> source{27, 1, 2, 0, 2, 3, 27, 0, 0};
  auto run = [&] { return decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 3, source, {}, d3d9::BlendPalette::Split8); };
  ASSERT_TRUE(run());
  ASSERT_TRUE(draw.palette);
  EXPECT_EQ(draw.palette->count, 2u);
  EXPECT_TRUE(draw.palette->batches.empty());
  const auto before = draw.palette->vertices;
  ASSERT_EQ(before.size(), 3u);
  EXPECT_EQ(before[0].indices[0], 0);
  EXPECT_EQ(before[1].indices[0], 1);
  EXPECT_EQ(before[1].indices[1], 1);
  EXPECT_EQ(before[1].weight, 1.f);
  source[0] = source[6] = 12;
  state.pnMtx[4].pos = {{1, 0, 0, 12}, {0, 1, 0, 5}, {0, 0, 1, -4}};
  ASSERT_TRUE(run());
  ASSERT_TRUE(draw.palette);
  EXPECT_EQ(draw.palette->modelView[0][3], 12.f);
  EXPECT_EQ(draw.palette->modelView[0][15], 1.f);
  ASSERT_EQ(draw.vertex_count(), before.size());
  EXPECT_EQ(std::memcmp(before.data(), draw.palette->vertices.data(), before.size() * sizeof(before[0])), 0);
  state.projType = GX_ORTHOGRAPHIC;
  ASSERT_TRUE(run());
  EXPECT_FALSE(draw.palette);
  EXPECT_EQ(draw.vertices.front().x, 13.f);
  source[0] = 30;
  EXPECT_FALSE(run());
}

TEST_F(D3D9Decode, FullPaletteRetainsNineAndTenSlotsWithoutSplitting) {
  using enum d3d9::BlendPalette;
  EXPECT_EQ(d3d9::blend_palette_for_index(6), Disabled);
  EXPECT_EQ(d3d9::blend_palette_for_index(7), Split8);
  EXPECT_EQ(d3d9::blend_palette_for_index(8), Split8);
  EXPECT_EQ(d3d9::blend_palette_for_index(9), Full10);
  state.projType = GX_PERSPECTIVE;
  state.vtxDesc[GX_VA_PNMTXIDX] = GX_DIRECT;
  for (u8 slots = 9; slots <= 10; ++slots) {
    std::vector<u8> source;
    for (u8 i = 0; i < slots; ++i) {
      source.insert(source.end(), {u8(3 * i), i, 0});
      state.pnMtx[i].pos = {{1, 0, 0, float(i)}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    }
    ASSERT_TRUE(decode_d3d9_draw(draw, map, state, GX_TRIANGLESTRIP, GX_VTXFMT2, slots, source, {}, Full10));
    ASSERT_TRUE(draw.palette);
    EXPECT_EQ(draw.palette->count, slots);
    EXPECT_TRUE(draw.palette->batches.empty());
    ASSERT_EQ(draw.palette->vertices.size(), slots);
    for (u8 i = 0; i < slots; ++i) {
      EXPECT_EQ(draw.palette->vertices[i].indices[0], i);
      EXPECT_EQ(draw.palette->modelView[i][3], float(i));
    }
  }
}

TEST_F(D3D9Decode, TenSlotsSplitOnTriangleBoundariesWithLocalIndices) {
  state.projType = GX_PERSPECTIVE;
  state.vtxDesc[GX_VA_PNMTXIDX] = GX_DIRECT;
  std::vector<u8> source;
  for (u8 i = 0; i < 10; ++i) {
    source.insert(source.end(), {u8(3 * i), i, 0});
    state.pnMtx[i].pos = {{1, 0, 0, float(i)}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  }
  const std::vector<u16> indices{0,1,2, 3,4,5, 6,7,0, 7,8,9, 9,7,0};
  const std::span<const u8> bytes{reinterpret_cast<const u8*>(indices.data()), indices.size() * sizeof(u16)};
  ASSERT_TRUE(decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 10, source, bytes, d3d9::BlendPalette::Split8));
  ASSERT_TRUE(draw.palette);
  const auto& p = *draw.palette;
  ASSERT_EQ(p.batches.size(), 2u);
  EXPECT_EQ(p.batches[0].vertexCount, 8u);
  EXPECT_EQ(p.batches[1].vertexCount, 4u);
  unsigned visited = 0;
  for (const auto& batch : p.batches) {
    ASSERT_LE(batch.count, 8u);
    ASSERT_EQ(batch.firstIndex, visited);
    ASSERT_EQ(batch.indexCount % 3, 0u);
    for (unsigned i = 0; i < batch.indexCount; ++i, ++visited) {
      ASSERT_LT(draw.indices[visited], batch.vertexCount);
      const auto& v = p.vertices.at(batch.firstVertex + draw.indices[visited]);
      ASSERT_LT(v.indices[0], batch.count);
      EXPECT_EQ(v.x, float(indices[visited]));
      EXPECT_EQ(p.modelView[batch.slots[v.indices[0]]][3], v.x);
    }
  }
  EXPECT_EQ(visited, indices.size());
}

TEST_F(D3D9Decode, SelectedMapTexgenAndPostMatrixStaySeparate) {
  set(GX_VA_TEX1, GX_DIRECT, GX_TEX_ST, GX_U8, 2);
  state.numTevStages = 2;
  state.tevStages[0].texMapId = GX_TEXMAP0;
  state.tevStages[0].texCoordId = GX_TEXCOORD0;
  auto& stage = state.tevStages[1];
  stage.texCoordId = GX_TEXCOORD3;
  stage.texMapId = GX_TEXMAP5;
  stage.colorPass.d = GX_CC_TEXC;
  state.tcgs[3] = {GX_TG_MTX3x4, GX_TG_TEX1, GX_TEXMTX2, GX_PTTEXMTX1};
  state.texMtxs[2] = {{2, 0, 3, 1}, {0, 3, 0, -1}, {0, 1, 0, 2}};
  state.ptTexMtxs[1] = {{1, 0, 0, 5}, {0, 2, 0, 0}, {0, 0, 1, 0}};
  ASSERT_TRUE(decode({0, 0, 2, 4, 1, 0, 4, 0, 0, 1, 0, 0}));
  EXPECT_EQ(map, GX_TEXMAP5);
  EXPECT_EQ(draw.vertices[0].u, 0.5f);
  EXPECT_EQ(draw.vertices[0].v, 1.f);
  EXPECT_TRUE(draw.base.projectedUV);
  EXPECT_EQ(draw.base.uvTransform, (d3d9::Matrix{2, 0, 9, 0, 0, 6, -2, 0, 0, 1, 2, 0, 0, 0, 0, 1}));
}

TEST_F(D3D9Decode, PerVertexTexgenReadsIndependentNbtIndices) {
  state.vtxDesc[GX_VA_TEX0MTXIDX] = GX_DIRECT;
  set(GX_VA_NRM, GX_INDEX8, GX_NRM_NBT3, GX_S8, 6);
  const s8 nbt[]{0, 0, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, -64, 0};
  state.arrays[GX_VA_NRM] = {nbt, sizeof(nbt), 9, true};
  state.tcgs[0] = {GX_TG_MTX2x4, GX_TG_TANGENT, GX_IDENTITY};
  state.texMtxs[0] = {{2, 0, 0, 5}, {0, -1, 0, 0}, {0, 0, 0, 0}};
  const std::vector<u8> bytes{30, 1, 1, 0, 0, 1, 60, 1, 0, 0, 0, 1, 60, 0, 1, 0, 0, 1};
  ASSERT_TRUE(decode(bytes));
  EXPECT_EQ(draw.vertices[0].nz, 1.f);
  EXPECT_EQ(draw.vertices[0].u, 6.f);
  EXPECT_EQ(draw.vertices[0].v, 1.f);
  EXPECT_EQ(draw.vertices[1].u, 0.5f);
  EXPECT_EQ(draw.vertices[1].v, -1.f);
  --state.arrays[GX_VA_NRM].size;
  EXPECT_FALSE(decode(bytes));
}

TEST_F(D3D9Decode, UiIntensityDoesNotPunchHolesInOpaqueOrFadingPanes) {
  state.projType = GX_ORTHOGRAPHIC;
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  const std::vector<u8> data{0, 0, 255, 255, 255, 128, 1, 0, 255, 255, 255, 255, 0, 1, 255, 255, 255, 0};
  state.numTevStages = 1;
  auto& a = state.tevStages[0];
  a.texMapId = GX_TEXMAP0;
  a.texCoordId = GX_TEXCOORD0;
  a.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO};
  a.alphaPass = {GX_CA_RASA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO};
  ASSERT_TRUE(decode(data));
  EXPECT_TRUE(draw.rasterAlphaOnly);
  EXPECT_EQ(draw.vertices[0].color >> 24, 128u);

  state.numTevStages = 2;
  state.colorRegs[GX_TEVREG1] = {1, 1, 1, 0.5f};
  a.colorPass = {GX_CC_C0, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO};
  a.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A1};
  auto& b = state.tevStages[1];
  b.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_CPREV, GX_CC_ZERO};
  b.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_APREV, GX_CA_ZERO};
  ASSERT_TRUE(decode(data));
  EXPECT_TRUE(draw.rasterAlphaOnly);
  EXPECT_EQ(draw.vertices[0].color >> 24, 64u);
  EXPECT_EQ(draw.vertices[1].color >> 24, 128u);
  EXPECT_EQ(draw.vertices[2].color >> 24, 0u);
  state.projType = GX_PERSPECTIVE;
  ASSERT_TRUE(decode(data));
  EXPECT_FALSE(draw.rasterAlphaOnly);
  state.projType = GX_ORTHOGRAPHIC;
  a.alphaPass = {GX_CA_A0, GX_CA_A1, GX_CA_TEXA, GX_CA_ZERO};
  ASSERT_TRUE(decode(data));
  EXPECT_FALSE(draw.rasterAlphaOnly);
}

TEST_F(D3D9Decode, UiCursorKeepsShadowTintAndIndependentCornerMask) {
  state.projType = GX_ORTHOGRAPHIC;
  state.numTevStages = 1;
  auto& a = state.tevStages[0];
  a.texMapId = GX_TEXMAP0;
  a.texCoordId = GX_TEXCOORD0;
  a.colorPass = {GX_CC_C0, GX_CC_C0, GX_CC_C0, GX_CC_ZERO};
  a.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::Constant);
  EXPECT_EQ(draw.tint->high, 0u);

  state.numTevStages = 2;
  state.colorRegs[GX_TEVREG0] = {1, 238.f / 255, 64.f / 255, 0};
  a.colorPass = {GX_CC_C0, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO};
  a.alphaPass = {GX_CA_A0, GX_CA_TEXA, GX_CA_TEXA, GX_CA_ZERO};
  auto& b = state.tevStages[1];
  b.texMapId = GX_TEXMAP1;
  b.texCoordId = GX_TEXCOORD1;
  b.tevSwapTex = GX_TEV_SWAP1;
  b.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_C0, GX_CC_ZERO};
  b.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.secondary && draw.secondary->uiMask);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP1);
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->high, 0xffee40u);
  state.tevSwapTable[1].alpha = GX_CH_RED;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.secondary);
}

TEST_F(D3D9Decode, UiGlowBlendsTwoLayersBeforeTintAndMask) {
  state.projType = GX_ORTHOGRAPHIC;
  state.numTevStages = 4;
  state.colorRegs[GX_TEVREG0] = {1, 1, 1, 146.f / 255};
  state.colorRegs[GX_TEVREG1] = {1, 1, 1, 200.f / 255};
  state.kcolors[0] = {1, 221.f / 255, 175.f / 255, 1};
  state.tcgs[1].src = state.tcgs[3].src = GX_TG_TEX0;
  auto& a = state.tevStages[0];
  a.texMapId = GX_TEXMAP1;
  a.texCoordId = GX_TEXCOORD1;
  a.colorPass.d = GX_CC_TEXC;
  auto& b = state.tevStages[1];
  b.texMapId = GX_TEXMAP3;
  b.texCoordId = GX_TEXCOORD3;
  b.colorPass = {GX_CC_CPREV, GX_CC_TEXC, GX_CC_A0, GX_CC_ZERO};
  auto& mask = state.tevStages[2];
  mask.texMapId = GX_TEXMAP0;
  mask.texCoordId = GX_TEXCOORD0;
  mask.indTexMtxId = GX_ITM_0;
  mask.colorPass = {GX_CC_CPREV, GX_CC_TEXC, GX_CC_A1, GX_CC_ZERO};
  mask.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  auto& tint = state.tevStages[3];
  tint.kcSel = GX_TEV_KCSEL_K0;
  tint.colorPass = {GX_CC_ZERO, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO};
  tint.alphaPass.d = GX_CA_APREV;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.secondary && draw.secondary->uiGlow && draw.secondary->shade);
  EXPECT_EQ(map, GX_TEXMAP1);
  EXPECT_EQ(draw.secondary->shade->map, GX_TEXMAP3);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP0);
  EXPECT_EQ(draw.secondary->uiGlow->firstWeight, 146);
  EXPECT_EQ(draw.secondary->uiGlow->secondWeight, 200);
  EXPECT_EQ(draw.secondary->uiGlow->tint, 0xffddafu);
  state.tcgs[3].src = GX_TG_TEX1;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.secondary);
}

TEST_F(D3D9Decode, UnblendedOrthoTrimWritesZeroWithoutVertexColors) {
  state.projType = GX_ORTHOGRAPHIC;
  state.blendMode = GX_BM_NONE;
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.colorPass = {GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO};
  const std::vector<u8> quad{0, 0, 8, 0, 8, 2, 0, 2};
  ASSERT_TRUE(decode(quad, 4, GX_QUADS));
  EXPECT_EQ(map, GX_TEXMAP_NULL);
  EXPECT_FALSE(draw.tint);
  for (const auto& vertex : draw.vertices) EXPECT_EQ(vertex.color, 0u);

  // A biased fill or a register-driven overlay must not match the trim.
  stage.colorOp.bias = GX_TB_ADDHALF;
  ASSERT_TRUE(decode(quad, 4, GX_QUADS));
  EXPECT_NE(draw.vertices.front().color, 0u);
  stage.colorOp.bias = GX_TB_ZERO;
  stage.colorPass.d = GX_CC_C0;
  state.colorRegs[GX_TEVREG0] = {1, 0, 0, 1};
  ASSERT_TRUE(decode(quad, 4, GX_QUADS));
  EXPECT_EQ(draw.vertices.front().color & 0xffffff, 0xff0000u);
}

TEST_F(D3D9Decode, FlatRegisterAndMixedRasterSources) {
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.colorPass.d = GX_CC_C1;
  stage.alphaPass.d = GX_CA_A2;
  state.colorRegs[GX_TEVREG1] = {1, 0, 0.5f, 0};
  state.colorRegs[GX_TEVREG2] = {0, 0, 0, 0.25f};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_EQ(draw.vertices[0].color, 0x40ff0080u);
  state.numChans = 2;
  stage.channelId = GX_COLOR1A1;
  stage.colorPass.d = GX_CC_RASC;
  stage.alphaPass.d = GX_CA_RASA;
  state.colorChannelConfig[GX_COLOR1].matSrc = GX_SRC_VTX;
  state.colorChannelState[GX_ALPHA1].matColor = {0, 0, 0, 1};
  set(GX_VA_CLR1, GX_DIRECT, GX_CLR_RGB, GX_RGB565);
  ASSERT_TRUE(decode({0, 0, 0xf8, 0, 1, 0, 7, 0xe0, 0, 1, 0, 0x1f}));
  EXPECT_EQ(draw.vertices[0].color, 0xffff0000u);
  EXPECT_EQ(draw.vertices[1].color, 0xff00ff00u);
  EXPECT_EQ(draw.vertices[2].color, 0xff0000ffu);
}

TEST_F(D3D9Decode, TextureAlphaTracksAnimatedRegisterWithoutChangingVertices) {
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.colorPass.d = GX_CC_TEXC;
  stage.alphaPass = {GX_CA_ZERO, GX_CA_A1, GX_CA_TEXA, GX_CA_ZERO};
  for (int alpha : {0, 128, 255, -1, 256}) {
    state.colorRegs[GX_TEVREG1] = {1, 1, 1, float(alpha) / 255.f};
    ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
    EXPECT_EQ(draw.textureAlphaFactor, static_cast<u8>(alpha));
    EXPECT_EQ(draw.vertices.front().color, 0xffffffffu);
  }
  stage.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_KONST, GX_CA_ZERO};
  stage.kaSel = GX_TEV_KASEL_K2_G;
  state.kcolors[2] = {0, 0.5f, 0, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_EQ(draw.textureAlphaFactor, 128);
  stage.alphaOp.scale = GX_CS_SCALE_2;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.textureAlphaFactor);
  stage.alphaOp.scale = GX_CS_SCALE_1;
  state.tevSwapTable[GX_TEV_SWAP0].alpha = GX_CH_RED;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.textureAlphaFactor);
}

TEST_F(D3D9Decode, GrassShineDoesNotMaskStandingCutOrScaledBlades) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = state.depthUpdate = true;
  state.blendMode = GX_BM_NONE;
  state.alphaCompare = {GX_GEQUAL, 128, GX_AOP_AND, GX_LEQUAL, 255};
  state.numChans = 1;
  state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_VTX;
  state.numTevStages = 2;
  auto& base = state.tevStages[0];
  auto& shine = state.tevStages[1];
  base.texMapId = shine.texMapId = GX_TEXMAP0;
  base.texCoordId = shine.texCoordId = GX_TEXCOORD0;
  base.channelId = shine.channelId = GX_COLOR0A0;
  base.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO};
  base.alphaPass = {GX_CA_ZERO, GX_CA_A1, GX_CA_RASA, GX_CA_RASA};
  base.alphaOp.bias = GX_TB_SUBHALF;
  shine.colorPass = {GX_CC_ZERO, GX_CC_APREV, GX_CC_C1, GX_CC_CPREV};
  shine.colorOp.scale = GX_CS_SCALE_4;
  shine.alphaPass.d = GX_CA_TEXA;
  shine.alphaOp.outReg = GX_TEVREG2;

  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  for (u8 alpha : {128, 121, 115}) {
    state.colorRegs[GX_TEVREG1] = {1, 1, 1, alpha == 128 ? 82.f / 255 : 0.f};
    ASSERT_TRUE(decode({0, 0, 1, 2, 3, 0, 1, 0, 1, 2, 3, alpha, 0, 1, 1, 2, 3, 0}));
    EXPECT_TRUE(draw.textureAlphaOnly);
    EXPECT_FALSE(draw.textureAlphaFactor);
    EXPECT_EQ(draw.alphaFunc, GX_GEQUAL);
    EXPECT_EQ(draw.alphaRef, 128u);
    EXPECT_EQ(draw.vertices[0].color >> 24, 0u);
    EXPECT_EQ(draw.vertices[1].color >> 24, alpha);
  }

  // The immediate path uses indexed strips and writes a signed A2 before
  // each blade. The final stage overwrites A2 instead of reading it.
  const u8 pos[]{0, 0, 0, 1, 1, 0, 1, 1};
  const u8 clr[]{255, 255, 255, 0, 255, 255, 255, 128, 255, 255, 255, 115};
  set(GX_VA_POS, GX_INDEX8, GX_POS_XY, GX_U8);
  set(GX_VA_CLR0, GX_INDEX8, GX_CLR_RGBA, GX_RGBA8);
  state.arrays[GX_VA_POS] = {pos, sizeof(pos), 2, false};
  state.arrays[GX_VA_CLR0] = {clr, sizeof(clr), 4, false};
  for (int frame = -40; frame <= -2; ++frame) {
    const float height = frame == -2 ? 1.f : -frame / 40.f;
    state.pnMtx[0].pos.m1[1] = height;
    state.colorRegs[GX_TEVREG2] = {0, 0, 0, float(-256 - frame * 256 / 40) / 255};
    const u8 tip = frame == -2 ? 2 : 1;
    ASSERT_TRUE(decode({0, 0, 1, tip, 2, 0, 3, tip}, 4, GX_TRIANGLESTRIP));
    EXPECT_TRUE(draw.textureAlphaOnly);
    EXPECT_EQ(draw.modelView[5], height);
    EXPECT_EQ(draw.indices.size(), 6u);
    EXPECT_EQ(draw.vertices[1].color >> 24, clr[4 * tip + 3]);
  }
}

TEST_F(D3D9Decode, FinalAlphaMustCopyTheSameUnmodifiedTextureSample) {
  state.numTevStages = 3;
  auto& base = state.tevStages[0];
  auto& last = state.tevStages[2];
  base.texMapId = last.texMapId = GX_TEXMAP1;
  base.texCoordId = last.texCoordId = GX_TEXCOORD1;
  base.colorPass.d = GX_CC_TEXC;
  base.alphaPass.d = GX_CA_RASA;
  last.alphaPass.a = GX_CA_TEXA;
  const auto check = [&](bool expected) {
    ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
    EXPECT_EQ(draw.textureAlphaOnly, expected);
  };
  check(true);
  const auto reject = [&](auto& field, auto value) {
    const auto saved = field;
    field = value;
    check(false);
    field = saved;
  };
  reject(last.texMapId, GX_TEXMAP0);
  reject(last.texCoordId, GX_TEXCOORD0);
  reject(last.indTexMtxId, GX_ITM_0);
  reject(state.tevSwapTable[0].alpha, GX_CH_RED);
  reject(last.alphaOp.op, GX_TEV_SUB);
  reject(last.alphaOp.bias, GX_TB_ADDHALF);
  reject(last.alphaOp.scale, GX_CS_SCALE_2);
  reject(last.alphaPass.d, GX_CA_A2);
  last.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO};
  check(false);
}

TEST_F(D3D9Decode, TwilightSquaresKeepBlackFactorAndIndependentVertexAlpha) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = true;
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_INVSRCALPHA;
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.channelId = GX_COLOR0A0;
  stage.colorPass = {GX_CC_C1, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  state.colorRegs[GX_TEVREG1] = {0, 0, 0, 1};
  state.numChans = 1;
  state.colorChannelConfig[GX_COLOR0].matSrc = GX_SRC_VTX;
  state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_VTX;
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  const std::vector<u8> vertices{0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 128, 0, 1, 0, 0, 0, 255};
  ASSERT_TRUE(decode(vertices));
  EXPECT_EQ(map, GX_TEXMAP0);
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->low, 0u);
  EXPECT_EQ(draw.tint->high, 0u);
  EXPECT_FALSE(draw.textureAlphaFactor);
  EXPECT_FALSE(draw.rasterColorOnly);
  EXPECT_EQ(draw.vertices[0].color >> 24, 0u);
  EXPECT_EQ(draw.vertices[1].color >> 24, 128u);
  EXPECT_EQ(draw.vertices[2].color >> 24, 255u);

  // A different branch of the same batch routine uses coloured vertices.
  stage.colorPass.b = GX_CC_RASC;
  state.colorRegs[GX_TEVREG1] = {0, 0.5f, 0.5f, 1};
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, ParticleRampPreservesBothAnimatedColorsAndThePrimaryAlpha) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = true;
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_ONE;
  state.numChans = 2;
  for (auto channel : {GX_COLOR0, GX_COLOR1, GX_ALPHA0, GX_ALPHA1})
    state.colorChannelConfig[channel].matSrc = GX_SRC_VTX;
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  set(GX_VA_CLR1, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_U8);
  state.numTevStages = 2;
  auto& base = state.tevStages[0];
  auto& env = state.tevStages[1];
  base.texMapId = env.texMapId = GX_TEXMAP0;
  base.texCoordId = env.texCoordId = GX_TEXCOORD0;
  base.channelId = GX_COLOR0A0;
  env.channelId = GX_COLOR1A1;
  base.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_ZERO};
  base.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  env.colorPass = {GX_CC_RASC, GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV};
  env.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
  const std::vector<u8> vertices{
      0, 0, 250, 64, 0, 128, 238, 0, 0, 255, 0, 0,
      1, 0, 233, 73, 0, 64, 178, 0, 0, 255, 1, 0,
      0, 1, 216, 81, 0, 0, 0, 0, 0, 255, 0, 1};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.particle);
  EXPECT_EQ(map, GX_TEXMAP0);
  EXPECT_TRUE(draw.particle->batched);
  EXPECT_FALSE(draw.particle->mask);
  EXPECT_FALSE(draw.particle->indirect);
  EXPECT_TRUE(draw.vertices.empty());
  EXPECT_FALSE(draw.secondary);
  EXPECT_FALSE(draw.tint);
  EXPECT_FALSE(draw.rasterAlphaOnly);
  ASSERT_EQ(draw.vertex_count(), 3);
  EXPECT_EQ(draw.particle->vertices[0].primary, 0x80fa4000u);
  EXPECT_EQ(draw.particle->vertices[0].secondary, 0xffee0000u);
  EXPECT_EQ(draw.particle->vertices[1].secondary, 0xffb20000u);
  EXPECT_EQ(draw.particle->vertices[2].secondary, 0xff000000u);

  state.numIndStages = 1;
  state.indStages[0] = {GX_TEXCOORD1, GX_TEXMAP2, GX_ITS_1, GX_ITS_1};
  state.tcgs[1].src = state.tcgs[2].src = GX_TG_TEX0;
  state.indTexMtxs[0].mtx.m0.x = state.indTexMtxs[0].mtx.m1.y = 0.75f;
  state.indTexMtxs[0].scaleExp = -3;
  base.indTexMtxId = GX_ITM_0;
  base.indTexBiasSel = GX_ITB_STU;
  state.numTevStages = 3;
  auto& mask = state.tevStages[2];
  mask.texMapId = GX_TEXMAP3;
  mask.texCoordId = GX_TEXCOORD2;
  mask.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO};
  mask.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.particle && draw.particle->mask && draw.particle->indirect);
  EXPECT_EQ(draw.particle->indirect->map, GX_TEXMAP2);
  EXPECT_EQ(draw.particle->mask->map, GX_TEXMAP3);
  EXPECT_FLOAT_EQ(draw.particle->scaleS, 0.09375f);
  EXPECT_FLOAT_EQ(draw.particle->scaleT, 0.09375f);
  EXPECT_EQ(draw.particle->vertices[1].u, 1.f);
  auto reject = [&](auto& field, auto invalid) {
    const auto saved = field;
    field = invalid;
    ASSERT_TRUE(decode(vertices));
    EXPECT_FALSE(draw.particle);
    field = saved;
  };
  reject(env.channelId, GX_COLOR0A0);
  reject(env.indTexMtxId, GX_ITM_0);
  reject(state.indTexMtxs[0].mtx.m0.y, 1.f);
  reject(state.tcgs[2].src, GX_TG_TEX1);
  reject(state.colorChannelConfig[GX_COLOR1].lightingEnabled, true);
  reject(state.projType, GX_ORTHOGRAPHIC);
  reject(state.depthUpdate, true);
  reject(mask.alphaPass.c, GX_CA_RASA);
  reject(state.tevSwapTable[0].alpha, GX_CH_RED);
}

TEST_F(D3D9Decode, ParticleRegisterRampKeepsTextureMotionSeparateFromCoverage) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = true;
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_INVSRCALPHA;
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_U8);
  state.numTevStages = 2;
  auto& base = state.tevStages[0];
  base.texMapId = GX_TEXMAP0;
  base.texCoordId = GX_TEXCOORD0;
  base.colorPass = {GX_CC_C1, GX_CC_C0, GX_CC_TEXC, GX_CC_ZERO};
  base.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_A0};
  state.colorRegs[GX_TEVREG0] = {1, 0.5f, 0, 0.25f};
  state.colorRegs[GX_TEVREG1] = {0.5f, 0, 0, 1};
  state.tcgs[0].mtx = GX_TEXMTX0;
  state.texMtxs[0] = {{1, 0, 0, 0.5f}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  auto& mask = state.tevStages[1];
  mask.texMapId = GX_TEXMAP3;
  mask.texCoordId = GX_TEXCOORD1;
  mask.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO};
  mask.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO};
  state.tcgs[1].src = GX_TG_TEX0;
  const std::vector<u8> vertices{0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.particle && draw.particle->mask);
  EXPECT_FALSE(draw.particle->batched);
  EXPECT_FALSE(draw.particle->indirect);
  EXPECT_FALSE(draw.textureAlphaFactor);
  EXPECT_TRUE(draw.rasterAlphaOnly);
  EXPECT_EQ(draw.particle->vertices[1].primary, 0x40ff8000u);
  EXPECT_EQ(draw.particle->vertices[1].secondary, 0xff800000u);
  EXPECT_EQ(draw.particle->vertices[1].u, 1.f);
  EXPECT_FLOAT_EQ(draw.base.uvTransform[2], 0.5f);
  EXPECT_EQ(draw.particle->mask->stage.uvTransform, d3d9::Identity);
}

TEST_F(D3D9Decode, ParticleCoverageMaskPreservesRegisterColorAndTextureAlpha) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = true;
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_ONE;
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.colorPass = {GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_C0};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_A0, GX_CA_ZERO};
  state.colorRegs[GX_TEVREG0] = {1, 0.5f, 0, 0.25f};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::Constant);
  EXPECT_EQ(draw.tint->high, 0xff8000u);
  EXPECT_EQ(draw.textureAlphaFactor, 64);
  EXPECT_FALSE(draw.rasterColorOnly);
  EXPECT_FALSE(draw.rasterAlphaOnly);
  EXPECT_EQ(map, GX_TEXMAP0);

  state.colorRegs[GX_TEVREG0] = {0, 0, 0, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->high, 0u);
  EXPECT_EQ(draw.textureAlphaFactor, 255);

  stage.indTexMtxId = GX_ITM_0;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.tint);
  stage.indTexMtxId = GX_ITM_OFF;
  state.numTevStages = 2;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, ParticleCoverageMaskPreservesBatchedVertexRgbaOnlyForUnlitMask) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = true;
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_INVSRCALPHA;
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.channelId = GX_COLOR0A0;
  stage.colorPass = {GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  state.numChans = 1;
  state.colorChannelConfig[GX_COLOR0].matSrc = GX_SRC_VTX;
  state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_VTX;
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  const std::vector<u8> vertices{0, 0, 0, 0, 0, 64, 1, 0, 24, 12, 6, 128, 0, 1, 255, 0, 0, 255};
  ASSERT_TRUE(decode(vertices));
  EXPECT_EQ(map, GX_TEXMAP0);
  EXPECT_TRUE(draw.rasterColorOnly);
  EXPECT_FALSE(draw.rasterAlphaOnly);
  EXPECT_FALSE(draw.tint);
  EXPECT_FALSE(draw.textureAlphaFactor);
  EXPECT_EQ(draw.vertices[0].color, 0x40000000u);
  EXPECT_EQ(draw.vertices[1].color, 0x80180c06u);

  auto reject = [&](auto& field, auto invalid) {
    const auto saved = field;
    field = invalid;
    ASSERT_TRUE(decode(vertices));
    EXPECT_FALSE(draw.rasterColorOnly);
    field = saved;
  };
  reject(stage.colorPass.d, GX_CC_TEXC);
  reject(stage.alphaPass.c, GX_CA_A0);
  reject(state.colorChannelConfig[GX_COLOR0].lightingEnabled, true);
  reject(state.colorChannelConfig[GX_ALPHA0].matSrc, GX_SRC_REG);
  reject(state.depthUpdate, true);
  reject(state.blendFacDst, GX_BL_ZERO);
  reject(state.tevSwapTable[GX_TEV_SWAP0].alpha, GX_CH_RED);
  reject(state.projType, GX_ORTHOGRAPHIC);
}

TEST_F(D3D9Decode, RegisterRampUnderAdditiveHighlightKeepsMeshAndMask) {
  state.numTevStages = 2;
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.colorPass = {GX_CC_C1, GX_CC_KONST, GX_CC_TEXC, GX_CC_C2};
  first.kcSel = GX_TEV_KCSEL_K1;
  state.colorRegs[GX_TEVREG2] = {-77.f / 255, -113.f / 255, -73.f / 255, 1};
  state.kcolors[1] = {1, 1, 1, 1};
  auto& second = state.tevStages[1];
  second.texMapId = GX_TEXMAP1;
  second.texCoordId = GX_TEXCOORD1;
  second.colorPass = {GX_CC_ZERO, GX_CC_KONST, GX_CC_TEXC, GX_CC_CPREV};
  second.kcSel = GX_TEV_KCSEL_K2;
  state.kcolors[2] = {88.f / 255, 1, 48.f / 255, 0};
  state.tcgs[1] = {GX_TG_MTX2x4, GX_TG_NRM, GX_TEXMTX0, GX_PTTEXMTX1};
  state.texMtxs[0] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  state.ptTexMtxs[1] = {{0.5f, 0, 0, 0.5f}, {0, -0.5f, 0, 0.5f}, {0, 0, 1, 0}};
  set(GX_VA_NRM, GX_DIRECT, GX_NRM_XYZ, GX_S8, 6);
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_U8, 1);
  const std::vector<u8> vertices{0,0, 64,0,0, 1,0,  1,0, 0,64,0, 0,1,  0,1, 0,0,64, 1,1};
  for (bool green : {false, true}) {
    state.colorRegs[GX_TEVREG1] = {0, green ? 1.f : 0.f, green ? 0.f : 1.f, 1};
    state.texMtxs[0].m0[0] = green ? -1.f : 1.f;
    ASSERT_TRUE(decode(vertices));
    EXPECT_EQ(map, GX_TEXMAP0);
    ASSERT_TRUE(draw.tint);
    EXPECT_EQ(draw.tint->low, green ? 0x00ff00u : 0x0000ffu);
    EXPECT_EQ(draw.tint->high, 0xffffffu);
    EXPECT_EQ(draw.tint->diffuseScale, 0);
    EXPECT_EQ(draw.tint->subtract, 0x4d7149u);
    ASSERT_TRUE(draw.secondary);
    EXPECT_EQ(draw.secondary->map, GX_TEXMAP1);
    EXPECT_EQ(draw.secondary->rgb, 0x58ff30u);
    ASSERT_EQ(draw.vertex_count(), 3u);
    EXPECT_TRUE(draw.vertices.empty());
    const auto& v = draw.secondary->vertices;
    EXPECT_EQ(v[0].base.color, 0xffffffffu);
    EXPECT_EQ(v[0].base.u, 0.5f);
    EXPECT_EQ(v[0].base.v, 0.f);
    EXPECT_EQ(v[0].u, green ? 0.f : 1.f);
    EXPECT_EQ(v[0].v, 0.5f);
    EXPECT_EQ(v[1].v, 0.f);
  }
  second.colorPass.d = GX_CC_ZERO;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.tint);
  EXPECT_FALSE(draw.secondary);
  EXPECT_EQ(draw.vertices.size(), 3u);
}

TEST_F(D3D9Decode, OpaqueGroundUsesBothAlbedosAndRawAlphaInsteadOfCloudShadow) {
  // F_SP103 Ordon Village, field soil/grass transition.
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = state.depthUpdate = state.colorUpdate = true;
  state.depthFunc = GX_LEQUAL;
  state.cullMode = GX_CULL_BACK;
  state.blendMode = GX_BM_NONE;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  state.numChans = 1;
  state.colorChannelConfig[GX_COLOR0].matSrc = state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_VTX;
  state.numTevStages = 5;
  auto& base = state.tevStages[0];
  auto& cloud = state.tevStages[1];
  auto& other = state.tevStages[2];
  auto& lit = state.tevStages[3];
  auto& finish = state.tevStages[4];
  base.channelId = other.channelId = lit.channelId = finish.channelId = GX_COLOR0A0;
  base.texMapId = GX_TEXMAP0;
  base.texCoordId = GX_TEXCOORD0;
  base.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASA, GX_CC_ZERO};
  base.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  cloud.texMapId = GX_TEXMAP1;
  cloud.texCoordId = GX_TEXCOORD1;
  cloud.colorOp.outReg = GX_TEVREG2;
  cloud.colorPass = {GX_CC_ZERO, GX_CC_ONE, GX_CC_KONST, GX_CC_TEXC};
  other.texMapId = GX_TEXMAP2;
  other.texCoordId = GX_TEXCOORD2;
  other.colorPass = {GX_CC_TEXC, GX_CC_ZERO, GX_CC_RASA, GX_CC_CPREV};
  other.alphaPass = {GX_CA_ZERO, GX_CA_KONST, GX_CA_APREV, GX_CA_ZERO};
  lit.colorOp.scale = GX_CS_SCALE_4;
  lit.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_CPREV, GX_CC_ZERO};
  finish.colorPass = {GX_CC_KONST, GX_CC_C2, GX_CC_CPREV, GX_CC_C0};
  cloud.alphaPass = lit.alphaPass = finish.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
  state.tcgs[0] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTIDENTITY};
  state.tcgs[2] = {GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY, GX_PTIDENTITY};
  set(GX_VA_NRM, GX_DIRECT, GX_NRM_XYZ, GX_S8, 6);
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_U8, 2);
  set(GX_VA_TEX1, GX_DIRECT, GX_TEX_ST, GX_U8, 2);
  state.pnMtx[0].pos.m0[3] = 31.f;
  const std::vector<u8> vertices{0, 0, 0, 64, 0, 1, 2, 3,   0, 0, 0, 2, 1,
                                 1, 0, 0, 64, 0, 1, 2, 3, 128, 1, 3, 6, 2,
                                 0, 1, 0, 64, 0, 1, 2, 3, 255, 2, 4, 0, 3};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.secondary && draw.secondary->groundBlend);
  // Matching the TEV recipe alone must leave baked wall colours out.
  EXPECT_FALSE(draw.secondary->paintedBase);
  EXPECT_EQ(map, GX_TEXMAP0);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP2);
  EXPECT_TRUE(draw.depthWrite);
  EXPECT_EQ(draw.blendMode, GX_BM_NONE);
  EXPECT_EQ(draw.modelView[3], 31.f);
  EXPECT_EQ(draw.indices, (std::vector<u16>{0, 1, 2}));
  const auto& v = draw.secondary->vertices;
  ASSERT_EQ(v.size(), 3u);
  EXPECT_EQ(v[0].base.color, 0x00010203u);
  EXPECT_EQ(v[1].base.color, 0x80010203u);
  EXPECT_EQ(v[2].base.color, 0xff010203u);
  EXPECT_EQ(v[1].base.x, 1.f);
  EXPECT_EQ(v[1].base.ny, 1.f);
  EXPECT_EQ(v[1].base.u, 0.25f);
  EXPECT_EQ(v[1].base.v, 0.75f);
  EXPECT_EQ(v[1].u, 1.5f);
  EXPECT_EQ(v[1].v, 0.5f);

  apply_ground_color(draw, state, AURORA_TERRAIN_NONE);
  apply_ground_color(draw, state, AURORA_TERRAIN_OVERLAY);
  state.colorChannelConfig[GX_COLOR0].matSrc = GX_SRC_REG;
  apply_ground_color(draw, state, AURORA_TERRAIN_TINT);
  EXPECT_FALSE(draw.secondary->paintedBase);
  state.colorChannelConfig[GX_COLOR0].matSrc = GX_SRC_VTX;
  apply_ground_color(draw, state, AURORA_TERRAIN_PAINTED_BASE);
  EXPECT_TRUE(draw.secondary->paintedBase);
  EXPECT_EQ(v[1].base.color, 0x80010203u);

  // Black has no hue. Keep both blend endpoints, the half weight and the two UVs.
  for (auto role : {AURORA_TERRAIN_SOFT_SHADING, AURORA_TERRAIN_TINT}) {
    ASSERT_TRUE(decode(vertices));
    auto& ground = *draw.secondary;
    ground.vertices[0].base.color = 0;
    ground.vertices[1].base.color = 0x80402080u;
    ground.vertices[2].base.color = 0xffff40a0u;
    apply_ground_color(draw, state, role);
    EXPECT_TRUE(ground.paintedBase);
    const bool rock = role == AURORA_TERRAIN_SOFT_SHADING;
    EXPECT_EQ(ground.vertices[0].base.color, rock ? 0x00999999u : 0x00e6e6e6u);
    EXPECT_EQ(ground.vertices[1].base.color, rock ? 0x805a2db3u : 0x80763becu);
    EXPECT_EQ(ground.vertices[2].base.color, 0xffff40a0u);
    EXPECT_EQ(ground.vertices[1].base.u, 0.25f);
    EXPECT_EQ(ground.vertices[1].u, 1.5f);
    EXPECT_EQ(draw.indices, (std::vector<u16>{0, 1, 2}));
  }

  state.tcgs[2].src = GX_TG_TEX0;
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.secondary && draw.secondary->groundBlend);
  EXPECT_EQ(draw.secondary->vertices[1].u, 0.25f);
  EXPECT_EQ(draw.secondary->vertices[1].v, 0.75f);
  state.tcgs[2].src = GX_TG_TEX1;
  auto ordinary = [&] { return decode(vertices) && !draw.secondary && map == GX_TEXMAP0; };
  state.depthUpdate = false;
  EXPECT_TRUE(ordinary());
  state.depthUpdate = true;
  state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_REG;
  EXPECT_TRUE(ordinary());
  state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_VTX;
  state.tcgs[2].src = GX_TG_NRM;
  EXPECT_TRUE(ordinary());
  state.tcgs[2].src = GX_TG_TEX1;
  other.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASA, GX_CC_CPREV};
  EXPECT_TRUE(ordinary());
}

TEST_F(D3D9Decode, ShadedHighlightKeepsAlbedoFirstAndTransformsIndependent) {
  state.numTevStages = 3;
  auto& shade = state.tevStages[0];
  auto& base = state.tevStages[1];
  auto& add = state.tevStages[2];
  shade.texMapId = GX_TEXMAP2;
  shade.texCoordId = GX_TEXCOORD2;
  shade.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_C1};
  base.texMapId = GX_TEXMAP0;
  base.texCoordId = GX_TEXCOORD0;
  base.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO};
  add.texMapId = GX_TEXMAP1;
  add.texCoordId = GX_TEXCOORD1;
  add.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_TEXC, GX_CC_CPREV};
  add.colorOp.scale = GX_CS_SCALE_4;
  add.alphaPass = {GX_CA_KONST, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO};
  add.kaSel = GX_TEV_KASEL_K1_A;
  state.kcolors[1] = {0, 0, 0, 0.75f};
  state.tcgs[0] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTTEXMTX0};
  state.tcgs[1] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTTEXMTX1};
  state.tcgs[2] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY, GX_PTTEXMTX2};
  state.ptTexMtxs[0] = {{1, 0, 0, 0.25f}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  state.ptTexMtxs[1] = {{1, 0, 0, 0}, {0, 1, 0, 0.5f}, {0, 0, 1, 0}};
  state.ptTexMtxs[2] = {{-1, 0, 0, 1}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_U8, 2);
  const std::vector<u8> vertices{0, 0, 2, 3, 1, 0, 0, 1, 0, 1, 1, 0};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.secondary && draw.secondary->shade);
  EXPECT_EQ(map, GX_TEXMAP0);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP1);
  EXPECT_EQ(draw.secondary->shade->map, GX_TEXMAP2);
  EXPECT_EQ(draw.textureAlphaFactor, 191);
  EXPECT_EQ(draw.base.uvTransform[2], 0.25f);
  EXPECT_EQ(draw.secondary->stage.uvTransform[6], 0.5f);
  EXPECT_EQ(draw.secondary->shade->stage.uvTransform[0], -1.f);
  EXPECT_EQ(draw.secondary->vertices.front().base.u, 0.5f);
  state.ptTexMtxs[0] = {{1, 0, 0, -0.25f}, {0, 1, 0, 0}, {0, 0, 1, 0}};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.secondary && draw.secondary->shade);
  EXPECT_EQ(draw.base.uvTransform[2], -0.25f);
  EXPECT_EQ(draw.secondary->vertices.front().base.u, 0.5f);

  // Reject unrelated three-stage materials or a mask requiring another stream.
  state.tcgs[2].src = GX_TG_TEX1;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.secondary);
  EXPECT_EQ(map, GX_TEXMAP2);
  state.tcgs[2].src = GX_TG_TEX0;
  add.alphaPass.a = GX_CA_TEXA;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.secondary);
  EXPECT_FALSE(draw.textureAlphaFactor);
}

TEST_F(D3D9Decode, AdditiveTextureUsesIndependentMapCoordinateAndFactor) {
  state.numTevStages = 2;
  auto& base = state.tevStages[0];
  base.texMapId = GX_TEXMAP2;
  base.texCoordId = GX_TEXCOORD0;
  base.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO};
  auto& second = state.tevStages[1];
  second.texMapId = GX_TEXMAP5;
  second.texCoordId = GX_TEXCOORD3;
  second.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_C1, GX_CC_CPREV};
  state.colorRegs[GX_TEVREG1] = {0, 0.5f, 1, 0};
  state.tcgs[3] = {GX_TG_MTX2x4, GX_TG_TEX1, GX_TEXMTX0};
  state.texMtxs[0] = {{2, 0, 0, 4}, {0, 3, 0, -1}, {0, 0, 1, 0}};
  set(GX_VA_TEX1, GX_DIRECT, GX_TEX_ST, GX_U8);
  const std::vector<u8> vertices{0, 0, 2, 3, 1, 0, 0, 1, 0, 1, 1, 0};
  ASSERT_TRUE(decode(vertices));
  ASSERT_TRUE(draw.secondary);
  EXPECT_FALSE(draw.tint);
  EXPECT_EQ(map, GX_TEXMAP2);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP5);
  EXPECT_EQ(draw.secondary->rgb, 0x0080ffu);
  EXPECT_EQ(draw.secondary->vertices.front().u, 2.f);
  EXPECT_EQ(draw.secondary->vertices.front().v, 3.f);
  EXPECT_EQ(draw.secondary->stage.uvTransform[2], 4.f);
  EXPECT_EQ(draw.base.uvTransform[2], 0.f);
  state.vtxDesc[GX_VA_PNMTXIDX] = GX_DIRECT;
  state.projType = GX_PERSPECTIVE;
  const std::vector<u8> mixed{0, 0, 0, 2, 3, 3, 1, 0, 0, 1, 0, 0, 1, 1, 0};
  ASSERT_TRUE(decode_d3d9_draw(draw, map, state, GX_TRIANGLES, GX_VTXFMT2, 3, mixed, {}, d3d9::BlendPalette::Split8));
  ASSERT_TRUE(draw.secondary);
  ASSERT_TRUE(draw.palette);
  EXPECT_EQ(draw.palette->vertices.front().u1, 2.f);
  EXPECT_EQ(draw.palette->vertices.front().v1, 3.f);
  EXPECT_EQ(draw.secondary->stage.uvTransform[2], 4.f);
  state.vtxDesc[GX_VA_PNMTXIDX] = GX_NONE;
  second.colorOp.scale = GX_CS_SCALE_2;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.secondary);
  second.colorOp.scale = GX_CS_SCALE_1;
  second.tevSwapTex = GX_TEV_SWAP1;
  state.tevSwapTable[1].red = GX_CH_BLUE;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.secondary);
  second.tevSwapTex = GX_TEV_SWAP0;
  second.indTexMtxId = GX_ITM_0;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.secondary);
  second.indTexMtxId = GX_ITM_OFF;
  second.texCoordId = GX_TEXCOORD_NULL;
  ASSERT_TRUE(decode(vertices));
  EXPECT_FALSE(draw.secondary);
}

TEST_F(D3D9Decode, UntexturedBlendKeepsKonstSeparateFromVertexCoverage) {
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  const std::vector<u8> triangle{0, 0, 33, 66, 99, 128, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 255};
  state.numTevStages = 1;
  state.blendMode = GX_BM_BLEND;
  auto& stage = state.tevStages[0];
  stage.colorPass = {GX_CC_ZERO, GX_CC_KONST, GX_CC_RASC, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_RASA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO};
  stage.kcSel = GX_TEV_KCSEL_K0;
  state.kcolors[0] = {1, 0.5f, 0.25f, 0};
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(map, GX_TEXMAP_NULL);
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::RasterColor);
  EXPECT_EQ(draw.tint->high, 0xff8040u);
  EXPECT_EQ(draw.vertices[0].color, 0x80214263u);
  stage.colorPass = {GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO};
  ASSERT_TRUE(decode(triangle));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::Constant);
  EXPECT_EQ(draw.tint->high, 0u);
  EXPECT_EQ(draw.vertices[0].color >> 24, 128u);
  stage.colorOp.bias = GX_TB_ADDHALF;
  ASSERT_TRUE(decode(triangle));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, BlendedMaskRequiresEqualEndpointsOrAnAdditiveGlint) {
  const std::vector<u8> triangle{0, 0, 1, 0, 0, 1};
  state.numTevStages = 3;
  state.blendMode = GX_BM_BLEND;
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.colorPass.d = GX_CC_TEXC;
  first.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  auto& last = state.tevStages[2];
  last.kcSel = GX_TEV_KCSEL_K2;
  last.colorPass = {GX_CC_C0, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO};
  state.colorRegs[1] = {0, 0, 0, 1};
  state.kcolors[2] = {0, 0, 0, 0};
  ASSERT_TRUE(decode(triangle));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::Constant);
  EXPECT_EQ(draw.tint->high, 0u);
  EXPECT_EQ(map, GX_TEXMAP0);
  state.kcolors[2] = {1, 0, 0, 0};
  ASSERT_TRUE(decode(triangle));
  EXPECT_FALSE(draw.tint);

  state.numTevStages = 2;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_ONE;
  first.kcSel = GX_TEV_KCSEL_K2;
  first.colorPass = {GX_CC_C0, GX_CC_KONST, GX_CC_TEXC, GX_CC_ZERO};
  auto& next = state.tevStages[1];
  next.texMapId = GX_TEXMAP1;
  next.texCoordId = GX_TEXCOORD1;
  next.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO};
  ASSERT_TRUE(decode(triangle));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::Texture);
  EXPECT_EQ(draw.tint->high, 0xff0000u);
  state.blendFacDst = GX_BL_INVSRCALPHA;
  ASSERT_TRUE(decode(triangle));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, MaskWithFadingKonstAndScaledRasterColour) {
  state.numTevStages = 2;
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.colorPass = {GX_CC_ZERO, GX_CC_KONST, GX_CC_TEXC, GX_CC_ZERO};
  first.alphaPass = {GX_CA_ZERO, GX_CA_KONST, GX_CA_TEXA, GX_CA_ZERO};
  first.kcSel = GX_TEV_KCSEL_K1;
  first.kaSel = GX_TEV_KASEL_K1_A;
  auto& second = state.tevStages[1];
  second.colorPass = {GX_CC_ZERO, GX_CC_CPREV, GX_CC_RASC, GX_CC_ZERO};
  second.colorOp.scale = GX_CS_SCALE_4;
  second.alphaPass.a = GX_CA_APREV;
  for (int alpha : {130, 60, 0}) {
    state.kcolors[1] = {0, 0, 0, alpha / 255.f};
    ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
    ASSERT_TRUE(draw.tint);
    EXPECT_EQ(draw.tint->low, 0u);
    EXPECT_EQ(draw.tint->high, 0u);
    EXPECT_EQ(draw.tint->diffuseScale, 4);
    EXPECT_EQ(draw.textureAlphaFactor, alpha);
  }
  second.alphaPass.b = GX_CA_RASA;
  state.kcolors[1] = {95.f / 255, 75.f / 255, 50.f / 255, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->high, 0x5f4b32u);
  EXPECT_FALSE(draw.textureAlphaFactor);
  first.colorOp.bias = GX_TB_ADDHALF;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, RecolourPreviousTextureSample) {
  state.numTevStages = 2;
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.colorPass.a = GX_CC_TEXC;
  state.tevStages[1].colorPass = {GX_CC_C0, GX_CC_C1, GX_CC_CPREV, GX_CC_ZERO};
  state.colorRegs[GX_TEVREG0] = {64.f / 255, 0, 96.f / 255, 0};
  state.colorRegs[GX_TEVREG1] = {190.f / 255, 64.f / 255, 1, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->low, 0x400060u);
  EXPECT_EQ(draw.tint->high, 0xbe40ffu);
  EXPECT_FALSE(draw.secondary);
  state.tevSwapTable[GX_TEV_SWAP0].red = GX_CH_BLUE;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, RasterAlphaDrivesColourIndependentlyOfTextureCoverage) {
  state.numTevStages = 2;
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.channelId = GX_COLOR0A0;
  first.colorPass = {GX_CC_ZERO, GX_CC_RASA, GX_CC_ONE, GX_CC_ZERO};
  first.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  auto& next = state.tevStages[1];
  next.colorPass = {GX_CC_ZERO, GX_CC_C1, GX_CC_CPREV, GX_CC_C0};
  next.alphaPass = {GX_CA_ZERO, GX_CA_APREV, GX_CA_TEXA, GX_CA_KONST};
  state.colorRegs[GX_TEVREG1] = {0, 0, 0, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->input, d3d9::TintInput::RasterAlpha);
  EXPECT_EQ(draw.tint->high, 0u);
  EXPECT_EQ(map, GX_TEXMAP0);
  next.colorPass.b = GX_CC_TEXC;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, DestinationMultiplyUsesCompareFloorOnlyForMatchingMaterial) {
  state.numTevStages = 2;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_DSTCLR;
  state.blendFacDst = GX_BL_ZERO;
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.colorOp.scale = GX_CS_DIVIDE_2;
  first.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_KONST};
  auto& second = state.tevStages[1];
  second.texMapId = GX_TEXMAP1;
  second.texCoordId = GX_TEXCOORD1;
  second.colorPass = {GX_CC_TEXC, GX_CC_CPREV, GX_CC_ONE, GX_CC_KONST};
  second.colorOp.op = GX_TEV_COMP_R8_GT;
  second.kcSel = GX_TEV_KCSEL_K1;
  state.kcolors[1] = {200.f / 255, 200.f / 255, 210.f / 255, 1};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  ASSERT_TRUE(draw.tint);
  EXPECT_EQ(draw.tint->low, 0xc8c8d2u);
  EXPECT_EQ(draw.tint->high, 0xffffffu);
  state.blendFacSrc = GX_BL_SRCALPHA;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_FALSE(draw.tint);
}

TEST_F(D3D9Decode, SolidEmissionRequiresMarkedOpaqueTextureAndLiveKonst) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = state.depthUpdate = state.colorUpdate = true;
  state.depthFunc = GX_LEQUAL;
  state.blendMode = GX_BM_NONE;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  stage.kcSel = GX_TEV_KCSEL_K0;
  const auto texture = std::make_shared<d3d9::Texture>();
  const auto sample = [&] {
    if (!decode({0, 0, 1, 0, 0, 1}) || !draw.tint || map != GX_TEXMAP0) return false;
    draw.base.texture = texture;
    return true;
  };
  state.kcolors[0] = {0, 0, 0, 1};
  ASSERT_TRUE(sample());
  EXPECT_EQ(solid_emission_rgb(AURORA_EMISSION_SWITCH, draw, state), 0u);
  state.kcolors[0] = {0.5f, 0.5f, 0.5f, 1};
  ASSERT_TRUE(sample());
  EXPECT_EQ(draw.tint->high, 0x808080u);
  EXPECT_TRUE(solid_emission_rgb(AURORA_EMISSION_SWITCH, draw, state));
  EXPECT_FALSE(solid_emission_rgb(AURORA_EMISSION_NONE, draw, state));
  EXPECT_FALSE(solid_emission_rgb(AURORA_EMISSION_SOL, draw, state));

  stage.kcSel = GX_TEV_KCSEL_K1;
  stage.alphaPass = {GX_CA_ZERO, GX_CA_KONST, GX_CA_TEXA, GX_CA_ZERO};
  state.kcolors[1] = {140.f / 255, 210.f / 255, 1, 1};
  ASSERT_TRUE(sample());
  EXPECT_EQ(draw.tint->high, 0x8cd2ffu);
  EXPECT_TRUE(solid_emission_rgb(AURORA_EMISSION_SOL, draw, state));
  EXPECT_FALSE(solid_emission_rgb(AURORA_EMISSION_SWITCH, draw, state));
  const auto reject = [&](auto& field, auto value) {
    const auto saved = field;
    field = value;
    EXPECT_FALSE(solid_emission_rgb(AURORA_EMISSION_SOL, draw, state));
    field = saved;
  };
  reject(draw.sky, true);
  reject(draw.terrainOverlay, true);
  reject(draw.authoredVertexColor, true);
  reject(draw.waterLayer, AURORA_WATER_SURFACE);
  reject(draw.depthWrite, false);
  reject(draw.blendMode, GX_BM_BLEND);
  reject(state.alphaCompare.comp0, GX_GEQUAL);
  reject(state.numTevStages, 2);
  reject(stage.colorOp.scale, GX_CS_SCALE_4);
  reject(stage.colorPass.c, GX_CC_RASC);
  reject(stage.texMapId, GX_TEXMAP1);
  draw.base.texture.reset();
  EXPECT_FALSE(solid_emission_rgb(AURORA_EMISSION_SOL, draw, state));
}

TEST_F(D3D9Decode, EmbersRequireBurningWoodAndFollowLiveRegister) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = state.depthUpdate = state.colorUpdate = true;
  state.depthFunc = GX_LEQUAL;
  state.blendMode = GX_BM_NONE;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  state.numTevStages = 2;
  auto& base = state.tevStages[0];
  auto& add = state.tevStages[1];
  base.texMapId = add.texMapId = GX_TEXMAP0;
  base.texCoordId = add.texCoordId = GX_TEXCOORD0;
  base.colorPass = {GX_CC_KONST, GX_CC_TEXC, GX_CC_RASC, GX_CC_C0};
  base.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  base.colorOp.scale = GX_CS_SCALE_4;
  add.colorPass = {GX_CC_C1, GX_CC_ZERO, GX_CC_TEXA, GX_CC_CPREV};
  add.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  draw.base.texture = std::make_shared<d3d9::Texture>();
  const auto embers = [&] { return solid_emission_rgb(AURORA_EMISSION_EMBERS, draw, state); };
  state.colorRegs[GX_TEVREG1] = {0.5f, 0, 0, 1};
  EXPECT_EQ(embers(), 0x800000u);
  state.colorRegs[GX_TEVREG1] = {0, 0, 0, 1};
  EXPECT_EQ(embers(), 0u);
  add.texCoordId = GX_TEXCOORD1;
  EXPECT_FALSE(embers());
  add.texCoordId = GX_TEXCOORD0;
  add.colorPass.c = GX_CC_TEXC;
  EXPECT_FALSE(embers());
  add.colorPass.c = GX_CC_TEXA;
  state.numTevStages = 1;
  EXPECT_FALSE(embers()); // Extinguished model uses the same material and image.
}

TEST_F(D3D9Decode, SolidEmissionFollowsBrightRegisterAndCutoutCoverage) {
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = state.depthUpdate = state.colorUpdate = true;
  state.depthFunc = GX_LEQUAL;
  state.blendMode = GX_BM_NONE;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.colorPass = {GX_CC_ZERO, GX_CC_C2, GX_CC_TEXC, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  stage.colorOp.scale = GX_CS_SCALE_4;
  state.colorRegs[GX_TEVREG2] = {1, 0, 0.5f, 1};
  state.colorRegs[GX_TEVREG1] = {1, 0.5f, 0, 1};
  const auto rgb = [&](AuroraEmission kind) {
    EXPECT_TRUE(decode({0, 0, 1, 0, 0, 1}));
    EXPECT_EQ(map, GX_TEXMAP0);
    draw.base.texture = std::make_shared<d3d9::Texture>();
    return solid_emission_rgb(kind, draw, state);
  };
  EXPECT_EQ(rgb(AURORA_EMISSION_BEAMOS), 0xff0080u);
  EXPECT_FALSE(rgb(AURORA_EMISSION_MARK));
  stage.colorOp.scale = GX_CS_SCALE_2;
  EXPECT_EQ(rgb(AURORA_EMISSION_EYE), 0xff0080u);
  state.alphaCompare = {GX_GEQUAL, 128, GX_AOP_AND, GX_LEQUAL, 255};
  EXPECT_EQ(rgb(AURORA_EMISSION_MARK), 0xff0080u);
  EXPECT_EQ(draw.alphaFunc, GX_GEQUAL);
  EXPECT_EQ(draw.alphaRef, 128u);
  EXPECT_FALSE(rgb(AURORA_EMISSION_EYE));
  state.alphaCompare.ref0 = 127;
  EXPECT_FALSE(rgb(AURORA_EMISSION_MARK));
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  stage.colorPass.a = GX_CC_C1;
  EXPECT_EQ(rgb(AURORA_EMISSION_BEAMOS_RAMP), 0xff0080u);
  state.colorRegs[GX_TEVREG2] = {0, 0, 0, 1};
  EXPECT_EQ(rgb(AURORA_EMISSION_BEAMOS_RAMP), 0u);
  stage.colorPass = {GX_CC_C2, GX_CC_C1, GX_CC_TEXC, GX_CC_ZERO};
  stage.indTexMtxId = GX_ITM_0;
  EXPECT_EQ(rgb(AURORA_EMISSION_LAVA), 0xff8000u);
  EXPECT_FALSE(rgb(AURORA_EMISSION_HEART));
  stage.indTexMtxId = GX_ITM_OFF;
  stage.colorPass.a = GX_CC_KONST;
  stage.kcSel = GX_TEV_KCSEL_K1;
  stage.colorOp.scale = GX_CS_SCALE_4;
  EXPECT_EQ(rgb(AURORA_EMISSION_HEART), 0xff8000u);
  stage.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO};
  state.kcolors[1] = {0.5f, 1, 1, 1};
  EXPECT_EQ(rgb(AURORA_EMISSION_LARGE_SOL), 0x80ffffu);
  EXPECT_FALSE(rgb(AURORA_EMISSION_SOL));

  stage.colorPass = {GX_CC_KONST, GX_CC_TEXC, GX_CC_RASC, GX_CC_C0};
  stage.channelId = GX_COLOR0A0;
  stage.kcSel = GX_TEV_KCSEL_K0;
  state.numChans = 1;
  state.colorChannelConfig[0].matSrc = GX_SRC_VTX;
  for (auto kind : {AURORA_EMISSION_WINDOW, AURORA_EMISSION_SKYLIGHT}) {
    state.colorChannelConfig[0].lightingEnabled = false;
    state.vtxDesc[GX_VA_CLR0] = GX_NONE;
    EXPECT_FALSE(rgb(kind));
    state.vtxDesc[GX_VA_CLR0] = GX_DIRECT;
    EXPECT_EQ(solid_emission_rgb(kind, draw, state), 0xffffffu);
    state.colorChannelConfig[0].lightingEnabled = true;
    EXPECT_FALSE(solid_emission_rgb(kind, draw, state));
  }
}

TEST_F(D3D9Decode, SurfaceFamilyRestrictsHintsToOrdinaryOpaqueGeometry) {
  state.numTevStages = 1;
  state.tevStages[0].texMapId = GX_TEXMAP0;
  state.tevStages[0].texCoordId = GX_TEXCOORD0;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  draw.perspective = draw.depthTest = draw.depthWrite = draw.colorWrite = true;
  draw.base.texture = std::make_shared<d3d9::Texture>();
  ASSERT_TRUE(accepts_surface_family(draw, state));
  const auto reject = [&](auto& field, auto value) {
    const auto saved = field;
    field = value;
    EXPECT_FALSE(accepts_surface_family(draw, state));
    field = saved;
  };
  reject(draw.terrainOverlay, true);
  reject(draw.rasterColorOnly, true);
  reject(draw.emission, AURORA_EMISSION_SOL);
  reject(draw.waterLayer, AURORA_WATER_SURFACE);
  reject(draw.depthWrite, false);
  reject(draw.blendMode, GX_BM_BLEND);
  reject(state.alphaCompare.comp0, GX_GEQUAL);
  reject(state.tevStages[0].texMapId, GX_TEXMAP1);
  reject(state.numTevStages, 2);
}

TEST_F(D3D9Decode, TwilightRoomColorRequiresOpaqueLitVertexCloudRecipe) {
  set(GX_VA_NRM, GX_DIRECT, GX_NRM_XYZ, GX_S8, 6);
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  state.projType = GX_PERSPECTIVE;
  state.depthCompare = state.depthUpdate = state.colorUpdate = true;
  state.blendMode = GX_BM_NONE;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  state.numChans = 1;
  state.colorChannelConfig[0].lightingEnabled = true;
  state.colorChannelConfig[0].matSrc = GX_SRC_VTX;
  state.colorChannelConfig[GX_ALPHA0].matSrc = GX_SRC_VTX;
  state.numTevStages = 3;
  auto& base = state.tevStages[0];
  base.texMapId = GX_TEXMAP0;
  base.texCoordId = GX_TEXCOORD0;
  base.channelId = GX_COLOR0A0;
  base.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO};
  base.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  auto& cloud = state.tevStages[1];
  cloud.texMapId = GX_TEXMAP1;
  cloud.texCoordId = GX_TEXCOORD1;
  cloud.colorPass = {GX_CC_ZERO, GX_CC_ONE, GX_CC_KONST, GX_CC_TEXC};
  cloud.colorOp.outReg = GX_TEVREG2;
  auto& mix = state.tevStages[2];
  mix.colorPass = {GX_CC_KONST, GX_CC_C2, GX_CC_CPREV, GX_CC_C0};
  mix.colorOp.scale = GX_CS_SCALE_4;
  ASSERT_TRUE(decode({0, 0, 0, 0, 64, 0, 84, 85, 120,
                      1, 0, 0, 0, 64, 1, 86, 255, 0,
                      0, 1, 0, 0, 64, 50, 2, 3, 255}));
  draw.base.texture = std::make_shared<d3d9::Texture>();
  ASSERT_TRUE(is_twilight_room_color(draw, state));
  EXPECT_TRUE(accepts_surface_family(draw, state));
  draw.authoredVertexColor = true;
  EXPECT_FALSE(accepts_surface_family(draw, state));
  draw.authoredVertexColor = false;
  state.numTevStages = 4;
  EXPECT_FALSE(accepts_surface_family(draw, state));
  EXPECT_FALSE(is_twilight_room_color(draw, state));
  state.tevStages[3].colorPass = {GX_CC_C1, GX_CC_CPREV, GX_CC_APREV, GX_CC_ZERO};
  ASSERT_TRUE(is_twilight_room_color(draw, state));
  const auto reject = [&](auto& field, auto value) {
    const auto saved = field;
    field = value;
    EXPECT_FALSE(is_twilight_room_color(draw, state));
    field = saved;
  };
  reject(draw.perspective, false);
  reject(draw.sky, true);
  reject(draw.terrainOverlay, true);
  reject(draw.waterLayer, AURORA_WATER_SURFACE);
  reject(draw.depthWrite, false);
  reject(draw.blendMode, GX_BM_BLEND);
  reject(state.alphaCompare.comp0, GX_GEQUAL);
  reject(state.vtxDesc[GX_VA_PNMTXIDX], GX_DIRECT);
  reject(state.vtxDesc[GX_VA_CLR0], GX_NONE);
  reject(state.colorChannelConfig[0].matSrc, GX_SRC_REG);
  reject(state.colorChannelConfig[0].lightingEnabled, false);
  reject(base.colorPass.c, GX_CC_RASA);
  reject(cloud.colorOp.outReg, GX_TEVPREV);
  reject(mix.colorOp.scale, GX_CS_SCALE_1);
  EXPECT_EQ(draw.vertices[0].color, 0x78005455u);
  d3d9::apply_room_vertex_gain(draw);
  EXPECT_EQ(draw.vertices[0].color, 0x7800fcffu);
  EXPECT_EQ(draw.vertices[1].color, 0x0003ffffu);
  EXPECT_EQ(draw.vertices[2].color, 0xff960609u);
}

TEST_F(D3D9Decode, DaylightShadeHasAFloorAndKeepsAlpha) {
  const auto shade = d3d9::daylight_shade_table(.65f);
  EXPECT_EQ(shade[0], 89u);
  EXPECT_EQ(shade[255], 255u);
  EXPECT_TRUE(std::is_sorted(shade.begin(), shade.end()));
  draw.vertices.resize(1);
  draw.vertices[0].color = 0x730080ff;
  d3d9::apply_daylight_shade(draw, shade);
  EXPECT_EQ(draw.vertices[0].color, 0x735983ffu);
}

TEST_F(D3D9Decode, TerrainOverlayRequiresBlendedTexturedWorldGeometryAndReferencedAlpha) {
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  state.projType = GX_PERSPECTIVE;
  state.cullMode = GX_CULL_BACK;
  state.depthCompare = true;
  state.depthFunc = GX_LEQUAL;
  state.depthUpdate = false;
  state.colorUpdate = true;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_INVSRCALPHA;
  state.alphaCompare = {GX_ALWAYS, 0, GX_AOP_OR, GX_ALWAYS, 0};
  state.numTevStages = 1;
  auto& stage = state.tevStages[0];
  stage.texMapId = GX_TEXMAP0;
  stage.texCoordId = GX_TEXCOORD0;
  stage.channelId = GX_COLOR0A0;
  stage.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO};
  stage.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
  // TuchiMichi in Field room 6 has just a 229â€“255 fade.
  ASSERT_TRUE(decode({0, 0, 1, 2, 3, 229, 1, 0, 1, 2, 3, 255, 0, 1, 1, 2, 3, 255}));
  ASSERT_EQ(map, GX_TEXMAP0);
  EXPECT_FALSE(is_terrain_overlay(draw, state));
  draw.base.texture = std::make_shared<d3d9::Texture>();
  ASSERT_TRUE(is_terrain_overlay(draw, state));
  state.alphaCompare.op = GX_AOP_AND;
  EXPECT_TRUE(is_terrain_overlay(draw, state));
  const auto reject = [&](auto& field, auto value) {
    const auto saved = field;
    field = value;
    EXPECT_FALSE(is_terrain_overlay(draw, state));
    field = saved;
  };
  reject(draw.perspective, false);
  reject(draw.sky, true);
  reject(draw.colorWrite, false);
  reject(draw.depthTest, false);
  reject(draw.depthWrite, true);
  reject(draw.depthFunc, GX_LESS);
  reject(draw.cull, GX_CULL_NONE);
  reject(draw.blendMode, GX_BM_NONE);
  reject(draw.srcBlend, GX_BL_ONE);
  reject(draw.dstBlend, GX_BL_ONE);
  reject(draw.alphaFunc, GX_GREATER);
  reject(state.alphaCompare.comp0, GX_GREATER);
  reject(state.alphaCompare.op, GX_AOP_XOR);
  reject(draw.water, d3d9::WaterRole::Murk);
  reject(draw.waterLayer, AURORA_WATER_SURFACE);
  draw.secondary = std::make_unique<d3d9::SecondaryTexture>();
  for (const auto& vertex : draw.vertices) draw.secondary->vertices.push_back({vertex, 0, 0});
  draw.vertices.clear();
  EXPECT_TRUE(is_terrain_overlay(draw, state));
  draw.indices = {1, 2, 1};
  EXPECT_FALSE(is_terrain_overlay(draw, state));
}

TEST_F(D3D9Decode, WaterMurkPreservesPaletteCoverageAndVariant) {
  set(GX_VA_CLR0, GX_DIRECT, GX_CLR_RGBA, GX_RGBA8);
  const std::vector<u8> triangle{0, 0, 8, 9, 10, 11, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 255};
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacDst = GX_BL_INVSRCALPHA;
  state.numTevStages = 2;
  state.loadedTextures[0].mFormat = GX_TF_I4;
  state.colorRegs[GX_TEVREG1] = {125.f / 255, 137.f / 255, 112.f / 255, 160.f / 255};
  state.kcolors[3] = {0, 0, 0, 180.f / 255};
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.channelId = GX_COLOR0A0;
  first.colorPass = {GX_CC_ZERO, GX_CC_RASC, GX_CC_C1, GX_CC_ZERO};
  first.alphaPass = {GX_CA_RASA, GX_CA_ZERO, GX_CA_TEXA, GX_CA_A1};
  auto& second = state.tevStages[1];
  second.kcSel = GX_TEV_KCSEL_K0;
  second.kaSel = GX_TEV_KASEL_K3_A;
  second.colorPass = {GX_CC_KONST, GX_CC_ONE, GX_CC_CPREV, GX_CC_C0};
  second.alphaPass = {GX_CA_ZERO, GX_CA_KONST, GX_CA_APREV, GX_CA_ZERO};
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::Murk);
  EXPECT_EQ(draw.waterVariant, d3d9::WaterVariant::Default);
  EXPECT_EQ(draw.waterColor, 0xa07d8970u);
  EXPECT_EQ(draw.waterOpacity, 180u);
  EXPECT_EQ(draw.vertices[0].color, 0x0b08090au);

  state.numTevStages = 3;
  auto& last = state.tevStages[2];
  last.colorPass.d = GX_CC_CPREV;
  last.kaSel = second.kaSel;
  last.alphaPass = second.alphaPass;
  first.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_A1, GX_CA_ZERO};
  second.texMapId = GX_TEXMAP0;
  second.texCoordId = GX_TEXCOORD0;
  second.alphaPass = {GX_CA_RASA, GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV};
  state.kcolors[3] = {0, 0, 0, 0};
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::Murk);
  EXPECT_EQ(draw.waterVariant, d3d9::WaterVariant::VertexMurk);
  EXPECT_EQ(draw.waterOpacity, 0u);
  EXPECT_EQ(draw.vertices[0].color, 0x0b08090au);
  second.alphaOp.clamp = false;
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::None);
  second.alphaOp.clamp = true;
  state.kcolors[0] = {1, 0, 0, 1};
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::None);
}

TEST_F(D3D9Decode, WaterMasksKeepScrollsSeparateAndRolesDistinct) {
  set(GX_VA_TEX0, GX_DIRECT, GX_TEX_ST, GX_U8, 2);
  const std::vector<u8> triangle{0, 0, 2, 4, 1, 0, 4, 0, 0, 1, 0, 0};
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_DSTCLR;
  state.blendFacDst = GX_BL_ZERO;
  state.numTevStages = 2;
  state.loadedTextures[0].mFormat = state.loadedTextures[1].mFormat = GX_TF_I4;
  state.tcgs[1] = {GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX1};
  state.texMtxs[1] = {{1, 0, 0, 3}, {0, 1, 0, -1}, {0, 0, 1, 0}};
  auto& first = state.tevStages[0];
  first.texMapId = GX_TEXMAP0;
  first.texCoordId = GX_TEXCOORD0;
  first.channelId = GX_COLOR0A0;
  first.kcSel = GX_TEV_KCSEL_7_8;
  first.kaSel = GX_TEV_KASEL_K3_A;
  first.colorOp.scale = GX_CS_DIVIDE_2;
  first.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_KONST};
  first.alphaPass = {GX_CA_ZERO, GX_CA_KONST, GX_CA_RASA, GX_CA_ZERO};
  auto& second = state.tevStages[1];
  second.texMapId = GX_TEXMAP1;
  second.texCoordId = GX_TEXCOORD1;
  second.colorPass = {GX_CC_TEXC, GX_CC_CPREV, GX_CC_ONE, GX_CC_KONST};
  second.alphaPass.d = GX_CA_APREV;
  second.colorOp.op = GX_TEV_COMP_R8_GT;
  second.kcSel = GX_TEV_KCSEL_K1;
  state.kcolors[1] = {200.f / 255, 200.f / 255, 210.f / 255, 1};
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::Shimmer);
  EXPECT_EQ(draw.waterColor, 0xffc8c8d2u);
  ASSERT_TRUE(draw.secondary);
  EXPECT_EQ(draw.secondary->map, GX_TEXMAP1);
  EXPECT_EQ(draw.secondary->stage.uvTransform[2], 3.f);
  EXPECT_EQ(draw.secondary->vertices[0].u, 0.5f);
  EXPECT_EQ(draw.secondary->vertices[0].base.u, 0.5f);

  state.blendFacSrc = GX_BL_SRCALPHA;
  state.blendFacDst = GX_BL_ONE;
  first.colorOp.scale = GX_CS_SCALE_1;
  first.colorPass = {GX_CC_ZERO, GX_CC_RASA, GX_CC_ONE, GX_CC_ZERO};
  first.alphaPass = {GX_CA_ZERO, GX_CA_RASA, GX_CA_TEXA, GX_CA_ZERO};
  second.colorOp.op = GX_TEV_ADD;
  second.colorPass = {GX_CC_ZERO, GX_CC_C1, GX_CC_CPREV, GX_CC_C0};
  second.alphaPass = {GX_CA_ZERO, GX_CA_APREV, GX_CA_TEXA, GX_CA_KONST};
  second.kaSel = GX_TEV_KASEL_7_8;
  second.alphaOp.clamp = false;
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::Additive);
  EXPECT_EQ(draw.waterVariant, d3d9::WaterVariant::RasterAlpha);
  EXPECT_EQ(draw.waterOpacity, 223u);
  first.colorPass.b = GX_CC_RASC;
  second.kaSel = GX_TEV_KASEL_6_8;
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.waterVariant, d3d9::WaterVariant::Default);
  EXPECT_EQ(draw.waterOpacity, 191u);
  first.colorPass.c = GX_CC_TEXC;
  first.colorOp.scale = GX_CS_SCALE_2;
  second.colorPass.d = GX_CC_ZERO;
  second.colorOp.scale = GX_CS_SCALE_4;
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.waterVariant, d3d9::WaterVariant::ScaledRaster);
  second.alphaOp.clamp = true;
  ASSERT_TRUE(decode(triangle));
  EXPECT_EQ(draw.water, d3d9::WaterRole::None);
  EXPECT_FALSE(draw.secondary);
}

TEST_F(D3D9Decode, RiverMultiplyRequiresK1AndNoTexture) {
  state.depthUpdate = false;
  state.blendMode = GX_BM_BLEND;
  state.blendFacSrc = GX_BL_ZERO;
  state.blendFacDst = GX_BL_SRCCLR;
  state.numTevStages = 1;
  auto& first = state.tevStages[0];
  first.channelId = GX_COLOR0A0;
  first.kcSel = GX_TEV_KCSEL_K1;
  first.colorPass = {GX_CC_ONE, GX_CC_ZERO, GX_CC_RASA, GX_CC_KONST};
  first.alphaPass.a = GX_CA_RASA;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_EQ(draw.water, d3d9::WaterRole::Shimmer);
  EXPECT_EQ(map, GX_TEXMAP_NULL);
  EXPECT_FALSE(draw.secondary);
  first.kcSel = GX_TEV_KCSEL_K0;
  ASSERT_TRUE(decode({0, 0, 1, 0, 0, 1}));
  EXPECT_EQ(draw.water, d3d9::WaterRole::None);
}

TEST_F(D3D9Decode, ForwardDepthClipAndCombinedAlpha) {
  state.proj.m2 = {0, 0, 0.125f, -3};
  state.proj.m3 = {0, 0, -1, 0};
  state.renderViewport = {1, 2, 320, 224, 0.25f, 0.75f};
  state.renderScissor = {5, 6, 300, 200};
  state.blendFacSrc = GX_BL_INVDSTALPHA;
  state.depthCompare = false;
  state.alphaCompare = {GX_GEQUAL, 75, GX_AOP_AND, GX_LEQUAL, 75};
  ASSERT_TRUE(decode({0, 0, 1, 0, 1, 1}));
  EXPECT_EQ(draw.projection[10], -0.875f);
  EXPECT_EQ(draw.projection[11], -3.f);
  EXPECT_EQ(draw.width, 320.f);
  EXPECT_EQ(draw.minZ, 0.25f);
  EXPECT_EQ(draw.scissorX, 5);
  EXPECT_EQ(draw.scissorWidth, 300u);
  EXPECT_EQ(draw.srcBlend, GX_BL_ZERO);
  EXPECT_FALSE(draw.depthWrite);
  EXPECT_FALSE(draw.alphaWrite);
  EXPECT_EQ(draw.alphaFunc, GX_EQUAL);
  EXPECT_EQ(draw.alphaRef, 75u);
  state.alphaCompare = {GX_NEVER, 0, GX_AOP_XNOR, GX_EQUAL, 33};
  ASSERT_TRUE(decode({0, 0, 1, 0, 1, 1}));
  EXPECT_EQ(draw.alphaFunc, GX_NEQUAL);
  EXPECT_EQ(draw.alphaRef, 33u);
}

TEST(Water, SelectOwnerWithinInstanceOnly) {
  using namespace d3d9;
  std::array<Draw, 9> draws;
  auto texture = std::make_shared<Texture>();
  auto setup = [&](int i, uint64_t group, AuroraWaterLayer layer, WaterRole role) {
    auto& d = draws[i];
    d.perspective = true;
    d.colorWrite = true;
    d.vertices.resize(3);
    d.indices = {0, 1, 2};
    d.base.texture = texture;
    d.waterGroup = group;
    d.waterLayer = layer;
    d.water = role;
  };
  setup(0, 1, AURORA_WATER_MURK, WaterRole::Murk);
  setup(1, 2, AURORA_WATER_SURFACE, WaterRole::Shimmer);
  draws[1].base.texture.reset(); // river
  setup(2, 2, AURORA_WATER_MURK, WaterRole::Murk);
  setup(3, 1, AURORA_WATER_SURFACE, WaterRole::Shimmer);
  setup(4, 1, AURORA_WATER_GLINT, WaterRole::Additive);
  setup(5, 1, AURORA_WATER_GLINT, WaterRole::Additive);
  draws[5].waterVariant = WaterVariant::ScaledRaster; // partial overlap
  setup(6, 3, AURORA_WATER_GLINT, WaterRole::Additive); // no owner
  setup(7, 1, AURORA_WATER_WAVES, WaterRole::None);
  draws[7].blendMode = GX_BM_BLEND;
  draws[7].srcBlend = GX_BL_SRCALPHA;
  draws[7].dstBlend = GX_BL_ONE;
  setup(8, 1, AURORA_WATER_NONE, WaterRole::None); // shoreline
  draws[0].fogIndex = 4;
  draws[2].fogIndex = 8;
  const auto plan = water_surfaces(draws);
  ASSERT_EQ(plan.size(), 7u);
  EXPECT_TRUE(plan[0].skip);
  EXPECT_TRUE(plan[1].skip);
  EXPECT_FALSE(plan[2].skip);
  EXPECT_EQ(plan[2].murk, &draws[2]);
  EXPECT_FALSE(plan[3].skip);
  EXPECT_EQ(plan[3].murk, &draws[0]);
  EXPECT_EQ(plan[2].fog_index(), 8u);
  EXPECT_EQ(plan[3].fog_index(), 4u);
  EXPECT_EQ(plan[5].fog_index(), 0u);
  EXPECT_TRUE(plan[4].skip);
  EXPECT_EQ(plan[5].draw, &draws[6]);
  EXPECT_FALSE(plan[5].skip);
  EXPECT_TRUE(plan[6].skip);
}

TEST(Water, TwilightMurkUsesFlatRampAndPreservesClearWater) {
  using namespace d3d9;
  const std::array<size_t, 3> ends{2, 4, 6};
  std::array<uint8_t, 6> levels{255, 255, 204, 204, 136, 136};
  Draw murk;
  murk.waterColor = 0x14ff9b6c;
  WaterSurface surface{nullptr, &murk};
  EXPECT_EQ(surface.display_tint(25), 0u);
  murk.waterTintAlpha = murk_ramp_alpha(levels, ends, 20, 189);
  EXPECT_EQ(murk.waterTintAlpha, 103u);
  EXPECT_EQ(surface.display_tint(25), 0x52ff9b6cu);
  EXPECT_EQ(surface.display_tint(300), surface.display_tint(25));
  EXPECT_EQ(surface.display_tint(0) >> 24, 0u);
  EXPECT_EQ(murk_ramp_alpha(levels, ends, 255, 189), 189);
  EXPECT_EQ(murk_ramp_alpha(std::span(levels).first(5), ends, 20, 189), 0);
  levels[5] = 119;
  EXPECT_EQ(murk_ramp_alpha(levels, ends, 20, 189), 0);
  levels[4] = levels[5] = 221;
  EXPECT_EQ(murk_ramp_alpha(levels, ends, 20, 189), 0);
}

TEST(Water, RippleSizeKeepsScrollAndProjection) {
  using namespace d3d9;
  const Matrix input{2, 4, 0.25f, 0, -6, 8, -0.5f, 0, 1, 2, 3, 0, 0, 0, 0, 1};
  const Matrix expected{1, 2, 0.25f, 0, -3, 4, -0.5f, 0, 1, 2, 3, 0, 0, 0, 0, 1};
  EXPECT_EQ(ripple_transform(input, 1.f), input);
  EXPECT_EQ(ripple_transform(input, 0.5f), expected);
}

TEST(Water, RippleTuningFiltersAcrossSeamsAndPreservesSource) {
  using namespace d3d9;
  Texture height{8, 1, std::vector<uint8_t>(32, 0)};
  height.rgba[28] = 255;
  const auto original = height.rgba;
  const auto base = water_normal(height);
  const auto flat = water_normal(height, 0.f);
  const auto strong = water_normal(height, 0.7f);
  const auto smooth = water_normal(height, 0.35f, 1.f);
  EXPECT_EQ(base.rgba, water_normal(height, 0.35f, 0.f).rgba);
  EXPECT_EQ(flat.rgba[0], 128);
  EXPECT_LT(strong.rgba[0], base.rgba[0]);
  EXPECT_GT(smooth.rgba[0], base.rgba[0]);
  EXPECT_LT(smooth.rgba[4], base.rgba[4]); // the wrapped impulse spreads to x = 1
  EXPECT_EQ(height.rgba, original);
  EXPECT_TRUE(water_normal(height, 0.35f, -0.1f).rgba.empty());
  EXPECT_TRUE(water_normal(height, 0.35f, 1.1f).rgba.empty());
}

TEST(Water, DarkCrestsAndPeriodicFineDetail) {
  using namespace d3d9;
  Texture mask{16, 16, std::vector<uint8_t>(16 * 16 * 4, 255)};
  const auto pixel = [](size_t x, size_t y) { return (y * 16 + x) * 4; };
  // A dark crest at (13,4) also appears at (3,2) in the rotated fine pattern.
  mask.rgba[pixel(13, 4)] = 0;
  const auto original = mask.rgba;
  const auto map = water_normal(mask);
  EXPECT_EQ(mask.rgba, original);
  for (auto [x, y] : {std::pair{13, 4}, std::pair{3, 2}}) {
    // Octahedral RG encodes (x+y, x-y). Both slopes lean away from the peak.
    EXPECT_LT(map.rgba[pixel(x - 1, y)], 128);
    EXPECT_LT(map.rgba[pixel(x - 1, y) + 1], 128);
    EXPECT_GT(map.rgba[pixel(x + 1, y)], 128);
    EXPECT_LT(map.rgba[pixel(x, y - 1)], 128);
    EXPECT_GT(map.rgba[pixel(x, y - 1) + 1], 128);
  }
  EXPECT_GT(map.rgba[pixel(2, 2)], map.rgba[pixel(12, 4)]);
  const auto smooth = water_normal(mask, 0.35f, 1.f);
  EXPECT_GT(smooth.rgba[pixel(2, 2)], map.rgba[pixel(2, 2)]);
}

TEST(Water, NormalWrapAndInvalidInput) {
  using namespace d3d9;
  Texture height{3, 1, std::vector<uint8_t>(12, 0)};
  height.rgba[8] = 255;
  const auto n = water_normal(height);
  ASSERT_EQ(n.rgba.size(), 12u);
  EXPECT_LT(n.rgba[0], 128); // bright trough on the left wraps to the last texel
  EXPECT_EQ(n.rgba[0], n.rgba[1]);
  EXPECT_GT(n.rgba[4], 128);
  EXPECT_EQ(n.rgba[8], 128);
  EXPECT_EQ(n.rgba[9], 128);
  EXPECT_EQ(n.rgba[11], 255);
  height.rgba.pop_back();
  EXPECT_TRUE(water_normal(height).rgba.empty());
  EXPECT_TRUE(water_normal({}).rgba.empty());
}

} // namespace
} // namespace aurora::gx
