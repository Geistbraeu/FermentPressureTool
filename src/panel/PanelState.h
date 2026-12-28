#ifndef PANEL_STATE_H
#define PANEL_STATE_H

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include "panel/SettingsLimits.h"

namespace Panel {
constexpr uint32_t SAMPLE_MAX_AGE_MS = 3000;

struct Settings {
  uint32_t revision = 0;
  float pressureBar = 1.0f;
  float pressureHysteresisBar = 0.035f;
  float temperatureC = 20.0f;
  float temperatureHysteresisC = 0.5f;
  uint32_t heaterIntervalMs = 10000;
  bool enabled = false;
};
struct Calibration {
  float offsetVoltage = 0.515f;
  float maxPsi = 100.0f;
  float temperatureOffset = 0.0f;
};

struct Channel {
  Settings settings;
  float pressureBar = 0;
  float pressureVoltage = 0;
  float temperatureC = 0;
  float rawTemperatureC = 0;
  uint32_t pressureAt = 0;
  uint32_t temperatureAt = 0;
  bool pressureValid = false;
  bool temperatureValid = false;
  bool calibrationValid = true;
  bool valveOpen = false;
  uint32_t valveActivationsPerHour = 0;
  bool manualValveOpen = false;
  uint32_t manualValveStartedAt = 0;
  bool heaterOn = false;
};

enum class PowerCycleStatus : uint8_t { Idle, InProgress, Completed, Busy, Expired, OutputError };
enum class ControlStartupStatus : uint8_t {
  Starting, I2cInitFailed, ExpanderInitFailed, ExpanderArmFailed,
  WatchdogInitFailed, WatchdogSubscribeFailed, Running
};
const char* controlStartupStatusName(ControlStartupStatus status);

struct Snapshot {
  Channel channel[2];
  float chipTemperatureC = 0;
  uint32_t chipTemperatureAt = 0;
  bool chipTemperatureValid = false;
  float cabinetTemperatureC = 0;
  uint32_t cabinetTemperatureAt = 0;
  bool cabinetTemperatureValid = false;
  uint8_t displayBrightness[2] = {
      DEFAULT_DISPLAY_BRIGHTNESS, DEFAULT_DISPLAY_BRIGHTNESS};
  bool displayEnabled[2] = {true, true};
  uint32_t updatedAt = 0;
  uint32_t mirrorValidAfter = 0;
  bool outputFault = false;
  bool pcfFault = false;
  bool adsFault = true;
  bool displayI2cChecked = false;
  bool displayI2cFault = false;
  bool ferminatorPowerOn = false;
  bool mirrorInvalidated = false;
  PowerCycleStatus powerCycle = PowerCycleStatus::Idle;
  ControlStartupStatus controlStartup = ControlStartupStatus::Starting;
  int32_t controlStartupError = 0;
};

enum class CommandKind : uint8_t {
  Setpoints, SetCalibration, Button, Valve, RestartPower, RestartPanel, DisplaySettings
};
struct Command {
  CommandKind kind;
  uint8_t channel;
  Settings settings;
  Calibration calibration;
  uint8_t displayMask;
  uint8_t displayBrightness[2];
  bool displayEnabled[2];
  uint32_t buttonSequence;
  uint8_t button;
  char id[49];
  uint32_t observedUptimeMs;
  uint32_t ttlMs;
  uint32_t enqueuedAt;
};
struct Result {
  CommandKind kind;
  uint8_t channel;
  uint32_t revision;
  char id[49];
  char status[32];
};

extern QueueHandle_t commands;
extern QueueHandle_t results;
void readSnapshot(Snapshot& snapshot);
void publishSnapshot(const Snapshot& snapshot);
bool validSettings(const Settings& settings, uint8_t channel);
bool validCalibration(const Calibration& calibration);
void controlTask(void*);
void startNetwork();
void networkLoop();
}
#endif
