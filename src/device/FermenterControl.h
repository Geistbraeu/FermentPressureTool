#ifndef FERMENTER_CONTROL_H
#define FERMENTER_CONTROL_H

#include <stdint.h>

namespace FermenterControl {

constexpr bool fresh(bool valid, uint32_t now, uint32_t sampledAt,
                     uint32_t maxAgeMs) {
  return valid && static_cast<uint32_t>(now - sampledAt) <= maxAgeMs;
}

constexpr bool pressureValve(bool enabled, bool measurementValid,
                            bool valveOpen, float pressure,
                            float threshold, float hysteresis) {
  return !enabled || !measurementValid ? false
       : pressure > threshold ? true
       : pressure < threshold - hysteresis ? false
       : valveOpen;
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
