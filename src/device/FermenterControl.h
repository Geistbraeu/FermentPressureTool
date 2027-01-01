#ifndef FERMENTER_CONTROL_H
#define FERMENTER_CONTROL_H

#include <stdint.h>

namespace FermenterControl {

constexpr uint32_t FERMINATOR_POWER_OFF_MS = 5000;
constexpr uint32_t FERMINATOR_POWER_REQUEST_MAX_AGE_MS = 3000;
constexpr uint32_t MANUAL_VALVE_OPEN_MS = 10000;
constexpr uint32_t HEATER_LAST_VALID_MAX_AGE_MS = 2000;

constexpr bool powerCycleElapsed(uint32_t now, uint32_t startedAt) {
  return static_cast<uint32_t>(now - startedAt) >= FERMINATOR_POWER_OFF_MS;
}

constexpr bool fresh(bool valid, uint32_t now, uint32_t sampledAt,
                     uint32_t maxAgeMs) {
  return valid && static_cast<uint32_t>(now - sampledAt) <= maxAgeMs;
}

constexpr bool manualValveActive(bool active, uint32_t now, uint32_t startedAt) {
  return active && static_cast<uint32_t>(now - startedAt) < MANUAL_VALVE_OPEN_MS;
}

constexpr bool pressureValve(bool enabled, bool measurementValid,
                            bool valveOpen, float pressure,
                            float threshold, float hysteresis) {
  return !enabled || !measurementValid ? false
       : pressure > threshold ? true
       : pressure < threshold - hysteresis ? false
       : valveOpen;
}

constexpr bool pressureValveWithManualOpen(bool manualOpen, bool enabled,
                                          bool measurementValid, bool valveOpen,
                                          float pressure, float threshold,
                                          float hysteresis) {
  return manualOpen || pressureValve(enabled, measurementValid, valveOpen,
                                     pressure, threshold, hysteresis);
}

constexpr bool heaterMeasurementValid(bool measurementValid, bool heaterOn,
                                      uint32_t now, uint32_t sampledAt) {
  return measurementValid ||
      (heaterOn && fresh(true, now, sampledAt, HEATER_LAST_VALID_MAX_AGE_MS));
}

constexpr bool heater(bool enabled, bool measurementValid, bool heaterOn,
                      float temperature, float target, float hysteresis,
                      bool minimumIntervalElapsed) {
  return !enabled || !measurementValid ? false
       : !minimumIntervalElapsed ? heaterOn
       : temperature < target - hysteresis ? true
       : temperature >= target ? false
       : heaterOn;
}

}

#endif
