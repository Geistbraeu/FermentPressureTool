#ifndef PANEL_PROTOCOL_RULES_H
#define PANEL_PROTOCOL_RULES_H

#include <stdint.h>

namespace Panel {
constexpr bool validButtonWindow(uint32_t now, uint32_t observed,
                                 uint32_t ttl, uint32_t connectedAt) {
  return ttl > 0 && ttl <= 15000 && now - observed <= ttl &&
         static_cast<int32_t>(observed - connectedAt) >= 0;
}

constexpr bool validButtonSequence(uint32_t sequence, uint32_t previous) {
  return sequence != 0 && sequence > previous;
}
}
#endif
