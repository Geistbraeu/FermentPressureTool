#include "panel/PanelState.h"
#include "panel/PanelDisplay.h"
#include "config.h"
#include "device/FermenterControl.h"
#include "device/OutputExpander.h"
#include "device/OledMirror.h"
#include <Adafruit_SH110X.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <Preferences.h>
#include <Wire.h>
#include <WiFi.h>
#include <esp_task_wdt.h>
#include <math.h>
#include <new>
#include <string.h>

namespace {
constexpr uint8_t kPower = PanelHardwareConfig::FERMINATOR_POWER_CHANNEL;
constexpr uint8_t kValve1 = PanelHardwareConfig::FERMINATOR_SOLENOID_CHANNEL;
constexpr uint8_t kValve2 = PanelHardwareConfig::FERMZILLA_SOLENOID_CHANNEL;
constexpr uint8_t kHeater = PanelHardwareConfig::HEATER_CHANNEL;
constexpr uint8_t kPressureAdsChannels[] = {
    PanelHardwareConfig::PRESSURE_F1_CHANNEL,
    PanelHardwareConfig::PRESSURE_F2_CHANNEL};
constexpr uint32_t kButtonMs = 200;
constexpr uint32_t kButtonGapMs = 200;
constexpr float kPressurePsiToBar = 0.0689476f;
uint16_t adcDataRateSps = Panel::DEFAULT_ADS_RATE_SPS;
constexpr uint16_t kValveActivityWindowSeconds = 3600;

struct ValveActivityWindow {
  uint16_t buckets[kValveActivityWindowSeconds] = {};
  uint16_t currentBucket = 0;
  uint32_t lastSecond = 0;
  uint32_t count = 0;
  bool initialized = false;
};
ValveActivityWindow valveActivity[2];

void updateValveActivity(ValveActivityWindow& window, bool valveOpen,
                         uint32_t nowMs, uint32_t& count) {
  const uint32_t nowSecond = nowMs / 1000;
  if (!window.initialized) {
    window.lastSecond = nowSecond;
    window.initialized = true;
  } else {
    const uint32_t elapsedSeconds = nowSecond - window.lastSecond;
    if (elapsedSeconds >= kValveActivityWindowSeconds) {
      memset(window.buckets, 0, sizeof(window.buckets));
      window.count = 0;
      window.currentBucket = 0;
    } else {
      for (uint32_t step = 0; step < elapsedSeconds; ++step) {
        window.currentBucket =
            (window.currentBucket + 1) % kValveActivityWindowSeconds;
        window.count -= window.buckets[window.currentBucket];
        window.buckets[window.currentBucket] = 0;
      }
    }
    window.lastSecond = nowSecond;
  }

  if (valveOpen) {
    ++window.buckets[window.currentBucket];
    ++window.count;
  }
  count = window.count;
}

float pressureBarFromVoltage(float voltage, const Panel::Calibration& calibration) {
  float pressure = (voltage - calibration.offsetVoltage) / 4.0f *
      calibration.maxPsi * kPressurePsiToBar;
  return pressure < 0 ? 0 : pressure;
}

uint16_t adsDataRateBits(uint16_t samplesPerSecond) {
  switch (samplesPerSecond) {
    case 16: return 0x0020u;
    case 32: return 0x0040u;
    case 64: return 0x0060u;
    case 128: return 0x0080u;
    case 250: return 0x00a0u;
    case 475: return 0x00c0u;
    case 860: return 0x00e0u;
    default: return 0x0040u;
  }
}

uint8_t pcfButtonChannel(uint8_t button) {
  switch (button) {
    case 0: return PanelHardwareConfig::FERMINATOR_TEMP_UP_CHANNEL;
    case 1: return PanelHardwareConfig::FERMINATOR_TEMP_DOWN_CHANNEL;
    case 2: return PanelHardwareConfig::FERMINATOR_START_STOP_CHANNEL;
    case 3: return PanelHardwareConfig::FERMINATOR_FAN_CHANNEL;
    default: return 0xff;
  }
}

struct StoredSettings {
  uint32_t magic;
  Panel::Settings settings;
};
constexpr uint32_t kSettingsMagic = 0x46455231;

OneWire wire1(PanelHardwareConfig::TEMP_F1_PIN);
OneWire wire2(PanelHardwareConfig::TEMP_F2_PIN);
DallasTemperature temperatures[] = {DallasTemperature(&wire1), DallasTemperature(&wire2)};
Adafruit_SH1107 oled1(PanelDisplay::WIDTH, PanelDisplay::HEIGHT, &Wire, -1,
                      PanelHardwareConfig::I2C_CLOCK_HZ, PanelHardwareConfig::I2C_CLOCK_HZ);
Adafruit_SH1107 oled2(PanelDisplay::WIDTH, PanelDisplay::HEIGHT, PanelHardwareConfig::OLED_F1_MOSI_PIN,
                      PanelHardwareConfig::OLED_F1_SCK_PIN,
                      PanelHardwareConfig::OLED_F1_DC_PIN,
                      PanelHardwareConfig::OLED_F1_RESET_PIN,
                      PanelHardwareConfig::OLED_F1_CS_PIN);

int32_t lastPcfWriteError = 0;
bool pcfFaultLatched = false;
bool writeMaskOnce(uint8_t mask) {
  Wire.beginTransmission(PanelHardwareConfig::PCF8574_ADDRESS);
  if (Wire.write(mask) != 1) {
    Wire.endTransmission();
    lastPcfWriteError = -1;
    pcfFaultLatched = true;
    return false;
  }
  lastPcfWriteError = Wire.endTransmission();
  if (lastPcfWriteError != 0) pcfFaultLatched = true;
  return lastPcfWriteError == 0;
}
bool writeMask(void*, uint8_t mask) {
  uint8_t failures = 0;
  const bool written = retryOutputWrite(
      [&]() {
        if (writeMaskOnce(mask)) return true;
        ++failures;
        return false;
      },
      []() { vTaskDelay(pdMS_TO_TICKS(10)); });
  if (written) pcfFaultLatched = false;
  if (written && failures)
    Serial.printf("[CTRL] PCF8574 write recovered after %u failed attempt(s)\n",
                  static_cast<unsigned>(failures));
  return written;
}
void disableOutputs(void*) { digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW); }
bool enableOutputs(void*) {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, HIGH);
  return true;
}
OutputExpander outputs(nullptr, writeMask, disableOutputs, enableOutputs);

bool writeRegister(uint8_t reg, uint16_t value) {
  Wire.beginTransmission(PanelHardwareConfig::ADS1115_ADDRESS);
  Wire.write(reg);
  Wire.write(static_cast<uint8_t>(value >> 8));
  Wire.write(static_cast<uint8_t>(value));
  return Wire.endTransmission() == 0;
}
bool readRegister(uint8_t reg, uint16_t& value) {
  Wire.beginTransmission(PanelHardwareConfig::ADS1115_ADDRESS);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(PanelHardwareConfig::ADS1115_ADDRESS, static_cast<uint8_t>(2)) != 2)
    return false;
  value = (static_cast<uint16_t>(Wire.read()) << 8) | static_cast<uint8_t>(Wire.read());
  return true;
}

bool probeI2cDisplay() {
  Wire.beginTransmission(DisplayConfig::OLED_I2C_ADDRESS);
  return Wire.endTransmission() == 0;
}

bool initializeI2cDisplay() {
  // The library allocates a new I2C device on each begin; destroy the old one first.
  oled1.~Adafruit_SH1107();
  new (&oled1) Adafruit_SH1107(PanelDisplay::WIDTH, PanelDisplay::HEIGHT, &Wire, -1,
                              PanelHardwareConfig::I2C_CLOCK_HZ,
                              PanelHardwareConfig::I2C_CLOCK_HZ);
  return oled1.begin(DisplayConfig::OLED_I2C_ADDRESS, false);
}

bool validTemperatureAddress(const uint8_t* address) {
  return address[0] == 0x28 && OneWire::crc8(address, 7) == address[7];
}

bool loadCabinetTemperatureAddress(DeviceAddress& address) {
  Preferences prefs;
  if (!prefs.begin(PanelTemperatureConfig::NVS_NAMESPACE, true) &&
      !prefs.begin(PanelTemperatureConfig::NVS_NAMESPACE, false)) {
    Serial.println("[1-Wire] Cannot open cabinet sensor address storage");
    return false;
  }

  bool loaded = false;
  if (!prefs.isKey(PanelTemperatureConfig::INTERNAL_SENSOR_ADDRESS_KEY)) {
    Serial.println("[1-Wire] No saved cabinet DS18B20 address");
  } else if (prefs.getBytesLength(PanelTemperatureConfig::INTERNAL_SENSOR_ADDRESS_KEY) !=
                 sizeof(DeviceAddress) ||
             prefs.getBytes(PanelTemperatureConfig::INTERNAL_SENSOR_ADDRESS_KEY, address,
                            sizeof(DeviceAddress)) != sizeof(DeviceAddress) ||
             !validTemperatureAddress(address)) {
    Serial.println("[1-Wire] Saved cabinet DS18B20 address is invalid");
  } else {
    loaded = true;
  }
  prefs.end();
  return loaded;
}

float readFermenterTemperature(uint8_t channel, const DeviceAddress& cabinetAddress,
                               bool cabinetAddressValid) {
  DallasTemperature& sensor = temperatures[channel];
  if (channel != 1) return sensor.getTempCByIndex(0);

  DeviceAddress address = {};
  float value = DEVICE_DISCONNECTED_C;
  bool found = false;
  for (uint8_t index = 0; index < sensor.getDeviceCount(); ++index) {
    if (!sensor.getAddress(address, index) || !validTemperatureAddress(address) ||
        (cabinetAddressValid &&
         memcmp(address, cabinetAddress, sizeof(DeviceAddress)) == 0)) {
      continue;
    }
    if (found) return DEVICE_DISCONNECTED_C;
    value = sensor.getTempC(address);
    found = true;
  }
  return found ? value : DEVICE_DISCONNECTED_C;
}

void loadSettings(Panel::Snapshot& snapshot, Panel::Calibration (&cal)[2]) {
  Preferences prefs;
  bool firstSettingsPresent = false;
  if (prefs.begin("panelctrl", true)) {
    const uint16_t storedAdsRate =
        prefs.getUShort("adsRate", Panel::DEFAULT_ADS_RATE_SPS);
    if (Panel::validAdsRate(storedAdsRate)) adcDataRateSps = storedAdsRate;
    else {
      adcDataRateSps = Panel::DEFAULT_ADS_RATE_SPS;
      Serial.println("[NVS] Invalid ADS1115 sample rate; using default");
    }
    uint8_t storedBrightness[2] = {
        Panel::DEFAULT_DISPLAY_BRIGHTNESS, Panel::DEFAULT_DISPLAY_BRIGHTNESS};
    if (prefs.getBytesLength("dispBright") == sizeof(storedBrightness) &&
        prefs.getBytes("dispBright", storedBrightness, sizeof(storedBrightness)) ==
            sizeof(storedBrightness)) {
      for (uint8_t i = 0; i < 2; ++i) {
        if (Panel::validDisplayBrightness(storedBrightness[i])) {
          snapshot.displayBrightness[i] = storedBrightness[i];
        } else {
          Serial.printf("[NVS] Invalid OLED brightness for display %u; using default\n", i + 1);
        }
      }
    }
    for (uint8_t i = 0; i < 2; ++i) {
      const char* settingKey = i ? "settings2" : "settings1";
      const char* calKey = i ? "cal2" : "cal1";
      if (i == 0) firstSettingsPresent = prefs.isKey(settingKey);
      StoredSettings stored{};
      if (prefs.getBytesLength(settingKey) == sizeof(stored) &&
          prefs.getBytes(settingKey, &stored, sizeof(stored)) == sizeof(stored) &&
          stored.magic == kSettingsMagic && Panel::validSettings(stored.settings, i)) {
        snapshot.channel[i].settings = stored.settings;
      } else if (prefs.isKey(settingKey)) {
        Serial.printf("[NVS] Invalid settings for fermenter %u; control disabled\n", i + 1);
      }
      Panel::Calibration loaded;
      if (prefs.getBytesLength(calKey) == sizeof(loaded) &&
          prefs.getBytes(calKey, &loaded, sizeof(loaded)) == sizeof(loaded) &&
          Panel::validCalibration(loaded)) {
        cal[i] = loaded;
      } else if (prefs.isKey(calKey)) {
        snapshot.channel[i].settings.enabled = false;
        snapshot.channel[i].calibrationValid = false;
        Serial.printf("[NVS] Invalid calibration for fermenter %u; control disabled\n", i + 1);
      }
    }
    prefs.end();
  }
  if (firstSettingsPresent) return;

  Preferences legacy;
  if (!legacy.begin("config", true)) return;
  if (legacy.isKey("maxPressure") && legacy.getInt("pressureAdc", 0) == 1) {
    Panel::Settings migrated;
    migrated.revision = 1;
    migrated.enabled = true;
    migrated.pressureBar = legacy.getFloat("maxPressure", 0) * kPressurePsiToBar;
    migrated.pressureHysteresisBar = legacy.getFloat("hysteresis", 0.5f) * kPressurePsiToBar;
    Panel::Calibration migratedCal;
    migratedCal.offsetVoltage = legacy.getFloat("offsetVoltage", 0.515f);
    migratedCal.maxPsi = legacy.getFloat("sensorMaxPsi", 100.0f);
    migratedCal.temperatureOffset = legacy.getFloat("tempOffset", 0.0f);
    if (Panel::validSettings(migrated, 0) && Panel::validCalibration(migratedCal) &&
        prefs.begin("panelctrl", false)) {
      StoredSettings stored{};
      stored.magic = kSettingsMagic;
      stored.settings = migrated;
      const bool saved = prefs.putBytes("cal1", &migratedCal, sizeof(migratedCal)) == sizeof(migratedCal) &&
          prefs.putBytes("settings1", &stored, sizeof(stored)) == sizeof(stored);
      prefs.end();
      if (saved) {
        cal[0] = migratedCal;
        snapshot.channel[0].settings = migrated;
        Serial.println("[NVS] Migrated Ferminator ADS1115 settings");
      } else Serial.println("[NVS] Migration failed; control disabled");
    } else Serial.println("[NVS] Legacy settings invalid; control disabled");
  }
  legacy.end();
}

bool saveSettings(uint8_t channel, const Panel::Settings& s) {
  Preferences prefs;
  if (!prefs.begin("panelctrl", false)) return false;
  StoredSettings stored{};
  stored.magic = kSettingsMagic;
  stored.settings = s;
  const bool saved = prefs.putBytes(channel ? "settings2" : "settings1",
                                    &stored, sizeof(stored)) == sizeof(stored);
  prefs.end();
  return saved;
}

bool sameSettings(const Panel::Settings& a, const Panel::Settings& b, uint8_t channel) {
  return a.revision == b.revision && a.enabled == b.enabled &&
      a.pressureBar == b.pressureBar && a.pressureHysteresisBar == b.pressureHysteresisBar &&
      (channel == 0 || (a.temperatureC == b.temperatureC &&
       a.temperatureHysteresisC == b.temperatureHysteresisC &&
       a.heaterIntervalMs == b.heaterIntervalMs));
}

void result(const Panel::Command& command, const char* status) {
  Panel::Result response{};
  response.kind = command.kind;
  response.channel = command.channel;
  response.revision = command.settings.revision;
  strlcpy(response.id, command.id, sizeof(response.id));
  strlcpy(response.status, status, sizeof(response.status));
  if (xQueueSend(Panel::results, &response, 0) != pdTRUE)
    Serial.println("[CTRL] Result queue full; confirmation lost");
}

String displayIpAddress() {
  const String address = WiFi.status() == WL_CONNECTED &&
                         WiFi.localIP() != IPAddress(0, 0, 0, 0)
      ? WiFi.localIP().toString()
      : WiFi.softAPIP().toString();
  return address == "0.0.0.0" ? "--" : address;
}

void drawDisplays(const Panel::Snapshot& snapshot, bool firstReady, bool secondReady,
                  float cabinetTemperatureC, bool cabinetTemperatureValid) {
  const String ip = displayIpAddress();
  if (firstReady)
    PanelDisplay::draw(oled1, snapshot, 1, 0, ip, NAN,
                       cabinetTemperatureC, cabinetTemperatureValid);
  if (secondReady && snapshot.displayEnabled[1])
    PanelDisplay::draw(oled2, snapshot, 0, 1, ip, temperatureRead(),
                       cabinetTemperatureC, cabinetTemperatureValid);
}

void applyDisplaySettings(const Panel::Snapshot& snapshot, bool firstReady, bool secondReady) {
  Adafruit_SH1107* displays[] = {&oled1, &oled2};
  const bool ready[] = {firstReady, secondReady};
  for (uint8_t i = 0; i < 2; ++i) {
    if (!ready[i]) continue;
    displays[i]->setContrast(snapshot.displayBrightness[i]);
    displays[i]->oled_command(snapshot.displayEnabled[i] ? SH110X_DISPLAYON
                                                         : SH110X_DISPLAYOFF);
  }
}

void recordStartupFailure(Panel::Snapshot& state, Panel::ControlStartupStatus status,
                          int32_t error) {
  outputs.disarm();
  state.outputFault = true;
  state.pcfFault = pcfFaultLatched;
  state.controlStartup = status;
  state.controlStartupError = error;
  Panel::publishSnapshot(state);
  Serial.printf("[CTRL] Startup failed: %s (code %ld); outputs disabled\n",
                Panel::controlStartupStatusName(status), static_cast<long>(error));
}

[[noreturn]] void haltControl(Panel::Snapshot& state, Panel::ControlStartupStatus status,
                              int32_t error) {
  recordStartupFailure(state, status, error);
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(10000));
    Serial.printf("[CTRL] Startup failed: %s (code %ld); outputs disabled\n",
                  Panel::controlStartupStatusName(status), static_cast<long>(error));
  }
}
}

namespace Panel {
void controlTask(void*) {
  Snapshot state;
  Calibration calibration[2];
  DeviceAddress cabinetTemperatureAddress = {};
  const bool cabinetTemperatureAddressValid =
      loadCabinetTemperatureAddress(cabinetTemperatureAddress);
  loadSettings(state, calibration);
  if (!Wire.begin(PanelHardwareConfig::I2C_SDA_PIN, PanelHardwareConfig::I2C_SCL_PIN,
                  PanelHardwareConfig::I2C_CLOCK_HZ)) {
    haltControl(state, ControlStartupStatus::I2cInitFailed, 0);
  }
  Wire.setTimeOut(50);
  if (!outputs.initialize())
    recordStartupFailure(state, ControlStartupStatus::ExpanderInitFailed, lastPcfWriteError);
  else if (!outputs.arm())
    recordStartupFailure(state, ControlStartupStatus::ExpanderArmFailed, lastPcfWriteError);
  const esp_err_t watchdogInit =
      esp_task_wdt_init(PanelHardwareConfig::WATCHDOG_TIMEOUT_SECONDS, true);
  if (watchdogInit != ESP_OK)
    haltControl(state, ControlStartupStatus::WatchdogInitFailed, watchdogInit);
  const esp_err_t watchdogSubscribe = esp_task_wdt_add(nullptr);
  if (watchdogSubscribe != ESP_OK)
    haltControl(state, ControlStartupStatus::WatchdogSubscribeFailed, watchdogSubscribe);
  if (outputs.armed()) state.controlStartup = ControlStartupStatus::Running;
  state.ferminatorPowerOn = outputs.armed();

  bool display1 = probeI2cDisplay() && initializeI2cDisplay();
  bool display2 = oled2.begin();
  state.displayI2cChecked = true;
  state.displayI2cFault = !display1;
  if (!display1) Serial.println("[OLED] I2C display unavailable");
  if (!display2) Serial.println("[OLED] SPI display initialization failed");
  applyDisplaySettings(state, display1, display2);
  for (auto& sensor : temperatures) {
    sensor.begin();
    sensor.setWaitForConversion(false);
    sensor.requestTemperatures();
  }

  uint32_t tempStarted = millis();
  float cabinetTemperatureC = 0;
  bool cabinetTemperatureValid = false;
  uint32_t lastRediscover = millis();
  uint32_t lastDisplay = 0;
  uint32_t lastDisplayCheck = millis();
  uint32_t lastOutputCheck = 0;
  uint32_t lastStartupFaultLog = millis();
  uint32_t heaterChangedAt = millis();
  uint32_t adcStarted = 0;
  uint8_t adcChannel = 0;
  bool adcPending = false;
  bool buttonActive = false;
  bool buttonReleasedBefore = false;
  bool powerCycling = false;
  bool panelRestartPending = false;
  bool outputRecoveryAllowed = true;
  uint32_t panelRestartAt = 0;
  uint32_t powerOffAt = 0;
  uint32_t buttonAt = 0;
  uint32_t buttonReleasedAt = 0;
  Command activeButton{};
  Command activePower{};

  for (;;) {
    uint32_t now = millis();
    if (esp_task_wdt_reset() != ESP_OK) {
      Serial.println("[CTRL] Watchdog reset failed; outputs disabled");
      outputs.disarm();
      state.outputFault = true;
      outputRecoveryAllowed = false;
    }
    if (!outputs.armed() && state.controlStartup != ControlStartupStatus::Running &&
        now - lastStartupFaultLog >= 10000) {
      Serial.printf("[CTRL] Startup failed: %s (code %ld); outputs disabled\n",
                    controlStartupStatusName(state.controlStartup),
                    static_cast<long>(state.controlStartupError));
      lastStartupFaultLog = now;
    }

    if (buttonActive && now - buttonAt >= kButtonMs) {
      const bool released = outputs.set(pcfButtonChannel(activeButton.button), false);
      if (!released) state.outputFault = true;
      result(activeButton, released ? "completed" : "output_error");
      buttonActive = false;
      buttonReleasedBefore = true;
      buttonReleasedAt = now;
    }
    if (powerCycling && FermenterControl::powerCycleElapsed(now, powerOffAt)) {
      const bool released = outputs.set(kPower, false);
      state.ferminatorPowerOn = released;
      if (!released) state.outputFault = true;
      state.powerCycle = released ? PowerCycleStatus::Completed
                                  : PowerCycleStatus::OutputError;
      state.mirrorValidAfter = millis();
      state.mirrorInvalidated = true;
      powerCycling = false;
      if (activePower.id[0]) result(activePower, released ? "completed" : "output_error");
    }

    Command command{};
    bool valveResultPending = false;
    if (xQueueReceive(commands, &command, 0) == pdTRUE) {
      if (command.kind == CommandKind::DisplaySettings) {
        const uint8_t displayMask = command.displayMask;
        bool valid = displayMask != 0 && (displayMask & ~0x03u) == 0;
        uint8_t brightness[2] = {
            state.displayBrightness[0], state.displayBrightness[1]};
        bool enabled[2] = {state.displayEnabled[0], state.displayEnabled[1]};
        for (uint8_t i = 0; i < 2; ++i) {
          if (displayMask & (1u << i)) {
            valid = valid && validDisplayBrightness(command.displayBrightness[i]);
            brightness[i] = command.displayBrightness[i];
            enabled[i] = command.displayEnabled[i];
          }
        }
        if (!valid) {
          Serial.println("[OLED] Rejected invalid display brightness");
          if (command.id[0]) result(command, "invalid");
        } else if (command.id[0] && millis() - command.enqueuedAt > command.ttlMs) {
          result(command, "expired");
        } else {
          const bool brightnessChanged =
              brightness[0] != state.displayBrightness[0] ||
              brightness[1] != state.displayBrightness[1];
          bool saved = true;
          if (brightnessChanged) {
            Preferences prefs;
            if (!prefs.begin("panelctrl", false)) {
              saved = false;
            } else {
              saved = prefs.putBytes("dispBright", brightness, sizeof(brightness)) ==
                      sizeof(brightness);
              prefs.end();
            }
          }
          if (!saved) {
            Serial.println("[NVS] Failed to save OLED brightness; display settings unchanged");
            if (command.id[0]) result(command, "storage_error");
          } else {
            for (uint8_t i = 0; i < 2; ++i) {
              state.displayBrightness[i] = brightness[i];
              state.displayEnabled[i] = enabled[i];
            }
            applyDisplaySettings(state, display1, display2);
            publishSnapshot(state);
            if (command.id[0]) result(command, "applied");
          }
        }
      } else if (command.kind == CommandKind::Setpoints) {
        Channel& channel = state.channel[command.channel < 2 ? command.channel : 0];
        if (buttonActive) result(command, "busy");
        else if (!validSettings(command.settings, command.channel)) result(command, "invalid");
        else if (command.settings.enabled && !channel.calibrationValid)
          result(command, "calibration_error");
        else if (command.settings.revision < channel.settings.revision) result(command, "stale");
        else if (command.settings.revision == channel.settings.revision) {
          result(command, sameSettings(command.settings, channel.settings, command.channel)
                              ? "applied" : "revision_conflict");
        } else if (!saveSettings(command.channel, command.settings)) result(command, "storage_error");
        else {
          channel.settings = command.settings;
          publishSnapshot(state);
          result(command, "applied");
        }
      } else if (command.kind == CommandKind::SetCalibration) {
        if (command.channel >= 2 || !validCalibration(command.calibration)) {
          Serial.println("[CTRL] Rejected invalid pressure calibration command");
        } else {
          calibration[command.channel] = command.calibration;
          Channel& channel = state.channel[command.channel];
          channel.calibrationValid = true;
          if (channel.pressureValid &&
              channel.pressureVoltage >= 0.3f && channel.pressureVoltage <= 4.7f) {
            channel.pressureBar = pressureBarFromVoltage(
                channel.pressureVoltage, calibration[command.channel]);
            channel.pressureAt = millis();
          } else {
            channel.pressureValid = false;
          }
        }
      } else if (command.kind == CommandKind::Valve) {
        if (millis() - command.observedUptimeMs > command.ttlMs) {
          result(command, "expired");
        } else if (!outputs.armed()) {
          result(command, "output_error");
        } else {
          Channel& channel = state.channel[command.channel];
          channel.manualValveOpen = command.button == 1;
          channel.manualValveStartedAt = millis();
          valveResultPending = true;
        }
      } else if (command.kind == CommandKind::RestartPower) {
        if (!FermenterControl::fresh(true, millis(), command.enqueuedAt,
                                     FermenterControl::FERMINATOR_POWER_REQUEST_MAX_AGE_MS) ||
            (command.id[0] && millis() - command.observedUptimeMs > command.ttlMs)) {
          if (!powerCycling) state.powerCycle = PowerCycleStatus::Expired;
          if (command.id[0]) result(command, "expired");
          Serial.println("[CTRL] Ferminator restart refused: request expired");
        } else if (buttonActive || powerCycling || !outputs.armed()) {
          if (!powerCycling) state.powerCycle = outputs.armed() ? PowerCycleStatus::Busy
                                                                : PowerCycleStatus::OutputError;
          if (command.id[0]) result(command, outputs.armed() ? "busy" : "output_error");
          Serial.println("[CTRL] Ferminator restart refused: busy or outputs unavailable");
        } else if (!outputs.set(kPower, true)) {
          state.outputFault = true;
          state.powerCycle = PowerCycleStatus::OutputError;
          if (command.id[0]) result(command, "output_error");
          Serial.println("[CTRL] Ferminator restart failed");
        } else {
          state.ferminatorPowerOn = false;
          state.powerCycle = PowerCycleStatus::InProgress;
          state.mirrorInvalidated = true;
          state.mirrorValidAfter = now;
          powerOffAt = millis();
          powerCycling = true;
          activePower = command;
          if (command.id[0]) result(command, "started");
          Serial.println("[CTRL] Ferminator power cycle started");
        }
      } else if (command.kind == CommandKind::RestartPanel) {
        if (!command.id[0]) {
          panelRestartPending = true;
          panelRestartAt = now;
        } else if (!FermenterControl::fresh(true, now, command.enqueuedAt, command.ttlMs) ||
                   !FermenterControl::fresh(true, now, command.observedUptimeMs, command.ttlMs)) {
          result(command, "expired");
        } else if (panelRestartPending || powerCycling) {
          result(command, "busy");
        } else {
          panelRestartPending = true;
          panelRestartAt = now;
          result(command, "scheduled");
        }
      } else {
        if (command.button > 3) result(command, "invalid");
        else if (!command.ttlMs || command.ttlMs > 15000 ||
                 now - command.observedUptimeMs > command.ttlMs) result(command, "expired");
        else if (!state.ferminatorPowerOn || buttonActive ||
                 (buttonReleasedBefore && now - buttonReleasedAt < kButtonGapMs))
          result(command, "busy");
        else if (!outputs.set(pcfButtonChannel(command.button), true)) {
          state.outputFault = true;
          result(command, "output_error");
        } else {
          buttonActive = true;
          activeButton = command;
          buttonAt = now;
        }
      }
    }

    const bool previousAdsFault = state.adsFault;
    if (!adcPending) {
      const uint8_t adsChannel = kPressureAdsChannels[adcChannel];
      const uint16_t config = static_cast<uint16_t>(
          0xc103u | (adsChannel << 12) | adsDataRateBits(adcDataRateSps));
      adcPending = writeRegister(1, config);
      adcStarted = now;
      if (!adcPending) {
        state.adsFault = true;
        state.channel[0].pressureValid = state.channel[1].pressureValid = false;
      }
    } else if (now - adcStarted >= 15) {
      uint16_t raw = 0;
      uint16_t config = 0;
      const uint8_t adsChannel = kPressureAdsChannels[adcChannel];
      const uint16_t expectedConfig = static_cast<uint16_t>(
          0x4103u | (adsChannel << 12) | adsDataRateBits(adcDataRateSps));
      const bool configOk = readRegister(1, config);
      if (configOk && !(config & 0x8000u) && now - adcStarted < 100) {
        vTaskDelay(pdMS_TO_TICKS(5));
      } else if (configOk && (config & 0x8000u) &&
                 (config & 0x7fffu) == expectedConfig &&
                 readRegister(0, raw)) {
        adcPending = false;
        const float volts = static_cast<int16_t>(raw) * (6.144f / 32768.0f);
        Channel& c = state.channel[adcChannel];
        c.pressureVoltage = volts;
        if (c.calibrationValid && volts >= 0.3f && volts <= 4.7f) {
          const float p = pressureBarFromVoltage(volts, calibration[adcChannel]);
          c.pressureBar = c.pressureValid ? c.pressureBar * 0.7f + p * 0.3f : p;
          c.pressureAt = now;
          c.pressureValid = true;
        } else c.pressureValid = false;
        state.adsFault = false;
        adcChannel ^= 1;
      } else {
        adcPending = false;
        state.adsFault = true;
        state.channel[0].pressureValid = state.channel[1].pressureValid = false;
        adcChannel ^= 1;
      }
    }
    if (previousAdsFault != state.adsFault)
      Serial.println(state.adsFault ? "[ADS] ADS1115 unavailable; pressure control disabled"
                                   : "[ADS] ADS1115 communication restored");

    if (now - tempStarted >= 800) {
      const float chipTemperatureC = temperatureRead();
      state.chipTemperatureValid = isfinite(chipTemperatureC);
      if (state.chipTemperatureValid) {
        state.chipTemperatureC = chipTemperatureC;
        state.chipTemperatureAt = millis();
      }
      for (uint8_t i = 0; i < 2; ++i) {
        const float value = readFermenterTemperature(
            i, cabinetTemperatureAddress, cabinetTemperatureAddressValid);
        Channel& c = state.channel[i];
        c.temperatureValid = c.calibrationValid && isfinite(value) && value != DEVICE_DISCONNECTED_C &&
                             value >= -40.0f && value < 85.0f;
        if (c.temperatureValid) {
          c.rawTemperatureC = value;
          c.temperatureC = value - calibration[i].temperatureOffset;
          c.temperatureAt = now;
        }
        if (i == 1 && cabinetTemperatureAddressValid) {
          const float cabinetValue = temperatures[i].getTempC(cabinetTemperatureAddress);
          cabinetTemperatureValid = isfinite(cabinetValue) &&
              cabinetValue != DEVICE_DISCONNECTED_C && cabinetValue >= -55.0f &&
              cabinetValue <= 125.0f;
          if (cabinetTemperatureValid) cabinetTemperatureC = cabinetValue;
        }
        temperatures[i].requestTemperatures();
      }
      state.cabinetTemperatureValid = cabinetTemperatureValid;
      if (cabinetTemperatureValid) {
        state.cabinetTemperatureC = cabinetTemperatureC;
        state.cabinetTemperatureAt = millis();
      }
      tempStarted = millis();
    }
    if (now - lastRediscover >= 10000) {
      for (auto& sensor : temperatures) {
        if (sensor.getDeviceCount() == 0) {
          sensor.begin();
          sensor.setWaitForConversion(false);
          sensor.requestTemperatures();
          tempStarted = millis();
        }
      }
      lastRediscover = now;
    }
    for (uint8_t i = 0; i < 2; ++i) {
      Channel& c = state.channel[i];
      c.manualValveOpen = FermenterControl::manualValveActive(
          c.manualValveOpen, millis(), c.manualValveStartedAt);
      c.pressureValid = FermenterControl::fresh(c.pressureValid, now, c.pressureAt, SAMPLE_MAX_AGE_MS);
      c.temperatureValid = FermenterControl::fresh(c.temperatureValid, now, c.temperatureAt, SAMPLE_MAX_AGE_MS);
      const bool desired = FermenterControl::pressureValveWithManualOpen(
          c.manualValveOpen, c.settings.enabled && c.calibrationValid, c.pressureValid,
          c.valveOpen, c.pressureBar, c.settings.pressureBar, c.settings.pressureHysteresisBar);
      if (!outputs.set(i ? kValve2 : kValve1, desired)) state.outputFault = true;
      c.valveOpen = outputs.armed() && desired;
    }
    Channel& c2 = state.channel[1];
    const bool usableTemp = FermenterControl::heaterMeasurementValid(
        c2.temperatureValid, c2.heaterOn, now, c2.temperatureAt);
    const bool safeTemp = safeHeaterTemperature(usableTemp, c2.rawTemperatureC,
                                               c2.temperatureC);
    const bool heat = FermenterControl::heater(c2.settings.enabled && c2.calibrationValid,
        safeTemp, c2.heaterOn,
        c2.temperatureC, c2.settings.temperatureC, c2.settings.temperatureHysteresisC,
        now - heaterChangedAt >= c2.settings.heaterIntervalMs);
    if (!outputs.set(kHeater, heat)) state.outputFault = true;
    const bool actualHeat = outputs.armed() && heat;
    if (actualHeat != c2.heaterOn) heaterChangedAt = now;
    c2.heaterOn = actualHeat;

    if (now - lastOutputCheck >= 500) {
      if (outputs.armed()) {
        if (!writeMask(nullptr, outputs.mask())) {
          outputs.disarm();
          state.outputFault = true;
          Serial.println("[CTRL] PCF8574 unavailable; outputs disabled");
        }
      } else if (outputRecoveryAllowed && !panelRestartPending) {
        if (outputs.initialize() && outputs.arm()) {
          state.outputFault = false;
          state.controlStartup = ControlStartupStatus::Running;
          state.controlStartupError = 0;
          state.ferminatorPowerOn = true;
          Serial.println("[CTRL] PCF8574 recovered; outputs re-armed");
        } else {
          outputs.disarm();
        }
      }
      lastOutputCheck = now;
    }
    state.pcfFault = pcfFaultLatched;
    if (!outputs.armed()) {
      state.outputFault = true;
      state.ferminatorPowerOn = false;
      if (powerCycling) {
        powerCycling = false;
        state.powerCycle = PowerCycleStatus::OutputError;
        if (activePower.id[0]) result(activePower, "output_error");
      }
      state.channel[0].valveOpen = state.channel[1].valveOpen = false;
      state.channel[0].manualValveOpen = state.channel[1].manualValveOpen = false;
      state.channel[1].heaterOn = false;
    }
    for (uint8_t i = 0; i < 2; ++i) {
      updateValveActivity(valveActivity[i], state.channel[i].valveOpen,
                          millis(), state.channel[i].valveActivationsPerHour);
    }
    if (state.mirrorInvalidated && state.ferminatorPowerOn && !powerCycling) {
      OledMirror::Status mirror;
      OledMirror::getStatus(mirror);
      if (mirror.ready && static_cast<int32_t>(mirror.lastUpdateMs - state.mirrorValidAfter) > 0)
        state.mirrorInvalidated = false;
    }
    if (now - lastDisplayCheck >= 1000) {
      const bool detected = probeI2cDisplay();
      if (!detected && display1) {
        display1 = false;
        Serial.println("[OLED] I2C display unavailable");
      } else if (detected && !display1) {
        display1 = initializeI2cDisplay();
        if (display1) {
          applyDisplaySettings(state, true, false);
          Serial.println("[OLED] I2C display restored");
        } else {
          Serial.println("[OLED] I2C display initialization failed");
        }
      }
      state.displayI2cFault = !display1;
      lastDisplayCheck = now;
    }
    state.updatedAt = millis();
    publishSnapshot(state);
    if (valveResultPending) result(command, outputs.armed() ? "applied" : "output_error");
    if (panelRestartPending && !powerCycling && millis() - panelRestartAt >= 300) {
      outputs.disarm();
      Serial.println("[CTRL] Restarting panel after settings update");
      ESP.restart();
    }
    if (!buttonActive && now - lastDisplay >= 1000) {
      drawDisplays(state, display1, display2, cabinetTemperatureC,
                   cabinetTemperatureValid);
      lastDisplay = now;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
}
