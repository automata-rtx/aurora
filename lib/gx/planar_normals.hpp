#pragma once

#include "../d3d9/backend.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <utility>
#include <vector>

namespace aurora::gx {
struct PlanarNormalOverride {
  uint32_t vertex;
  float nx, ny, nz;
};

namespace planar {
using Point = std::array<double, 3>;

struct Face {
  Point normal{};
  double area{};
  int axis{-1}; // Only vertical constant-X or constant-Z walls are candidates.
  bool visited{};
};

inline Face face(const Point& a, const Point& b, const Point& c) {
  const Point u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
  const Point v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
  Point n{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
  const double length = std::hypot(n[0], n[1], n[2]);
  if (length <= 0.01) return {};
  for (auto& value : n) value /= length;
  int axis = -1;
  if (a[0] == b[0] && b[0] == c[0]) axis = 0;
  if (a[2] == b[2] && b[2] == c[2]) axis = 2;
  return {n, length * 0.5, axis};
}

// Edge handles are offsets into the triangle list. Match exact endpoints even
// across separate GX strips or UV seams. Never weld the submitted vertices.
constexpr size_t Open = SIZE_MAX;
constexpr size_t Ambiguous = SIZE_MAX - 1;
constexpr size_t next(size_t i) { return i % 3 == 2 ? i - 2 : i + 1; }

inline std::vector<size_t> adjacency(std::span<const Point> points, std::span<const uint16_t> indices) {
  std::map<std::pair<Point, Point>, size_t> first;
  std::vector<size_t> neighbour(indices.size(), Open);
  for (size_t i = 0; i < indices.size(); ++i) {
    const auto& a = points[indices[i]];
    const auto& b = points[indices[next(i)]];
    auto [it, inserted] = first.emplace(std::minmax(a, b), i);
    if (inserted) continue;
    const size_t j = it->second;
    if (neighbour[j] == Open) {
      neighbour[i] = j;
      neighbour[j] = i;
    } else {
      // Three or more faces make both the plane and its boundary unreliable.
      if (neighbour[j] != Ambiguous) neighbour[neighbour[j]] = Ambiguous;
      neighbour[j] = neighbour[i] = Ambiguous;
    }
  }
  return neighbour;
}
} // namespace planar

// Run on one complete, rigid architectural group in model space. The caller
// applies these edits to DX9 copies only, after GX texture generation.
inline std::vector<PlanarNormalOverride> planar_normal_overrides(std::span<const d3d9::Vertex> vertices,
                                                               std::span<const uint16_t> indices) {
  using namespace planar;
  if (indices.size() < 9 || indices.size() % 3 != 0 || vertices.size() > 65536) return {};
  std::vector<Point> points, normals;
  points.reserve(vertices.size());
  normals.reserve(vertices.size());
  for (const auto& v : vertices) {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return {};
    const double length = std::hypot(double(v.nx), double(v.ny), double(v.nz));
    if (!std::isfinite(length) || length == 0) return {};
    points.push_back({v.x, v.y, v.z});
    normals.push_back({v.nx / length, v.ny / length, v.nz / length});
  }
  std::vector<size_t> uses(vertices.size()), patchUses(vertices.size());
  for (const auto index : indices) {
    if (index >= vertices.size()) return {};
    ++uses[index];
  }
  std::vector<Face> faces;
  faces.reserve(indices.size() / 3);
  for (size_t i = 0; i < indices.size(); i += 3) {
    faces.push_back(face(points[indices[i]], points[indices[i + 1]], points[indices[i + 2]]));
  }
  const auto neighbour = adjacency(points, indices);

  std::vector<PlanarNormalOverride> edits;
  std::vector<size_t> patch;
  std::vector<uint16_t> touched;
  for (size_t seed = 0; seed < faces.size(); ++seed) {
    auto& root = faces[seed];
    if (root.visited || root.axis < 0) continue;
    root.visited = true;
    const int axis = root.axis, horizontal = 2 - axis;
    // GX winding can oppose the normals. Require one consistent hemisphere.
    const float sign = normals[indices[seed * 3]][axis] < 0 ? -1.f : 1.f;
    Point low = points[indices[seed * 3]], high = low;
    double area = 0, perimeter = 0, straight = 0;
    bool valid = true, horizontalJoin = false, verticalJoin = false;
    std::set<Point> tilted, smoothed;
    touched.clear();
    patch.assign(1, seed);
    // Finish the whole component even after a veto, so a smaller subset
    // cannot qualify later by starting at the opposite end of a strip.
    for (size_t f = 0; f < patch.size(); ++f) {
      const size_t start = patch[f] * 3;
      area += faces[patch[f]].area;
      for (size_t i = start; i < start + 3; ++i) {
        const auto index = indices[i];
        const auto& a = points[index];
        const auto& b = points[indices[next(i)]];
        if (patchUses[index]++ == 0) touched.push_back(index);
        for (int k : {horizontal, 1}) {
          low[k] = std::min(low[k], a[k]);
          high[k] = std::max(high[k], a[k]);
        }
        const double alignment = sign * normals[index][axis];
        if (alignment < 0.25) valid = false;
        if (alignment < 0.906307787) tilted.insert(a); // More than 25 degrees.

        const size_t j = neighbour[i];
        const double dx = std::abs(a[horizontal] - b[horizontal]), dy = std::abs(a[1] - b[1]);
        if (j == Ambiguous) {
          valid = false;
          continue;
        }
        if (j != Open) {
          auto& other = faces[j / 3];
          if (other.axis == axis) {
            // Opposing winding or overlapping coplanar faces are ambiguous.
            if (other.normal[axis] * root.normal[axis] < 0 || a == points[indices[j]]) valid = false;
            if (!other.visited) {
              other.visited = true;
              patch.push_back(j / 3);
            }
            continue;
          }
          // Only right-angle returns are evidence of a hard corner. Veto
          // shallow joins (curvature), bevels and degenerate neighbours.
          if (!other.area || std::abs(other.normal[axis]) >= 0.1) valid = false;
          horizontalJoin |= dy < 1 && dx >= 1;
          verticalJoin |= dx < 1 && dy >= 1;
          for (size_t k : {i, next(i)}) {
            const auto p = indices[k];
            const auto q = points[p] == points[indices[j]] ? indices[j] : indices[next(j)];
            if (normals[p] == normals[q]) smoothed.insert(points[p]);
          }
        }
        const double length = std::hypot(dx, dy);
        perimeter += length;
        if (std::min(dx, dy) <= std::max(0.125, 0.01 * length)) straight += length;
      }
    }
    for (auto index : touched) {
      // A shared output index cannot receive two normals without splitting
      // the mesh and changing its Remix replacement identity.
      if (patchUses[index] != uses[index]) valid = false;
      patchUses[index] = 0;
    }
    const double width = high[horizontal] - low[horizontal], height = high[1] - low[1];
    if (!valid || !horizontalJoin || !verticalJoin || smoothed.size() < 2 || tilted.size() < 2 ||
        patch.size() < 3 || width < 250 || height < 250 || area < 90000 || area < 0.55 * width * height ||
        straight < 0.95 * perimeter) continue;
    for (auto index : touched) {
      if (normals[index][axis] * sign < 1.0) {
        edits.push_back({index, axis == 0 ? sign : 0.f, 0.f, axis == 2 ? sign : 0.f});
      }
    }
  }
  std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) { return a.vertex < b.vertex; });
  return edits;
}
} // namespace aurora::gx
