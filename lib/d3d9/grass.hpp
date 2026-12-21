#pragma once

#include "sdk_fog.hpp"

#include <aurora/d3d9.h>
#include <remix/remix_c.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace aurora::d3d9 {

// Retained SDK assets belong to one device registration. Each mesh binds its
// material at creation. Keep both settings cached so toggles never invalidate
// handles referenced by earlier frames on the Remix command stream.
class Grass {
  struct Group {
    remixapi_MeshHandle mesh{};
    std::vector<remixapi_Transform> transforms;
    SdkFogBatch fog;
  };
  struct Material {
    remixapi_MaterialHandle handle{};
    Group groups[3][2][3]; // quality, cut, variant
  };
  Material materials[2];
  remixapi_TextureHandle texture{};
  bool collecting{}, failed{};

  bool prepare_material(const remixapi_Interface& sdk, const wchar_t* path, bool scattering) {
    if (!texture && (!path || sdk.CreateTextureFromFile(path, &texture) != REMIXAPI_ERROR_CODE_SUCCESS || !texture))
      return false;
    auto& handle = materials[scattering].handle;
    if (handle) return true;
    remixapi_MaterialInfoOpaqueSubsurfaceEXT thin{};
    thin.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_SUBSURFACE_EXT;
    thin.subsurfaceMeasurementDistance = .45f;
    thin.subsurfaceTransmittanceColor = {.30f, .45f, .16f};
    thin.subsurfaceSingleScatteringAlbedo = {.38f, .65f, .18f};
    thin.subsurfaceVolumetricAnisotropy = .10f;
    remixapi_MaterialInfoOpaqueEXT opaque{};
    opaque.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO_OPAQUE_EXT;
    if (scattering) opaque.pNext = &thin;
    opaque.albedoConstant = {1.f, 1.f, 1.f};
    opaque.opacityConstant = 1.f;
    opaque.roughnessConstant = .78f;
    opaque.alphaTestType = 7; // Always. Coverage comes from the triangles.
    remixapi_MaterialInfo info{};
    info.sType = REMIXAPI_STRUCT_TYPE_MATERIAL_INFO;
    info.pNext = &opaque;
    info.hash = 0x4b555341424c4400ull + scattering; // KUSABLD, separate SDK handles
    info.albedoTexture = texture;
    info.spriteSheetRow = info.spriteSheetCol = 1;
    info.filterMode = 1;
    info.wrapModeU = 1;
    info.wrapModeV = 0;
    return sdk.CreateMaterial(&info, &handle) == REMIXAPI_ERROR_CODE_SUCCESS && handle;
  }

  static bool prepare_mesh(const remixapi_Interface& sdk, const AuroraGrassMesh& mesh,
                           remixapi_MaterialHandle material, remixapi_MeshHandle& handle) {
    if (!mesh.vertices || !mesh.indices || !mesh.vertexCount || !mesh.indexCount || mesh.indexCount % 3 ||
        *std::max_element(mesh.indices, mesh.indices + mesh.indexCount) >= mesh.vertexCount)
      return false;
    std::vector<remixapi_HardcodedVertex> vertices(mesh.vertexCount);
    for (unsigned i = 0; i < mesh.vertexCount; ++i) {
      auto& v = vertices[i];
      const auto& p = mesh.vertices[i];
      v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
      v.normal[0] = p.nx; v.normal[1] = p.ny; v.normal[2] = p.nz;
      v.texcoord[0] = p.u;
      v.texcoord[1] = p.v * .5f; // Lower half of the DDS repeats the root texels.
      v.color = 0xffffffffu;
    }
    remixapi_MeshInfoSurfaceTriangles surface{};
    surface.vertices_values = vertices.data();
    surface.vertices_count = mesh.vertexCount;
    surface.indices_values = mesh.indices;
    surface.indices_count = mesh.indexCount;
    surface.material = material;
    remixapi_MeshInfo info{};
    info.sType = REMIXAPI_STRUCT_TYPE_MESH_INFO;
    info.surfaces_values = &surface;
    info.surfaces_count = 1;
    return sdk.CreateMesh(&info, &handle) == REMIXAPI_ERROR_CODE_SUCCESS && handle;
  }

  static unsigned variant(const remixapi_Transform& t) {
    // Use the fixed root rather than submission order, which changes with culling.
    const auto x = uint32_t(std::lround(t.matrix[0][3]));
    const auto z = uint32_t(std::lround(t.matrix[2][3]));
    const auto h = x * 0x9e3779b9u ^ z * 0x85ebca6bu;
    return (h ^ (h >> 16)) % 3;
  }

  template<class F> void each_group(F visit) {
    for (auto& material : materials)
      for (auto& quality : material.groups)
        for (auto& family : quality)
          for (auto& group : family) visit(group);
  }

public:
  static bool supported(const remixapi_Interface& sdk) {
    return sdk.CreateTextureFromFile && sdk.DestroyTexture && sdk.CreateMaterial && sdk.DestroyMaterial &&
           sdk.CreateMesh && sdk.DestroyMesh && sdk.DrawInstance;
  }
  bool available() const { return collecting && !failed; }
  bool needs_texture() const { return !texture; }

  void begin_frame() {
    each_group([](Group& group) {
      group.transforms.clear();
      group.fog.clear();
    });
    collecting = true;
  }

  bool queue(const remixapi_Interface& sdk, const wchar_t* path, unsigned quality, bool scattering, bool cut,
             const AuroraGrassMesh* meshes, unsigned variants, const float* world, unsigned count,
             uint32_t fogToken = 0) {
    if (!available() || !supported(sdk) || quality < 1 || quality > 3 || variants != (quality == 1 ? 1u : 3u) ||
        !meshes || !world || !count) return false;
    auto& material = materials[scattering];
    auto& groups = material.groups[quality - 1][cut];
    if (!prepare_material(sdk, path, scattering)) {
      failed = true;
      return false;
    }
    // Accept a whole packet or none. A later failure must still replay previously accepted groups.
    for (unsigned v = 0; v < variants; ++v) {
      if (!groups[v].mesh && !prepare_mesh(sdk, meshes[v], material.handle, groups[v].mesh)) {
        failed = true;
        return false;
      }
    }
    static_assert(sizeof(remixapi_Transform) == 12 * sizeof(float));
    for (unsigned i = 0; i < count; ++i) {
      remixapi_Transform t;
      std::memcpy(t.matrix, world + 12 * i, sizeof(t.matrix));
      groups[variants == 1 ? 0 : variant(t)].transforms.push_back(t);
    }
    for (unsigned v = 0; v < variants; ++v)
      groups[v].fog.append(static_cast<uint32_t>(groups[v].transforms.size()), fogToken);
    return true;
  }

  bool replay(const remixapi_Interface& sdk, DrawInstanceFogV1 drawFog = nullptr,
              const FogV1* (*resolve)(uint32_t) = nullptr) {
    if (!collecting) return true;
    collecting = false;
    bool success = true;
    each_group([&](Group& group) {
      if (group.transforms.empty()) return;
      remixapi_InstanceInfoGpuInstancingEXT inst{};
      inst.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO_GPU_INSTANCING_EXT;
      inst.instanceTransforms_values = group.transforms.data();
      inst.instanceTransforms_count = static_cast<uint32_t>(group.transforms.size());
      remixapi_InstanceInfo draw{};
      draw.sType = REMIXAPI_STRUCT_TYPE_INSTANCE_INFO;
      draw.pNext = &inst;
      draw.mesh = group.mesh;
      draw.doubleSided = 1;
      for (unsigned i = 0; i < 3; ++i) draw.transform.matrix[i][i] = 1.f;
      if (group.fog.submit(sdk, draw, drawFog, resolve) != REMIXAPI_ERROR_CODE_SUCCESS) success = false;
    });
    if (!success) failed = true;
    return success;
  }

  void shutdown(const remixapi_Interface& sdk) {
    each_group([&](Group& group) { if (group.mesh) sdk.DestroyMesh(group.mesh); });
    for (auto& material : materials)
      if (material.handle) sdk.DestroyMaterial(material.handle);
    if (texture) sdk.DestroyTexture(texture);
    *this = Grass{};
  }
};
} // namespace aurora::d3d9
