#pragma once

#include "backend.hpp"
#include "fog_data.hpp"

#include <string>

namespace aurora::gx {
struct GXState;
}

namespace aurora::d3d9 {
// A FIFO ticket has no associated data until replay. Never share mutable
// storage between the SDK producer and the GX command consumer.
void capture_sdk_fog(uint32_t ticket, const gx::GXState& state, uint32_t width,
                     const AuroraEnvironmentFog* environment) noexcept;
const FogV1* sdk_fog_data(uint32_t ticket) noexcept;

// Frame ownership follows the draw list: begin on the window thread, capture on
// the FIFO consumer, then read after the drain barrier through the end of replay.
void begin_fog_frame(bool runtime) noexcept;
void finish_fog_trace() noexcept;
void delay_linear_fog(float fraction) noexcept; // once after the FIFO drain, before SDK and DX9 replay
bool fog_tracing() noexcept;
void fog_label(std::string name) noexcept;
void capture_fog(Draw& draw, const gx::GXState& state, uint32_t targetWidth) noexcept;
const FogV1* fog_data(uint32_t index) noexcept;
} // namespace aurora::d3d9
