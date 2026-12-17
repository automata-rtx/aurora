#include "gx/wall_normals.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

namespace aurora::gx {
namespace {

class PlanarNormals : public ::testing::Test {
protected:
  // A 400 x 400 vertical wall split into two strips at a UV seam. The GX
  // winding points to -Z, while the original normals face the room (+Z).
  // Separate side and floor triangles share positions and tilted normals
  // across the corner but have their own output vertices.
  std::vector<d3d9::Vertex> vertices{
      {0, 0, 0, -.6f, 0, .8f},   {0, 400, 0, -.6f, 0, .8f},  {200, 400, 0, 0, .6f, .8f}, {200, 0, 0, 0, -.6f, .8f},
      {200, 0, 0, 0, -.6f, .8f}, {200, 400, 0, 0, .6f, .8f}, {400, 400, 0, .6f, 0, .8f}, {400, 0, 0, .6f, 0, .8f},
      {0, 400, 0, -.6f, 0, .8f}, {0, 0, 0, -.6f, 0, .8f},    {0, 0, -100, -1, 0, 0},     {0, 0, 0, -.6f, 0, .8f},
      {200, 0, 0, 0, -.6f, .8f}, {200, 0, -100, 0, -1, 0},
  };
  std::vector<uint16_t> indices{0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7, 8, 9, 10, 11, 12, 13};

  void SetUp() override { vertices[2].u = vertices[3].u = 1.f; }

  // Use a separate strip to exercise geometric adjacency independently
  // of the shared output index veto.
  void add_neighbor(uint16_t a, uint16_t b, d3d9::Vertex c) {
    vertices.insert(vertices.end(), {vertices[a], vertices[b], c});
    indices.insert(indices.end(), {14, 15, 16});
  }

  void expect_wall(float nx, float nz) {
    const auto corrections = planar_normal_overrides(vertices, indices);
    std::array<bool, 8> seen{};
    ASSERT_EQ(corrections.size(), seen.size());
    for (const auto& correction : corrections) {
      ASSERT_LT(correction.vertex, seen.size());
      EXPECT_FALSE(seen[correction.vertex]);
      seen[correction.vertex] = true;
      EXPECT_FLOAT_EQ(correction.nx, nx);
      EXPECT_FLOAT_EQ(correction.ny, 0.f);
      EXPECT_FLOAT_EQ(correction.nz, nz);
    }
  }
};

TEST_F(PlanarNormals, JoinsExactEdgesAcrossStripsAndLeavesAdjacentFacesAlone) { expect_wall(0.f, 1.f); }

TEST_F(PlanarNormals, ScopeAcrossDrawsPreservesIndicesColorsAndBothUVSets) {
  WallNormals cache;
  for (int frame = 0; frame < 3; ++frame) {
    // First two frames differ only in material animation. The last replaces
    // the corner geometry while retaining the draw sizes and allocation sites.
    if (frame == 2) vertices[8].x = -1.f;
    std::array<d3d9::Draw, 2> draws;
    auto& a = draws[0];
    auto& b = draws[1];
    a.vertices.assign(vertices.begin(), vertices.begin() + 4);
    a.indices.assign(indices.begin(), indices.begin() + 6);
    b.secondary = std::make_unique<d3d9::SecondaryTexture>();
    for (size_t i = 4; i < vertices.size(); ++i)
      b.secondary->vertices.push_back({vertices[i], float(i), float(frame)});
    for (size_t i = 6; i < indices.size(); ++i) b.indices.push_back(indices[i] - 4);
    a.vertices[1].color = 0x8899aabb;
    a.vertices[1].u = float(frame);
    const auto ia = a.indices, ib = b.indices;
    cache.apply(draws);
    EXPECT_EQ(a.indices, ia);
    EXPECT_EQ(b.indices, ib);
    ASSERT_EQ(a.vertices.size(), 4u);
    ASSERT_EQ(b.secondary->vertices.size(), vertices.size() - 4);
    EXPECT_EQ(a.vertices[1].color, 0x8899aabbu);
    EXPECT_EQ(a.vertices[1].u, float(frame));
    for (size_t i = 0; i < vertices.size(); ++i) {
      const auto& v = i < 4 ? a.vertices[i] : b.secondary->vertices[i - 4].base;
      EXPECT_EQ(v.x, vertices[i].x);
      EXPECT_EQ(v.y, vertices[i].y);
      EXPECT_EQ(v.z, vertices[i].z);
      const bool corrected = i < 8 && frame != 2;
      EXPECT_EQ(v.nx, corrected ? 0.f : vertices[i].nx);
      EXPECT_EQ(v.ny, corrected ? 0.f : vertices[i].ny);
      EXPECT_EQ(v.nz, corrected ? 1.f : vertices[i].nz);
      if (i >= 4) {
        EXPECT_EQ(b.secondary->vertices[i - 4].u, float(i));
        EXPECT_EQ(b.secondary->vertices[i - 4].v, float(frame));
      }
    }
  }
}

TEST_F(PlanarNormals, PreservesHemisphereOnNegativeXWall) {
  for (auto& v : vertices) {
    const auto src = v;
    v.x = 2000.f - src.z;
    v.z = src.x;
    v.nx = -src.nz;
    v.nz = src.nx;
  }
  expect_wall(-1.f, 0.f);
}

TEST_F(PlanarNormals, NeverChangesAnIndexUsedByAnotherFace) {
  indices[13] = 0; // Side triangle now uses the wall vertex directly.
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, PreservesASmoothBendEvenWithTwoSquareCornersElsewhere) {
  // A broad planar panel can still be part of a curved surface. Extend
  // its right edge at a shallow angle like the adjacent facet of a cylinder.
  add_neighbor(7, 6, {600, 0, -60, .8f, 0, .6f});
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, NearbyButDisconnectedEdgesDoNotCountAsJoins) {
  vertices[8].x = -.125f;
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, RejectsThreeFacesOnOneGeometricEdge) {
  add_neighbor(2, 3, {200, 0, 100, 1, 0, 0});
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, HardEdgesAloneDoNotProveSmoothingAcrossCorners) {
  for (unsigned i = 8; i < vertices.size(); ++i) {
    vertices[i].nx = i < 11 ? -1.f : 0.f;
    vertices[i].ny = i < 11 ? 0.f : -1.f;
    vertices[i].nz = 0.f;
  }
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, RequiresTiltAtDistinctPositionsAcrossUVSeams) {
  for (auto& v : vertices) {
    if (v.x == 200.f && v.y == 0.f && v.z == 0.f)
      continue;
    v.nx = v.ny = 0.f;
    v.nz = 1.f;
  }
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, SmallDecorativePanelsRemainSmooth) {
  for (auto& v : vertices) {
    v.x *= .25f;
    v.y *= .25f;
  }
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

TEST_F(PlanarNormals, IrregularOutlineVetoesAnOtherwiseEligiblePatch) {
  vertices[6].y = 260.f; // A long sloping perimeter segment, still exactly planar.
  EXPECT_TRUE(planar_normal_overrides(vertices, indices).empty());
}

} // namespace
} // namespace aurora::gx
