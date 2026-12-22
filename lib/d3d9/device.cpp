#include "backend.hpp"
#include "fog.hpp"
#include "particle_mask.hpp"
#include "texture.hpp"
#include "water_normal.hpp"
#include "water.hpp"
#include "../logging.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d9.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#ifdef AURORA_REMIX_SDK
#include <remix/remix_c.h>
#endif

#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>
#include <dolphin/gx/GXEnum.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>

#ifdef AURORA_REMIX_LIGHT_TEST
#include "../../tests/remix_light_test.hpp"
#elif defined(AURORA_REMIX_SDK)
#include "../gfx/dds_io.hpp"
#include "../io.hpp"
#include "grass.hpp"
#include "local_lights.hpp"
#include "twilight_lights.hpp"
#endif

namespace aurora::d3d9 {
namespace {
using Microsoft::WRL::ComPtr;
constexpr Module Log{"d3d9"};

struct RippleSettings {
  int strength{100};
  int smoothing{};
  bool operator==(const RippleSettings&) const = default;
};
RippleSettings s_rippleSettings;
float s_rippleScale = 1.f;

struct CachedTexture {
  std::weak_ptr<const Texture> source;
  ComPtr<IDirect3DTexture9> image;
  ComPtr<IDirect3DTexture9> ripple;
  ComPtr<IDirect3DTexture9> embers;
  RippleSettings rippleSettings;
};

// The FIFO consumer alone appends draws. Its drain barrier publishes the complete list
// before the window thread touches it. Only the window thread touches COM resources.
std::vector<Draw> s_draws;
struct CharacterPose {
  uint32_t actor, slot;
  std::array<float, AURORA_BULBLIN_JOINTS * 12> matrices;
};
std::vector<CharacterPose> s_characterPoses;
uint32_t s_characterPose{};
using SetBulblin = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD, DWORD, const float*);
using BulblinEnabled = BOOL(WINAPI*)();
SetBulblin s_setBulblin{};
BulblinEnabled s_bulblinEnabled{};

void clear_draws() noexcept {
  s_draws.clear();
  s_characterPoses.clear();
  s_characterPose = 0;
}

ParticleMaskCache s_particleMasks;
bool s_offscreen{};
SkyFrame s_sky{};
using SetTwilightSky = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD);
SetTwilightSky s_setTwilightSky{};
using SetWeather = HRESULT(WINAPI*)(IDirect3DDevice9*, float, float);
SetWeather s_setWeather{};
static_assert(sizeof(AuroraPhysicalSkyV1) == 160 && offsetof(AuroraPhysicalSkyV1, controls) == 144);
using SetPhysicalSky = HRESULT(WINAPI*)(IDirect3DDevice9*, const AuroraPhysicalSkyV1*);
SetPhysicalSky s_setPhysicalSky{};
static_assert(sizeof(AuroraCloudQuad) == 68 && offsetof(AuroraCloudQuad, texture) == 64);
static_assert(sizeof(AuroraSkyClouds) == 46952 && offsetof(AuroraSkyClouds, quads) == 6152);
using SetPhysicalSkyV2 = HRESULT(WINAPI*)(IDirect3DDevice9*, const AuroraPhysicalSkyV1*, const AuroraSkyClouds*);
SetPhysicalSkyV2 s_setPhysicalSkyV2{};
bool s_physicalSky{};
AuroraDaylight s_daylight{};
struct SkyBuffers {
  ComPtr<IDirect3DVertexBuffer9> vertices;
  ComPtr<IDirect3DIndexBuffer9> indices;
  UINT vertexBytes{}, indexBytes{};
};
std::vector<SkyBuffers> s_skyBuffers;
HMODULE s_module{};
FARPROC s_initializeRemix{};
using SetWater = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD, DWORD);
SetWater s_setWater{};
using SetWaterV2 = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD, DWORD, DWORD);
SetWaterV2 s_setWaterV2{};
using SetWaterV3 = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD, DWORD, DWORD, DWORD);
SetWaterV3 s_setWaterV3{};
bool s_waterScattering{};
DWORD s_waterDensity = 25;
bool s_proceduralWater{};
using MarkMaterial = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DMATERIAL9*);
MarkMaterial s_setStaticDecal{};
MarkMaterial s_setVertexColor{};
using SetSurfaceFamily = HRESULT(WINAPI*)(IDirect3DDevice9*, const D3DMATERIAL9*, DWORD);
SetSurfaceFamily s_setSurfaceFamily{};
using SetEmission = HRESULT(WINAPI*)(D3DMATERIAL9*, float);
SetEmission s_setEmission{};
SetEmission s_setMaskedEmission{};
using SetFog = HRESULT(WINAPI*)(IDirect3DDevice9*, const FogV1*);
SetFog s_setFog{};
using SetBloom = HRESULT(WINAPI*)(IDirect3DDevice9*, DWORD, DWORD, DWORD, DWORD, float);
SetBloom s_setBloom{};
AuroraBloom s_bloom{};
#ifdef AURORA_REMIX_SDK
remixapi_Interface s_remix{}; // Published only after successful device registration.
#endif
#ifdef AURORA_REMIX_LIGHT_TEST
RemixLightTest s_lightTest;
#elif defined(AURORA_REMIX_SDK)
LocalLights s_localLights;
TwilightLights s_twilightLights;
Grass s_grass;
DrawInstanceFogV1 s_drawInstanceFog{};

// The public SDK streams textures by filename, even after CreateTextureFromFile
// returns. Cache a single versioned DDS beside the other local game caches.
std::filesystem::path grass_texture(const unsigned char* bytes) {
  if (!bytes || !g_config.cachePath || !*g_config.cachePath) return {};
  const auto decoded = gfx::convert_texture(GX_TF_RGB5A3, 32, 32, 1, {bytes, 2048});
  if (decoded.data.size() != 32 * 32 * 4) return {};
  // Match GX repeat U / clamp V with Remix's repeating sampler.
  std::array<uint8_t, 32 * 64 * 4> pixels;
  for (unsigned row = 0; row < 64; ++row)
    std::memcpy(pixels.data() + row * 128, decoded.data.data() + std::min(row, 31u) * 128, 128);
  for (unsigned i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
  const auto dds = gfx::dds::encode_rgba8_dds(32, 64, {pixels.data(), pixels.size()});
  const auto path = io::fs_path_from_string(g_config.cachePath) / "kusa-blades-v1.dds";
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec || !dds.size()) return {};
  if (std::filesystem::file_size(path, ec) == dds.size()) {
    if (auto contents = io::read_file(path); contents && contents->size() == dds.size() &&
        !std::memcmp(contents->data(), dds.data(), dds.size())) return path;
  }
  if (!io::write_file_atomic(path, {dds.data(), dds.size()})) return {};
  return path;
}
#endif
ComPtr<IDirect3D9Ex> s_api;
ComPtr<IDirect3DDevice9Ex> s_device;
std::unordered_map<const Texture*, CachedTexture> s_textures;
D3DPRESENT_PARAMETERS s_params{};
bool s_vsync{}, s_reset{}, s_inScene{};
BlendPalette s_indexedBlend{};
bool s_waterWrap{};
Matrix s_view{Identity};
std::array<D3DLIGHT9, 2> s_directionalLights{};
std::array<bool, s_directionalLights.size()> s_lightEnabled{};
unsigned s_errors{};

bool check(HRESULT hr, const char* operation) noexcept {
  if (SUCCEEDED(hr)) {
    return true;
  }
  if (s_errors < 10) {
    Log.error("{} failed (0x{:08x})", operation, static_cast<uint32_t>(hr));
    ++s_errors;
  }
  return false;
}

DWORD interval() noexcept { return s_vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE; }

#ifdef AURORA_REMIX_SDK
remixapi_Interface probe_remix() noexcept {
  if (!s_initializeRemix) {
    return {};
  }
  remixapi_InitializeLibraryInfo info{};
  info.sType = REMIXAPI_STRUCT_TYPE_INITIALIZE_LIBRARY_INFO;
  info.version = REMIXAPI_VERSION_MAKE(REMIXAPI_VERSION_MAJOR, REMIXAPI_VERSION_MINOR, REMIXAPI_VERSION_PATCH);
  remixapi_Interface sdk{};
  const auto result = reinterpret_cast<PFN_remixapi_InitializeLibrary>(s_initializeRemix)(&info, &sdk);
  if (result != REMIXAPI_ERROR_CODE_SUCCESS || !sdk.dxvk_RegisterD3D9Device || !sdk.Shutdown) {
    Log.warn("Remix SDK unavailable (initialize {}, register {}, shutdown {})", static_cast<uint32_t>(result),
             sdk.dxvk_RegisterD3D9Device != nullptr, sdk.Shutdown != nullptr);
    return {};
  }
  return sdk;
}
#endif

bool create_device(HWND hwnd, UINT width, UINT height) noexcept {
  // Both system D3D9 and app-local Remix expose the ordinary Ex factory. The SDK
  // factory would disable conversion of these native fixed-function draws.
  if (!s_module) {
    s_module = LoadLibraryExW(L"d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!s_module) {
      Log.error("Cannot load d3d9.dll (Win32 error {})", GetLastError());
      return false;
    }
    s_initializeRemix = GetProcAddress(s_module, "remixapi_InitializeLibrary");
    s_setWater = reinterpret_cast<SetWater>(GetProcAddress(s_module, "DusklightWaterV1"));
    s_setWaterV2 = reinterpret_cast<SetWaterV2>(GetProcAddress(s_module, "DusklightWaterV2"));
    s_setWaterV3 = reinterpret_cast<SetWaterV3>(GetProcAddress(s_module, "DusklightWaterV3"));
    s_setStaticDecal = reinterpret_cast<MarkMaterial>(GetProcAddress(s_module, "DusklightStaticDecalV1"));
    s_setMaskedEmission = reinterpret_cast<SetEmission>(GetProcAddress(s_module, "DusklightSetMaskedEmissionV1"));
    s_setEmission = reinterpret_cast<SetEmission>(GetProcAddress(s_module, "DusklightSetEmissionV1"));
    const auto* disableFamilies = std::getenv("DUSKLIGHT_DISABLE_SURFACE_FAMILIES");
    if (s_initializeRemix && (!disableFamilies || std::strcmp(disableFamilies, "1") != 0))
      s_setSurfaceFamily = reinterpret_cast<SetSurfaceFamily>(GetProcAddress(s_module, "DusklightSurfaceFamilyV1"));
    s_setVertexColor = reinterpret_cast<MarkMaterial>(GetProcAddress(s_module, "DusklightSetVertexColorV1"));
  }
  char path[32768]{};
  GetModuleFileNameA(s_module, path, sizeof(path));
  const bool remix = s_initializeRemix != nullptr;
  Log.info("Loaded {} (Remix export {})", path, remix);
  const auto create = reinterpret_cast<decltype(&Direct3DCreate9Ex)>(GetProcAddress(s_module, "Direct3DCreate9Ex"));
  if (!create) {
    Log.error("Direct3DCreate9Ex unavailable");
    return false;
  }
#ifdef AURORA_REMIX_SDK
  const auto sdk = probe_remix();
#endif
  if (!check(create(D3D_SDK_VERSION, &s_api), "Direct3DCreate9Ex")) {
    return false;
  }

  s_params.BackBufferWidth = width;
  s_params.BackBufferHeight = height;
  s_params.BackBufferFormat = D3DFMT_A8R8G8B8;
  s_params.BackBufferCount = 1;
  s_params.SwapEffect = D3DSWAPEFFECT_DISCARD;
  s_params.hDeviceWindow = hwnd;
  s_params.Windowed = TRUE;
  s_params.EnableAutoDepthStencil = TRUE;
  s_params.AutoDepthStencilFormat = D3DFMT_D24S8;
  s_params.PresentationInterval = interval();
  // The presentation parameters are in/out. Keep our requested size and format for
  // viewport mapping and later resets, independent of driver writes to the struct.
  auto params = s_params;
  if (!check(s_api->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                   D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &params, nullptr,
                                   &s_device),
             "CreateDeviceEx")) {
    return false;
  }
#ifdef AURORA_REMIX_SDK
  if (sdk.dxvk_RegisterD3D9Device) {
    const auto result = sdk.dxvk_RegisterD3D9Device(s_device.Get());
    if (result == REMIXAPI_ERROR_CODE_SUCCESS) {
      s_remix = sdk;
      // The optional frame exports enqueue work on the registered device's command stream.
      s_setTwilightSky = reinterpret_cast<SetTwilightSky>(GetProcAddress(s_module, "DusklightTwilightSkyV1"));
      s_setWeather = reinterpret_cast<SetWeather>(GetProcAddress(s_module, "DusklightWeatherV1"));
      s_setPhysicalSky = reinterpret_cast<SetPhysicalSky>(GetProcAddress(s_module, "DusklightPhysicalSkyV1"));
      s_setPhysicalSkyV2 = reinterpret_cast<SetPhysicalSkyV2>(GetProcAddress(s_module, "DusklightPhysicalSkyV2"));
      s_setBloom = reinterpret_cast<SetBloom>(GetProcAddress(s_module, "DusklightBloomV1"));
      s_setFog = reinterpret_cast<SetFog>(GetProcAddress(s_module, "DusklightFogV1"));
#ifndef AURORA_REMIX_LIGHT_TEST
      s_drawInstanceFog = reinterpret_cast<DrawInstanceFogV1>(GetProcAddress(s_module, "DusklightDrawInstanceFogV1"));
#endif
      s_bulblinEnabled = reinterpret_cast<BulblinEnabled>(GetProcAddress(s_module, "DusklightBulblinEnabledV1"));
      if (s_bulblinEnabled)
        s_setBulblin = reinterpret_cast<SetBulblin>(GetProcAddress(s_module, "DusklightBulblinV1"));
      Log.info("Registered D3D9Ex device with Remix SDK {}.{}.{}", REMIXAPI_VERSION_MAJOR, REMIXAPI_VERSION_MINOR,
               REMIXAPI_VERSION_PATCH);
    } else {
      Log.warn("Remix SDK registration failed ({}), continuing with D3D9Ex", static_cast<uint32_t>(result));
    }
  }
#endif
  D3DADAPTER_IDENTIFIER9 adapter{};
  D3DCAPS9 caps{};
  const bool haveCaps = SUCCEEDED(s_device->GetDeviceCaps(&caps));
  s_waterWrap = haveCaps && caps.MaxTextureBlendStages >= 6 && (caps.PrimitiveMiscCaps & D3DPMISCCAPS_TSSARGTEMP);
  const bool indexed = remix && haveCaps && caps.MaxVertexBlendMatrices >= 2 && (caps.DeclTypes & D3DDTCAPS_UBYTE4);
  s_indexedBlend = indexed ? blend_palette_for_index(caps.MaxVertexBlendMatrixIndex) : BlendPalette::Disabled;
  Log.info("Indexed GX matrix blending {}", s_indexedBlend == BlendPalette::Full10 ? "10 slots" :
                                            s_indexedBlend == BlendPalette::Split8 ? "8 slots" : "disabled");
  s_api->GetAdapterIdentifier(D3DADAPTER_DEFAULT, 0, &adapter);
  Log.info("D3D9Ex fixed-function renderer on {} ({}x{}, vsync {})", adapter.Description, width, height, s_vsync);
  return true;
}

void full_viewport() noexcept {
  const D3DVIEWPORT9 viewport{0, 0, s_params.BackBufferWidth, s_params.BackBufferHeight, 0.f, 1.f};
  s_device->SetViewport(&viewport);
  s_device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
}

} // namespace

IDirect3DTexture9* upload_rgba(std::span<const uint8_t> pixels, uint32_t width, uint32_t height) noexcept {
  if (!active() || !width || !height || size_t(width) * height > pixels.size() / 4) {
    return nullptr;
  }
  ComPtr<IDirect3DTexture9> image;
  if (!check(s_device->CreateTexture(width, height, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &image,
                                     nullptr),
             "CreateTexture")) {
    return nullptr;
  }
  D3DLOCKED_RECT rect{};
  // This is the first and only upload to a fresh texture. DISCARD can rename
  // the buffer before Remix hashes the original slice, aliasing unrelated images.
  if (!check(image->LockRect(0, &rect, nullptr, 0), "LockRect")) {
    return nullptr;
  }
  const auto* rgba = pixels.data();
  for (uint32_t y = 0; y < height; ++y) {
    auto* row = static_cast<uint8_t*>(rect.pBits) + size_t(y) * rect.Pitch;
    for (uint32_t x = 0; x < width; ++x, rgba += 4, row += 4) {
      row[0] = rgba[2];
      row[1] = rgba[1];
      row[2] = rgba[0];
      row[3] = rgba[3];
    }
  }
  if (!check(image->UnlockRect(0), "UnlockRect")) {
    return nullptr;
  }
  return image.Detach();
}

namespace {
IDirect3DTexture9* texture_for(const std::shared_ptr<const Texture>& source) noexcept {
  if (!source) {
    return nullptr;
  }
  auto& entry = s_textures[source.get()];
  if (entry.source.lock() != source) {
    entry.ripple.Reset();
    entry.embers.Reset();
    entry.image.Attach(upload_rgba(source->rgba, source->width, source->height));
    entry.source = source;
  }
  return entry.image.Get();
}

// Work in D3D row-vector convention after this one transpose. J3D supplies
// view * model, so world = modelView * inverse(view) in D3D convention.
DirectX::XMMATRIX to_d3d(const Matrix& matrix) noexcept {
  return DirectX::XMMatrixTranspose(DirectX::XMMATRIX(matrix.data()));
}

void transform(D3DTRANSFORMSTATETYPE slot, const DirectX::XMMATRIX& matrix) noexcept {
  DirectX::XMFLOAT4X4 out;
  DirectX::XMStoreFloat4x4(&out, matrix);
  const auto d3d = std::bit_cast<D3DMATRIX>(out);
  s_device->SetTransform(slot, &d3d);
}

bool sky_color(const Draw& draw) noexcept {
  return draw.sky && draw.colorWrite && (!draw.depthTest || (!draw.depthWrite && draw.depthFunc == GX_LEQUAL));
}

bool set_viewport(const Draw& draw, Matrix& projection) noexcept {
  const auto width = s_params.BackBufferWidth;
  const auto height = s_params.BackBufferHeight;
  const auto clip = [](int64_t coord, UINT limit) { return static_cast<LONG>(std::clamp<int64_t>(coord, 0, limit)); };
  const RECT scissor{clip(draw.scissorX, width), clip(draw.scissorY, height),
                     clip(int64_t(draw.scissorX) + draw.scissorWidth, width),
                     clip(int64_t(draw.scissorY) + draw.scissorHeight, height)};
  if (scissor.left >= scissor.right || scissor.top >= scissor.bottom || !std::isfinite(draw.x) ||
      !std::isfinite(draw.y) || !std::isfinite(draw.width) || !std::isfinite(draw.height) ||
      !std::isfinite(draw.minZ) || !std::isfinite(draw.maxZ)) {
    return false;
  }
  const auto pixel = [](float coord, UINT limit) {
    return static_cast<DWORD>(std::clamp(std::round(coord), 0.f, static_cast<float>(limit)));
  };
  const auto x = pixel(draw.x, width), y = pixel(draw.y, height);
  const auto right = pixel(draw.x + draw.width, width), bottom = pixel(draw.y + draw.height, height);
  if (right <= x || bottom <= y) {
    return false;
  }
  D3DVIEWPORT9 viewport{
      x, y, right - x, bottom - y, std::clamp(draw.minZ, 0.f, 1.f), std::clamp(draw.maxZ, 0.f, 1.f)};
  // Signal a far backdrop before Remix prepares raster state, including
  // untextured layers. Preserve native depth and all occlusion writers.
  if (s_initializeRemix && sky_color(draw)) {
    viewport.MinZ = viewport.MaxZ = 1.f;
  }
  // GX viewports may extend beyond the target. Preserve their scale and offset when
  // restricting D3D's viewport to the backbuffer. Align 2D draws to D3D9 pixel centres.
  const float offset = draw.perspective ? 0.f : -0.5f;
  const float sx = draw.width / viewport.Width, sy = draw.height / viewport.Height;
  const float tx = 2.f * (draw.x + offset - x) / viewport.Width + sx - 1.f;
  const float ty = 1.f - sy - 2.f * (draw.y + offset - y) / viewport.Height;
  for (unsigned i = 0; i < 4; ++i) {
    projection[i] = sx * projection[i] + tx * projection[12 + i];
    projection[4 + i] = sy * projection[4 + i] + ty * projection[12 + i];
  }
  return check(s_device->SetViewport(&viewport), "SetViewport") &&
         check(s_device->SetScissorRect(&scissor), "SetScissorRect");
}

D3DBLEND blend_factor(uint32_t factor, bool source) noexcept {
  switch (factor) {
  case GX_BL_ZERO:
    return D3DBLEND_ZERO;
  case GX_BL_SRCCLR:
    return source ? D3DBLEND_DESTCOLOR : D3DBLEND_SRCCOLOR;
  case GX_BL_INVSRCCLR:
    return source ? D3DBLEND_INVDESTCOLOR : D3DBLEND_INVSRCCOLOR;
  case GX_BL_SRCALPHA:
    return D3DBLEND_SRCALPHA;
  case GX_BL_INVSRCALPHA:
    return D3DBLEND_INVSRCALPHA;
  case GX_BL_DSTALPHA:
    return D3DBLEND_DESTALPHA;
  case GX_BL_INVDSTALPHA:
    return D3DBLEND_INVDESTALPHA;
  default:
    return D3DBLEND_ONE;
  }
}

D3DTEXTUREADDRESS address(uint32_t wrap) noexcept {
  return wrap == GX_REPEAT ? D3DTADDRESS_WRAP : wrap == GX_MIRROR ? D3DTADDRESS_MIRROR : D3DTADDRESS_CLAMP;
}

void set_sampler(DWORD index, const TextureStage& stage) noexcept {
  auto* d = s_device.Get();
  d->SetSamplerState(index, D3DSAMP_ADDRESSU, address(stage.wrapS));
  d->SetSamplerState(index, D3DSAMP_ADDRESSV, address(stage.wrapT));
  d->SetSamplerState(index, D3DSAMP_MINFILTER, stage.linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
  d->SetSamplerState(index, D3DSAMP_MAGFILTER, stage.linear ? D3DTEXF_LINEAR : D3DTEXF_POINT);
  transform(static_cast<D3DTRANSFORMSTATETYPE>(D3DTS_TEXTURE0 + index), to_d3d(stage.uvTransform));
  d->SetTextureStageState(index, D3DTSS_TEXTURETRANSFORMFLAGS,
                          stage.projectedUV ? D3DTTFF_COUNT3 | D3DTTFF_PROJECTED : D3DTTFF_COUNT2);
}

bool has_modifier(const Draw& draw) noexcept {
  return draw.tint && (draw.tint->diffuseScale || draw.tint->subtract);
}

void disable_stage(DWORD index) noexcept {
  s_device->SetTextureStageState(index, D3DTSS_COLOROP, D3DTOP_DISABLE);
  s_device->SetTextureStageState(index, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

void set_ground_blend(const Draw& draw) noexcept {
  auto* d = s_device.Get();
  set_sampler(0, draw.base);
  d->SetRenderState(D3DRS_TEXTUREFACTOR, 0xffffffff);
  d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  d->SetTextureStageState(0, D3DTSS_COLOROP, draw.secondary->paintedBase ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
  d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  // If the second upload failed, retain the opaque base without a Remix marker.
  auto* second = texture_for(draw.secondary->stage.texture);
  if (!second) return;
  set_sampler(1, draw.secondary->stage);
  d->SetTexture(1, second);
  d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
  d->SetTextureStageState(1, D3DTSS_CONSTANT, 0x44554701); // Dusklight ground blend v1
  d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
  d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
  d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_BLENDDIFFUSEALPHA);
  d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
  d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
}

// Keep both scrolling samples independent. RGB uses their product to
// interpolate shadow to lit. Alpha saturates the weighted sum before A0.
void set_clouds(const Draw& draw, IDirect3DTexture9* second) noexcept {
  auto* d = s_device.Get();
  const auto& cloud = *draw.secondary->cloud;
  set_sampler(0, draw.base);
  set_sampler(1, draw.secondary->stage);
  d->SetTexture(1, second);
  d->SetRenderState(D3DRS_TEXTUREFACTOR, (DWORD(cloud.weight) << 24) | cloud.shadow);
  d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TFACTOR);
  d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
  d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
  d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
  d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
  d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
  d->SetTextureStageState(1, D3DTSS_ALPHAARG0, D3DTA_CURRENT);
  d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  d->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_TFACTOR);
  d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_MULTIPLYADD);
  d->SetTextureStageState(2, D3DTSS_CONSTANT, cloud.lit);
  d->SetTextureStageState(2, D3DTSS_COLORARG0, D3DTA_CURRENT);
  d->SetTextureStageState(2, D3DTSS_COLORARG1, D3DTA_CONSTANT);
  d->SetTextureStageState(2, D3DTSS_COLORARG2, D3DTA_TFACTOR);
  d->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_LERP);
  d->SetTextureStageState(2, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
  d->SetTextureStageState(2, D3DTSS_ALPHAARG2, D3DTA_CONSTANT);
  d->SetTextureStageState(2, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
}

// Remix rerasterizes sky draws after the original D3D9 command. Supply
// bound streams for that path. Reuse slots and discard their old contents.
bool submit_sky(size_t slot, const void* data, UINT stride, UINT vertices, const uint16_t* indices, UINT count) {
  auto* d = s_device.Get();
  if (slot == s_skyBuffers.size()) s_skyBuffers.emplace_back();
  auto& buffers = s_skyBuffers[slot];
  constexpr DWORD usage = D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC;
  const UINT vb = vertices * stride, ib = count * sizeof(uint16_t);
  if (!buffers.vertices || buffers.vertexBytes < vb) {
    buffers.vertexBytes = std::max(vb, 4096u);
    if (!check(d->CreateVertexBuffer(buffers.vertexBytes, usage, 0, D3DPOOL_DEFAULT,
                                     buffers.vertices.ReleaseAndGetAddressOf(), nullptr), "CreateVertexBuffer")) return false;
  }
  if (!buffers.indices || buffers.indexBytes < ib) {
    buffers.indexBytes = std::max(ib, 1024u);
    if (!check(d->CreateIndexBuffer(buffers.indexBytes, usage, D3DFMT_INDEX16, D3DPOOL_DEFAULT,
                                    buffers.indices.ReleaseAndGetAddressOf(), nullptr), "CreateIndexBuffer")) return false;
  }
  auto upload = [](auto* buffer, const void* src, UINT bytes) {
    void* dst = nullptr;
    if (!check(buffer->Lock(0, bytes, &dst, D3DLOCK_DISCARD), "Sky buffer lock")) return false;
    std::memcpy(dst, src, bytes);
    return check(buffer->Unlock(), "Sky buffer unlock");
  };
  if (!upload(buffers.vertices.Get(), data, vb) || !upload(buffers.indices.Get(), indices, ib)) return false;
  const bool ok = check(d->SetStreamSource(0, buffers.vertices.Get(), 0, stride), "SetStreamSource") &&
                  check(d->SetIndices(buffers.indices.Get()), "SetIndices") &&
                  check(d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, vertices, 0, count / 3), "DrawIndexedPrimitive");
  d->SetStreamSource(0, nullptr, 0, 0);
  d->SetIndices(nullptr);
  return ok;
}

void clear_water(const Draw& draw) noexcept {
  auto* d = s_device.Get();
  d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
  const bool wrap = draw.water == WaterRole::Additive && s_waterWrap;
  if (wrap) d->SetTextureStageState(2, D3DTSS_RESULTARG, D3DTA_CURRENT);
  DWORD last = 1;
  if (wrap) last = 5;
  else if (draw.water == WaterRole::Murk) last = 2;
  else if (draw.water == WaterRole::Shimmer) last = 3;
  for (DWORD i = 1; i <= last; ++i) disable_stage(i);
  d->SetTexture(1, nullptr);
  d->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
}

bool set_water(const Draw& draw, IDirect3DTexture9* image) noexcept {
  auto* d = s_device.Get();
  bool ok = true;
  auto stage = [&](DWORD index, D3DTEXTURESTAGESTATETYPE state, DWORD value) {
    ok &= check(d->SetTextureStageState(index, state, value), "Water texture stage");
  };
  if (draw.secondary) {
    auto* second = texture_for(draw.secondary->stage.texture);
    if (!second) return false;
    set_sampler(1, draw.secondary->stage);
    ok &= check(d->SetTexture(1, second), "Water second texture");
    stage(1, D3DTSS_TEXCOORDINDEX, 1);
  }
  if (image) set_sampler(0, draw.base);
  ok &= check(d->SetRenderState(D3DRS_TEXTUREFACTOR, draw.waterColor), "Water colour");
  auto color = [&stage](DWORD i, DWORD op, DWORD a, DWORD b = D3DTA_CURRENT) {
    stage(i, D3DTSS_COLORARG1, a);
    stage(i, D3DTSS_COLORARG2, b);
    stage(i, D3DTSS_COLOROP, op);
  };
  auto alpha = [&stage](DWORD i, DWORD op, DWORD a, DWORD b = D3DTA_TEXTURE) {
    stage(i, D3DTSS_ALPHAARG1, a);
    stage(i, D3DTSS_ALPHAARG2, b);
    stage(i, D3DTSS_ALPHAOP, op);
  };
  switch (draw.water) {
  case WaterRole::Murk:
    // Raster RGB * C1. Invert the mask only on the alpha path, then
    // saturate before applying K3.a. The pond weights both terms by a.
    color(0, D3DTOP_MODULATE, D3DTA_DIFFUSE, D3DTA_TFACTOR);
    alpha(0, D3DTOP_MODULATE, D3DTA_DIFFUSE, D3DTA_TEXTURE | D3DTA_COMPLEMENT);
    color(1, D3DTOP_SELECTARG1, D3DTA_CURRENT);
    if (draw.waterVariant == WaterVariant::VertexMurk) {
      stage(1, D3DTSS_ALPHAARG0, D3DTA_CURRENT);
      alpha(1, D3DTOP_MULTIPLYADD, D3DTA_DIFFUSE, D3DTA_TFACTOR);
    } else {
      alpha(1, D3DTOP_ADD, D3DTA_CURRENT, D3DTA_TFACTOR);
    }
    stage(2, D3DTSS_CONSTANT, DWORD(draw.waterOpacity) << 24);
    color(2, D3DTOP_SELECTARG1, D3DTA_CURRENT);
    alpha(2, D3DTOP_MODULATE, D3DTA_CURRENT, D3DTA_CONSTANT);
    break;
  case WaterRole::Shimmer:
    if (!image) {
      color(0, D3DTOP_ADD, D3DTA_TFACTOR, D3DTA_DIFFUSE | D3DTA_ALPHAREPLICATE | D3DTA_COMPLEMENT);
      alpha(0, D3DTOP_SELECTARG1, D3DTA_DIFFUSE);
      break;
    }
    // A soft R8 comparison, centred at T1 = (T0 * raster + 7/8) / 2.
    // Stage 1 computes (2*T1 + 1 - T0*raster)/3 using a 2/3 weight.
    // Stage 2 expands the difference about that threshold. Keep the
    // final multiplier bounded by K1 and white even at black vertices.
    color(0, D3DTOP_MODULATE, D3DTA_DIFFUSE, D3DTA_TEXTURE);
    stage(0, D3DTSS_CONSTANT, DWORD(draw.waterOpacity) << 24);
    alpha(0, D3DTOP_MODULATE, D3DTA_DIFFUSE, D3DTA_CONSTANT);
    stage(1, D3DTSS_CONSTANT, 0xffaaaaaa);
    stage(1, D3DTSS_COLORARG0, D3DTA_CONSTANT);
    color(1, D3DTOP_LERP, D3DTA_TEXTURE, D3DTA_CURRENT | D3DTA_COMPLEMENT);
    stage(2, D3DTSS_CONSTANT, 0xff202020);
    color(2, D3DTOP_ADDSIGNED2X, D3DTA_CURRENT, D3DTA_CONSTANT);
    stage(3, D3DTSS_CONSTANT, 0xffffffff);
    stage(3, D3DTSS_COLORARG0, D3DTA_CURRENT);
    color(3, D3DTOP_LERP, D3DTA_CONSTANT, D3DTA_TFACTOR);
    for (DWORD i = 1; i <= 3; ++i) alpha(i, D3DTOP_SELECTARG1, D3DTA_CURRENT, D3DTA_CURRENT);
    break;
  case WaterRole::Additive: {
    const bool scaled = draw.waterVariant == WaterVariant::ScaledRaster;
    const bool rasterAlpha = draw.waterVariant == WaterVariant::RasterAlpha;
    color(0, scaled ? D3DTOP_MODULATE2X : D3DTOP_SELECTARG1,
          rasterAlpha ? D3DTA_DIFFUSE | D3DTA_ALPHAREPLICATE : D3DTA_DIFFUSE, D3DTA_TEXTURE);
    color(1, scaled ? D3DTOP_MODULATE4X : D3DTOP_MODULATE, D3DTA_CURRENT, D3DTA_TFACTOR);
    alpha(0, D3DTOP_MODULATE, D3DTA_DIFFUSE);
    alpha(1, D3DTOP_MODULATE, D3DTA_CURRENT);
    // GX wraps p + bias in byte space, where p = vertex alpha * T0 * T1.
    // Save the positive remainder in TEMP. Fade the high side across
    // 1/16 rather than clamping the sum to an opaque sheet. On devices
    // without TEMP retain the product alone.
    if (s_waterWrap) {
      for (DWORD i = 2; i <= 5; ++i) color(i, D3DTOP_SELECTARG1, D3DTA_CURRENT);
      stage(2, D3DTSS_CONSTANT, DWORD(256 - draw.waterOpacity) << 24);
      stage(2, D3DTSS_RESULTARG, D3DTA_TEMP);
      alpha(2, D3DTOP_SUBTRACT, D3DTA_CURRENT, D3DTA_CONSTANT);
      for (DWORD i = 3; i <= 4; ++i) {
        stage(i, D3DTSS_CONSTANT, 0xffffffff);
        alpha(i, D3DTOP_MODULATE4X, i == 3 ? D3DTA_TEMP : D3DTA_CURRENT, D3DTA_CONSTANT);
      }
      stage(5, D3DTSS_CONSTANT, DWORD((255 + draw.waterOpacity) / 2) << 24);
      stage(5, D3DTSS_ALPHAARG0, D3DTA_TEMP);
      alpha(5, D3DTOP_MULTIPLYADD, D3DTA_CURRENT | D3DTA_COMPLEMENT, D3DTA_CONSTANT);
    }
    break;
  }
  default: ok = false;
  }
  if (!ok) clear_water(draw);
  return ok;
}

bool bind_surface(const WaterSurface& surface, IDirect3DTexture9* image, D3DMATERIAL9& previous) {
  auto* d = s_device.Get();
  const auto& draw = *surface.draw;
  if (!image || (!s_setWaterV3 && !s_setWaterV2 && !s_setWater) || FAILED(d->GetMaterial(&previous))) return false;
  // Retain the original texture in slot zero for Remix replacement lookup.
  // Murk-only surfaces have no directional ripple input and stay smooth.
  IDirect3DTexture9* normal = nullptr;
  auto stage = draw.base;
  // A flat slot 1 still identifies a ripple-capable surface when switching
  // from zero converted strength to the procedural simulation.
  if (draw.water == WaterRole::Shimmer && (s_rippleSettings.strength > 0 || s_proceduralWater)) {
    auto& cached = s_textures.at(draw.base.texture.get());
    if (!cached.ripple || cached.rippleSettings != s_rippleSettings) {
      const auto map = water_normal(*draw.base.texture, 0.35f * (s_rippleSettings.strength / 100.f),
                                    s_rippleSettings.smoothing / 100.f);
      cached.ripple.Attach(upload_rgba(map.rgba, map.width, map.height));
      cached.rippleSettings = s_rippleSettings;
    }
    normal = cached.ripple.Get();
    stage.uvTransform = ripple_transform(stage.uvTransform, s_rippleScale);
  }
  const DWORD palette = surface.murk ? surface.murk->waterColor : 0x00abdce4;
  const DWORD opacity = surface.murk ? surface.murk->waterOpacity : 128;
  if (s_setWaterV3) {
    if (!check(s_setWaterV3(d, palette, opacity, s_waterDensity, s_waterScattering), "DusklightWaterV3")) return false;
  } else if (s_setWaterV2) {
    if (!check(s_setWaterV2(d, palette, opacity, s_waterDensity), "DusklightWaterV2")) return false;
  } else if (!check(s_setWater(d, palette, opacity), "DusklightWaterV1")) return false;
  // Unused by the water texture stages. Remix snapshots this display tint per draw.
  d->SetRenderState(D3DRS_TEXTUREFACTOR, surface.display_tint(s_waterDensity));
  d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
  d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
  d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
  set_sampler(0, stage);
  d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  if (normal) {
    d->SetTexture(1, normal);
    d->SetSamplerState(1, D3DSAMP_SRGBTEXTURE, FALSE);
    set_sampler(1, stage);
    d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
    d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
  }
  return true;
}

bool mark_emission(const Draw& draw, D3DMATERIAL9& previous) noexcept {
  const bool embers = draw.emission == AURORA_EMISSION_EMBERS;
  const auto mark = embers ? s_setMaskedEmission : s_setEmission;
  if (!mark) return false;
  float gain = 1.f;
  switch (draw.emission) {
  case AURORA_EMISSION_EMBERS: {
    const float red = float((draw.emissionRGB >> 16) & 255) / 255.f;
    if (red == 0.f) return false;
    gain = 1.6f * red * red;
    // The base was bound by set_material. Cache the static inverse-alpha
    // mask alongside that revision, leaving the live BRK gain out of it.
    const auto& base = *draw.base.texture;
    auto& mask = s_textures.at(&base).embers;
    if (!mask) {
      std::vector<uint8_t> rgba(base.rgba.size(), 0);
      for (size_t i = 0; i < rgba.size(); i += 4) {
        rgba[i] = 255 - base.rgba[i + 3];
        rgba[i + 3] = 255;
      }
      mask.Attach(upload_rgba(rgba, base.width, base.height));
    }
    if (!mask || !check(s_device->SetTexture(1, mask.Get()), "Bind ember mask")) return false;
    break;
  }
  case AURORA_EMISSION_TORCH: gain = 10.f; break; // Multiplier on the additive override.
  case AURORA_EMISSION_LAVA: gain = 1.8f; break;
  case AURORA_EMISSION_WINDOW: gain = 6.f; break;
  // The arch and dome share a backing that supplies the main light for the arena.
  case AURORA_EMISSION_SKYLIGHT: gain = 12.f; break;
  case AURORA_EMISSION_EYE: gain = 0.25f; break;
  case AURORA_EMISSION_MARK: gain = 0.4f; break;
  case AURORA_EMISSION_HEART: gain = 0.45f; break;
  default: break;
  }
  // A Beamos pulse can reach true black. Retain its zero multiplier below,
  // otherwise the default white texture factor flashes for the off frame.
  if (draw.emissionRGB || draw.emission == AURORA_EMISSION_TORCH) {
    if (!check(s_device->GetMaterial(&previous), "Read emitter material")) return false;
    auto marked = previous;
    if (!check(mark(&marked, gain), "Mark emitter") ||
        !check(s_device->SetMaterial(&marked), "Bind emitter material")) return false;
  }

  if (draw.emission == AURORA_EMISSION_TORCH) return true; // Preserve LERP and displacement scale.
  if (draw.emission == AURORA_EMISSION_WINDOW || draw.emission == AURORA_EMISSION_SKYLIGHT)
    return true; // Preserve DIFFUSE × TEXTURE.
  // Remix reads one texture and a live multiplier. Keep the native path intact
  // and preserve alpha even when the game's colour stage used a two-colour ramp.
  const DWORD factor = (DWORD(draw.textureAlphaFactor.value_or(255)) << 24) | (embers ? 0xffffffu : draw.emissionRGB);
  s_device->SetRenderState(D3DRS_TEXTUREFACTOR, factor);
  s_device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
  s_device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TEXTURE);
  s_device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  return draw.emissionRGB != 0;
}

// D3D9 natively interpolates DIFFUSE and SPECULAR using the original
// texture. Leave stage 1 disabled so a missing helper or plain D3D9 can
// still display the ramp. Remix samples the optional helper at raw TEX0.
void set_particle(const Draw& draw) noexcept {
  auto* d = s_device.Get();
  set_sampler(0, draw.base);
  d->SetTextureStageState(0, D3DTSS_COLORARG0, D3DTA_TEXTURE);
  d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
  d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_SPECULAR);
  d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_LERP);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
  d->SetTextureStageState(0, D3DTSS_ALPHAOP, draw.rasterAlphaOnly ? D3DTOP_SELECTARG1 : D3DTOP_MODULATE);
  d->SetRenderState(D3DRS_TEXTUREFACTOR, 0xffffffff);

  const auto& ramp = *draw.particle;
  if (!s_initializeRemix || (!ramp.mask && !ramp.indirect)) return;
  const auto* mask = ramp.mask ? &ramp.mask->stage : nullptr;
  const auto* indirect = ramp.indirect ? &ramp.indirect->stage : nullptr;
  const auto helper = s_particleMasks.get(draw.base, mask, indirect);
  if (!helper) return;
  const float scale = ramp.scaleS / float(draw.base.texture->width);
  if (indirect && scale != ramp.scaleT / float(draw.base.texture->height)) return;
  auto* image = texture_for(helper);
  if (!image || !check(d->SetTexture(1, image), "Bind particle helper")) return;
  set_sampler(1, indirect ? draw.base : *mask);
  d->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
  d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
  // Mode 1 is an ordinary RGBA mask. Mode 2 uses the direct intensity
  // for the second endpoint. Mode 3 uses the displaced sample for both.
  const DWORD mode = indirect ? (ramp.batched ? 2 : 3) : 1;
  if (indirect) d->SetRenderState(D3DRS_TEXTUREFACTOR, std::bit_cast<DWORD>(scale));
  d->SetTextureStageState(1, D3DTSS_CONSTANT, 0x44555000 | mode);
}

bool set_material(const Draw& draw, const WaterSurface* surface, D3DMATERIAL9& previous, bool& bound) noexcept {
  auto* d = s_device.Get();
  d->SetRenderState(D3DRS_CULLMODE, draw.cull == GX_CULL_FRONT  ? D3DCULL_CW
                                    : draw.cull == GX_CULL_BACK ? D3DCULL_CCW
                                                                : D3DCULL_NONE);
  // GXCompare and D3DCMPFUNC have the same ordering, starting at zero and one respectively.
  static_assert(GX_NEVER == 0 && GX_ALWAYS + 1 == D3DCMP_ALWAYS);
  d->SetRenderState(D3DRS_ZENABLE, draw.depthTest);
  d->SetRenderState(D3DRS_ZWRITEENABLE, draw.depthTest && draw.depthWrite);
  d->SetRenderState(D3DRS_ZFUNC, draw.depthFunc + 1);
  d->SetRenderState(D3DRS_ALPHATESTENABLE, draw.alphaFunc != GX_ALWAYS);
  d->SetRenderState(D3DRS_ALPHAFUNC, draw.alphaFunc + 1);
  d->SetRenderState(D3DRS_ALPHAREF, draw.alphaRef);
  constexpr DWORD rgb = D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE;
  d->SetRenderState(D3DRS_COLORWRITEENABLE,
                    (draw.colorWrite ? rgb : 0) | (draw.alphaWrite ? D3DCOLORWRITEENABLE_ALPHA : 0));
  const bool subtract = draw.blendMode == GX_BM_SUBTRACT;
  d->SetRenderState(D3DRS_ALPHABLENDENABLE, draw.blendMode == GX_BM_BLEND || subtract);
  d->SetRenderState(D3DRS_BLENDOP, subtract ? D3DBLENDOP_REVSUBTRACT : D3DBLENDOP_ADD);
  d->SetRenderState(D3DRS_SRCBLEND, subtract ? D3DBLEND_ONE : blend_factor(draw.srcBlend, true));
  d->SetRenderState(D3DRS_DESTBLEND, subtract ? D3DBLEND_ONE : blend_factor(draw.dstBlend, false));

  auto* image = texture_for(draw.base.texture);
  if (draw.base.texture && !image) {
    return false;
  }
  d->SetTexture(0, image);
  if (draw.particle) {
    set_particle(draw);
    return true;
  }
  if (surface && (draw.water == WaterRole::Shimmer || draw.water == WaterRole::Murk) &&
      (bound = bind_surface(*surface, image, previous))) return true;
  // Fall back to the base sample if the secondary image is unavailable.
  if (draw.water != WaterRole::None && set_water(draw, image)) return true;
  if (image && draw.secondary && draw.secondary->groundBlend) {
    set_ground_blend(draw);
    return true;
  }
  if (image && draw.secondary && draw.secondary->cloud) {
    if (auto* second = texture_for(draw.secondary->stage.texture)) {
      set_clouds(draw, second);
      return true;
    }
  }
  const auto& tint = draw.tint;
  const bool ramp = tint && tint->low != 0;
  const DWORD rgbFactor = tint ? (ramp ? tint->low : tint->high) : 0xffffff;
  if (tint || draw.textureAlphaFactor) {
    d->SetRenderState(D3DRS_TEXTUREFACTOR, (DWORD(draw.textureAlphaFactor.value_or(255)) << 24) | rgbFactor);
  }
  // LERP computes arg0 * arg1 + (1 - arg0) * arg2, independently per channel.
  // A black low endpoint reduces to a plain TFACTOR * TEXTURE modulation.
  if (ramp) {
    d->SetTextureStageState(0, D3DTSS_COLORARG0, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_CONSTANT, 0xff000000 | tint->high);
  }
  d->SetTextureStageState(0, D3DTSS_COLORARG1, ramp ? D3DTA_CONSTANT : tint ? D3DTA_TFACTOR : D3DTA_DIFFUSE);
  const auto input = tint ? tint->input : TintInput::Texture;
  const DWORD mask = input == TintInput::RasterAlpha ? D3DTA_DIFFUSE | D3DTA_ALPHAREPLICATE
                     : input == TintInput::RasterColor ? D3DTA_DIFFUSE : D3DTA_TEXTURE;
  d->SetTextureStageState(0, D3DTSS_COLORARG2, ramp ? D3DTA_TFACTOR : mask);
  const bool modulate = input == TintInput::RasterColor || (image && input != TintInput::Constant && !draw.rasterColorOnly);
  d->SetTextureStageState(0, D3DTSS_COLOROP, ramp ? D3DTOP_LERP : modulate ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
  const bool textureAlphaOnly = image && draw.textureAlphaOnly;
  const DWORD alphaSource = draw.textureAlphaFactor ? D3DTA_TFACTOR : D3DTA_DIFFUSE;
  d->SetTextureStageState(0, D3DTSS_ALPHAARG1, textureAlphaOnly ? D3DTA_TEXTURE : alphaSource);
  const auto* shade = draw.secondary ? draw.secondary->shade.get() : nullptr;
  // Shaded highlights output KONST alpha independently of all three images.
  const bool modulateAlpha = image && !shade && !draw.rasterAlphaOnly && !textureAlphaOnly;
  d->SetTextureStageState(0, D3DTSS_ALPHAOP, modulateAlpha ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
  if (has_modifier(draw)) {
    const auto scale = tint->diffuseScale;
    d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
    if (tint->subtract) {
      d->SetTextureStageState(1, D3DTSS_CONSTANT, 0xff000000 | tint->subtract);
      d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CONSTANT);
      d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_SUBTRACT);
    } else {
      d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      d->SetTextureStageState(1, D3DTSS_COLOROP,
                              scale == 4 ? D3DTOP_MODULATE4X : scale == 2 ? D3DTOP_MODULATE2X : D3DTOP_MODULATE);
    }
    d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  }
  if (image) {
    set_sampler(0, draw.base);
  }
  if (draw.secondary && draw.secondary->uiMask) {
    auto* mask = texture_for(draw.secondary->stage.texture);
    if (!image || !mask) return false;
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTexture(1, mask);
    set_sampler(1, draw.secondary->stage);
    d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
    d->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
  } else if (draw.secondary && draw.secondary->uiGlow) {
    const auto& glow = *draw.secondary->uiGlow;
    auto* layer = texture_for(shade->stage.texture);
    auto* mask = texture_for(draw.secondary->stage.texture);
    if (!image || !layer || !mask) return false;
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    // Nested RGB interpolation. Only the final texture contributes opacity.
    for (DWORD i = 1; i <= 2; ++i) {
      d->SetTexture(i, i == 1 ? layer : mask);
      set_sampler(i, i == 1 ? shade->stage : draw.secondary->stage);
      d->SetTextureStageState(i, D3DTSS_TEXCOORDINDEX, i - 1);
      d->SetTextureStageState(i, D3DTSS_CONSTANT, DWORD(i == 1 ? glow.firstWeight : glow.secondWeight) << 24);
      d->SetTextureStageState(i, D3DTSS_COLORARG0, D3DTA_CONSTANT | D3DTA_ALPHAREPLICATE);
      d->SetTextureStageState(i, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      d->SetTextureStageState(i, D3DTSS_COLORARG2, D3DTA_CURRENT);
      d->SetTextureStageState(i, D3DTSS_COLOROP, D3DTOP_LERP);
      d->SetTextureStageState(i, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
      d->SetTextureStageState(i, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
      d->SetTextureStageState(i, D3DTSS_ALPHAOP, i == 1 ? D3DTOP_SELECTARG1 : D3DTOP_MODULATE);
    }
    d->SetTextureStageState(3, D3DTSS_CONSTANT, glow.tint);
    d->SetTextureStageState(3, D3DTSS_COLORARG1, D3DTA_CONSTANT);
    d->SetTextureStageState(3, D3DTSS_COLORARG2, D3DTA_CURRENT);
    d->SetTextureStageState(3, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(3, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
    d->SetTextureStageState(3, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  } else if (draw.secondary && draw.secondary->coverageMasks) {
    // Stage zero supplies RGB + C0 and A0. Never draw an unmasked rectangle.
    auto* maskImage = texture_for(shade->stage.texture);
    auto* phaseImage = texture_for(draw.secondary->stage.texture);
    if (!image || !maskImage || !phaseImage) return false;
    d->SetTextureStageState(0, D3DTSS_CONSTANT, draw.secondary->rgb);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_CONSTANT);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_ADD);
    for (DWORD i = 1; i <= 2; ++i) {
      d->SetTexture(i, i == 1 ? maskImage : phaseImage);
      set_sampler(i, i == 1 ? shade->stage : draw.secondary->stage);
      d->SetTextureStageState(i, D3DTSS_TEXCOORDINDEX, i - 1);
      d->SetTextureStageState(i, D3DTSS_COLORARG1, D3DTA_CURRENT);
      d->SetTextureStageState(i, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      d->SetTextureStageState(i, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
      d->SetTextureStageState(i, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
      d->SetTextureStageState(i, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    }
  } else if (draw.secondary && !draw.secondary->cloud) {
    const auto& highlight = *draw.secondary;
    bool shaded = false;
    if (shade) {
      if (auto* maskImage = texture_for(shade->stage.texture)) {
        d->SetTexture(1, maskImage);
        set_sampler(1, shade->stage);
        d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
        d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
        d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TEXTURE);
        d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
        d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
        d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        shaded = true;
      }
    }
    if (auto* second = texture_for(highlight.stage.texture)) {
      // Finish the signed base offset before adding the tinted sample.
      // MULTIPLYADD is arg1 * arg2 + arg0. Only the RGB combiner changes.
      const DWORD index = shaded || has_modifier(draw) ? 2 : 1;
      d->SetTexture(index, second);
      set_sampler(index, highlight.stage);
      d->SetTextureStageState(index, D3DTSS_TEXCOORDINDEX, 1);
      d->SetTextureStageState(index, D3DTSS_CONSTANT, 0xff000000 | highlight.rgb);
      d->SetTextureStageState(index, D3DTSS_COLORARG0, D3DTA_CURRENT);
      d->SetTextureStageState(index, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      d->SetTextureStageState(index, D3DTSS_COLORARG2, D3DTA_CONSTANT);
      d->SetTextureStageState(index, D3DTSS_COLOROP, D3DTOP_MULTIPLYADD);
      d->SetTextureStageState(index, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
      d->SetTextureStageState(index, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    }
  }
  return true;
}
} // namespace

bool initialize(SDL_Window* window, bool vsync) noexcept {
  const auto hwnd = static_cast<HWND>(
      SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
  int width{}, height{};
  if (!hwnd || !SDL_GetWindowSizeInPixels(window, &width, &height)) {
    Log.error("Cannot resolve SDL window for D3D9Ex");
    return false;
  }
  s_vsync = vsync;
  if (!create_device(hwnd, std::max(width, 1), std::max(height, 1))) {
    shutdown();
    return false;
  }
  return true;
}

bool active() noexcept { return s_device.Get() != nullptr; }
BlendPalette indexed_blending() noexcept { return s_indexedBlend; }
IDirect3DDevice9Ex* device() noexcept { return s_device.Get(); }
void set_vsync(bool vsync) noexcept { s_vsync = vsync; }
void set_view(const Matrix& view) noexcept { s_view = view; }

bool has_water_materials() noexcept { return has_water_density() || (active() && s_setWater); }
bool has_water_density() noexcept { return active() && (s_setWaterV3 || s_setWaterV2); }
bool has_water_scattering() noexcept { return active() && s_setWaterV3; }
void set_water_scattering(bool enabled) noexcept { s_waterScattering = enabled; }
void set_water_density(int percent) noexcept { s_waterDensity = std::clamp(percent, 0, 300); }

bool has_procedural_water() noexcept {
#ifdef AURORA_REMIX_SDK
  return has_water_density() && s_remix.SetConfigVariable;
#else
  return false;
#endif
}

void set_water_waves(bool tuned, int wavelengthCm) noexcept {
#ifdef AURORA_REMIX_SDK
  if (!has_procedural_water()) return;
  // Match the stock dispersion (wavelength / period²) as the peak moves.
  const int cm = tuned ? std::clamp(wavelengthCm, 10, 200) : 36;
  const float period = 0.77f * std::sqrt(float(cm) / 36.f);
  const auto set = [](const char* name, float value, int precision = 2) {
    char text[24]{};
    const auto result = std::to_chars(text, text + sizeof(text) - 1, value, std::chars_format::fixed, precision);
    if (result.ec != std::errc{} || s_remix.SetConfigVariable(name, text) != REMIXAPI_ERROR_CODE_SUCCESS)
      Log.warn("Remix could not update {}", name);
  };
  set("rtx.waterSim.waveSlope", tuned ? 0.05f : 0.035f, 3);
  set("rtx.waterSim.waveSpread", tuned ? 0.65f : 0.4f);
  set("rtx.waterSim.wavePeakLengthMeters", float(cm) / 100.f);
  set("rtx.waterSim.wavePeriodSeconds", period);
#endif
}

void set_procedural_water(bool enabled) noexcept {
#ifdef AURORA_REMIX_SDK
  if (!has_procedural_water()) return;
  // The SDK queues the change for the render thread. Detail replaces the
  // converted normals on horizontal water while the simulation is active.
  if ((enabled && s_remix.SetConfigVariable("rtx.waterSim.detail", "True") != REMIXAPI_ERROR_CODE_SUCCESS) ||
      s_remix.SetConfigVariable("rtx.waterSim.enable", enabled ? "True" : "False") != REMIXAPI_ERROR_CODE_SUCCESS) {
    Log.warn("Remix could not change the water simulation mode");
    return;
  }
  s_proceduralWater = enabled;
#endif
}

void set_water_ripples(int strength, int size, int smoothing) noexcept {
  s_rippleSettings = {std::clamp(strength, 0, 300), std::clamp(smoothing, 0, 100)};
  s_rippleScale = 100.f / std::clamp(size, 25, 400);
}
bool has_grass() noexcept {
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  return s_inScene && s_grass.available() && Grass::supported(s_remix);
#else
  return false;
#endif
}

bool queue_grass(const unsigned char* rgb5a3, unsigned quality, bool scattering, bool cut,
                 const AuroraGrassMesh* meshes, unsigned variants, const float* world, unsigned count) noexcept {
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  if (!has_grass()) return false;
  std::filesystem::path path;
  if (s_grass.needs_texture()) path = grass_texture(rgb5a3);
  if (s_grass.queue(s_remix, path.empty() ? nullptr : path.c_str(), quality, scattering, cut,
                    meshes, variants, world, count, s_drawInstanceFog ? aurora_d3d9_capture_sdk_fog() : 0)) return true;
  if (!s_grass.available()) Log.warn("Remix grass setup failed, using indexed DX9 grass");
#endif
  return false;
}

bool has_local_lights() noexcept {
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  return active() && LocalLights::supported(s_remix);
#else
  return false;
#endif
}

bool has_twilight_lights() noexcept {
  // This export and the private distant-light extension ship together in Twilight V1.
  return s_setVertexColor && has_local_lights();
}

void set_local_lights(const AuroraLocalLight* lights, unsigned count) noexcept {
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  if (has_local_lights() && (lights || !count)) s_localLights.submit(lights, count);
#endif
}

void set_twilight_light(unsigned slot, const AuroraTwilightLight& light) noexcept {
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  if (has_twilight_lights()) s_twilightLights.submit(slot, light);
#endif
}

void set_directional_light(unsigned slot, float x, float y, float z, float r, float g, float b) noexcept {
  if (slot >= s_directionalLights.size()) {
    return;
  }
  auto& light = s_directionalLights[slot];
  light.Type = D3DLIGHT_DIRECTIONAL;
  light.Direction = {x, y, z};
  light.Diffuse = {r, g, b, 1.f};
}
void set_bloom(const AuroraBloom& bloom) noexcept { s_bloom = bloom; }
bool has_character_pose() noexcept {
  // Gate only the producer. Already queued scopes must always reach their matching clear.
  return active() && s_setBulblin && s_bulblinEnabled && s_bulblinEnabled();
}
void set_character_pose(uint32_t actor, uint8_t slot, const void* matrixBytes) noexcept {
  s_characterPose = 0;
  if (!s_setBulblin || !matrixBytes || slot >= 4) return;
  auto& pose = s_characterPoses.emplace_back();
  pose.actor = actor;
  pose.slot = slot;
  std::memcpy(pose.matrices.data(), matrixBytes, sizeof(pose.matrices));
  s_characterPose = static_cast<uint32_t>(s_characterPoses.size());
}
void enqueue(Draw&& draw) noexcept {
  draw.characterPose = s_characterPose;
  if (sky_color(draw) && !draw.indices.empty()) s_sky.recordColor();
  s_draws.emplace_back(std::move(draw));
}
bool offscreen() noexcept { return s_offscreen; }
bool sky() noexcept { return s_sky.inList; }
bool has_sky_probe() noexcept { return active() && s_initializeRemix; }
void set_weather(float rain, float cloudShadowStrength) noexcept {
  if (s_inScene && s_setWeather)
    check(s_setWeather(s_device.Get(), rain, cloudShadowStrength), "DusklightWeatherV1");
}
bool has_physical_sky() noexcept { return s_inScene && s_setPhysicalSky; }
void set_daylight(AuroraDaylight daylight) noexcept {
  if (s_inScene) s_daylight = daylight;
}
bool set_physical_sky(const AuroraPhysicalSkyV1* sky) noexcept {
  // Submit on the window thread before replay. S_FALSE requests raster fallback.
  // Both sides expire the snapshot each frame, so clearing an inactive sky is free.
  if (!has_physical_sky() || (!sky && !s_physicalSky)) return false;
  const HRESULT result = s_setPhysicalSky(s_device.Get(), sky);
  s_physicalSky = check(result, "DusklightPhysicalSkyV1") && result == S_OK && sky;
  return s_physicalSky;
}
bool has_sky_clouds() noexcept { return s_inScene && s_setPhysicalSkyV2; }
bool set_physical_sky_v2(const AuroraPhysicalSkyV1* sky, const AuroraSkyClouds* clouds) noexcept {
  if (!has_sky_clouds() || (!sky && !s_physicalSky)) return false;
  const HRESULT result = s_setPhysicalSkyV2(s_device.Get(), sky, clouds);
  s_physicalSky = check(result, "DusklightPhysicalSkyV2") && result == S_OK && sky;
  return s_physicalSky;
}
void set_sky(uint8_t list) noexcept { s_sky.select(list); }
void set_offscreen(bool enabled) noexcept { s_offscreen = enabled; }

bool begin_frame(uint32_t width, uint32_t height) noexcept {
  if (!active() || !width || !height || s_inScene) {
    return false;
  }
  if (s_reset || width != s_params.BackBufferWidth || height != s_params.BackBufferHeight ||
      interval() != s_params.PresentationInterval) {
    // No outstanding backbuffer or depth surface references. Ex preserves ordinary
    // default-pool textures and UI buffers across a same-device reset.
    s_params.BackBufferWidth = width;
    s_params.BackBufferHeight = height;
    s_params.PresentationInterval = interval();
    auto params = s_params;
    s_skyBuffers.clear();
    if (!check(s_device->ResetEx(&params, nullptr), "ResetEx")) {
      s_reset = true;
      return false;
    }
    s_reset = false;
    Log.info("Reset D3D9Ex to {}x{}, vsync {}", width, height, s_vsync);
  }
  full_viewport();
  if (!check(s_device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000, 1.f, 0), "Clear") ||
      !check(s_device->BeginScene(), "BeginScene")) {
    s_reset = true;
    return false;
  }
  s_inScene = true;
  begin_fog_frame(s_setFog != nullptr);
  s_sky = {};
  s_daylight = {};
  s_physicalSky = false;
  s_bloom = {};
  s_directionalLights = {};
#ifdef AURORA_REMIX_LIGHT_TEST
  s_lightTest.begin(s_remix);
#elif defined(AURORA_REMIX_SDK)
  s_twilightLights.begin_frame();
  s_grass.begin_frame();
#endif
  return true;
}

void replay() noexcept {
  finish_fog_trace();
  // Both sky submission and lighting can arrive after room geometry. Never
  // apply yesterday's state to a menu, a rejected sky or a moon-only frame.
  const bool daylight = s_inScene && s_physicalSky && s_directionalLights[0].Type == D3DLIGHT_DIRECTIONAL;
  const bool shadeRooms = daylight && s_daylight.vertexShading > 0.f;
  std::array<uint8_t, 256> shadeTable;
  if (shadeRooms) shadeTable = daylight_shade_table(std::min(1.f, s_daylight.vertexShading));
  if (daylight) {
    auto& sun = s_directionalLights[0].Diffuse;
    const float scale = 1.f + s_daylight.sunBoost;
    sun.r *= scale;
    sun.g *= scale;
    sun.b *= scale;
    delay_linear_fog(s_daylight.fogDelay);
    if (s_bloom.glowEnabled && s_bloom.mode == AURORA_BLOOM_DUSK && s_bloom.threshold > 110) {
      s_bloom.threshold -= uint8_t((s_bloom.threshold - 110) * s_daylight.bloomReduction + 0.5f);
    }
  }
  if (s_inScene && s_setTwilightSky) {
    check(s_setTwilightSky(s_device.Get(), static_cast<DWORD>(s_sky.resolve(s_physicalSky))), "DusklightTwilightSkyV1");
  }
  if (s_inScene && s_setFog) check(s_setFog(s_device.Get(), nullptr), "Reset DusklightFogV1");
  // The game resolves bloom late in the GX stream. Replay has the entire frame
  // here, before any D3D draw can trigger Remix injection. Send UNSET on gaps.
  if (s_inScene && s_setBloom) {
    const DWORD params = s_bloom.threshold | (DWORD(s_bloom.size) << 8) | (DWORD(s_bloom.density) << 16) |
                         (DWORD(s_bloom.soft != 0) << 24) | (DWORD(s_bloom.glowEnabled != 0) << 25);
    check(s_setBloom(s_device.Get(), s_bloom.mode, params, s_bloom.blendRGBA, s_bloom.monoRGBA, s_bloom.multiplier),
          "DusklightBloomV1");
  }
#ifndef AURORA_REMIX_LIGHT_TEST
#ifdef AURORA_REMIX_SDK
  if (s_inScene) {
    const auto result = s_localLights.replay(s_remix);
    if (result != REMIXAPI_ERROR_CODE_SUCCESS && s_errors < 10) {
      Log.warn("Remix local light submission failed ({}), retrying", static_cast<uint32_t>(result));
      ++s_errors;
    }
    const auto twilight = s_twilightLights.replay(s_remix);
    if (twilight != REMIXAPI_ERROR_CODE_SUCCESS && s_errors < 10) {
      Log.warn("Remix Twilight light submission failed ({}), retrying", static_cast<uint32_t>(twilight));
      ++s_errors;
    }
  }
#endif
  // Remix reads legacy lights even with D3DRS_LIGHTING off. Keep the isolated
  // SDK light test independent and discard stale state on UI-only frames too.
  if (s_inScene && s_initializeRemix) {
    for (unsigned slot = 0; slot < s_directionalLights.size(); ++slot) {
      const auto& light = s_directionalLights[slot];
      const bool enabled = light.Type == D3DLIGHT_DIRECTIONAL && check(s_device->SetLight(slot, &light), "SetLight");
      if ((enabled || s_lightEnabled[slot]) && check(s_device->LightEnable(slot, enabled), "LightEnable")) {
        s_lightEnabled[slot] = enabled;
      }
    }
  }
#endif
  // Release expired revisions on UI-only frames too. A failed upload can retry
  // next frame without repeating the same allocation for every use this frame.
  std::erase_if(s_textures, [](const auto& pair) { return !pair.second.image || pair.second.source.expired(); });
  if (!s_inScene || s_draws.empty()) {
    clear_draws();
    return;
  }
  auto* d = s_device.Get();
  static_assert(sizeof(Vertex) == 36 && sizeof(DualUVVertex) == 44);
  d->SetVertexShader(nullptr);
  d->SetPixelShader(nullptr);
  constexpr DWORD vertexFormat = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE;
  static_assert(sizeof(ParticleVertex) == 40 && offsetof(ParticleVertex, primary) == 24 &&
                offsetof(ParticleVertex, secondary) == 28 && offsetof(ParticleVertex, u) == 32);
  constexpr DWORD blendFormat = D3DFVF_XYZB2 | D3DFVF_LASTBETA_UBYTE4 | D3DFVF_NORMAL | D3DFVF_DIFFUSE;
  static_assert(sizeof(BlendVertex) == 52 && offsetof(BlendVertex, indices) == 16 &&
                offsetof(BlendVertex, nx) == 20 && offsetof(BlendVertex, u) == 36);
  DWORD currentFormat = 0;
  bool blending = false;
  const auto set_blending = [&](bool enable) {
    d->SetRenderState(D3DRS_VERTEXBLEND, enable ? D3DVBF_1WEIGHTS : D3DVBF_DISABLE);
    d->SetRenderState(D3DRS_INDEXEDVERTEXBLENDENABLE, enable);
    blending = enable;
  };
  set_blending(false);
  size_t skySlot = 0;
  d->SetRenderState(D3DRS_LIGHTING, FALSE);
  d->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
  d->SetRenderState(D3DRS_FOGENABLE, FALSE);
  d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
  d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
  d->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
  d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
  disable_stage(3);
  disable_stage(2);
  disable_stage(1);
  for (DWORD index = 0; index < 3; ++index) {
    d->SetSamplerState(index, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
  }

  const auto identity = DirectX::XMMatrixIdentity();
  auto view = to_d3d(s_view);
  auto inverseView = DirectX::XMMatrixInverse(nullptr, view);
  if (DirectX::XMMatrixIsNaN(inverseView) || DirectX::XMMatrixIsInfinite(inverseView)) {
    view = inverseView = identity;
  }
  const auto surfaces = has_water_materials() ? water_surfaces(s_draws) : std::vector<WaterSurface>{};
  auto nextSurface = surfaces.begin();
  uint32_t currentFog = 0;
  uint32_t currentPose = 0;
  const auto clearPose = [&] {
    check(s_setBulblin(d, 0, 0, nullptr), "Clear DusklightBulblinV1");
    currentPose = 0;
  };
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  // The first world draw establishes the camera. Queue before HUD injection.
  bool grassPending = true;
  const auto replayGrass = [&] {
    if (!s_grass.replay(s_remix, s_drawInstanceFog, sdk_fog_data))
      Log.warn("Remix grass submission failed, using DX9 next frame");
    grassPending = false;
  };
#endif
  for (auto& draw : s_draws) {
    const auto* surface = nextSurface != surfaces.end() && nextSurface->draw == &draw ? &*nextSurface++ : nullptr;
    if (surface && surface->skip) continue;
    const auto count = draw.vertex_count();
    if (draw.cull == GX_CULL_ALL || draw.indices.empty() || draw.indices.size() % 3 != 0 || !count ||
        (!draw.palette && count > 65536) || *std::max_element(draw.indices.begin(), draw.indices.end()) >= count) {
      continue;
    }
    auto projection = draw.projection;
    if (!set_viewport(draw, projection)) {
      continue;
    }
    const DWORD format = (draw.palette ? blendFormat : vertexFormat) | (draw.secondary ? D3DFVF_TEX2 : D3DFVF_TEX1) |
                         (draw.particle ? D3DFVF_SPECULAR : 0);
    if (format != currentFormat) {
      if (!check(d->SetFVF(format), "SetFVF")) continue;
      currentFormat = format;
    }
    D3DMATERIAL9 previous;
    bool bound = false;
    if (!set_material(draw, surface, previous, bound)) continue;
    // Switch only at submitted material boundaries. Split GX primitives and
    // eight-slot batches retain the same complete world-space pose.
    if (draw.characterPose != currentPose) {
      if (currentPose) clearPose();
      if (draw.characterPose) {
        const auto& pose = s_characterPoses[draw.characterPose - 1];
        if (check(s_setBulblin(d, pose.actor, pose.slot, pose.matrices.data()), "DusklightBulblinV1")) {
          currentPose = draw.characterPose;
        } else {
          clearPose();
        }
      }
    }
    // Scope the runtime metadata to the actual draw order, including every split palette batch.
    // The merged shimmer draw owns the skipped murk layer's colour and atmospheric fog.
    const uint32_t fogIndex = bound ? surface->fog_index() : (draw.water == WaterRole::Murk ? 0 : draw.fogIndex);
    if (s_setFog && fogIndex != currentFog) {
      if (check(s_setFog(d, fog_data(fogIndex)), "DusklightFogV1")) {
        currentFog = fogIndex;
      } else {
        check(s_setFog(d, nullptr), "Clear rejected DusklightFogV1");
        currentFog = 0;
      }
    }
    const bool decal = draw.terrainOverlay && !bound && s_setStaticDecal &&
                       check(s_setStaticDecal(d, &previous), "DusklightStaticDecalV1");
    const bool shade = shadeRooms && draw.daylightShade;
    const bool authored = (draw.authoredVertexColor || draw.rasterColorOnly || shade) &&
                          !bound && !draw.terrainOverlay && s_setVertexColor &&
                          check(s_setVertexColor(d, &previous), "DusklightSetVertexColorV1");
    const bool emissive = draw.emission != AURORA_EMISSION_NONE && !bound && !decal && !authored &&
                          mark_emission(draw, previous);
    const bool family = draw.surfaceFamily && s_setSurfaceFamily && !bound && !decal && !authored &&
                        !emissive && !draw.characterPose &&
                        check(d->GetMaterial(&previous), "Read surface material") &&
                        check(s_setSurfaceFamily(d, &previous, draw.surfaceFamily), "DusklightSurfaceFamilyV1");
    if (authored && draw.authoredVertexColor) apply_room_vertex_gain(draw);
    if (authored && shade) apply_daylight_shade(draw, shadeTable);
    if (blending != bool(draw.palette)) set_blending(bool(draw.palette));
    transform(D3DTS_VIEW, draw.perspective ? view : identity);
    transform(D3DTS_PROJECTION, to_d3d(projection));
    const auto submit = [&](const void* data, UINT stride, UINT vertices, UINT first, UINT indices) {
      if (draw.sky && s_initializeRemix &&
          submit_sky(skySlot++, data, stride, vertices, draw.indices.data() + first, indices)) return;
      check(d->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, vertices, indices / 3, draw.indices.data() + first,
                                      D3DFMT_INDEX16, data, stride), "DrawIndexedPrimitiveUP");
    };
    const UINT indexCount = static_cast<UINT>(draw.indices.size());
    if (draw.palette) {
      const auto& palette = *draw.palette;
      const auto setBone = [&](unsigned index, unsigned slot) {
        transform(D3DTS_WORLDMATRIX(index), DirectX::XMMatrixMultiply(to_d3d(palette.modelView[slot]), inverseView));
      };
      if (palette.batches.empty()) {
        for (unsigned i = 0; i < palette.count; ++i) setBone(i, i);
        submit(palette.vertices.data(), sizeof(BlendVertex), static_cast<UINT>(count), 0, indexCount);
      } else {
        for (const auto& batch : palette.batches) {
          for (unsigned i = 0; i < batch.count; ++i) setBone(i, batch.slots[i]);
          submit(palette.vertices.data() + batch.firstVertex, sizeof(BlendVertex), batch.vertexCount,
                 batch.firstIndex, batch.indexCount);
        }
      }
    } else {
      const auto mv = to_d3d(draw.modelView);
      transform(D3DTS_WORLD, draw.perspective ? DirectX::XMMatrixMultiply(mv, inverseView) : mv);
      if (draw.particle) {
        submit(draw.particle->vertices.data(), sizeof(ParticleVertex), static_cast<UINT>(count), 0, indexCount);
      } else if (draw.secondary) {
        submit(draw.secondary->vertices.data(), sizeof(DualUVVertex), static_cast<UINT>(count), 0, indexCount);
      } else {
        submit(draw.vertices.data(), sizeof(Vertex), static_cast<UINT>(count), 0, indexCount);
      }
    }
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
    if (grassPending && draw.perspective && !draw.sky) replayGrass();
#endif
    if (draw.emission == AURORA_EMISSION_EMBERS) d->SetTexture(1, nullptr);
    if (bound || decal || authored || emissive || family) check(d->SetMaterial(&previous), "Restore draw material");
    if (bound) {
      d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
    }
    if (draw.particle && (draw.particle->mask || draw.particle->indirect)) {
      d->SetTexture(1, nullptr);
      d->SetTextureStageState(1, D3DTSS_CONSTANT, 0);
      d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      d->SetRenderState(D3DRS_TEXTUREFACTOR, 0xffffffff);
    } else if (draw.water != WaterRole::None) {
      clear_water(draw);
    } else if (draw.secondary) {
      if (draw.secondary->uiGlow) disable_stage(3);
      if (draw.secondary->groundBlend) d->SetTextureStageState(1, D3DTSS_CONSTANT, 0);
      const DWORD last = draw.secondary->shade || draw.secondary->cloud || has_modifier(draw) ? 2 : 1;
      for (DWORD index = 1; index <= last; ++index) {
        disable_stage(index);
        d->SetTexture(index, nullptr);
        d->SetTextureStageState(index, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        d->SetTextureStageState(index, D3DTSS_TEXCOORDINDEX, index);
      }
    } else if (has_modifier(draw)) {
      disable_stage(1);
    }
  }
  if (currentPose) clearPose();
#if defined(AURORA_REMIX_SDK) && !defined(AURORA_REMIX_LIGHT_TEST)
  if (grassPending) replayGrass();
#endif
  if (currentFog) check(s_setFog(d, nullptr), "Clear DusklightFogV1");
  if (blending) set_blending(false);
  d->SetFVF(vertexFormat | D3DFVF_TEX1);
  d->SetTexture(0, nullptr);
  d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
  d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
  full_viewport();
  clear_draws();
}

void end_frame() noexcept {
  if (!s_inScene) {
    return;
  }
  s_inScene = false;
  if (!check(s_device->EndScene(), "EndScene")) {
    s_reset = true;
    return;
  }
#ifdef AURORA_REMIX_LIGHT_TEST
  s_lightTest.measure(s_remix, s_device.Get());
#endif
  const HRESULT hr = s_device->PresentEx(nullptr, nullptr, nullptr, nullptr, 0);
  s_reset = !check(hr, "PresentEx") || hr == S_PRESENT_MODE_CHANGED;
}

void shutdown() noexcept {
  if (s_inScene) {
    s_device->EndScene();
  }
  clear_draws();
  s_particleMasks.clear();
  s_textures.clear();
  s_skyBuffers.clear();
#ifdef AURORA_REMIX_LIGHT_TEST
  s_lightTest.shutdown(s_remix);
#elif defined(AURORA_REMIX_SDK)
  s_grass.shutdown(s_remix);
  s_drawInstanceFog = nullptr;
  const auto lightResult = s_localLights.shutdown(s_remix);
  const auto twilightResult = s_twilightLights.shutdown(s_remix);
  if (twilightResult != REMIXAPI_ERROR_CODE_SUCCESS) {
    Log.warn("Remix Twilight light cleanup failed ({})", static_cast<uint32_t>(twilightResult));
  }
  if (lightResult != REMIXAPI_ERROR_CODE_SUCCESS) {
    Log.warn("Remix local light cleanup failed ({})", static_cast<uint32_t>(lightResult));
  }
#endif
#ifdef AURORA_REMIX_SDK
  if (s_remix.Shutdown) {
    // This SDK releases the registered device and its parent to zero.
    const auto shutdown = s_remix.Shutdown;
    s_remix = {};
    s_device.Detach();
    s_api.Detach();
    const auto result = shutdown();
    if (result != REMIXAPI_ERROR_CODE_SUCCESS) {
      Log.warn("Remix SDK shutdown failed ({})", static_cast<uint32_t>(result));
    }
  }
#endif
  s_device.Reset();
  s_api.Reset();
  s_setBloom = nullptr;
  s_setFog = nullptr;
  s_setBulblin = nullptr;
  s_bulblinEnabled = nullptr;
  s_bloom = {};
  // Explicit unload can hang after Remix device destruction, even without SDK registration.
  // Retain one module reference until process exit and reuse it on recreation.
  if (s_module && !s_initializeRemix) {
    FreeLibrary(std::exchange(s_module, nullptr));
  }
  s_params = {};
  s_view = Identity;
  s_lightEnabled = {};
  s_proceduralWater = false;
  s_setTwilightSky = nullptr;
  s_setWeather = nullptr;
  s_setPhysicalSky = nullptr;
  s_setPhysicalSkyV2 = nullptr;
  s_physicalSky = false;
  s_sky = {};
  s_offscreen = s_inScene = s_reset = false;
  s_indexedBlend = BlendPalette::Disabled;
  s_errors = 0;
}
} // namespace aurora::d3d9
