#pragma once

#include "fog_data.hpp"

#include <remix/remix_c.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace aurora::d3d9 {
// Private DusklightDrawInstanceFogV1 ABI. Ranges cover the transform array
// in order, starting at zero. The runtime copies them before returning.
struct SdkFogRangeV1 {
  uint32_t endExclusive;
  FogV1 fog;
};
static_assert(sizeof(SdkFogRangeV1) == 76 && offsetof(SdkFogRangeV1, fog) == 4);
using DrawInstanceFogV1 = remixapi_ErrorCode(REMIXAPI_CALL*)(const remixapi_InstanceInfo*,
                                                            const SdkFogRangeV1*, uint32_t);

// One per SDK draw. The producer records packet boundaries in the final
// transform order. Only replay, after the FIFO drain, may resolve tokens.
class SdkFogBatch {
  struct Packet {
    uint32_t endExclusive;
    uint32_t token;
  };
  std::vector<Packet> packets;
  std::vector<SdkFogRangeV1> ranges;

public:
  void clear() { packets.clear(); }

  // Pass the cumulative transform count. A packet may contribute nothing
  // to this group after partitioning by material or mesh variant.
  void append(uint32_t endExclusive, uint32_t token) {
    if (!endExclusive || (!packets.empty() && endExclusive == packets.back().endExclusive)) return;
    if (!packets.empty() && packets.back().token == token)
      packets.back().endExclusive = endExclusive;
    else
      packets.push_back({endExclusive, token});
  }

  remixapi_ErrorCode submit(const remixapi_Interface& sdk, const remixapi_InstanceInfo& draw,
                           DrawInstanceFogV1 drawFog, const FogV1* (*resolve)(uint32_t)) {
    if (!drawFog || !resolve || packets.empty()) return sdk.DrawInstance(&draw);
    ranges.clear();
    bool hasFog = false;
    for (const auto& packet : packets) {
      const FogV1* fog = packet.token ? resolve(packet.token) : nullptr;
      const FogV1 state = fog && fog->type ? *fog : FogV1{};
      hasFog |= state.type != 0;
      if (!ranges.empty() && ranges.back().fog == state)
        ranges.back().endExclusive = packet.endExclusive;
      else
        ranges.push_back({packet.endExclusive, state});
    }
    if (!hasFog) return sdk.DrawInstance(&draw);
    return drawFog(&draw, ranges.data(), static_cast<uint32_t>(ranges.size()));
  }
};
} // namespace aurora::d3d9
