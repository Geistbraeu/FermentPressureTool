#include <Arduino.h>
#include <Adafruit_SH110X.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <Wire.h>
#include "config.h"

namespace {
constexpr uint32_t kI2cTimeoutMs = 50;
constexpr uint32_t kI2cClockHz = 50000;
constexpr uint32_t kToggleIntervalMs = 5000;
constexpr uint32_t kWifiTimeoutMs = 15000;
constexpr uint32_t kApRetryMs = 5000;
constexpr char kApName[] = "Ferment_Setup";

bool outputHigh = false;
uint32_t lastToggleMs = 0;
Adafruit_SH1107 oled1(128, 128, &Wire, -1, kI2cClockHz, kI2cClockHz);
Adafruit_SH1107 oled2(128, 128, PanelHardwareConfig::OLED_F2_MOSI_PIN,
                      PanelHardwareConfig::OLED_F2_SCK_PIN,
                      PanelHardwareConfig::OLED_F2_DC_PIN,
                      PanelHardwareConfig::OLED_F2_RESET_PIN,
                      PanelHardwareConfig::OLED_F2_CS_PIN);
bool display1Ready = false;
bool display2Ready = false;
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

void drawDisplay(Adafruit_SH1107& oled, const char* label) {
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
  oled.display();
}

void drawDisplays() {
  if (display1Ready) drawDisplay(oled1, "I2C");
  if (display2Ready) drawDisplay(oled2, "SPI");
}

void setOutput(bool high) {
  digitalWrite(PanelHardwareConfig::OUTPUT_ENABLE_PIN, high ? HIGH : LOW);
  outputHigh = high;
  lastToggleMs = millis();
  Serial.printf("[GPIO6] %s\n", high ? "HIGH (on)" : "LOW (off)");
}

bool scanI2c() {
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
      ++found;
    } else if (result != 2) {
      Serial.printf("[I2C] Error %u at 0x%02X\n", result, address);
    }
  }
  Serial.printf("[I2C] Scan complete: %u device(s)\n", found);
  Serial.println("[I2C] Address ACK does not identify a device or an isolator");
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
  Serial.println("\n[TEST] Hardware test; disconnect power loads");
  setOutput(false);
  const bool i2cReady = scanI2c();
  if (i2cReady) {
    display1Ready = oled1.begin(DisplayConfig::OLED_I2C_ADDRESS, false);
  }
  display2Ready = oled2.begin();
  Serial.println(display1Ready ? "[OLED] I2C initialized" : "[OLED] I2C initialization failed");
  Serial.println(display2Ready ? "[OLED] SPI initialized (device presence not verified)"
                              : "[OLED] SPI initialization failed");
  drawDisplays();
  setOutput(true);
  startWifi();
}

void loop() {
  if (static_cast<uint32_t>(millis() - lastToggleMs) >= kToggleIntervalMs) {
    setOutput(!outputHigh);
  }
  wifiLoop();
  delay(10);
}
