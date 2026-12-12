#include <Arduino.h>
#include "config.h"
#include "device/OledMirror.h"
#include "panel/PanelState.h"

void setup() {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW);
  pinMode(PanelHardwareConfig::OUTPUT_ENABLE_PIN, OUTPUT);
  Serial.begin(NetworkConfig::SERIAL_BAUD_RATE);
  Serial.println("[BOOT] Two-fermenter controller");

  Panel::commands = xQueueCreate(8, sizeof(Panel::Command));
  Panel::results = xQueueCreate(8, sizeof(Panel::Result));
  if (!Panel::commands || !Panel::results ||
      xTaskCreatePinnedToCore(Panel::controlTask, "control", 8192, nullptr,
                              2, nullptr, 0) != pdPASS) {
    Serial.println("[BOOT] FATAL: unable to start control task");
    for (;;) delay(1000);
  }
  if (!OledMirror::begin()) {
    Serial.println("[BOOT] Ferminator OLED capture unavailable");
  }
  Panel::startNetwork();
}

void loop() {
  Panel::networkLoop();
  delay(10);
}
