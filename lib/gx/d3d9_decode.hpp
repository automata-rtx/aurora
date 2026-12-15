#pragma once

#include "../d3d9/backend.hpp"
#include <dolphin/gx.h>

#include <span>

namespace aurora::gx {
struct GXState;

// Decode at FIFO consumption time. bind_texture resolves the base and optional stages together.
// Index bytes are optional, unaligned native-endian u16s from GX_AURORA_DRAW_INDEXED.
bool decode_d3d9_draw(d3d9::Draw& draw, GXTexMapID& map, const GXState& state, GXPrimitive prim, GXVtxFmt fmt,
                      u16 vertexCount, std::span<const u8> vertices, std::span<const u8> indices = {},
                      bool indexedBlend = false, bool sky = false) noexcept;
} // namespace aurora::gx
