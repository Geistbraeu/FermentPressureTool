#include "panel/PanelState.h"
#include <math.h>

namespace Panel {
QueueHandle_t commands = nullptr;
QueueHandle_t results = nullptr;
static portMUX_TYPE snapshotMutex = portMUX_INITIALIZER_UNLOCKED;
static Snapshot sharedSnapshot;

const char* controlStartupStatusName(ControlStartupStatus status) {
  switch (status) {
    case ControlStartupStatus::Starting: return "starting";
    case ControlStartupStatus::I2cInitFailed: return "i2c_init_failed";
    case ControlStartupStatus::ExpanderInitFailed: return "pcf_init_failed";
    case ControlStartupStatus::ExpanderArmFailed: return "pcf_arm_failed";
    case ControlStartupStatus::WatchdogInitFailed: return "watchdog_init_failed";
    case ControlStartupStatus::WatchdogSubscribeFailed: return "watchdog_subscribe_failed";
    case ControlStartupStatus::Running: return "running";
  }
  return "unknown";
}

void readSnapshot(Snapshot& snapshot) {
  portENTER_CRITICAL(&snapshotMutex);
  snapshot = sharedSnapshot;
  portEXIT_CRITICAL(&snapshotMutex);
}

void publishSnapshot(const Snapshot& snapshot) {
  portENTER_CRITICAL(&snapshotMutex);
  sharedSnapshot = snapshot;
  portEXIT_CRITICAL(&snapshotMutex);
}

bool validSettings(const Settings& s, uint8_t channel) {
  return channel < 2 && s.revision > 0 &&
      isfinite(s.pressureBar) && isfinite(s.pressureHysteresisBar) &&
      validPressure(s.pressureBar, s.pressureHysteresisBar) &&
      (channel == 0 ||
       (isfinite(s.temperatureC) && isfinite(s.temperatureHysteresisC) &&
        validTemperatureSettings(s.temperatureC, s.temperatureHysteresisC,
                                 s.heaterIntervalMs)));
}

bool validCalibration(const Calibration& c) {
  return isfinite(c.offsetVoltage) && c.offsetVoltage >= 0.3f && c.offsetVoltage <= 1.0f &&
      isfinite(c.maxPsi) && c.maxPsi >= 1.0f && c.maxPsi <= 1000.0f &&
      isfinite(c.temperatureOffset) && fabsf(c.temperatureOffset) <= 10.0f;
}
}
