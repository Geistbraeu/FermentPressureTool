#ifndef PANEL_PROTOCOL_RULES_H
#define PANEL_PROTOCOL_RULES_H

#include <stdint.h>
#include "panel/SettingsLimits.h"

namespace Panel {
constexpr bool telemetryDue(uint32_t now, uint32_t lastSent, uint32_t intervalMs,
                            uint8_t manualMask, uint8_t previousManualMask) {
  return (manualMask & ~previousManualMask) ||
      now - lastSent >= (manualMask ? MANUAL_TELEMETRY_INTERVAL_MS : intervalMs);
}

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
