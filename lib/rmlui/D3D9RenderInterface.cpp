#include "D3D9RenderInterface.hpp"

#include "RuntimeTextureProvider.hpp"
#include "../d3d9/backend.hpp"
#include "../d3d9/texture.hpp"
#include "../logging.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace aurora::rmlui {
namespace {
constexpr Module Log{"aurora::rmlui::d3d9"};
struct Vertex {
  float x, y, z;
  D3DCOLOR color;
  float u, v;
};
struct Geometry {
  std::vector<Vertex> vertices;
  // RmlUi guarantees immutable indices through ReleaseGeometry.
  Rml::Span<const int> indices;
};

void set_matrix(D3DTRANSFORMSTATETYPE slot, const Rml::ColumnMajorMatrix4f& matrix) {
  // Column-major storage of M is row-major storage of M^T for D3D row vectors.
  D3DMATRIX value;
  std::memcpy(&value, matrix.data(), sizeof(value));
  d3d9::device()->SetTransform(slot, &value);
}
} // namespace

void D3D9RenderInterface::BeginFrame(Rml::Vector2i size) {
  m_size = size;
  m_transform = Rml::Matrix4f::Identity();
  m_emptyScissor = false;
  EnableScissorRegion(false);
  EnableClipMask(false);

  const auto width = static_cast<float>(size.x);
  const auto height = static_cast<float>(size.y);
  set_matrix(D3DTS_VIEW, Rml::Matrix4f::Identity());
  set_matrix(D3DTS_PROJECTION, Rml::Matrix4f::FromColumns({2.f / width, 0.f, 0.f, 0.f}, {0.f, -2.f / height, 0.f, 0.f},
                                                          {0.f, 0.f, 1.f / 20000.f, 0.f},
                                                          {-1.f - 1.f / width, 1.f + 1.f / height, 0.5f, 1.f}));
  auto* d = d3d9::device();
  d->SetVertexShader(nullptr);
  d->SetPixelShader(nullptr);
  d->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
  d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  d->SetRenderState(D3DRS_LIGHTING, FALSE);
  d->SetRenderState(D3DRS_FOGENABLE, FALSE);
  d->SetRenderState(D3DRS_ZENABLE, FALSE);
  d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
  d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
  d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
  d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
  d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
  d->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
  d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
  d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  d->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
  d->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
  d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
  d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TEXTURE);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
  d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
  d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
  d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
  d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
  d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
  d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
  d->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
}

void D3D9RenderInterface::EndFrame() {
  d3d9::device()->SetTexture(0, nullptr);
  EnableScissorRegion(false);
  EnableClipMask(false);
}

Rml::CompiledGeometryHandle D3D9RenderInterface::CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                                 Rml::Span<const int> indices) {
  if (vertices.empty() || indices.empty() || indices.size() % 3 != 0 ||
      std::any_of(indices.begin(), indices.end(), [&](int i) { return i < 0 || size_t(i) >= vertices.size(); })) {
    return 0;
  }
  auto* data = new Geometry;
  data->indices = indices;
  data->vertices.reserve(vertices.size());
  for (const auto& vertex : vertices) {
    const auto color = vertex.colour;
    data->vertices.push_back({vertex.position.x, vertex.position.y, 0.f,
                              D3DCOLOR_ARGB(color.alpha, color.red, color.green, color.blue), vertex.tex_coord.x,
                              vertex.tex_coord.y});
  }
  return reinterpret_cast<Rml::CompiledGeometryHandle>(data);
}

void D3D9RenderInterface::RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                                         Rml::TextureHandle texture) {
  if (!geometry || (m_scissor && m_emptyScissor)) {
    return;
  }
  const auto& data = *reinterpret_cast<const Geometry*>(geometry);
  auto* d = d3d9::device();
  set_matrix(D3DTS_WORLD, m_transform * Rml::Matrix4f::Translate(translation.x, translation.y, 0.f));
  d->SetTexture(0, reinterpret_cast<IDirect3DTexture9*>(texture));
  d->SetTextureStageState(0, D3DTSS_COLOROP, texture ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
  d->SetTextureStageState(0, D3DTSS_ALPHAOP, texture ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
  const auto hr = d->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, static_cast<UINT>(data.vertices.size()),
                                            static_cast<UINT>(data.indices.size() / 3), data.indices.data(),
                                            D3DFMT_INDEX32, data.vertices.data(), sizeof(Vertex));
  if (FAILED(hr) && !m_reportedDrawFailure) {
    Log.error("D3D9 UI draw failed (0x{:08x})", static_cast<uint32_t>(hr));
    m_reportedDrawFailure = true;
  }
}

void D3D9RenderInterface::ReleaseGeometry(Rml::CompiledGeometryHandle geometry) {
  delete reinterpret_cast<Geometry*>(geometry);
}

Rml::TextureHandle D3D9RenderInterface::LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) {
  return load_ui_texture(dimensions, source, [this](Rml::Span<const Rml::byte> texels, Rml::Vector2i size, bool) {
    return GenerateTexture(texels, size);
  });
}

Rml::TextureHandle D3D9RenderInterface::GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) {
  return reinterpret_cast<Rml::TextureHandle>(
      d3d9::upload_rgba({source.data(), source.size()}, dimensions.x, dimensions.y));
}

void D3D9RenderInterface::ReleaseTexture(Rml::TextureHandle texture) {
  if (texture) {
    reinterpret_cast<IDirect3DTexture9*>(texture)->Release();
  }
}

void D3D9RenderInterface::SetTransform(const Rml::Matrix4f* transform) {
  m_transform = transform ? *transform : Rml::Matrix4f::Identity();
}

void D3D9RenderInterface::EnableScissorRegion(bool enable) {
  m_scissor = enable;
  d3d9::device()->SetRenderState(D3DRS_SCISSORTESTENABLE, enable);
}

void D3D9RenderInterface::SetScissorRegion(Rml::Rectanglei region) {
  const RECT scissor{std::max(0, region.Left()), std::max(0, region.Top()), std::min(m_size.x, region.Right()),
                     std::min(m_size.y, region.Bottom())};
  m_emptyScissor = scissor.right <= scissor.left || scissor.bottom <= scissor.top;
  if (!m_emptyScissor) {
    d3d9::device()->SetScissorRect(&scissor);
  }
}

void D3D9RenderInterface::EnableClipMask(bool enable) {
  d3d9::device()->SetRenderState(D3DRS_STENCILENABLE, enable);
  if (!enable) {
    m_stencilRef = 0;
  }
}

void D3D9RenderInterface::RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry,
                                           Rml::Vector2f translation) {
  auto* d = d3d9::device();
  if (operation == Rml::ClipMaskOperation::Intersect) {
    if (m_stencilRef == 255) {
      return;
    }
    d->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
    d->SetRenderState(D3DRS_STENCILREF, m_stencilRef++);
    d->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_INCRSAT);
  } else {
    const bool inverse = operation == Rml::ClipMaskOperation::SetInverse;
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    d->Clear(0, nullptr, D3DCLEAR_STENCIL, 0, 1.f, inverse ? 1 : 0);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, m_scissor);
    d->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
    d->SetRenderState(D3DRS_STENCILREF, inverse ? 0 : 1);
    d->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
    m_stencilRef = 1;
  }
  d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
  RenderGeometry(geometry, translation, 0);
  d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
  d->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
  d->SetRenderState(D3DRS_STENCILREF, m_stencilRef);
  d->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
}

Rml::CompiledShaderHandle D3D9RenderInterface::CompileShader(const Rml::String& name, const Rml::Dictionary&) {
  // ImageEffects skips the geometry entirely for a null handle. Keep the image,
  // omitting shader effects. Filter and backdrop calls use RmlUi's default no-op.
  return name == "image-effects" ? 1 : 0;
}

void D3D9RenderInterface::RenderShader(Rml::CompiledShaderHandle, Rml::CompiledGeometryHandle geometry,
                                       Rml::Vector2f translation, Rml::TextureHandle texture) {
  RenderGeometry(geometry, translation, texture);
}
} // namespace aurora::rmlui
