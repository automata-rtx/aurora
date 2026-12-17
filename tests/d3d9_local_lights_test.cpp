#include <gtest/gtest.h>
#include "d3d9/local_lights.hpp"
#include "d3d9/twilight_lights.hpp"

namespace aurora::d3d9 {
namespace {
struct Calls {
  unsigned adds{}, updates{}, removes{};
  remixapi_SceneLightHandle updated{}, removed{};
  remixapi_Float3D radiance{};
  remixapi_LightInfoSphereEXT sphere{};
  remixapi_LightInfoDistantEXT distant{};
  TwilightLightExt extra{};
  bool twilight{};
  bool fail{};

  void capture(const remixapi_LightInfo* info) {
    ASSERT_EQ(info->sType, REMIXAPI_STRUCT_TYPE_LIGHT_INFO);
    ASSERT_NE(info->pNext, nullptr);
    if (twilight) {
      distant = *static_cast<const remixapi_LightInfoDistantEXT*>(info->pNext);
      ASSERT_EQ(distant.sType, REMIXAPI_STRUCT_TYPE_LIGHT_INFO_DISTANT_EXT);
      ASSERT_NE(distant.pNext, nullptr);
      extra = *static_cast<const TwilightLightExt*>(distant.pNext);
      EXPECT_EQ(extra.sType, 0x44534c31u);
      EXPECT_EQ(extra.pNext, nullptr);
      radiance = info->radiance;
      return;
    }
    sphere = *static_cast<const remixapi_LightInfoSphereEXT*>(info->pNext);
    ASSERT_EQ(sphere.sType, REMIXAPI_STRUCT_TYPE_LIGHT_INFO_SPHERE_EXT);
    radiance = info->radiance;
  }
} calls;

struct RetainedLights : ::testing::Test {
  LocalLights lights;
  AuroraLocalLight lamp{1, 2, 0, 5, 10, -20, 12, 4, 2, 1};
  remixapi_Interface sdk{};

  void SetUp() override {
    calls = {};
    sdk.SceneLightAdd = [](const remixapi_LightInfo* info, remixapi_SceneLightHandle* out) {
      calls.capture(info);
      ++calls.adds;
      if (calls.fail) return REMIXAPI_ERROR_CODE_GENERAL_FAILURE;
      *out = reinterpret_cast<remixapi_SceneLightHandle>(uintptr_t(calls.adds));
      return REMIXAPI_ERROR_CODE_SUCCESS;
    };
    sdk.SceneLightUpdate = [](remixapi_SceneLightHandle id, const remixapi_LightInfo* info) {
      calls.capture(info);
      calls.updated = id;
      ++calls.updates;
      return calls.fail ? REMIXAPI_ERROR_CODE_GENERAL_FAILURE : REMIXAPI_ERROR_CODE_SUCCESS;
    };
    sdk.SceneLightRemove = [](remixapi_SceneLightHandle id) {
      calls.removed = id;
      ++calls.removes;
      return calls.fail ? REMIXAPI_ERROR_CODE_GENERAL_FAILURE : REMIXAPI_ERROR_CODE_SUCCESS;
    };
  }
};

TEST_F(RetainedLights, TwilightSlotsRetireOnOmission) {
  calls.twilight = true;
  TwilightLights room;
  AuroraTwilightLight key{{0, -1, 0}, {1, 2, 3}, 26, {}, 0, 0};
  AuroraTwilightLight fill{{0, 1, 0}, {4, 5, 6}, 45, {-100, -200, 300}, 10000, 24};
  room.submit(0, key);
  room.submit(1, fill);
  room.submit(AURORA_TWILIGHT_LIGHTS, fill);
  EXPECT_EQ(room.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  EXPECT_EQ(calls.adds, 2u);
  EXPECT_EQ(calls.distant.angularDiameterDegrees, 45);
  EXPECT_EQ(calls.distant.direction.y, 1);
  EXPECT_EQ(calls.extra.position[1], -200);
  EXPECT_EQ(calls.extra.attenuationRadius, 10000);
  EXPECT_EQ(calls.extra.visibilityDistance, 24);
  room.begin_frame();
  key.radiance[0] = 7;
  room.submit(0, key);
  EXPECT_EQ(room.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  EXPECT_EQ(calls.radiance.x, 7);
  EXPECT_EQ(calls.extra.attenuationRadius, 0);
  EXPECT_EQ(calls.extra.visibilityDistance, 0);
  EXPECT_EQ(calls.updates, 1u);
  EXPECT_EQ(calls.removes, 1u);
  EXPECT_NE(calls.updated, calls.removed);
  room.begin_frame();
  calls.fail = true;
  EXPECT_NE(room.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  calls.fail = false;
  EXPECT_EQ(room.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  EXPECT_EQ(calls.removes, 3u);
  EXPECT_EQ(calls.updated, calls.removed);
  room.shutdown(sdk);
  EXPECT_EQ(calls.removes, 3u);
}

TEST_F(RetainedLights, TwilightUsesAllSixSlotsAndScopesSpotShaping) {
  TwilightLights room;
  AuroraTwilightLight spot{{0, -1, 0}, {1, 2, 3}, 0, {1, 2, 3}, 0, 0, 45, 30, 0.1f};
  for (unsigned i = 0; i < 6; ++i) room.submit(i, spot);
  EXPECT_EQ(room.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  EXPECT_EQ(calls.adds, 6u);
  EXPECT_EQ(calls.sphere.pNext, nullptr);
  EXPECT_EQ(calls.sphere.position.z, 3);
  EXPECT_EQ(calls.sphere.radius, 45);
  EXPECT_TRUE(calls.sphere.shaping_hasvalue);
  EXPECT_EQ(calls.sphere.shaping_value.direction.y, -1);
  EXPECT_EQ(calls.sphere.shaping_value.coneAngleDegrees, 30);
  EXPECT_EQ(calls.sphere.shaping_value.coneSoftness, 0.1f);
  calls.twilight = true;
  room.begin_frame();
  spot.cutoffDegrees = 91;
  room.submit(0, spot);
  room.submit(5, {{0, -1, 0}, {1, 2, 3}, 50, {}, 0, 24});
  EXPECT_EQ(room.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  EXPECT_EQ(calls.updates, 1u);
  EXPECT_EQ(calls.removes, 5u);
  EXPECT_EQ(calls.extra.visibilityDistance, 24);
  room.shutdown(sdk);
  EXPECT_EQ(calls.removes, 6u);
}

TEST_F(RetainedLights, SnapshotAndStableHandle) {
  lights.submit(&lamp, 1);
  lamp.y += 9;
  lamp.r = 3;
  lights.replay(sdk);
  EXPECT_EQ(calls.sphere.position.y, 10);
  EXPECT_EQ(calls.sphere.radius, 12);
  EXPECT_EQ(calls.radiance.x, 4);
  lights.submit(&lamp, 1);
  lights.replay(sdk);
  EXPECT_EQ(calls.sphere.position.y, 19);
  EXPECT_EQ(calls.radiance.x, 3);
  lights.submit(&lamp, 1);
  lights.replay(sdk);
  lights.replay(sdk); // skipped paint
  EXPECT_EQ(calls.adds, 1u);
  EXPECT_EQ(calls.updates, 1u);
  EXPECT_EQ(calls.removes, 0u);
  lights.submit(nullptr, 0);
  lights.replay(sdk);
  EXPECT_EQ(calls.removes, 1u);
  EXPECT_EQ(calls.removed, calls.updated);
}

TEST_F(RetainedLights, ReorderAndSceneChange) {
  AuroraLocalLight pair[] = {lamp, lamp};
  pair[1].role = 1;
  lights.submit(pair, 2);
  lights.replay(sdk);
  std::swap(pair[0], pair[1]);
  lights.submit(pair, 2);
  lights.replay(sdk);
  EXPECT_EQ(calls.adds, 2u);
  EXPECT_EQ(calls.updates, 0u);
  lamp.scene++;
  lights.submit(&lamp, 1);
  lights.replay(sdk);
  EXPECT_EQ(calls.adds, 3u);
  EXPECT_EQ(calls.removes, 2u);
  lights.shutdown(sdk);
  EXPECT_EQ(calls.removes, 3u);
}

TEST_F(RetainedLights, PartialInterfaceAndTransientFailure) {
  auto incomplete = sdk;
  incomplete.SceneLightUpdate = nullptr;
  lights.submit(&lamp, 1);
  lights.replay(incomplete);
  EXPECT_EQ(calls.adds, 0u);
  calls.fail = true;
  EXPECT_NE(lights.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  calls.fail = false;
  lights.replay(sdk);
  EXPECT_EQ(calls.adds, 2u);
  lamp.g += 1;
  lights.submit(&lamp, 1);
  calls.fail = true;
  EXPECT_NE(lights.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  calls.fail = false;
  lights.replay(sdk);
  EXPECT_EQ(calls.updates, 2u);
  lamp.radius = 0;
  lights.submit(&lamp, 1);
  calls.fail = true;
  EXPECT_NE(lights.replay(sdk), REMIXAPI_ERROR_CODE_SUCCESS);
  calls.fail = false;
  lights.replay(sdk);
  EXPECT_EQ(calls.removes, 2u);
  EXPECT_EQ(calls.removed, calls.updated);
}
} // namespace
} // namespace aurora::d3d9
