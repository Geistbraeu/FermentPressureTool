#include <Arduino.h>
#include <Adafruit_SH110X.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <Preferences.h>
#include <Wire.h>
#include <math.h>
#include "config.h"
#include "panel/PanelDisplay.h"

namespace {
constexpr uint32_t kDisplayIntervalMs = 1000;
constexpr uint32_t kTemperatureIntervalMs = 5000;
constexpr uint32_t kConversionMs = 800;
constexpr char kTestIp[] = "192.0.2.123";

OneWire temperatureBus(PanelHardwareConfig::TEMP_F2_PIN);
DallasTemperature temperatureSensors(&temperatureBus);
DeviceAddress cabinetAddress = {};
bool cabinetAddressValid = false;
bool cabinetTemperatureValid = false;
float cabinetTemperature = 0;
bool conversionPending = false;
uint32_t conversionStartedMs = 0;
uint32_t lastTemperatureRequestMs = 0;
uint32_t lastDisplayMs = 0;

Adafruit_SH1107 oled1(PanelDisplay::WIDTH, PanelDisplay::HEIGHT, &Wire, -1,
                      PanelHardwareConfig::I2C_CLOCK_HZ, PanelHardwareConfig::I2C_CLOCK_HZ);
Adafruit_SH1107 oled2(PanelDisplay::WIDTH, PanelDisplay::HEIGHT,
                      PanelHardwareConfig::OLED_F1_MOSI_PIN,
                      PanelHardwareConfig::OLED_F1_SCK_PIN,
                      PanelHardwareConfig::OLED_F1_DC_PIN,
                      PanelHardwareConfig::OLED_F1_RESET_PIN,
                      PanelHardwareConfig::OLED_F1_CS_PIN);
bool display1Ready = false;
bool display2Ready = false;

bool validTemperatureAddress(const uint8_t* address) {
  return address[0] == 0x28 && OneWire::crc8(address, 7) == address[7];
}

void loadCabinetAddress() {
  Preferences prefs;
  if (!prefs.begin(PanelTemperatureConfig::NVS_NAMESPACE, true)) {
    Serial.println("[1-Wire] Cabinet address storage not available");
    return;
  }
  if (!prefs.isKey(PanelTemperatureConfig::INTERNAL_SENSOR_ADDRESS_KEY)) {
    Serial.println("[1-Wire] Cabinet address not configured");
  } else if (prefs.getBytesLength(PanelTemperatureConfig::INTERNAL_SENSOR_ADDRESS_KEY) !=
                 sizeof(cabinetAddress) ||
             prefs.getBytes(PanelTemperatureConfig::INTERNAL_SENSOR_ADDRESS_KEY,
                            cabinetAddress, sizeof(cabinetAddress)) != sizeof(cabinetAddress) ||
             !validTemperatureAddress(cabinetAddress)) {
    Serial.println("[1-Wire] Invalid saved cabinet address");
  } else {
    cabinetAddressValid = true;
    Serial.print("[1-Wire] Cabinet address: ");
    for (uint8_t byte : cabinetAddress) Serial.printf("%02X", byte);
    Serial.println();
  }
  prefs.end();
}

void drawDisplays() {
  Panel::Snapshot sample;
  sample.adsFault = false;
  for (auto& channel : sample.channel) {
    channel.settings.enabled = true;
    channel.temperatureValid = true;
    channel.pressureValid = true;
  }
  sample.channel[0].temperatureC = 19.8f;
  sample.channel[0].pressureBar = 1.15f;
  sample.channel[0].settings.pressureBar = 1.20f;
  sample.channel[1].temperatureC = 21.3f;
  sample.channel[1].settings.temperatureC = 22.0f;
  sample.channel[1].pressureBar = 0.85f;
  sample.channel[1].settings.pressureBar = 1.00f;
  sample.channel[1].heaterOn = true;
  if (display1Ready)
    PanelDisplay::draw(oled1, sample, 1, 0, kTestIp, NAN,
                       cabinetTemperature, cabinetTemperatureValid);
  if (display2Ready)
    PanelDisplay::draw(oled2, sample, 0, 1, kTestIp, temperatureRead(),
                       cabinetTemperature, cabinetTemperatureValid);
}

void updateCabinetTemperature(uint32_t now) {
  if (!cabinetAddressValid) return;
  if (conversionPending && now - conversionStartedMs >= kConversionMs) {
    conversionPending = false;
    const float value = temperatureSensors.getTempC(cabinetAddress);
    cabinetTemperatureValid = isfinite(value) && value != DEVICE_DISCONNECTED_C &&
                              value >= -55.0f && value <= 125.0f;
    if (cabinetTemperatureValid) {
      cabinetTemperature = value;
      Serial.printf("[1-Wire] Cabinet: %.1f C\n", value);
    } else {
      Serial.println("[1-Wire] Cabinet temperature unavailable");
    }
  }
  if (!conversionPending && now - lastTemperatureRequestMs >= kTemperatureIntervalMs) {
    temperatureSensors.requestTemperatures();
    conversionStartedMs = millis();
    lastTemperatureRequestMs = conversionStartedMs;
    conversionPending = true;
  }
}
}

void setup() {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW);
  pinMode(PanelHardwareConfig::OUTPUT_ENABLE_PIN, OUTPUT);
  Serial.begin(NetworkConfig::SERIAL_BAUD_RATE);
  Serial.println("[TEST] Display demo: fermenter values, heater indicator and IP are simulated; outputs disabled");
  loadCabinetAddress();
  temperatureSensors.begin();
  temperatureSensors.setWaitForConversion(false);
  if (Wire.begin(PanelHardwareConfig::I2C_SDA_PIN,
                 PanelHardwareConfig::I2C_SCL_PIN, PanelHardwareConfig::I2C_CLOCK_HZ)) {
    Wire.setTimeOut(50);
    display1Ready = oled1.begin(DisplayConfig::OLED_I2C_ADDRESS, false);
  } else {
    Serial.println("[I2C] Initialization failed");
  }
  display2Ready = oled2.begin();
  if (!display1Ready) Serial.println("[OLED] I2C display unavailable");
  if (!display2Ready) Serial.println("[OLED] SPI display initialization failed");
  if (cabinetAddressValid) {
    temperatureSensors.requestTemperatures();
    conversionStartedMs = millis();
    lastTemperatureRequestMs = conversionStartedMs;
    conversionPending = true;
  }
  drawDisplays();
}

void loop() {
  const uint32_t now = millis();
  updateCabinetTemperature(now);
  if (now - lastDisplayMs >= kDisplayIntervalMs) {
    lastDisplayMs = now;
    drawDisplays();
  }
  delay(10);
}
