#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#include <aurora/d3d9.h>

struct SDL_Window;
struct IDirect3DDevice9Ex;

namespace aurora::d3d9 {
// Mathematical row-major matrices acting on column vectors. Transpose once at D3D9 submission.
using Matrix = std::array<float, 16>;
inline constexpr Matrix Identity{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};

struct Vertex {
  float x{}, y{}, z{};
  float nx{}, ny{}, nz{1.f};
  uint32_t color{0xffffffff}; // ARGB
  float u{}, v{};
};
struct Texture {
  uint32_t width{}, height{};
  std::vector<uint8_t> rgba;
};
struct TextureStage {
  std::shared_ptr<const Texture> texture;
  Matrix uvTransform{Identity};
  uint32_t wrapS{}, wrapT{}; // GX wrap
  bool linear{true};
  bool projectedUV{};
};
struct DualUVVertex {
  Vertex base;
  float u{}, v{};
};
// A GX selector names one already-composed position matrix. An explicit
// weight lets Remix process the draw through its indexed skinning path.
struct BlendVertex {
  float x, y, z, weight;
  std::array<uint8_t, 4> indices;
  float nx, ny, nz;
  uint32_t color;
  float u, v, u1, v1;
};
enum class BlendPalette : uint8_t { Disabled, Split8, Full10 };

// Older Remix devices report a maximum index of 8 but only upload slots
// 0..7. Require an explicit index 9 or higher for all ten GX slots.
constexpr BlendPalette blend_palette_for_index(unsigned maxIndex) noexcept {
  return maxIndex >= 9 ? BlendPalette::Full10 : maxIndex >= 7 ? BlendPalette::Split8 : BlendPalette::Disabled;
}
struct BlendBatch {
  static constexpr unsigned Capacity = 8;
  std::array<uint8_t, Capacity> slots{};
  unsigned count{}, firstVertex{}, vertexCount{}, firstIndex{}, indexCount{};
};
struct MatrixPalette {
  std::array<Matrix, 10> modelView;
  unsigned count{};
  std::vector<BlendVertex> vertices;
  std::vector<BlendBatch> batches; // Empty when the whole palette fits.
};
// Multiplicative mask sharing the base UVs with its own transform and sampler.
struct ShadeMask {
  TextureStage stage;
  uint32_t map{};
};
// Keep both colours in the particle stream, even when a particular frame
// happens to have a black endpoint. Ordinary meshes keep their original FVF.
struct ParticleVertex {
  float x, y, z;
  float nx, ny, nz;
  uint32_t primary, secondary;
  float u, v;
};
struct ParticleRamp {
  std::vector<ParticleVertex> vertices;
  std::unique_ptr<ShadeMask> mask, indirect;
  float scaleS{}, scaleT{}; // Indirect matrix in texels, before normalization.
  bool batched{};
};
struct CloudBlend {
  uint32_t shadow{}, lit{}; // RGB endpoints, with final opacity in lit.a
  uint8_t weight{};
};
struct UiGlow {
  uint32_t tint{};
  uint8_t firstWeight{}, secondWeight{};
};
struct SecondaryTexture {
  std::optional<UiGlow> uiGlow;
  bool uiMask{}; // square the first sample's alpha and multiply by the second
  std::optional<CloudBlend> cloud;
  bool coverageMasks{}; // both extra samples multiply alpha, preserving base RGB
  bool groundBlend{}; // diffuse alpha selects the base albedo, not opacity
  bool paintedBase{}; // modulate only the first albedo with authored diffuse RGB
  TextureStage stage;
  uint32_t map{}, rgb{};
  std::unique_ptr<ShadeMask> shade;
  std::vector<DualUVVertex> vertices;
};
enum class TintInput : uint8_t { Texture, RasterAlpha, RasterColor, Constant };
enum class WaterRole : uint8_t { None, Murk, Shimmer, Additive };
enum class WaterVariant : uint8_t { Default, VertexMurk, RasterAlpha, ScaledRaster };
struct TextureTint {
  uint32_t low{}, high{}; // RGB at black and white texels
  uint8_t diffuseScale{}; // 0 skips the subsequent raster colour multiply
  uint32_t subtract{}; // signed TEV offset applied after interpolation
  TintInput input{}; // Constant selects high directly, independent of texture coverage
};
struct Draw {
  // Exactly one vertex stream is populated. Ordinary draws retain the TEX1 stride.
  std::vector<Vertex> vertices;
  std::unique_ptr<SecondaryTexture> secondary;
  std::unique_ptr<MatrixPalette> palette;
  std::unique_ptr<ParticleRamp> particle;
  auto vertex_count() const noexcept {
    if (particle) return particle->vertices.size();
    if (palette) return palette->vertices.size();
    return secondary ? secondary->vertices.size() : vertices.size();
  }
  std::vector<uint16_t> indices; // triangle list
  Matrix modelView{Identity}, projection{Identity}; // projection already converted to forward [0,1] Z
  bool perspective{};
  uint32_t fogIndex{}; // Frame-local metadata, zero means no GX fog.
  uint32_t characterPose{}; // Frame-local index shared by all fragments of a material.
  bool sky{}, rasterAlphaOnly{}, terrainOverlay{};
  bool textureAlphaOnly{}; // earlier raster alpha contributes to shading, not coverage
  bool rasterColorOnly{}; // texture supplies coverage only, preserve unlit vertex RGB
  bool authoredVertexColor{}; // matched room TEV; only use with the Remix vertex-color override
  bool daylightShade{}; // eligible room draw, resolved after the sky and lights arrive
  WaterRole water{};
  uint64_t waterGroup{};
  AuroraWaterLayer waterLayer{};
  AuroraEmission emission{};
  uint32_t emissionRGB{}; // Live bright endpoint for the marked draw only.
  WaterVariant waterVariant{};
  uint8_t surfaceFamily{}; // Legacy opaque material hint, never part of the texture or mesh identity.
  uint8_t waterOpacity{}; // K3.a for murk and textured shimmer, alpha bias for additive
  uint8_t waterTintAlpha{}; // Twilight MA06 display coverage, separate from medium density
  uint32_t waterColor{}; // ARGB C1 for murk and additive, K1 for shimmer
  TextureStage base;
  float x{}, y{}, width{}, height{}, minZ{}, maxZ{1.f};
  int32_t scissorX{}, scissorY{};
  uint32_t scissorWidth{}, scissorHeight{};
  uint32_t cull{}, blendMode{}, srcBlend{}, dstBlend{}, depthFunc{}; // numeric GX enum values
  bool depthTest{}, depthWrite{}, colorWrite{}, alphaWrite{};
  uint32_t alphaFunc{7}, alphaRef{}; // GX compare, 7 = always
  std::optional<TextureTint> tint;
  std::optional<uint8_t> textureAlphaFactor; // independent of vertex colour and texture bytes
};

// Apply once before upload, only when Remix can preserve the resulting diffuse RGB.
// Approximate the original 4x TEV stage with headroom for path-traced lighting.
inline void apply_room_vertex_gain(Draw& draw) noexcept {
  const auto gain = [](uint32_t c) {
    c &= 255u;
    return c >= 85u ? 255u : 3u * c;
  };
  for (auto& vertex : draw.vertices) {
    const auto c = vertex.color;
    vertex.color = (c & 0xff000000u) | (gain(c >> 16) << 16) | (gain(c >> 8) << 8) | gain(c);
  }
}

// One table per presentation. Preserve the diffuse alpha and the white endpoint.
inline std::array<uint8_t, 256> daylight_shade_table(float strength) noexcept {
  std::array<uint8_t, 256> table{};
  for (unsigned i = 0; i < table.size(); ++i)
    table[i] = uint8_t(255.f - strength * (255.f - float(i * i) / 255.f) + 0.5f);
  return table;
}

inline void apply_daylight_shade(Draw& draw, const std::array<uint8_t, 256>& table) noexcept {
  for (auto& vertex : draw.vertices) {
    const auto c = vertex.color;
    vertex.color = (c & 0xff000000u) | (table[(c >> 16) & 255] << 16) |
                   (table[(c >> 8) & 255] << 8) | table[c & 255];
  }
}

bool initialize(SDL_Window* window, bool vsync) noexcept;
bool active() noexcept;
BlendPalette indexed_blending() noexcept;
void shutdown() noexcept;
void set_vsync(bool vsync) noexcept;
bool begin_frame(uint32_t width, uint32_t height) noexcept;
void set_view(const Matrix& view) noexcept; // main thread, before replay
bool has_water_materials() noexcept;
bool has_water_density() noexcept;
void set_water_density(int percent) noexcept;
bool has_procedural_water() noexcept;
bool has_water_scattering() noexcept;
void set_water_scattering(bool enabled) noexcept;
void set_water_waves(bool tuned, int wavelengthCm) noexcept;
void set_procedural_water(bool enabled) noexcept;
void set_water_ripples(int strength, int size, int smoothing) noexcept;
void set_directional_light(unsigned slot, float x, float y, float z, float r, float g, float b) noexcept;
bool has_local_lights() noexcept;
bool has_grass() noexcept;
bool queue_grass(const unsigned char* rgb5a3, unsigned quality, bool scattering, bool cut,
                 const AuroraGrassMesh* meshes, unsigned variants, const float* world, unsigned count) noexcept;
bool has_twilight_lights() noexcept;
void set_twilight_light(unsigned slot, const AuroraTwilightLight& light) noexcept;
void set_local_lights(const AuroraLocalLight* lights, unsigned count) noexcept;
void set_bloom(const AuroraBloom& bloom) noexcept; // FIFO consumer
bool has_character_pose() noexcept;
void set_character_pose(uint32_t actor, uint8_t slot, const void* matrixBytes) noexcept; // FIFO consumer
void enqueue(Draw&& draw) noexcept; // FIFO consumer
void replay() noexcept; // after FIFO drain
IDirect3DDevice9Ex* device() noexcept;
void end_frame() noexcept;
bool offscreen() noexcept;
bool sky() noexcept;
bool has_sky_probe() noexcept;
bool has_physical_sky() noexcept;
void set_weather(float rain, float cloudShadowStrength) noexcept;
void set_daylight(AuroraDaylight daylight) noexcept;
bool set_physical_sky(const AuroraPhysicalSkyV1* sky) noexcept;
bool has_sky_clouds() noexcept;
bool set_physical_sky_v2(const AuroraPhysicalSkyV1* sky, const AuroraSkyClouds* clouds) noexcept;
void set_sky(uint8_t list) noexcept;

// The list ends before D3D replay. Keep its frame state even if no colour was drawn.
struct SkyFrame {
  bool inList{};
  enum class Mode : uint32_t { Normal, Twilight, TwilightEmpty } mode{};

  void select(uint8_t list) noexcept {
    inList = list != AURORA_SKY_END;
    if (list == AURORA_SKY_NORMAL) mode = Mode::Normal;
    if (list == AURORA_SKY_TWILIGHT && mode != Mode::Twilight) mode = Mode::TwilightEmpty;
  }

  void recordColor() noexcept {
    if (inList && mode == Mode::TwilightEmpty) mode = Mode::Twilight;
  }

  Mode resolve(bool physicalSky) const noexcept {
    return physicalSky && mode == Mode::TwilightEmpty ? Mode::Twilight : mode;
  }
};
void set_offscreen(bool enabled) noexcept;
[[nodiscard]] bool bind_texture(Draw& draw, uint32_t map) noexcept;
void trim_textures() noexcept;
void invalidate_textures() noexcept;
void clear_textures() noexcept;
void frame_size(uint32_t& width, uint32_t& height) noexcept;
} // namespace aurora::d3d9
