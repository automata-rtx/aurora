#pragma once

#include "backend.hpp"

#include <string>

namespace aurora::gx {
struct GXState;
}

namespace aurora::d3d9 {
// Wire layout for DusklightFogV1. The runtime copies the data synchronously.
struct FogV1 {
  uint32_t type{}, rgb{};
  float a{}, bMinusP{}, negQ{}, c{};
  float xScale{}, xBias{};
  std::array<float, 10> k{};
  bool operator==(const FogV1&) const = default;
};
static_assert(sizeof(FogV1) == 72);

// Frame ownership follows the draw list: begin on the window thread, capture on
// the FIFO consumer, then read after the drain barrier through the end of replay.
void begin_fog_frame(bool runtime) noexcept;
void finish_fog_trace() noexcept;
bool fog_tracing() noexcept;
void fog_label(std::string name) noexcept;
void capture_fog(Draw& draw, const gx::GXState& state, uint32_t targetWidth) noexcept;
const FogV1* fog_data(uint32_t index) noexcept;
} // namespace aurora::d3d9
