#pragma once

#include <array>
#include <cstdint>

namespace aurora::d3d9 {
// Shared by DusklightFogV1 and DusklightDrawInstanceFogV1. Copied synchronously.
struct FogV1 {
  uint32_t type{}, rgb{};
  float a{}, bMinusP{}, negQ{}, c{};
  float xScale{}, xBias{};
  std::array<float, 10> k{};
  bool operator==(const FogV1&) const = default;
};
static_assert(sizeof(FogV1) == 72);
} // namespace aurora::d3d9
