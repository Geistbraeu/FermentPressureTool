#include <Arduino.h>
#include <Adafruit_ADS1X15.h>
#include <Adafruit_SH110X.h>
#include <DallasTemperature.h>
#include <DNSServer.h>
#include <OneWire.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>
#include "config.h"
#include "device/OutputExpander.h"

namespace {
constexpr uint32_t kI2cTimeoutMs = 50;
constexpr uint32_t kI2cClockHz = 50000;
constexpr uint32_t kI2cPageIntervalMs = 5000;
constexpr size_t kI2cAddressesPerPage = 16;
constexpr uint32_t kPressureReadIntervalMs = 1000;
constexpr uint8_t kPressureAin0Channel = PanelHardwareConfig::PRESSURE_F2_CHANNEL;
constexpr uint8_t kPressureAin1Channel = PanelHardwareConfig::PRESSURE_F1_CHANNEL;
constexpr uint32_t kPcfOutputIntervalMs = 3000;
constexpr uint32_t kWifiTimeoutMs = 15000;
constexpr uint32_t kApRetryMs = 5000;
constexpr uint32_t kTemperatureIntervalMs = 5000;
constexpr uint32_t kConversionMs = 800;
constexpr char kApName[] = "Ferment_Setup";
constexpr char kTemperatureNamespace[] = "temp-sensors";
constexpr char kInternalAddressKey[] = "internal";

bool pcfTestRunning = false;
uint8_t activePcfChannel = 0;
uint32_t lastPcfOutputChangeMs = 0;
OneWire temperatureBus(PanelHardwareConfig::TEMP_F1_PIN);
DallasTemperature temperatureSensors(&temperatureBus);
OneWire secondaryTemperatureBus(PanelHardwareConfig::TEMP_F2_PIN);
DallasTemperature secondaryTemperatureSensors(&secondaryTemperatureBus);
DeviceAddress internalAddress = {};
DeviceAddress externalAddress = {};
DeviceAddress secondaryTemperatureAddress = {};
bool internalAddressSaved = false;
bool addressStorageReady = false;
bool internalPresent = false;
bool externalPresent = false;
bool internalTemperatureValid = false;
bool externalTemperatureValid = false;
bool secondaryTemperatureValid = false;
float internalTemperature = 0;
float externalTemperature = 0;
float secondaryTemperature = 0;
bool conversionPending = false;
uint32_t conversionStartedMs = 0;
uint32_t lastTemperatureScanMs = 0;
bool secondaryConversionPending = false;
uint32_t secondaryConversionStartedMs = 0;
uint32_t lastSecondaryTemperatureScanMs = 0;
Adafruit_ADS1115 ads1115;
bool ads1115Ready = false;
float pressureAin0Voltage = 0;
float pressureAin1Voltage = 0;
uint32_t lastPressureReadMs = 0;
Adafruit_SH1107 oled1(128, 128, &Wire, -1, kI2cClockHz, kI2cClockHz);
Adafruit_SH1107 oled2(128, 128, PanelHardwareConfig::OLED_F1_MOSI_PIN,
                      PanelHardwareConfig::OLED_F1_SCK_PIN,
                      PanelHardwareConfig::OLED_F1_DC_PIN,
                      PanelHardwareConfig::OLED_F1_RESET_PIN,
                      PanelHardwareConfig::OLED_F1_CS_PIN);
bool display1Ready = false;
bool display2Ready = false;
uint8_t i2cDeviceAddresses[0x7f - 1] = {};
size_t i2cDeviceCount = 0;
size_t i2cDisplayPage = 0;
uint32_t lastI2cPageSwitchMs = 0;
WebServer web(80);
DNSServer dns;
String ssid;
String password;
bool connecting = false;
bool connected = false;
bool apActive = false;
bool dnsActive = false;
uint32_t connectionStartedMs = 0;
uint32_t lastApAttemptMs = 0;

bool writePcfMask(void*, uint8_t mask) {
  Wire.beginTransmission(PanelHardwareConfig::PCF8574_ADDRESS);
  if (Wire.write(mask) != 1) {
    Wire.endTransmission();
    return false;
  }
  return Wire.endTransmission() == 0;
}

void disablePcfOutputs(void*) {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW);
}

bool enablePcfOutputs(void*) {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, HIGH);
  return true;
}

OutputExpander pcfOutputs(nullptr, writePcfMask, disablePcfOutputs, enablePcfOutputs);

void drawDisplay(Adafruit_SH1107& oled, const char* label, bool showPressureVoltages,
                 bool showSecondaryTemperature) {
  oled.clearDisplay();
  oled.setTextColor(SH110X_WHITE);
  oled.setTextSize(2);
  oled.setCursor(0, 0);
  oled.println(label);
  oled.setTextSize(1);
  oled.setCursor(0, 30);
  if (connected) {
    oled.println("WiFi connected");
    oled.println("IP:");
    oled.println(WiFi.localIP());
  } else if (apActive) {
    oled.println("Setup AP:");
    oled.println(kApName);
    oled.println("IP:");
    oled.println(WiFi.softAPIP());
  } else {
    oled.println(connecting ? "WiFi connecting" : "WiFi unavailable");
  }
  if (showPressureVoltages) {
    oled.setCursor(0, 80);
    if (!ads1115Ready) {
      oled.println("ADS1115 unavailable");
    } else {
      oled.print("F2 AIN0: ");
      oled.print(pressureAin0Voltage, 3);
      oled.println(" V");
      oled.print("F1 AIN1: ");
      oled.print(pressureAin1Voltage, 3);
      oled.println(" V");
    }
  } else if (showSecondaryTemperature) {
    oled.setCursor(0, 80);
    if (i2cDisplayPage == 0) {
      oled.print("GPIO2: ");
      if (secondaryTemperatureValid) oled.print(secondaryTemperature, 1); else oled.print("--");
      oled.println(" C");
    } else {
      size_t pageCount = (i2cDeviceCount + kI2cAddressesPerPage - 1) /
                         kI2cAddressesPerPage;
      if (pageCount == 0) pageCount = 1;
      size_t page = i2cDisplayPage - 1;
      if (page >= pageCount) page = 0;
      oled.print("I2C ");
      oled.print(i2cDeviceCount);
      oled.print(" (");
      oled.print(page + 1);
      oled.print("/");
      oled.print(pageCount);
      oled.println(")");
      for (size_t row = 0; row < 4; ++row) {
        const size_t firstAddress = page * kI2cAddressesPerPage + row * 4;
        if (firstAddress >= i2cDeviceCount) break;
        oled.setCursor(0, 90 + row * 10);
        for (size_t column = 0; column < 4; ++column) {
          const size_t index = firstAddress + column;
          if (index >= i2cDeviceCount) break;
          if (column != 0) oled.print(" ");
          oled.print("0x");
          if (i2cDeviceAddresses[index] < 0x10) oled.print("0");
          oled.print(i2cDeviceAddresses[index], HEX);
        }
      }
      if (i2cDeviceCount == 0) {
        oled.setCursor(0, 90);
        oled.println("No devices found");
      }
    }
  }
  oled.display();
}

void drawDisplays() {
  if (display1Ready) drawDisplay(oled1, "I2C F2", false, true);
  if (display2Ready) drawDisplay(oled2, "SPI F1", true, false);
}

bool validTemperatureAddress(const uint8_t* address) {
  return address[0] == 0x28 && OneWire::crc8(address, 7) == address[7];
}

void printAddress(const uint8_t* address) {
  for (size_t i = 0; i < sizeof(DeviceAddress); ++i) Serial.printf("%02X", address[i]);
}

void loadInternalAddress() {
  Preferences prefs;
  if (!prefs.begin(kTemperatureNamespace, true)) {
    // A namespace without a key is created when opening it for writing below.
    if (!prefs.begin(kTemperatureNamespace, false)) {
      Serial.println("[1-Wire] Cannot open address storage");
      return;
    }
  }
  if (prefs.isKey(kInternalAddressKey)) {
    if (prefs.getBytesLength(kInternalAddressKey) != sizeof(internalAddress) ||
        prefs.getBytes(kInternalAddressKey, internalAddress, sizeof(internalAddress)) != sizeof(internalAddress) ||
        !validTemperatureAddress(internalAddress)) {
      Serial.println("[1-Wire] Invalid saved internal address; refusing to overwrite");
      prefs.end();
      return;
    }
    internalAddressSaved = true;
    Serial.print("[1-Wire] Saved internal address: ");
    printAddress(internalAddress);
    Serial.println();
  }
  prefs.end();
  addressStorageReady = true;
}

bool saveInternalAddress(const uint8_t* address) {
  Preferences prefs;
  if (!prefs.begin(kTemperatureNamespace, false)) return false;
  const bool saved = prefs.putBytes(kInternalAddressKey, address, sizeof(internalAddress)) ==
                     sizeof(internalAddress);
  DeviceAddress verified = {};
  const bool verifiedSaved = saved &&
      prefs.getBytes(kInternalAddressKey, verified, sizeof(verified)) == sizeof(verified) &&
      memcmp(address, verified, sizeof(verified)) == 0;
  prefs.end();
  if (!verifiedSaved) return false;
  memcpy(internalAddress, address, sizeof(internalAddress));
  internalAddressSaved = true;
  return true;
}

void scanTemperatures(bool allowRegistration) {
  temperatureSensors.begin();
  temperatureSensors.setWaitForConversion(false);
  temperatureBus.reset_search();
  DeviceAddress address = {};
  DeviceAddress onlyAddress = {};
  DeviceAddress candidateExternal = {};
  unsigned int count = 0;
  unsigned int externalCount = 0;
  bool invalidAddress = false;
  internalPresent = false;
  externalPresent = false;

  while (temperatureBus.search(address)) {
    ++count;
    Serial.print("[1-Wire] Found: ");
    printAddress(address);
    Serial.println();
    if (!validTemperatureAddress(address)) {
      invalidAddress = true;
      Serial.println("[1-Wire] Invalid ROM CRC or unsupported device");
      continue;
    }
    if (count == 1) memcpy(onlyAddress, address, sizeof(onlyAddress));
    if (internalAddressSaved && memcmp(address, internalAddress, sizeof(internalAddress)) == 0) {
      internalPresent = true;
    } else {
      ++externalCount;
      memcpy(candidateExternal, address, sizeof(candidateExternal));
    }
  }

  if (allowRegistration && addressStorageReady && !internalAddressSaved) {
    if (count == 1 && !invalidAddress) {
      if (saveInternalAddress(onlyAddress)) {
        internalPresent = true;
        externalCount = 0;
        Serial.print("[1-Wire] Internal address saved: ");
        printAddress(internalAddress);
        Serial.println();
      } else {
        addressStorageReady = false;
        Serial.println("[1-Wire] Failed to save or verify internal address");
      }
    } else {
      Serial.println("[1-Wire] Connect only the internal DS18B20 and restart to register it");
    }
  }
  if (internalAddressSaved && !invalidAddress && externalCount == 1) {
    if (memcmp(externalAddress, candidateExternal, sizeof(externalAddress)) != 0) {
      externalTemperatureValid = false;
    }
    memcpy(externalAddress, candidateExternal, sizeof(externalAddress));
    externalPresent = true;
  } else if (internalAddressSaved && externalCount > 1) {
    Serial.println("[1-Wire] Multiple external candidates; identification is ambiguous");
  }
  if (!internalPresent) internalTemperatureValid = false;
  if (!externalPresent) externalTemperatureValid = false;
  if (internalAddressSaved && !internalPresent) Serial.println("[1-Wire] Internal sensor not found");
  if (internalPresent || externalPresent) {
    temperatureSensors.requestTemperatures();
    conversionStartedMs = millis();
    conversionPending = true;
  }
  lastTemperatureScanMs = millis();
  drawDisplays();
}

bool readTemperature(DallasTemperature& sensors, const uint8_t* address, float& temperature) {
  const float value = sensors.getTempC(address);
  if (!isfinite(value) || value < -55.0f || value > 125.0f) {
    Serial.print("[1-Wire] Temperature read failed: ");
    printAddress(address);
    Serial.println();
    return false;
  }
  temperature = value;
  return true;
}

void temperatureLoop() {
  const uint32_t now = millis();
  if (conversionPending && static_cast<uint32_t>(now - conversionStartedMs) >= kConversionMs) {
    conversionPending = false;
    if (internalPresent) {
      internalTemperatureValid =
          readTemperature(temperatureSensors, internalAddress, internalTemperature);
    }
    if (externalPresent) {
      externalTemperatureValid =
          readTemperature(temperatureSensors, externalAddress, externalTemperature);
    }
    if (internalTemperatureValid) Serial.printf("[1-Wire] Internal: %.1f C\n", internalTemperature);
    if (externalTemperatureValid) Serial.printf("[1-Wire] External: %.1f C\n", externalTemperature);
    drawDisplays();
  }
  if (!conversionPending && static_cast<uint32_t>(now - lastTemperatureScanMs) >= kTemperatureIntervalMs) {
    scanTemperatures(false);
  }
}

void scanSecondaryTemperature() {
  secondaryTemperatureSensors.begin();
  secondaryTemperatureSensors.setWaitForConversion(false);
  secondaryTemperatureBus.reset_search();
  DeviceAddress address = {};
  DeviceAddress candidate = {};
  unsigned int count = 0;
  while (secondaryTemperatureBus.search(address)) {
    if (!validTemperatureAddress(address)) continue;
    ++count;
    memcpy(candidate, address, sizeof(candidate));
  }

  secondaryTemperatureValid = false;
  if (count == 1) {
    memcpy(secondaryTemperatureAddress, candidate, sizeof(candidate));
    secondaryTemperatureSensors.requestTemperatures();
    secondaryConversionStartedMs = millis();
    secondaryConversionPending = true;
  } else {
    secondaryConversionPending = false;
    if (count > 1) Serial.println("[1-Wire GPIO2] Multiple sensors found; temperature is ambiguous");
  }
  lastSecondaryTemperatureScanMs = millis();
  drawDisplays();
}

void secondaryTemperatureLoop() {
  const uint32_t now = millis();
  if (secondaryConversionPending &&
      static_cast<uint32_t>(now - secondaryConversionStartedMs) >= kConversionMs) {
    secondaryConversionPending = false;
    secondaryTemperatureValid =
        readTemperature(secondaryTemperatureSensors, secondaryTemperatureAddress,
                        secondaryTemperature);
    if (secondaryTemperatureValid) {
      Serial.printf("[1-Wire GPIO2] Temperature: %.1f C\n", secondaryTemperature);
    }
    drawDisplays();
  }
  if (!secondaryConversionPending &&
      static_cast<uint32_t>(now - lastSecondaryTemperatureScanMs) >= kTemperatureIntervalMs) {
    scanSecondaryTemperature();
  }
}

bool initializePcf8574() {
  if (!pcfOutputs.initialize()) {
    Serial.println("[PCF] Safe initialization failed; GPIO6 remains LOW");
    return false;
  }
  Serial.println("[PCF] Safe mask 0xFF written; outputs held disabled");
  return true;
}

void startPcfOutputTest() {
  if (!pcfOutputs.arm()) {
    Serial.println("[PCF] Could not enable outputs; GPIO6 remains LOW");
    return;
  }
  if (!pcfOutputs.set(0, true)) {
    pcfOutputs.disarm();
    Serial.println("[PCF] Failed to activate P0; GPIO6 LOW, test stopped");
    return;
  }
  activePcfChannel = 0;
  lastPcfOutputChangeMs = millis();
  pcfTestRunning = true;
  Serial.println("[PCF] P0 active for 3 seconds");
}

void pcfOutputTestLoop(uint32_t now) {
  if (!pcfTestRunning ||
      static_cast<uint32_t>(now - lastPcfOutputChangeMs) < kPcfOutputIntervalMs) {
    return;
  }
  const uint8_t nextChannel = static_cast<uint8_t>((activePcfChannel + 1) % 4);
  if (!pcfOutputs.set(activePcfChannel, false) ||
      !pcfOutputs.set(nextChannel, true)) {
    pcfOutputs.disarm();
    pcfTestRunning = false;
    Serial.println("[PCF] Output write failed; GPIO6 LOW, test stopped");
    return;
  }
  activePcfChannel = nextChannel;
  lastPcfOutputChangeMs = millis();
  Serial.printf("[PCF] P%u active for 3 seconds\n", activePcfChannel);
}

void initializeAds1115() {
  if (!ads1115.begin(PanelHardwareConfig::ADS1115_ADDRESS, &Wire)) {
    Serial.println("[ADC] ADS1115 not detected");
    return;
  }
  ads1115.setGain(GAIN_TWOTHIRDS);
  ads1115.setDataRate(RATE_ADS1115_16SPS);
  ads1115Ready = true;
  Serial.println("[ADC] ADS1115 initialized; F2 pressure on AIN0, F1 pressure on AIN1");
}

void updatePressureVoltages() {
  if (!ads1115Ready) return;
  const int16_t rawAin0 = ads1115.readADC_SingleEnded(kPressureAin0Channel);
  const int16_t rawAin1 = ads1115.readADC_SingleEnded(kPressureAin1Channel);
  pressureAin0Voltage = ads1115.computeVolts(rawAin0);
  pressureAin1Voltage = ads1115.computeVolts(rawAin1);
  lastPressureReadMs = millis();
  Serial.printf("[ADC] F2 AIN0: %.3f V, F1 AIN1: %.3f V\n",
                pressureAin0Voltage, pressureAin1Voltage);
  drawDisplays();
}

bool scanI2c() {
  i2cDeviceCount = 0;
  Serial.printf("[I2C] Scanning SDA GPIO%d, SCL GPIO%d at %lu Hz\n",
                PanelHardwareConfig::I2C_SDA_PIN,
                PanelHardwareConfig::I2C_SCL_PIN,
                static_cast<unsigned long>(kI2cClockHz));
  if (!Wire.begin(PanelHardwareConfig::I2C_SDA_PIN,
                  PanelHardwareConfig::I2C_SCL_PIN, kI2cClockHz)) {
    Serial.println("[I2C] Initialization failed; scan skipped");
    return false;
  }
  Wire.setTimeOut(kI2cTimeoutMs);

  unsigned int found = 0;
  for (uint8_t address = 1; address < 0x7f; ++address) {
    Wire.beginTransmission(address);
    const uint8_t result = Wire.endTransmission();
    if (result == 0) {
      Serial.printf("[I2C] Device ACK at 0x%02X\n", address);
      i2cDeviceAddresses[i2cDeviceCount++] = address;
      ++found;
    } else if (result != 2) {
      Serial.printf("[I2C] Error %u at 0x%02X\n", result, address);
    }
  }
  Serial.printf("[I2C] Scan complete: %u device(s)\n", found);
  Serial.println("[I2C] Address ACK does not identify a device or an isolator");
  i2cDisplayPage = 1;
  lastI2cPageSwitchMs = millis();
  return true;
}

void loadWifiSettings() {
  Preferences prefs;
  bool configured = false;
  if (prefs.begin("panelnet", true)) {
    configured = prefs.getBool("configured", false);
    ssid = prefs.getString("ssid", "");
    password = prefs.getString("wifiPass", "");
    prefs.end();
  }
  if (!configured && ssid.isEmpty() && prefs.begin("wifi", true)) {
    ssid = prefs.getString("ssid", "");
    password = prefs.getString("pass", "");
    prefs.end();
  }
}

bool putString(Preferences& prefs, const char* key, const String& value) {
  if (value.isEmpty()) return !prefs.isKey(key) || prefs.remove(key);
  return prefs.putString(key, value) == value.length();
}

bool saveWifiSettings(const String& newSsid, const String& newPassword) {
  Preferences prefs;
  if (!prefs.begin("wifi", false)) return false;
  const bool legacySaved = putString(prefs, "ssid", newSsid) &&
                           putString(prefs, "pass", newPassword);
  prefs.end();
  if (!legacySaved || !prefs.begin("panelnet", false)) return false;
  const bool panelSaved = putString(prefs, "ssid", newSsid) &&
                          putString(prefs, "wifiPass", newPassword);
  prefs.end();
  return panelSaved;
}

void startConnection() {
  if (ssid.isEmpty()) return;
  Serial.println("[WiFi] Connecting to saved network");
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), password.c_str());
  connectionStartedMs = millis();
  connecting = true;
  connected = false;
  drawDisplays();
}

void startPortal() {
  lastApAttemptMs = millis();
  if (!WiFi.softAP(kApName)) {
    Serial.println("[WiFi] Setup AP failed; retrying");
    return;
  }
  apActive = true;
  dnsActive = dns.start(53, "*", WiFi.softAPIP());
  if (!dnsActive) Serial.println("[WiFi] Captive DNS failed; use the portal IP");
  Serial.printf("[WiFi] Open setup AP %s; http://%s/\n",
                kApName, WiFi.softAPIP().toString().c_str());
  drawDisplays();
}

void stopPortal() {
  if (!apActive) return;
  if (dnsActive) dns.stop();
  dnsActive = false;
  if (!WiFi.softAPdisconnect(true)) {
    Serial.println("[WiFi] Failed to stop setup AP");
    dnsActive = dns.start(53, "*", WiFi.softAPIP());
    if (!dnsActive) Serial.println("[WiFi] Captive DNS failed; use the portal IP");
    return;
  }
  apActive = false;
}

bool isPortalClient() {
  return apActive && web.client().localIP() == WiFi.softAPIP();
}

void handleSave() {
  if (!isPortalClient()) {
    web.send(403, "text/plain", "Setup portal is not active");
    return;
  }
  if (!web.hasArg("ssid") || !web.hasArg("pass") ||
      web.arg("ssid").isEmpty() || web.arg("ssid").length() > 32 ||
      web.arg("pass").length() > 63) {
    web.send(400, "text/plain", "SSID required (1-32 bytes); password at most 63 bytes");
    return;
  }
  const String newSsid = web.arg("ssid");
  const String newPassword = web.arg("pass");
  if (!saveWifiSettings(newSsid, newPassword)) {
    Serial.println("[WiFi] Settings save failed; some values may have changed");
    web.send(500, "text/plain", "Save failed; some values may have changed");
    return;
  }
  ssid = newSsid;
  password = newPassword;
  web.send(200, "text/html", "Saved. Connecting to Wi-Fi; see displays or Serial for IP.");
  Serial.println("[WiFi] Settings saved");
  startConnection();
}

void startWifi() {
  loadWifiSettings();
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.setHostname(NetworkConfig::HOSTNAME);
  web.on("/", HTTP_GET, []() {
    if (!isPortalClient()) {
      web.send(403, "text/plain", "Setup portal is not active");
      return;
    }
    web.send(200, "text/html",
             "<html><body><h1>Fermenter Wi-Fi setup</h1>"
             "<form action='/save' method='POST'>"
             "SSID: <input name='ssid' maxlength='32' required><br>"
             "Password: <input name='pass' type='password' maxlength='63'><br>"
             "<button type='submit'>Save</button></form></body></html>");
  });
  web.on("/save", HTTP_POST, handleSave);
  web.onNotFound([]() {
    if (isPortalClient()) {
      web.sendHeader("Location", "/", true);
      web.send(302, "text/plain", "Open setup");
    } else {
      web.send(404, "text/plain", "Not found");
    }
  });
  web.begin();
  if (ssid.isEmpty()) {
    Serial.println("[WiFi] No saved SSID");
    startPortal();
  } else {
    startConnection();
  }
}

void wifiLoop() {
  if (apActive && dnsActive) dns.processNextRequest();
  web.handleClient();
  if (WiFi.status() == WL_CONNECTED) {
    if (!connected) {
      connected = true;
      connecting = false;
      Serial.printf("[WiFi] Connected; IP %s\n", WiFi.localIP().toString().c_str());
      stopPortal();
      drawDisplays();
    } else if (apActive &&
               static_cast<uint32_t>(millis() - lastApAttemptMs) >= kApRetryMs) {
      lastApAttemptMs = millis();
      stopPortal();
    }
    return;
  }
  if (connected) {
    Serial.println("[WiFi] Connection lost");
    connected = false;
    startConnection();
  }
  if (connecting && static_cast<uint32_t>(millis() - connectionStartedMs) >= kWifiTimeoutMs) {
    connecting = false;
    Serial.println("[WiFi] Connection timed out");
    startPortal();
  } else if (!connecting && !apActive &&
             static_cast<uint32_t>(millis() - lastApAttemptMs) >= kApRetryMs) {
    startPortal();
  }
}
}

void setup() {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, LOW);
  pinMode(PanelHardwareConfig::OUTPUT_ENABLE_PIN, OUTPUT);
  Serial.begin(NetworkConfig::SERIAL_BAUD_RATE);
  delay(10000);
  Serial.println("\n[TEST] Disconnect Ferminator and power loads before PCF output cycling");
  const bool i2cReady = scanI2c();
  const bool pcfReady = i2cReady && initializePcf8574();
  if (i2cReady) {
    display1Ready = oled1.begin(DisplayConfig::OLED_I2C_ADDRESS, false);
    initializeAds1115();
  }
  display2Ready = oled2.begin();
  Serial.println(display1Ready ? "[OLED] I2C initialized" : "[OLED] I2C initialization failed");
  Serial.println(display2Ready ? "[OLED] SPI initialized (device presence not verified)"
                              : "[OLED] SPI initialization failed");
  if (ads1115Ready) updatePressureVoltages();
  else drawDisplays();
  loadInternalAddress();
  scanTemperatures(true);
  scanSecondaryTemperature();
  startWifi();
  if (pcfReady) startPcfOutputTest();
}

void loop() {
  const uint32_t now = millis();
  if (static_cast<uint32_t>(now - lastI2cPageSwitchMs) >= kI2cPageIntervalMs) {
    size_t devicePages = (i2cDeviceCount + kI2cAddressesPerPage - 1) /
                         kI2cAddressesPerPage;
    if (devicePages == 0) devicePages = 1;
    ++i2cDisplayPage;
    if (i2cDisplayPage > devicePages) i2cDisplayPage = 0;
    lastI2cPageSwitchMs = now;
    drawDisplays();
  }
  pcfOutputTestLoop(millis());
  if (ads1115Ready &&
      static_cast<uint32_t>(now - lastPressureReadMs) >= kPressureReadIntervalMs) {
    updatePressureVoltages();
  }
  temperatureLoop();
  secondaryTemperatureLoop();
  wifiLoop();
  delay(10);
}
