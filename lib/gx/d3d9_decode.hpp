#pragma once

#include "../d3d9/backend.hpp"
#include <dolphin/gx.h>

#include <optional>
#include <span>

namespace aurora::gx {
struct GXState;
void set_d3d9_projection(d3d9::Draw& draw, const GXState& state) noexcept;

// Call only for marked room geometry, after decoding and resolving textures.
void apply_ground_color(d3d9::Draw& draw, const GXState& state, AuroraTerrainRole role) noexcept;
bool is_terrain_overlay(const d3d9::Draw& draw, const GXState& state) noexcept;
bool accepts_surface_family(const d3d9::Draw& draw, const GXState& state) noexcept;
bool is_twilight_room_color(const d3d9::Draw& draw, const GXState& state) noexcept;

// Resolve the live bright endpoint at FIFO consumption. Black is a valid off state, distinct from no match.
std::optional<u32> solid_emission_rgb(AuroraEmission kind, const d3d9::Draw& draw, const GXState& state) noexcept;

// Decode at FIFO consumption time. bind_texture resolves the base and optional stages together.
// Index bytes are optional, unaligned native-endian u16s from GX_AURORA_DRAW_INDEXED.
bool decode_d3d9_draw(d3d9::Draw& draw, GXTexMapID& map, const GXState& state, GXPrimitive prim, GXVtxFmt fmt,
                      u16 vertexCount, std::span<const u8> vertices, std::span<const u8> indices = {},
                      d3d9::BlendPalette indexedBlend = d3d9::BlendPalette::Disabled, bool sky = false) noexcept;
} // namespace aurora::gx
