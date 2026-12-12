#include <Arduino.h>
#include <Wire.h>
#include <esp_task_wdt.h>
#include "config.h"
#include "device/OutputExpander.h"

namespace {
constexpr uint32_t kI2cTimeoutMs = 50;
constexpr uint32_t kCheckIntervalMs = 500;

bool writeMask(void*, uint8_t mask) {
  Wire.beginTransmission(PanelHardwareConfig::PCF8574_ADDRESS);
  if (Wire.write(mask) != 1) {
    Wire.endTransmission();
    return false;
  }
  return Wire.endTransmission() == 0;
}

void disableOutputs(void*) {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW);
}

bool enableOutputs(void*) {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, HIGH);
  return true;
}

OutputExpander outputs(nullptr, writeMask, disableOutputs, enableOutputs);

void failClosed(const char* message) {
  outputs.disarm();
  Serial.println(message);
  for (;;) {
    delay(1000);
  }
}
}

void setup() {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW);
  pinMode(PanelHardwareConfig::OUTPUT_ENABLE_PIN, OUTPUT);

  Serial.begin(NetworkConfig::SERIAL_BAUD_RATE);
  Serial.println("[BOOT] Commissioning firmware: all PCF8574 channels off");

  if (!Wire.begin(PanelHardwareConfig::I2C_SDA_PIN,
                  PanelHardwareConfig::I2C_SCL_PIN)) {
    failClosed("[BOOT] I2C initialization failed; outputs disabled");
  }
  Wire.setTimeOut(kI2cTimeoutMs);

  if (!outputs.initialize() || !outputs.arm()) {
    failClosed("[BOOT] PCF8574 initialization failed; outputs disabled");
  }
  if (esp_task_wdt_init(PanelHardwareConfig::WATCHDOG_TIMEOUT_SECONDS, true) != ESP_OK) {
    failClosed("[BOOT] Task watchdog initialization failed; outputs disabled");
  }
  if (esp_task_wdt_add(nullptr) != ESP_OK) {
    failClosed("[BOOT] Task watchdog subscription failed; outputs disabled");
  }
  Serial.println("[BOOT] Safe mask written; outputs enabled; watchdog active");
}

void loop() {
  // This commissioning build must keep every channel inactive.
  if (!writeMask(nullptr, 0xff)) {
    failClosed("[I2C] PCF8574 write failed; outputs disabled");
  }
  if (esp_task_wdt_reset() != ESP_OK) {
    failClosed("[WDT] Watchdog reset failed; outputs disabled");
  }
  delay(kCheckIntervalMs);
}
