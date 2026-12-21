#include <gtest/gtest.h>
#include "../lib/d3d9/grass.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace aurora::d3d9 {
namespace {
constexpr AuroraGrassVertex vertices[] = {
    {0, 0, 0, 0, 1, 0, 0, 1}, {1, 0, 0, 0, 1, 0, 1, 1}, {0, 1, 0, 0, 1, 0, .5f, 0}};
constexpr unsigned indices[] = {0, 1, 2};
constexpr AuroraGrassMesh triangle{vertices, 3, indices, 3};
constexpr AuroraGrassMesh meshes[] = {triangle, triangle, triangle};
constexpr auto success = REMIXAPI_ERROR_CODE_SUCCESS;
constexpr auto failure = REMIXAPI_ERROR_CODE_GENERAL_FAILURE;

struct Calls {
  unsigned textures{}, materials{}, meshCount{}, draws{};
  remixapi_TextureHandle texture{};
  std::map<remixapi_MaterialHandle, bool> thin;
  std::map<remixapi_MeshHandle, remixapi_MaterialHandle> material;
  std::set<uint64_t> hashes;
  std::map<int, remixapi_MeshHandle> clumps;
  bool scattering{};
} calls;

struct RemixGrass : ::testing::Test {
  Grass grass;
  remixapi_Interface sdk{};
  std::vector<float> world;

  void SetUp() override {
    calls = {};
    world.resize(1500 * 12);
    for (int i = 0; i < 1500; ++i) {
      auto* m = world.data() + i * 12;
      m[0] = m[5] = m[10] = 1;
      m[3] = float(i - 750);
    }
    sdk.CreateTextureFromFile = [](remixapi_Path path, remixapi_TextureHandle* out) {
      EXPECT_STREQ(path, L"grass.dds");
      EXPECT_EQ(calls.texture, nullptr);
      calls.texture = *out = reinterpret_cast<remixapi_TextureHandle>(uintptr_t(++calls.textures));
      return success;
    };
    sdk.CreateMaterial = [](const remixapi_MaterialInfo* info, remixapi_MaterialHandle* out) {
      EXPECT_EQ(info->albedoTexture, calls.texture);
      EXPECT_NE(info->hash, 0u);
      calls.hashes.insert(info->hash);
      const auto* opaque = static_cast<const remixapi_MaterialInfoOpaqueEXT*>(info->pNext);
      if (!opaque) return failure;
      EXPECT_EQ(opaque->sType, REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT);
      EXPECT_EQ(opaque->opacityConstant, 1.f);
      if (const auto* thin = static_cast<const remixapi_MaterialInfoOpaqueSubsurfaceEXT*>(opaque->pNext)) {
        EXPECT_EQ(thin->sType, REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_SUBSURFACE_EXT);
        EXPECT_EQ(thin->subsurfaceMeasurementDistance, .45f);
        EXPECT_FALSE(thin->subsurfaceDiffusionProfile);
      }
      *out = reinterpret_cast<remixapi_MaterialHandle>(uintptr_t(++calls.materials));
      calls.thin[*out] = opaque->pNext != nullptr;
      return success;
    };
    sdk.CreateMesh = [](const remixapi_MeshInfo* info, remixapi_MeshHandle* out) {
      if (info->surfaces_count != 1 || !info->surfaces_values) return failure;
      const auto& s = info->surfaces_values[0];
      EXPECT_EQ(s.vertices_count, 3u);
      EXPECT_EQ(s.indices_count, 3u);
      EXPECT_EQ(s.vertices_values[0].texcoord[1], .5f);
      EXPECT_EQ(s.vertices_values[2].texcoord[0], .5f);
      EXPECT_EQ(s.vertices_values[2].normal[1], 1.f);
      EXPECT_EQ(calls.thin.count(s.material), 1u);
      *out = reinterpret_cast<remixapi_MeshHandle>(uintptr_t(++calls.meshCount));
      calls.material[*out] = s.material;
      return success;
    };
    sdk.DrawInstance = [](const remixapi_InstanceInfo* info) {
      ++calls.draws;
      EXPECT_TRUE(info->doubleSided);
      EXPECT_EQ(calls.thin.at(calls.material.at(info->mesh)), calls.scattering);
      const auto* inst = static_cast<const remixapi_InstanceInfoGpuInstancingEXT*>(info->pNext);
      if (!inst || !inst->instanceTransforms_count || !inst->instanceTransforms_values) return failure;
      EXPECT_EQ(inst->sType, REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_GPU_INSTANCING_EXT);
      for (unsigned i = 0; i < inst->instanceTransforms_count; ++i) {
        const auto& m = inst->instanceTransforms_values[i].matrix;
        EXPECT_EQ(m[1][1], 1.f);
        EXPECT_TRUE(calls.clumps.emplace(int(m[0][3]), info->mesh).second);
      }
      return success;
    };
    sdk.DestroyMesh = [](remixapi_MeshHandle mesh) {
      EXPECT_EQ(calls.material.erase(mesh), 1u);
      return success;
    };
    sdk.DestroyMaterial = [](remixapi_MaterialHandle material) {
      for (const auto& [mesh, binding] : calls.material) EXPECT_NE(binding, material);
      EXPECT_EQ(calls.thin.erase(material), 1u);
      return success;
    };
    sdk.DestroyTexture = [](remixapi_TextureHandle texture) {
      EXPECT_TRUE(calls.thin.empty());
      EXPECT_EQ(calls.texture, texture);
      calls.texture = nullptr;
      return success;
    };
  }

  void TearDown() override {
    grass.shutdown(sdk);
    EXPECT_TRUE(calls.material.empty());
    EXPECT_TRUE(calls.thin.empty());
    EXPECT_EQ(calls.texture, nullptr);
  }

  bool queue(unsigned quality, bool scattering, bool cut = false, unsigned start = 0, unsigned count = 1,
             uint32_t fogToken = 0) {
    calls.scattering = scattering;
    return grass.queue(sdk, calls.texture ? nullptr : L"grass.dds", quality, scattering, cut, meshes,
                       quality == 1 ? 1 : 3, world.data() + start * 12, count, fogToken);
  }
};

constexpr FogV1 roomA{2, 0x9b738d, 1.f / 3000.f, 0.f, 1.f, 1.f};
constexpr FogV1 roomB{2, 0x9b738d, 1.f / 51000.f, 0.f, 1.f, 9000.f / 51000.f};
const FogV1* resolveRoom(uint32_t token) {
  EXPECT_NE(token, 0u);
  if (token == 1 || token == 2) return &roomA;
  if (token == 3) return &roomB;
  return nullptr;
}

TEST_F(RemixGrass, MixedRoomFogPreservesOneDrawPerVariantAndExactTransformOrder) {
  grass.begin_frame();
  ASSERT_TRUE(queue(3, true, false, 0, 300, 1));
  ASSERT_TRUE(queue(3, true, false, 300, 200, 2)); // Different packet, identical room state.
  ASSERT_TRUE(queue(3, true, false, 500, 100, 0));
  ASSERT_TRUE(queue(3, true, false, 600, 100, 99)); // Unresolved token also stays clear.
  ASSERT_TRUE(queue(3, true, false, 700, 400, 3)); // Same colour, different distances.
  ASSERT_TRUE(queue(3, true, false, 1100, 1, 1)); // Only one variant gets this packet.
  ASSERT_TRUE(queue(3, true, false, 1101, 99, 1));
  ASSERT_TRUE(queue(3, true, true, 1200, 300, 3));
  auto drawFog = [](const remixapi_InstanceInfo* info, const SdkFogRangeV1* ranges, uint32_t count) {
    const auto* inst = static_cast<const remixapi_InstanceInfoGpuInstancingEXT*>(info->pNext);
    if (!inst || !inst->instanceTransforms_count || !ranges) return failure;
    ++calls.draws;
    const auto* transforms = inst->instanceTransforms_values;
    const bool cut = transforms[0].matrix[0][3] >= 450.f;
    EXPECT_EQ(count, cut ? 1u : 4u);
    uint32_t start = 0;
    for (uint32_t j = 0; j < count; ++j) {
      const auto& range = ranges[j];
      if (range.endExclusive <= start || range.endExclusive > inst->instanceTransforms_count) return failure;
      for (; start < range.endExclusive; ++start) {
        const int id = int(transforms[start].matrix[0][3]) + 750;
        EXPECT_TRUE(calls.clumps.emplace(id, info->mesh).second);
        EXPECT_EQ(id >= 1200, cut);
        const auto expected = id < 500 ? roomA : id < 700 ? FogV1{} : id < 1100 || cut ? roomB : roomA;
        EXPECT_EQ(range.fog, expected);
      }
    }
    EXPECT_EQ(start, inst->instanceTransforms_count);
    return success;
  };
  ASSERT_TRUE(grass.replay(sdk, drawFog, resolveRoom));
  EXPECT_EQ(calls.clumps.size(), 1500u);
  EXPECT_EQ(calls.draws, 6u);
  EXPECT_EQ(calls.meshCount, 6u);
}

TEST_F(RemixGrass, MissingExportOrOffPacketsUseStockSubmissionWithoutStaleFog) {
  auto failFog = [](const remixapi_InstanceInfo*, const SdkFogRangeV1*, uint32_t) { return failure; };
  grass.begin_frame();
  ASSERT_TRUE(queue(1, false, false, 0, 5, 1));
  ASSERT_TRUE(grass.replay(sdk, nullptr, resolveRoom));
  grass.begin_frame();
  ASSERT_TRUE(queue(1, false, false, 5, 1, 0));
  ASSERT_TRUE(queue(1, false, false, 6, 1, 99));
  ASSERT_TRUE(grass.replay(sdk, failFog, resolveRoom));
  grass.begin_frame();
  ASSERT_TRUE(queue(1, false, false, 7, 1, 1));
  ASSERT_TRUE(grass.replay(sdk, failFog, nullptr));
  EXPECT_EQ(calls.draws, 3u);
  EXPECT_EQ(calls.clumps.size(), 8u);

  grass.begin_frame();
  ASSERT_TRUE(queue(1, false, false, 8, 1, 1));
  EXPECT_FALSE(grass.replay(sdk, failFog, resolveRoom));
  EXPECT_EQ(calls.draws, 3u); // No duplicate submission after an SDK error.
  grass.begin_frame();
  EXPECT_FALSE(queue(1, false));
}

TEST_F(RemixGrass, LiveSwitchesReuseOnlyMatchingMaterialsAndTemplates) {
  std::set<remixapi_MeshHandle> handles;
  for (int pass = 0; pass < 2; ++pass) {
    for (unsigned quality : {3u, 1u, 2u}) {
      for (bool scattering : {true, false}) {
        calls.clumps.clear();
        calls.draws = 0;
        grass.begin_frame();
        ASSERT_TRUE(queue(quality, scattering, false, 0, 1300));
        ASSERT_TRUE(queue(quality, scattering, true, 1300, 200));
        ASSERT_TRUE(grass.replay(sdk));
        grass.replay(sdk);
        EXPECT_EQ(calls.clumps.size(), 1500u);
        EXPECT_EQ(calls.draws, quality == 1 ? 2u : 6u);
        for (const auto& [id, mesh] : calls.clumps) handles.insert(mesh);
      }
    }
    EXPECT_EQ(calls.textures, 1u);
    EXPECT_EQ(calls.materials, 2u);
    EXPECT_EQ(calls.hashes.size(), 2u);
    EXPECT_EQ(calls.meshCount, 28u); // (1 + 3 + 3) variants × standing/cut × plain/thin
    EXPECT_EQ(handles.size(), 28u);
  }
}

TEST_F(RemixGrass, SnapshotsTransformsAndAssignsVariantsByPosition) {
  grass.begin_frame();
  ASSERT_TRUE(queue(3, true, false, 0, 100));
  std::swap_ranges(world.begin(), world.begin() + 12, world.begin() + 99 * 12);
  world[3] = 9000;
  ASSERT_TRUE(grass.replay(sdk));
  ASSERT_EQ(calls.clumps.size(), 100u);
  EXPECT_FALSE(calls.clumps.count(9000));
  const auto original = calls.clumps;
  world[3] = -651;
  calls.clumps.clear();
  grass.begin_frame();
  ASSERT_TRUE(queue(3, true, false, 0, 100));
  ASSERT_TRUE(grass.replay(sdk));
  EXPECT_EQ(calls.clumps, original);

  grass.begin_frame();
  ASSERT_TRUE(queue(1, false));
  grass.begin_frame(); // Skip replay, then render a frame without any grass.
  calls.clumps.clear();
  grass.replay(sdk);
  EXPECT_TRUE(calls.clumps.empty());
}

TEST_F(RemixGrass, StartupFailureFallsBackUntilShutdown) {
  const auto create = sdk.CreateMesh;
  sdk.CreateMesh = [](const remixapi_MeshInfo*, remixapi_MeshHandle*) { return failure; };
  grass.begin_frame();
  EXPECT_FALSE(queue(3, true));
  sdk.CreateMesh = create;
  grass.begin_frame();
  EXPECT_FALSE(queue(1, false));
  grass.replay(sdk);
  EXPECT_EQ(calls.draws, 0u);
  grass.shutdown(sdk);
  grass.begin_frame();
  ASSERT_TRUE(queue(1, false));
  EXPECT_TRUE(grass.replay(sdk));
  EXPECT_EQ(calls.draws, 1u);
}

TEST_F(RemixGrass, RejectsIncompleteInterfaceAndDoesNotDropAcceptedGroups) {
  grass.begin_frame();
  const auto destroy = sdk.DestroyTexture;
  sdk.DestroyTexture = nullptr;
  EXPECT_FALSE(queue(3, true));
  EXPECT_EQ(calls.textures, 0u);
  sdk.DestroyTexture = destroy;
  ASSERT_TRUE(queue(1, true));
  constexpr unsigned invalid[] = {0, 1, 3};
  AuroraGrassMesh broken[] = {triangle, triangle, {vertices, 3, invalid, 3}};
  EXPECT_FALSE(grass.queue(sdk, nullptr, 3, true, true, broken, 3, world.data() + 12, 100));
  EXPECT_TRUE(grass.replay(sdk));
  EXPECT_EQ(calls.draws, 1u);
  EXPECT_EQ(calls.clumps.size(), 1u);
  EXPECT_EQ(calls.clumps.count(-750), 1u);
}

TEST_F(RemixGrass, DrawFailureFallsBackUntilShutdown) {
  const auto draw = sdk.DrawInstance;
  sdk.DrawInstance = [](const remixapi_InstanceInfo*) { return failure; };
  grass.begin_frame();
  ASSERT_TRUE(queue(1, false));
  EXPECT_FALSE(grass.replay(sdk));
  sdk.DrawInstance = draw;
  grass.begin_frame();
  EXPECT_FALSE(queue(3, true));
  grass.shutdown(sdk);
  grass.begin_frame();
  ASSERT_TRUE(queue(3, true));
  EXPECT_TRUE(grass.replay(sdk));
  EXPECT_EQ(calls.draws, 1u);
}
} // namespace
} // namespace aurora::d3d9
