#ifndef PANEL_SETTINGS_LIMITS_H
#define PANEL_SETTINGS_LIMITS_H

#include <stdint.h>

namespace Panel {
constexpr float MAX_TEMP_C = 30.0f;
constexpr float MAX_PRESSURE_BAR = 1.72f;
constexpr uint16_t DEFAULT_ADS_RATE_SPS = 32;
constexpr uint32_t DEFAULT_TELEMETRY_INTERVAL_MS = 5000;
constexpr uint32_t MANUAL_TELEMETRY_INTERVAL_MS = 900;
constexpr uint8_t MIN_DISPLAY_BRIGHTNESS = 1;
constexpr uint8_t MAX_DISPLAY_BRIGHTNESS = 255;
constexpr uint8_t DEFAULT_DISPLAY_BRIGHTNESS = MAX_DISPLAY_BRIGHTNESS;

constexpr bool validTelemetryInterval(uint32_t intervalMs) {
  return intervalMs >= 1000 && intervalMs <= 10000;
}

constexpr bool validPressure(float pressure, float hysteresis) {
  return pressure >= 0.04f && pressure <= MAX_PRESSURE_BAR &&
      hysteresis >= 0.005f && hysteresis <= 0.13f && hysteresis < pressure;
}

constexpr bool validAdsRate(uint16_t samplesPerSecond) {
  return samplesPerSecond == 16 || samplesPerSecond == 32 ||
      samplesPerSecond == 64 || samplesPerSecond == 128 ||
      samplesPerSecond == 250 || samplesPerSecond == 475 ||
      samplesPerSecond == 860;
}

constexpr bool validTemperatureSettings(float temperature, float hysteresis,
                                        uint32_t intervalMs) {
  return temperature >= 0.0f && temperature <= MAX_TEMP_C &&
      hysteresis >= 0.1f && hysteresis <= 5.0f &&
      intervalMs >= 10000 && intervalMs <= 3600000;
}

constexpr bool validDisplayBrightness(uint32_t brightness) {
  return brightness >= MIN_DISPLAY_BRIGHTNESS &&
      brightness <= MAX_DISPLAY_BRIGHTNESS;
}

constexpr bool safeHeaterTemperature(bool valid, float raw, float adjusted) {
  return valid && raw < MAX_TEMP_C && adjusted < MAX_TEMP_C;
}
}
#endif
