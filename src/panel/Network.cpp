#include "panel/PanelState.h"
#include "panel/ProtocolRules.h"
#include "config.h"
#include "device/FermenterControl.h"
#include "device/OledMirror.h"
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_system.h>
#include <mbedtls/base64.h>
#include <math.h>

namespace {
WebServer web(80);
DNSServer dns;
WiFiClient plainClient;
WiFiClientSecure secureClient;
PubSubClient mqtt;
String deviceId;
String bootId;
String connectionId;
String topicRoot;
String adminPassword;
String csrfToken;
String powerCycleToken;
String ssid;
String wifiPassword;
String mqttHost;
String mqttUser;
String mqttPassword;
String caCertificate;
String timeServer;
uint16_t mqttPort = 1883;
bool mqttTls = false;
bool apActive = false;
bool networkReady = false;
bool mqttReady = false;
bool stationWasConnected = false;
uint32_t lastMqttAttempt = 0;
uint32_t lastWifiAttempt = 0;
uint32_t lastTelemetry = 0;
uint32_t lastFrameSequence = 0;
bool framePublished = false;
uint32_t lastButtonSequence = 0;
uint32_t lastActionSequence = 0;
uint32_t lastDisplaySequence[2] = {0, 0};
uint32_t mqttConnectedAt = 0;

String htmlEscape(String s) {
  s.replace("&", "&amp;");
  s.replace("<", "&lt;");
  s.replace(">", "&gt;");
  s.replace("\"", "&quot;");
  s.replace("'", "&#39;");
  return s;
}

String randomHex(size_t bytes) {
  String out;
  for (size_t i = 0; i < bytes; ++i) {
    char buffer[3];
    snprintf(buffer, sizeof(buffer), "%02x", static_cast<unsigned>(esp_random() & 0xff));
    out += buffer;
  }
  return out;
}

bool authorized() {
  if (web.authenticate("admin", adminPassword.c_str())) return true;
  web.requestAuthentication();
  return false;
}

bool csrfValid() {
  return web.hasArg("csrf") && web.arg("csrf") == csrfToken;
}

String topic(const char* suffix) { return topicRoot + suffix; }

const char* powerCycleStatus(Panel::PowerCycleStatus status) {
  switch (status) {
    case Panel::PowerCycleStatus::Idle: return "idle";
    case Panel::PowerCycleStatus::InProgress: return "in_progress";
    case Panel::PowerCycleStatus::Completed: return "completed";
    case Panel::PowerCycleStatus::Busy: return "busy";
    case Panel::PowerCycleStatus::Expired: return "expired";
    case Panel::PowerCycleStatus::OutputError: return "output_error";
  }
  return "unknown";
}

bool publishJson(const String& name, const JsonDocument& doc, bool retained = false) {
  if (doc.overflowed()) {
    Serial.printf("[MQTT] JSON capacity exceeded: %s\n", name.c_str());
    return false;
  }
  String payload;
  serializeJson(doc, payload);
  if (!mqtt.publish(name.c_str(), payload.c_str(), retained)) {
    Serial.printf("[MQTT] Publish failed: %s\n", name.c_str());
    return false;
  }
  return true;
}

void addSettings(JsonObject obj, const Panel::Settings& s, uint8_t channel) {
  obj["revision"] = s.revision;
  obj["enabled"] = s.enabled;
  obj["pressureBar"] = s.pressureBar;
  obj["pressureHysteresisBar"] = s.pressureHysteresisBar;
  if (channel == 1) {
    obj["temperatureC"] = s.temperatureC;
    obj["temperatureHysteresisC"] = s.temperatureHysteresisC;
    obj["heaterIntervalMs"] = s.heaterIntervalMs;
  }
}

void publishReported(uint8_t channel, uint32_t requestedRevision,
                     const char* status, bool accepted) {
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  StaticJsonDocument<512> doc;
  doc["v"] = 1;
  doc["bootId"] = bootId;
  doc["requestedRevision"] = requestedRevision;
  doc["accepted"] = accepted;
  doc["status"] = status;
  addSettings(doc.as<JsonObject>(), snapshot.channel[channel].settings, channel);
  publishJson(topic(channel ? "f2/reported" : "f1/reported"), doc, accepted);
}

void publishButtonResult(const char* id, const char* status) {
  StaticJsonDocument<256> doc;
  doc["v"] = 1;
  doc["bootId"] = bootId;
  doc["id"] = id;
  doc["status"] = status;
  publishJson(topic("f1/button/result"), doc);
}

void publishActionResult(Panel::CommandKind kind, uint8_t channel,
                         const char* id, const char* status) {
  StaticJsonDocument<256> doc;
  doc["v"] = 1;
  doc["bootId"] = bootId;
  doc["id"] = id;
  doc["status"] = status;
  const char* suffix = kind == Panel::CommandKind::RestartPower ? "f1/power/result"
                       : kind == Panel::CommandKind::DisplaySettings
                           ? (channel ? "f2/display/result" : "f1/display/result")
                           : channel ? "f2/valve/result" : "f1/valve/result";
  publishJson(topic(suffix), doc);
}

void publishTelemetry() {
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  OledMirror::Status mirror;
  OledMirror::getStatus(mirror);
  const uint32_t now = millis();
  const bool controlFresh = snapshot.updatedAt && now - snapshot.updatedAt <= 3000;
  for (uint8_t i = 0; i < 2; ++i) {
    const Panel::Channel& c = snapshot.channel[i];
    StaticJsonDocument<768> doc;
    doc["v"] = 1;
    doc["bootId"] = bootId;
    doc["connectionId"] = connectionId;
    doc["uptimeMs"] = now;
    doc["controlFresh"] = controlFresh;
    doc["pressureValid"] = controlFresh && c.pressureValid;
    if (controlFresh && c.pressureValid) doc["pressureBar"] = c.pressureBar;
    else doc["pressureBar"] = nullptr;
    if (c.pressureAt) doc["pressureAgeMs"] = now - c.pressureAt;
    else doc["pressureAgeMs"] = nullptr;
    doc["temperatureValid"] = controlFresh && c.temperatureValid;
    if (controlFresh && c.temperatureValid) doc["temperatureC"] = c.temperatureC;
    else doc["temperatureC"] = nullptr;
    if (c.temperatureAt) doc["temperatureAgeMs"] = now - c.temperatureAt;
    else doc["temperatureAgeMs"] = nullptr;
    if (controlFresh) doc["valveOpen"] = c.valveOpen; else doc["valveOpen"] = nullptr;
    if (controlFresh && !snapshot.outputFault) {
      const uint32_t elapsed = now - c.manualValveStartedAt;
      const bool manual = FermenterControl::manualValveActive(c.manualValveOpen, now,
                                                               c.manualValveStartedAt);
      doc["valveMode"] = manual ? "manual_open" : "auto";
      doc["valveManualRemainingMs"] = manual ? FermenterControl::MANUAL_VALVE_OPEN_MS - elapsed : 0;
    } else {
      doc["valveMode"] = nullptr;
      doc["valveManualRemainingMs"] = nullptr;
    }
    if (i == 1) {
      if (controlFresh) doc["heaterOn"] = c.heaterOn; else doc["heaterOn"] = nullptr;
    }
    doc["outputFault"] = snapshot.outputFault;
    doc["adsFault"] = snapshot.adsFault;
    doc["calibrationValid"] = c.calibrationValid;
    doc["enabled"] = c.settings.enabled;
    doc["revision"] = c.settings.revision;
    doc["displayBrightness"] = snapshot.displayBrightness[i];
    doc["displayEnabled"] = snapshot.displayEnabled[i];
    if (i == 0) {
      const bool currentFrame = controlFresh && snapshot.ferminatorPowerOn && mirror.ready &&
          (!snapshot.mirrorInvalidated ||
           static_cast<int32_t>(mirror.lastUpdateMs - snapshot.mirrorValidAfter) > 0);
      if (controlFresh && !snapshot.outputFault) doc["ferminatorPowerOn"] = snapshot.ferminatorPowerOn;
      else doc["ferminatorPowerOn"] = nullptr;
      doc["powerCycleStatus"] = powerCycleStatus(snapshot.powerCycle);
      doc["oledReady"] = currentFrame;
      doc["oledRecovering"] = mirror.recovering || (snapshot.mirrorInvalidated && !currentFrame);
      if (currentFrame) doc["oledAgeMs"] = now - mirror.lastUpdateMs;
      else doc["oledAgeMs"] = nullptr;
      doc["oledCaptureErrors"] = mirror.captureErrors;
    }
    publishJson(topic(i ? "f2/telemetry" : "f1/telemetry"), doc);
  }
}

void publishFrame() {
  OledMirror::Snapshot frame;
  OledMirror::getSnapshot(frame);
  Panel::Snapshot state;
  Panel::readSnapshot(state);
  if (!state.updatedAt || millis() - state.updatedAt > 3000 || !state.ferminatorPowerOn ||
      (state.mirrorInvalidated &&
       static_cast<int32_t>(frame.lastUpdateMs - state.mirrorValidAfter) <= 0)) return;
  if (!frame.ready || (framePublished && frame.sequence == lastFrameSequence)) return;
  uint8_t visible[OledMirror::FRAMEBUFFER_SIZE];
  for (size_t page = 0; page < 8; ++page) {
    memcpy(visible + page * 128,
           frame.framebuffer + page * OledMirror::RAM_WIDTH + OledMirror::VISIBLE_COLUMN_OFFSET,
           128);
  }
  unsigned char encoded[1400];
  size_t encodedLength = 0;
  if (mbedtls_base64_encode(encoded, sizeof(encoded), &encodedLength,
                            visible, sizeof(visible)) != 0) {
    Serial.println("[MQTT] OLED base64 encoding failed");
    return;
  }
  encoded[encodedLength] = 0;
  DynamicJsonDocument doc(2300);
  doc["v"] = 1;
  doc["bootId"] = bootId;
  doc["sequence"] = frame.sequence;
  doc["capturedUptimeMs"] = frame.lastUpdateMs;
  doc["knownState"] = frame.knownState;
  doc["flags"] = (frame.displayEnabled ? 1 : 0) | (frame.displayAllOn ? 2 : 0) |
                 (frame.inverse ? 4 : 0) | (frame.segmentRemap ? 8 : 0) |
                 (frame.comScanReverse ? 16 : 0);
  doc["startLine"] = frame.startLine;
  doc["displayOffset"] = frame.displayOffset;
  doc["encoding"] = "base64";
  doc["pixels"] = reinterpret_cast<const char*>(encoded);
  if (publishJson(topic("f1/oled"), doc)) {
    lastFrameSequence = frame.sequence;
    framePublished = true;
  }
}

bool numberField(JsonObjectConst obj, const char* key, float& value, bool required) {
  if (!obj.containsKey(key)) return !required;
  if (!obj[key].is<float>()) return false;
  value = obj[key].as<float>();
  return isfinite(value);
}

void handleDesired(uint8_t channel, JsonObjectConst obj) {
  Panel::Command command{};
  command.kind = Panel::CommandKind::Setpoints;
  command.channel = channel;
  if (!obj["revision"].is<uint32_t>() || !obj["v"].is<int>() || obj["v"].as<int>() != 1) {
    publishReported(channel, 0, "invalid", false);
    return;
  }
  command.settings.revision = obj["revision"].as<uint32_t>();
  command.settings.enabled = true;
  bool valid = numberField(obj, "pressureBar", command.settings.pressureBar, true) &&
      numberField(obj, "pressureHysteresisBar", command.settings.pressureHysteresisBar, false);
  if (obj.containsKey("enabled")) {
    if (!obj["enabled"].is<bool>()) valid = false;
    else command.settings.enabled = obj["enabled"].as<bool>();
  }
  if (channel == 0 && obj.containsKey("temperatureC")) valid = false;
  if (channel == 1) {
    valid = valid && numberField(obj, "temperatureC", command.settings.temperatureC, true) &&
        numberField(obj, "temperatureHysteresisC", command.settings.temperatureHysteresisC, false);
    if (obj.containsKey("heaterIntervalMs")) {
      if (!obj["heaterIntervalMs"].is<uint32_t>()) valid = false;
      else command.settings.heaterIntervalMs = obj["heaterIntervalMs"].as<uint32_t>();
    }
  }
  if (!valid || !Panel::validSettings(command.settings, channel)) {
    publishReported(channel, command.settings.revision, "invalid", false);
  } else if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    publishReported(channel, command.settings.revision, "busy", false);
  }
}

void handleButton(JsonObjectConst obj) {
  const char* id = obj["id"] | "";
  const char* button = obj["button"] | "";
  const char* requestBootId = obj["bootId"] | "";
  if (strlen(id) == 0 || strlen(id) > 48 || strcmp(requestBootId, bootId.c_str()) != 0 ||
      !obj["v"].is<int>() || obj["v"].as<int>() != 1 ||
      !obj["sequence"].is<uint32_t>() || !obj["observedUptimeMs"].is<uint32_t>() ||
      !obj["ttlMs"].is<uint32_t>()) {
    publishButtonResult(id, "invalid");
    return;
  }
  Panel::Command command{};
  command.kind = Panel::CommandKind::Button;
  command.buttonSequence = obj["sequence"].as<uint32_t>();
  command.observedUptimeMs = obj["observedUptimeMs"].as<uint32_t>();
  command.ttlMs = obj["ttlMs"].as<uint32_t>();
  strlcpy(command.id, id, sizeof(command.id));
  if (!strcmp(button, "temp_up")) command.button = 0;
  else if (!strcmp(button, "temp_down")) command.button = 1;
  else if (!strcmp(button, "start_stop")) command.button = 2;
  else if (!strcmp(button, "fan_speed")) command.button = 3;
  else {
    publishButtonResult(id, "invalid");
    return;
  }
  if (!Panel::validButtonSequence(command.buttonSequence, lastButtonSequence)) {
    publishButtonResult(id, "duplicate_or_stale");
    return;
  }
  lastButtonSequence = command.buttonSequence;
  if (!Panel::validButtonWindow(millis(), command.observedUptimeMs,
                                command.ttlMs, mqttConnectedAt)) {
    publishButtonResult(id, "expired");
  } else if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    publishButtonResult(id, "busy");
  }
}

void handleAction(Panel::CommandKind kind, uint8_t channel, JsonObjectConst obj) {
  const char* id = obj["id"] | "";
  const char* action = obj["action"] | "";
  const char* requestBootId = obj["bootId"] | "";
  const char* requestConnectionId = obj["connectionId"] | "";
  const bool validAction = kind == Panel::CommandKind::Valve
      ? (!strcmp(action, "open") || !strcmp(action, "auto"))
      : (!strcmp(action, "restart") && obj["confirm"].is<bool>() && obj["confirm"].as<bool>());
  if (!id[0] || strlen(id) > 48 || strcmp(requestBootId, bootId.c_str()) != 0 ||
      strcmp(requestConnectionId, connectionId.c_str()) != 0 || !validAction ||
      !obj["v"].is<int>() || obj["v"].as<int>() != 1 ||
      !obj["sequence"].is<uint32_t>() || !obj["observedUptimeMs"].is<uint32_t>() ||
      !obj["ttlMs"].is<uint32_t>()) {
    publishActionResult(kind, channel, id, "invalid");
    return;
  }
  Panel::Command command{};
  command.kind = kind;
  command.channel = channel;
  command.button = !strcmp(action, "open") ? 1 : 0;
  command.buttonSequence = obj["sequence"].as<uint32_t>();
  command.observedUptimeMs = obj["observedUptimeMs"].as<uint32_t>();
  command.ttlMs = obj["ttlMs"].as<uint32_t>();
  command.enqueuedAt = millis();
  strlcpy(command.id, id, sizeof(command.id));
  if (!Panel::validButtonSequence(command.buttonSequence, lastActionSequence)) {
    publishActionResult(kind, channel, id, "duplicate_or_stale");
    return;
  }
  lastActionSequence = command.buttonSequence;
  if (!Panel::validButtonWindow(command.enqueuedAt, command.observedUptimeMs,
                                command.ttlMs, mqttConnectedAt)) {
    publishActionResult(kind, channel, id, "expired");
  } else if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    publishActionResult(kind, channel, id, "busy");
  }
}

void handleDisplay(uint8_t channel, JsonObjectConst obj) {
  const char* id = obj["id"] | "";
  const char* requestBootId = obj["bootId"] | "";
  const char* requestConnectionId = obj["connectionId"] | "";
  if (channel >= 2 || !id[0] || strlen(id) > 48 ||
      strcmp(requestBootId, bootId.c_str()) != 0 ||
      strcmp(requestConnectionId, connectionId.c_str()) != 0 ||
      !obj["v"].is<int>() || obj["v"].as<int>() != 1 ||
      !obj["sequence"].is<uint32_t>() ||
      !obj["observedUptimeMs"].is<uint32_t>() ||
      !obj["ttlMs"].is<uint32_t>() ||
      !obj["brightness"].is<uint32_t>() ||
      !obj["enabled"].is<bool>()) {
    publishActionResult(Panel::CommandKind::DisplaySettings, channel, id, "invalid");
    return;
  }

  const uint32_t brightness = obj["brightness"].as<uint32_t>();
  if (!Panel::validDisplayBrightness(brightness)) {
    publishActionResult(Panel::CommandKind::DisplaySettings, channel, id, "invalid");
    return;
  }

  Panel::Command command{};
  command.kind = Panel::CommandKind::DisplaySettings;
  command.channel = channel;
  command.displayMask = static_cast<uint8_t>(1u << channel);
  command.displayBrightness[channel] = static_cast<uint8_t>(brightness);
  command.displayEnabled[channel] = obj["enabled"].as<bool>();
  command.buttonSequence = obj["sequence"].as<uint32_t>();
  command.observedUptimeMs = obj["observedUptimeMs"].as<uint32_t>();
  command.ttlMs = obj["ttlMs"].as<uint32_t>();
  command.enqueuedAt = millis();
  strlcpy(command.id, id, sizeof(command.id));

  if (!Panel::validButtonSequence(command.buttonSequence, lastDisplaySequence[channel])) {
    publishActionResult(command.kind, channel, id, "duplicate_or_stale");
  } else {
    lastDisplaySequence[channel] = command.buttonSequence;
    if (!Panel::validButtonWindow(command.enqueuedAt, command.observedUptimeMs,
                                  command.ttlMs, mqttConnectedAt)) {
      publishActionResult(command.kind, channel, id, "expired");
    } else if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
      publishActionResult(command.kind, channel, id, "busy");
    }
  }
}

void mqttMessage(char* name, byte* payload, unsigned int length) {
  if (length > 1024) {
    Serial.println("[MQTT] Rejected oversized command");
    return;
  }
  StaticJsonDocument<1200> doc;
  const DeserializationError error = deserializeJson(doc, payload, length);
  if (error || !doc.is<JsonObject>()) {
    Serial.println("[MQTT] Invalid command JSON");
    return;
  }
  JsonObjectConst obj = doc.as<JsonObjectConst>();
  if (topic("f1/desired") == name) handleDesired(0, obj);
  else if (topic("f2/desired") == name) handleDesired(1, obj);
  else if (topic("f1/button") == name) handleButton(obj);
  else if (topic("f1/valve") == name) handleAction(Panel::CommandKind::Valve, 0, obj);
  else if (topic("f2/valve") == name) handleAction(Panel::CommandKind::Valve, 1, obj);
  else if (topic("f1/power") == name) handleAction(Panel::CommandKind::RestartPower, 0, obj);
  else if (topic("f1/display") == name) handleDisplay(0, obj);
  else if (topic("f2/display") == name) handleDisplay(1, obj);
}

void startAccessPoint() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  const String name = String("Ferment-") + deviceId.substring(deviceId.length() - 6);
  if (!WiFi.softAP(name.c_str(), adminPassword.c_str())) {
    Serial.println("[WiFi] Setup access point failed");
    return;
  }
  apActive = true;
  if (!dns.start(53, "*", WiFi.softAPIP())) Serial.println("[WiFi] Captive DNS failed");
  Serial.printf("[WiFi] Setup AP %s; address %s\n", name.c_str(), WiFi.softAPIP().toString().c_str());
}

void loadNetwork() {
  Preferences p;
  if (!p.begin("panelnet", false)) {
    Serial.println("[NVS] Cannot open network settings");
    return;
  }
  adminPassword = p.getString("admin", "");
  if (adminPassword.length() < 12) {
    adminPassword = randomHex(8);
    if (p.putString("admin", adminPassword) == 0) {
      adminPassword = "";
      p.end();
      Serial.println("[NVS] Cannot save setup password");
      return;
    }
  }
  const bool configured = p.getBool("configured", false);
  ssid = p.getString("ssid", "");
  wifiPassword = p.getString("wifiPass", "");
  mqttHost = p.getString("mqttHost", "");
  mqttPort = p.getUShort("mqttPort", 1883);
  mqttUser = p.getString("mqttUser", "");
  mqttPassword = p.getString("mqttPass", "");
  mqttTls = p.getBool("mqttTls", false);
  caCertificate = p.getString("mqttCa", "");
  timeServer = p.getString("timeServer", "pool.ntp.org");
  p.end();
  if (!configured && ssid.isEmpty()) {
    Preferences old;
    if (old.begin("wifi", true)) {
      ssid = old.getString("ssid", "");
      wifiPassword = old.getString("pass", "");
      old.end();
    }
  }
  Serial.printf("[SETUP] Local admin user: admin; password: %s\n", adminPassword.c_str());
  networkReady = true;
}

Panel::Calibration getCalibration(uint8_t index) {
  Panel::Calibration c;
  Preferences p;
  if (p.begin("panelctrl", true)) {
    Panel::Calibration stored;
    const char* key = index ? "cal2" : "cal1";
    if (p.getBytesLength(key) == sizeof(stored) &&
        p.getBytes(key, &stored, sizeof(stored)) == sizeof(stored) &&
        Panel::validCalibration(stored)) c = stored;
    p.end();
  }
  return c;
}

String input(const char* name, const String& value, const char* type = "text") {
  return String("<input name='") + name + "' type='" + type + "' value='" + htmlEscape(value) + "'>";
}

void root() {
  if (!authorized()) return;
  Panel::Calibration a = getCalibration(0), b = getCalibration(1);
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  String page = "<!doctype html><meta name='viewport' content='width=device-width'>"
                "<title>Ferment panel</title><h1>Ferment panel</h1><p>Device: ";
  page += htmlEscape(deviceId);
  page += "</p><p><a href='/status'>Status JSON</a></p><form method='post' action='/save'>";
  page += input("csrf", csrfToken, "hidden");
  page += "<h2>Wi-Fi</h2>SSID " + input("ssid", ssid);
  page += "<br>Password (empty = unchanged) " + input("wifiPass", "", "password");
  page += "<label><input type='checkbox' name='clearWifi'> Clear</label>";
  page += "<h2>MQTT</h2>Host " + input("host", mqttHost);
  page += "<br>Port " + input("port", String(mqttPort), "number");
  page += "<br>User " + input("user", mqttUser);
  page += "<br>Password (empty = unchanged) " + input("mqttPass", "", "password");
  page += "<label><input type='checkbox' name='clearMqtt'> Clear</label>";
  page += String("<br><label><input type='checkbox' name='tls' value='1'") +
          (mqttTls ? " checked" : "") + "> TLS with CA verification</label>";
  page += "<br>NTP server " + input("ntp", timeServer);
  page += "<br>CA certificate PEM<br><textarea name='ca' rows='6' cols='40'>" +
          htmlEscape(caCertificate) + "</textarea>";
  page += "<h2>Sensor calibration</h2><p>Voltage offset (V), full scale (PSI), temperature offset (C).</p>";
  if (!snapshot.channel[0].calibrationValid || !snapshot.channel[1].calibrationValid)
    page += "<p>Invalid stored calibration: affected control is disabled. Save corrected values.</p>";
  page += "<p>F1 " + input("off1", String(a.offsetVoltage, 4), "number") + " " +
          input("psi1", String(a.maxPsi, 2), "number") + " " + input("temp1", String(a.temperatureOffset, 2), "number") + "</p>";
  page += "<p>F2 " + input("off2", String(b.offsetVoltage, 4), "number") + " " +
          input("psi2", String(b.maxPsi, 2), "number") + " " + input("temp2", String(b.temperatureOffset, 2), "number") + "</p>";
  page += "<p><button>Save and restart</button></p></form>";
  page += "<h2>Displays</h2><form method='post' action='/display'>";
  page += input("csrf", csrfToken, "hidden");
  for (uint8_t i = 0; i < 2; ++i) {
    const String displayNumber = String(i + 1);
    const char* brightnessName = i ? "brightness2" : "brightness1";
    const char* enabledName = i ? "enabled2" : "enabled1";
    page += String("<p>Display ") + displayNumber + " brightness (1-255): " +
        String("<input name='") + brightnessName +
        "' type='number' min='1' max='255' value='" +
        String(snapshot.displayBrightness[i]) + "'>" +
        String("<label><input type='checkbox' name='") + enabledName + "' value='1'" +
        (snapshot.displayEnabled[i] ? " checked" : "") + "> On</label></p>";
  }
  page += "<p><button>Apply display settings</button></p></form>"
          "<p>Brightness is saved. Displays always turn on after a restart.</p>";
  page += "<h2>Ferminator emergency restart</h2>"
          "<p>Use only if Ferminator is unresponsive. Its settings are not restored after power loss; "
          "restore them manually afterwards.</p>"
          "<form method='post' action='/restart-ferminator'>" +
          input("csrf", csrfToken, "hidden") + input("actionToken", powerCycleToken, "hidden") +
          "<label><input type='checkbox' name='confirm' value='1' required>"
          " I understand the settings must be restored manually</label><br>"
          "<button>Power-cycle Ferminator for 5 seconds</button></form>";
  page.replace("type='number'", "type='number' step='any'");
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/html; charset=utf-8", page);
}

bool parseFloat(const char* field, float& target) {
  if (!web.hasArg(field)) return false;
  const String value = web.arg(field);
  if (value.isEmpty()) return false;
  char* end = nullptr;
  target = strtof(value.c_str(), &end);
  return end && *end == '\0' && isfinite(target);
}

bool parseDisplayBrightness(const char* field, uint8_t& target) {
  if (!web.hasArg(field)) return false;
  const String value = web.arg(field);
  if (value.isEmpty()) return false;
  char* end = nullptr;
  const unsigned long parsed = strtoul(value.c_str(), &end, 10);
  if (!end || *end != '\0' || parsed > UINT16_MAX ||
      !Panel::validDisplayBrightness(static_cast<uint16_t>(parsed))) return false;
  target = static_cast<uint8_t>(parsed);
  return true;
}

void updateDisplays() {
  if (!authorized()) return;
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }
  Panel::Command command{};
  command.kind = Panel::CommandKind::DisplaySettings;
  command.displayMask = 0x03;
  if (!parseDisplayBrightness("brightness1", command.displayBrightness[0]) ||
      !parseDisplayBrightness("brightness2", command.displayBrightness[1])) {
    web.send(400, "text/plain", "Brightness must be between 1 and 255");
    return;
  }
  command.displayEnabled[0] = web.hasArg("enabled1");
  command.displayEnabled[1] = web.hasArg("enabled2");
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain", "Control queue busy; display settings were not applied");
    return;
  }
  web.send(202, "text/plain", "Display settings queued");
}

bool putString(Preferences& p, const char* key, const String& value) {
  if (value.isEmpty()) return !p.isKey(key) || p.remove(key);
  return p.putString(key, value) == value.length();
}

void save() {
  if (!authorized()) return;
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }
  Panel::Calibration a, b;
  String newSsid = web.arg("ssid"), host = web.arg("host"), user = web.arg("user");
  String newWifiPassword = web.arg("wifiPass");
  String newMqttPassword = web.arg("mqttPass");
  String ca = web.arg("ca"), ntp = web.arg("ntp"), port = web.arg("port");
  const bool tls = web.hasArg("tls");
  if (web.hasArg("clearWifi")) newWifiPassword = "";
  else if (newWifiPassword.isEmpty()) newWifiPassword = wifiPassword;
  if (web.hasArg("clearMqtt")) newMqttPassword = "";
  else if (newMqttPassword.isEmpty()) newMqttPassword = mqttPassword;
  char* end = nullptr;
  unsigned long portNumber = strtoul(port.c_str(), &end, 10);
  bool valid = newSsid.length() <= 32 && newWifiPassword.length() <= 63 &&
      host.length() <= 128 && user.length() <= 128 && newMqttPassword.length() <= 128 &&
      ca.length() <= 4096 && ntp.length() > 0 && ntp.length() <= 128 &&
      !port.isEmpty() && end && *end == '\0' && portNumber >= 1 && portNumber <= 65535 &&
      (!tls || !ca.isEmpty()) &&
      parseFloat("off1", a.offsetVoltage) && parseFloat("psi1", a.maxPsi) &&
      parseFloat("temp1", a.temperatureOffset) &&
      parseFloat("off2", b.offsetVoltage) && parseFloat("psi2", b.maxPsi) &&
      parseFloat("temp2", b.temperatureOffset) &&
      Panel::validCalibration(a) && Panel::validCalibration(b);
  if (!valid) { web.send(400, "text/plain", "Invalid settings"); return; }
  Preferences p;
  if (!p.begin("panelnet", false)) { web.send(500, "text/plain", "NVS unavailable"); return; }
  bool saved = putString(p, "ssid", newSsid) &&
      putString(p, "wifiPass", newWifiPassword) &&
      putString(p, "mqttHost", host) && p.putUShort("mqttPort", portNumber) > 0 &&
      putString(p, "mqttUser", user) && putString(p, "mqttPass", newMqttPassword) &&
      p.putBool("mqttTls", tls) > 0 && putString(p, "mqttCa", ca) &&
      putString(p, "timeServer", ntp) && p.putBool("configured", true) > 0;
  p.end();
  if (saved && p.begin("panelctrl", false)) {
    saved = p.putBytes("cal1", &a, sizeof(a)) == sizeof(a) &&
            p.putBytes("cal2", &b, sizeof(b)) == sizeof(b);
    p.end();
  } else saved = false;
  if (!saved) { web.send(500, "text/plain", "Settings save failed; some values may have changed"); return; }
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  if (!snapshot.updatedAt || millis() - snapshot.updatedAt > 3000) {
    web.send(503, "text/plain", "Settings saved, but control is unavailable; restart the panel manually");
    return;
  }
  Panel::Command command{};
  command.kind = Panel::CommandKind::RestartPanel;
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain", "Settings saved, but restart could not be scheduled");
    return;
  }
  web.send(200, "text/plain", "Saved; restarting after any active Ferminator power cycle");
}

void restartFerminator() {
  if (!authorized()) return;
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }
  if (web.arg("confirm") != "1" || web.arg("actionToken") != powerCycleToken) {
    web.send(400, "text/plain", "Confirmation required; reload the page before trying again");
    return;
  }
  powerCycleToken = randomHex(16);
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  if (!snapshot.updatedAt || millis() - snapshot.updatedAt > 3000 || snapshot.outputFault) {
    web.send(503, "text/plain", "Control outputs unavailable; Ferminator restart not scheduled");
    return;
  }
  Panel::Command command{};
  command.kind = Panel::CommandKind::RestartPower;
  command.enqueuedAt = millis();
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain", "Control queue busy");
    return;
  }
  web.send(202, "text/plain", "Power-cycle requested; check status and the display");
}

void status() {
  if (!authorized()) return;
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  StaticJsonDocument<1024> doc;
  doc["deviceId"] = deviceId;
  doc["bootId"] = bootId;
  doc["uptimeMs"] = millis();
  doc["mqttConnected"] = mqtt.connected();
  const bool controlFresh = snapshot.updatedAt && millis() - snapshot.updatedAt <= 3000;
  doc["controlFresh"] = controlFresh;
  if (controlFresh && !snapshot.outputFault) doc["ferminatorPowerOn"] = snapshot.ferminatorPowerOn;
  else doc["ferminatorPowerOn"] = nullptr;
  doc["powerCycleStatus"] = powerCycleStatus(snapshot.powerCycle);
  doc["outputFault"] = snapshot.outputFault;
  doc["adsFault"] = snapshot.adsFault;
  doc["display1Brightness"] = snapshot.displayBrightness[0];
  doc["display1Enabled"] = snapshot.displayEnabled[0];
  doc["display2Brightness"] = snapshot.displayBrightness[1];
  doc["display2Enabled"] = snapshot.displayEnabled[1];
  for (uint8_t i = 0; i < 2; ++i) {
    JsonObject c = doc.createNestedObject(i ? "f2" : "f1");
    addSettings(c, snapshot.channel[i].settings, i);
    c["pressureValid"] = controlFresh && snapshot.channel[i].pressureValid;
    c["calibrationValid"] = snapshot.channel[i].calibrationValid;
    if (controlFresh && snapshot.channel[i].pressureValid) c["measuredPressureBar"] = snapshot.channel[i].pressureBar;
    else c["measuredPressureBar"] = nullptr;
    c["temperatureValid"] = controlFresh && snapshot.channel[i].temperatureValid;
    if (controlFresh && snapshot.channel[i].temperatureValid) c["measuredTemperatureC"] = snapshot.channel[i].temperatureC;
    else c["measuredTemperatureC"] = nullptr;
    if (controlFresh) c["valveOpen"] = snapshot.channel[i].valveOpen; else c["valveOpen"] = nullptr;
    if (i) { if (controlFresh) c["heaterOn"] = snapshot.channel[i].heaterOn; else c["heaterOn"] = nullptr; }
  }
  String body;
  serializeJson(doc, body);
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", body);
}

void connectMqtt() {
  if (mqttHost.isEmpty()) return;
  if (mqttTls) secureClient.setCACert(caCertificate.c_str());
  const String will = topic("availability");
  const char* user = mqttUser.isEmpty() ? nullptr : mqttUser.c_str();
  const char* pass = mqttUser.isEmpty() ? nullptr : mqttPassword.c_str();
  if (!mqtt.connect(deviceId.c_str(), user, pass, will.c_str(), 1, true, "offline", true)) {
    Serial.printf("[MQTT] Connect failed: %d\n", mqtt.state());
    return;
  }
  mqttConnectedAt = millis();
  connectionId = randomHex(8);
  if (!mqtt.subscribe(topic("f1/desired").c_str(), 1) ||
      !mqtt.subscribe(topic("f2/desired").c_str(), 1) ||
      !mqtt.subscribe(topic("f1/button").c_str(), 1) ||
      !mqtt.subscribe(topic("f1/valve").c_str(), 1) ||
      !mqtt.subscribe(topic("f2/valve").c_str(), 1) ||
      !mqtt.subscribe(topic("f1/power").c_str(), 1) ||
      !mqtt.subscribe(topic("f1/display").c_str(), 1) ||
      !mqtt.subscribe(topic("f2/display").c_str(), 1) ||
      !mqtt.publish(will.c_str(), "online", true)) {
    Serial.println("[MQTT] Subscribe or availability failed");
    mqtt.disconnect();
    return;
  }
  publishReported(0, 0, "current", true);
  publishReported(1, 0, "current", true);
  publishTelemetry();
  framePublished = false;
}
}

namespace Panel {
void startNetwork() {
  const uint64_t mac = ESP.getEfuseMac();
  char device[24];
  snprintf(device, sizeof(device), "ferment-%012llx",
           static_cast<unsigned long long>(mac & 0xffffffffffffULL));
  deviceId = device;
  bootId = randomHex(8);
  topicRoot = "ferment/" + deviceId + "/";
  csrfToken = randomHex(16);
  powerCycleToken = randomHex(16);
  loadNetwork();
  if (!networkReady) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.setHostname(deviceId.c_str());
  startAccessPoint();
  if (!ssid.isEmpty()) WiFi.begin(ssid.c_str(), wifiPassword.c_str());
  web.on("/", HTTP_GET, root);
  web.on("/status", HTTP_GET, status);
  web.on("/save", HTTP_POST, save);
  web.on("/display", HTTP_POST, updateDisplays);
  web.on("/restart-ferminator", HTTP_POST, restartFerminator);
  web.begin();
  if (!mqtt.setBufferSize(4096)) {
    Serial.println("[MQTT] Buffer allocation failed");
    return;
  }
  mqttReady = true;
  mqtt.setClient(mqttTls ? static_cast<Client&>(secureClient) : static_cast<Client&>(plainClient));
  mqtt.setServer(mqttHost.c_str(), mqttPort);
  mqtt.setCallback(mqttMessage);
  mqtt.setKeepAlive(20);
  mqtt.setSocketTimeout(2);
  secureClient.setHandshakeTimeout(5);
  configTime(0, 0, timeServer.c_str());
}

void networkLoop() {
  if (!networkReady) return;
  const uint32_t now = millis();
  if (apActive) dns.processNextRequest();
  web.handleClient();
  if (WiFi.status() != WL_CONNECTED) {
    stationWasConnected = false;
    startAccessPoint();
    if (!ssid.isEmpty() && now - lastWifiAttempt >= 15000) {
      WiFi.reconnect();
      lastWifiAttempt = now;
    }
    if (!stationWasConnected) {
      stationWasConnected = true;
      Serial.printf("[WiFi] Connected; address %s\n", WiFi.localIP().toString().c_str());
      MDNS.end();
      if (!MDNS.begin(deviceId.c_str())) Serial.println("[WiFi] mDNS start failed");
    }
    if (mqtt.connected()) mqtt.disconnect();
    return;
  }
  if (apActive) {
    dns.stop();
    WiFi.softAPdisconnect(true);
    apActive = false;
  }
  if (!mqttReady) return;
  if (!mqtt.connected()) {
    if (now - lastMqttAttempt >= 5000) {
      lastMqttAttempt = now;
      connectMqtt();
    }
    return;
  }
  mqtt.loop();
  Result result{};
  while (xQueueReceive(results, &result, 0) == pdTRUE) {
    if (result.kind == CommandKind::Button) publishButtonResult(result.id, result.status);
    else if (result.kind == CommandKind::Valve || result.kind == CommandKind::RestartPower ||
             result.kind == CommandKind::DisplaySettings)
      publishActionResult(result.kind, result.channel, result.id, result.status);
    else publishReported(result.channel, result.revision, result.status, !strcmp(result.status, "applied"));
  }
  if (now - lastTelemetry >= 5000) {
    publishTelemetry();
    lastTelemetry = now;
  }
  publishFrame();
}
}
