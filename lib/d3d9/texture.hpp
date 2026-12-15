#pragma once

#include <cstdint>
#include <span>

struct IDirect3DTexture9;

namespace aurora::d3d9 {
// Transfers a single COM reference to the caller. The source is tightly packed RGBA8.
IDirect3DTexture9* upload_rgba(std::span<const uint8_t> rgba, uint32_t width, uint32_t height) noexcept;
} // namespace aurora::d3d9
