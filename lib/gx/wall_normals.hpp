#pragma once

#include "../gfx/hash.hpp"
#include "planar_normals.hpp"

#include <unordered_map>

namespace aurora::gx {
// One FIFO consumer. Ordinary GX strips and optimised display lists must see
// the same neighbours, but retain their original submissions and indices.
class WallNormals {
  std::unordered_map<uint64_t, std::vector<PlanarNormalOverride>> cache;
  size_t cachedEdits{};

  static d3d9::Vertex& base(d3d9::Draw& draw, size_t i) {
    return draw.secondary ? draw.secondary->vertices[i].base : draw.vertices[i];
  }

public:
  void apply(std::span<d3d9::Draw> draws) {
    if (draws.empty()) return;
    size_t count = 0;
    Hasher hash;
    for (auto& draw : draws) {
      const auto n = draw.vertex_count();
      if (draw.palette || draw.modelView != draws.front().modelView || n > 65536 - count) return;
      count += n;
      // Hash only immutable detector inputs. Never key by object address,
      // camera, material animation or original display list lifetime.
      hash.update(n);
      hash.update(draw.indices.size());
      hash.update(draw.indices.data(), draw.indices.size() * sizeof(uint16_t));
      for (size_t i = 0; i < n; ++i) hash.update(&base(draw, i), offsetof(d3d9::Vertex, color));
    }
    const auto key = hash.digest();
    auto it = cache.find(key);
    if (it == cache.end()) {
      std::vector<d3d9::Vertex> vertices;
      std::vector<uint16_t> indices;
      vertices.reserve(count);
      for (auto& draw : draws) {
        for (auto i : draw.indices) indices.push_back(static_cast<uint16_t>(vertices.size() + i));
        for (size_t i = 0; i < draw.vertex_count(); ++i) vertices.push_back(base(draw, i));
      }
      auto edits = planar_normal_overrides(vertices, indices);
      if (cache.size() >= 256 || cachedEdits + edits.size() > 262144) {
        cache.clear();
        cachedEdits = 0;
      }
      cachedEdits += edits.size();
      it = cache.emplace(key, std::move(edits)).first;
    }
    const auto& edits = it->second;
    auto edit = edits.begin();
    size_t offset = 0;
    for (auto& draw : draws) {
      const size_t end = offset + draw.vertex_count();
      while (edit != edits.end() && edit->vertex < end) {
        auto& v = base(draw, edit->vertex - offset);
        v.nx = edit->nx;
        v.ny = edit->ny;
        v.nz = edit->nz;
        ++edit;
      }
      offset = end;
    }
  }
};
} // namespace aurora::gx
