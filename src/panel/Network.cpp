#include "panel/PanelState.h"
#include "panel/ProtocolRules.h"
#include "build_info.h"
#include "config.h"
#include "device/FermenterControl.h"
#include "device/OledMirror.h"
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_sntp.h>
#include <esp_system.h>
#include <mbedtls/base64.h>
#include <atomic>
#include <math.h>
#include <stdlib.h>
#include <time.h>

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
String setupApPassword;
String csrfToken;
String ssid;
String wifiPassword;
String mqttHost;
String mqttUser;
String mqttPassword;
String caCertificate;
String timeServer;
uint16_t mqttPort = 1883;
bool mqttTls = false;
uint8_t wifiTxPowerDbm = 11;
bool apActive = false;
bool networkReady = false;
bool mqttReady = false;
bool stationWasConnected = false;
std::atomic<bool> timeSynchronized{false};
uint32_t timeSyncStartedAt = 0;
constexpr uint32_t TIME_SYNC_TIMEOUT_MS = 30000;
uint32_t lastMqttAttempt = 0;
uint32_t lastWifiAttempt = 0;
uint32_t lastTelemetry = 0;
uint32_t telemetryIntervalMs = Panel::DEFAULT_TELEMETRY_INTERVAL_MS;
uint8_t lastManualTelemetryMask = 0;
uint32_t lastFrameSequence = 0;
bool framePublished = false;
uint32_t lastButtonSequence = 0;
uint32_t lastActionSequence = 0;
uint32_t lastDisplaySequence[2] = {0, 0};
uint32_t mqttConnectedAt = 0;
bool firmwareUpdateStarted = false;
bool firmwareUpdateFinished = false;
bool firmwareUpdateHasError = false;
String firmwareUpdateErrorMessage;

struct FaultReport {
  bool controlFresh;
  bool outputFault;
  bool pcfFault;
  bool adsFault;
  bool displayI2cChecked;
  bool displayI2cFault;
  Panel::ControlStartupStatus startup;
  int32_t startupError;
};
FaultReport lastFaultReport{};
bool faultReportPublished = false;
bool faultPublishFailed = false;
uint32_t lastFaultAttempt = 0;

bool stationConnected() {
  return WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0);
}

void timeSyncCallback(struct timeval*) {
  timeSynchronized.store(true);
}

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

void publishFaultsIfChanged() {
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  const uint32_t now = millis();
  const FaultReport report{
      snapshot.updatedAt && now - snapshot.updatedAt <= 3000,
      snapshot.outputFault, snapshot.pcfFault, snapshot.adsFault,
      snapshot.displayI2cChecked, snapshot.displayI2cFault,
      snapshot.controlStartup, snapshot.controlStartupError};
  if (faultReportPublished &&
      report.controlFresh == lastFaultReport.controlFresh &&
      report.outputFault == lastFaultReport.outputFault &&
      report.pcfFault == lastFaultReport.pcfFault &&
      report.adsFault == lastFaultReport.adsFault &&
      report.displayI2cChecked == lastFaultReport.displayI2cChecked &&
      report.displayI2cFault == lastFaultReport.displayI2cFault &&
      report.startup == lastFaultReport.startup &&
      report.startupError == lastFaultReport.startupError) return;
  if (faultPublishFailed && now - lastFaultAttempt < 1000) return;
  lastFaultAttempt = now;
  StaticJsonDocument<768> doc;
  doc["v"] = 1;
  doc["bootId"] = bootId;
  doc["connectionId"] = connectionId;
  doc["uptimeMs"] = now;
  doc["controlFresh"] = report.controlFresh;
  doc["controlStartup"] = Panel::controlStartupStatusName(report.startup);
  doc["controlStartupError"] = report.startupError;
  if (report.controlFresh) {
    doc["outputFault"] = report.outputFault;
    doc["pcfFault"] = report.pcfFault;
    doc["adsFault"] = report.adsFault;
  } else {
    doc["outputFault"] = nullptr;
    doc["pcfFault"] = nullptr;
    doc["adsFault"] = nullptr;
  }
  if (report.controlFresh && report.displayI2cChecked)
    doc["displayI2cFault"] = report.displayI2cFault;
  else doc["displayI2cFault"] = nullptr;
  if (publishJson(topic("faults"), doc, true)) {
    lastFaultReport = report;
    faultReportPublished = true;
    faultPublishFailed = false;
  } else {
    faultPublishFailed = true;
  }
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
  const char* suffix = kind == Panel::CommandKind::RestartPanel ? "device/restart/result"
                       : kind == Panel::CommandKind::RestartPower ? "f1/power/result"
                       : kind == Panel::CommandKind::DisplaySettings
                           ? (channel ? "f1/display/result" : "f2/display/result")
                           : channel ? "f2/valve/result" : "f1/valve/result";
  publishJson(topic(suffix), doc);
}

uint8_t manualTelemetryMask(const Panel::Snapshot& snapshot, uint32_t now) {
  if (!snapshot.updatedAt || now - snapshot.updatedAt > 3000 || snapshot.outputFault)
    return 0;
  uint8_t mask = 0;
  for (uint8_t i = 0; i < 2; ++i) {
    const auto& channel = snapshot.channel[i];
    if (FermenterControl::manualValveActive(channel.manualValveOpen, now,
                                            channel.manualValveStartedAt))
      mask |= 1u << i;
  }
  return mask;
}

void publishTelemetry(const Panel::Snapshot& snapshot) {
  OledMirror::Status mirror;
  OledMirror::getStatus(mirror);
  const uint32_t now = millis();
  const bool controlFresh = snapshot.updatedAt && now - snapshot.updatedAt <= 3000;
  for (uint8_t i = 0; i < 2; ++i) {
    const Panel::Channel& c = snapshot.channel[i];
    StaticJsonDocument<1536> doc;
    doc["v"] = 1;
    doc["bootId"] = bootId;
    doc["connectionId"] = connectionId;
    doc["uptimeMs"] = now;
    doc["controlFresh"] = controlFresh;
    doc["chipTemperatureValid"] = controlFresh && snapshot.chipTemperatureValid;
    if (controlFresh && snapshot.chipTemperatureValid)
      doc["chipTemperatureC"] = snapshot.chipTemperatureC;
    else doc["chipTemperatureC"] = nullptr;
    if (snapshot.chipTemperatureAt) doc["chipTemperatureAgeMs"] = now - snapshot.chipTemperatureAt;
    else doc["chipTemperatureAgeMs"] = nullptr;
    doc["cabinetTemperatureValid"] = controlFresh && snapshot.cabinetTemperatureValid;
    if (controlFresh && snapshot.cabinetTemperatureValid)
      doc["cabinetTemperatureC"] = snapshot.cabinetTemperatureC;
    else doc["cabinetTemperatureC"] = nullptr;
    if (snapshot.cabinetTemperatureAt)
      doc["cabinetTemperatureAgeMs"] = now - snapshot.cabinetTemperatureAt;
    else doc["cabinetTemperatureAgeMs"] = nullptr;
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
    if (controlFresh) doc["valveActivationsPerHour"] = c.valveActivationsPerHour;
    else doc["valveActivationsPerHour"] = nullptr;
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
    doc["pcfFault"] = snapshot.pcfFault;
    doc["adsFault"] = snapshot.adsFault;
    if (controlFresh && snapshot.displayI2cChecked)
      doc["displayI2cFault"] = snapshot.displayI2cFault;
    else doc["displayI2cFault"] = nullptr;
    doc["calibrationValid"] = c.calibrationValid;
    doc["enabled"] = c.settings.enabled;
    doc["revision"] = c.settings.revision;
    const uint8_t displayIndex = i ? 0 : 1;
    doc["displayBrightness"] = snapshot.displayBrightness[displayIndex];
    doc["displayEnabled"] = snapshot.displayEnabled[displayIndex];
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
  else if (topic("device/restart") == name)
    handleAction(Panel::CommandKind::RestartPanel, 0, obj);
  else if (topic("f1/display") == name) handleDisplay(1, obj);
  else if (topic("f2/display") == name) handleDisplay(0, obj);
}

bool validWifiTxPower(uint8_t powerDbm) {
  return powerDbm == 11 || powerDbm == 13 || powerDbm == 15;
}

wifi_power_t configuredWifiTxPower() {
  if (wifiTxPowerDbm == 15) return WIFI_POWER_15dBm;
  if (wifiTxPowerDbm == 13) return WIFI_POWER_13dBm;
  return WIFI_POWER_11dBm;
}

void startAccessPoint() {
  if (apActive) return;
  WiFi.mode(WIFI_AP_STA);
  const String name = String("Ferment-") + deviceId.substring(deviceId.length() - 6);
  if (!WiFi.softAP(name.c_str(), setupApPassword.c_str())) {
    Serial.println("[WiFi] Setup access point failed");
    return;
  }
  if (!WiFi.setTxPower(configuredWifiTxPower()))
    Serial.printf("[WiFi] Failed to set transmit power to %u dBm\n", wifiTxPowerDbm);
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
  setupApPassword = p.getString("admin", "");
  if (setupApPassword.length() < 12) {
    setupApPassword = randomHex(8);
    if (p.putString("admin", setupApPassword) == 0) {
      setupApPassword = "";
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
  const uint8_t storedWifiTxPower = p.getUChar("wifiPower", 11);
  if (validWifiTxPower(storedWifiTxPower)) wifiTxPowerDbm = storedWifiTxPower;
  else Serial.println("[NVS] Invalid Wi-Fi transmit power; using 11 dBm");
  const uint32_t storedTelemetryInterval =
      p.getUInt("telemetryMs", Panel::DEFAULT_TELEMETRY_INTERVAL_MS);
  if (Panel::validTelemetryInterval(storedTelemetryInterval))
    telemetryIntervalMs = storedTelemetryInterval;
  else Serial.println("[NVS] Invalid telemetry interval; using 5000 ms");
  p.end();
  if (!configured && ssid.isEmpty()) {
    Preferences old;
    if (old.begin("wifi", true)) {
      ssid = old.getString("ssid", "");
      wifiPassword = old.getString("pass", "");
      old.end();
    }
  }
  Serial.printf("[SETUP] Access point password: %s\n", setupApPassword.c_str());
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

uint16_t getAdsDataRateSps() {
  Preferences prefs;
  if (!prefs.begin("panelctrl", true)) {
    Serial.println("[NVS] Cannot read ADS1115 sample rate");
    return Panel::DEFAULT_ADS_RATE_SPS;
  }
  const uint16_t rate = prefs.getUShort("adsRate", Panel::DEFAULT_ADS_RATE_SPS);
  prefs.end();
  if (!Panel::validAdsRate(rate)) {
    Serial.println("[NVS] Invalid ADS1115 sample rate; using default");
    return Panel::DEFAULT_ADS_RATE_SPS;
  }
  return rate;
}

String input(const char* name, const String& value, const char* type = "text") {
  return String("<input name='") + name + "' type='" + type + "' value='" + htmlEscape(value) + "'>";
}

String wifiTxPowerSelect() {
  String select = "<select name='wifiPower'>";
  const uint8_t levels[] = {11, 13, 15};
  for (const uint8_t level : levels) {
    select += String("<option value='") + level + "'" +
        (wifiTxPowerDbm == level ? " selected" : "") + ">" + level + " dBm</option>";
  }
  select += "</select>";
  return select;
}

String adsDataRateSelect(uint16_t currentRate) {
  String select = "<select name='adsRate'>";
  const uint16_t rates[] = {16, 32, 64, 128, 250, 475, 860};
  for (const uint16_t rate : rates) {
    select += String("<option value='") + rate + "'" +
        (currentRate == rate ? " selected" : "") + ">" + rate + " SPS</option>";
  }
  select += "</select>";
  return select;
}

String pressureScaleSelect(const char* name, float currentScale) {
  String select = String("<select name='") + name + "'>";
  if (currentScale != 30.0f && currentScale != 100.0f) {
    select += "<option value='current' selected>Current (" +
        String(currentScale, 1) + " PSI)</option>";
  }
  for (const uint8_t scale : {30, 100}) {
    select += String("<option value='") + scale + "'" +
        (currentScale == scale ? " selected" : "") + ">0-" + scale + " PSI</option>";
  }
  select += "</select>";
  return select;
}

void root() {
  const Panel::Calibration calibration[2] = {getCalibration(0), getCalibration(1)};
  const uint16_t adsRate = getAdsDataRateSps();
  String page = "<!doctype html><meta name='viewport' content='width=device-width'>"
                "<title>Ferment panel</title><h1>Ferment panel</h1><p>Device: ";
  page += htmlEscape(deviceId);
  page += "</p><p>Firmware: ";
  page += htmlEscape(buildinfo::kFirmwareVersion);
  page += "</p><p><a href='/status'>Status JSON</a></p>"
          "<h2>Wi-Fi and MQTT connection</h2><form method='post' action='/save'>";
  page += input("csrf", csrfToken, "hidden");
  page += "<h2>Wi-Fi</h2>SSID " + input("ssid", ssid);
  page += "<br>Password (empty = unchanged) " + input("wifiPass", "", "password");
  page += "<br>Wi-Fi transmit power " + wifiTxPowerSelect();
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
  page += "<p><button>Save connection settings</button></p></form>"
          "<h2>MQTT telemetry</h2><form method='post' action='/telemetry-interval'>";
  page += input("csrf", csrfToken, "hidden");
  page += "<p>Interval (1000-10000 ms): <input type='number' name='intervalMs' "
          "min='1000' max='10000' step='1' required value='" +
          String(telemetryIntervalMs) +
          "'></p><p>Manual valve opening temporarily uses 900 ms.</p>"
          "<p><button>Save telemetry interval</button></p></form>"
          "<h2>Pressure sensor scales</h2><form method='post' action='/calibration'>";
  page += input("csrf", csrfToken, "hidden");
  page += "<p>F1 / Ferminator: " + pressureScaleSelect("f1Scale", calibration[0].maxPsi) +
          "<br>F2 / FermZilla: " + pressureScaleSelect("f2Scale", calibration[1].maxPsi) +
          "</p><p><button>Save sensor scales</button></p></form>"
          "<h2>ADS1115 conversion rate</h2><form method='post' action='/ads-rate'>";
  page += input("csrf", csrfToken, "hidden");
  page += "<p>Sample rate: " + adsDataRateSelect(adsRate) +
          "</p><p><button>Save ADS1115 rate</button></p></form>"
          "<h2>Live values</h2>"
          "<p>Wi-Fi: <span id='wifi-state'>Loading</span>; MQTT: <span id='mqtt-state'>Loading</span>; "
          "control: <span id='control-state'>Loading</span></p>"
          "<p>Device time (UTC): <span id='time-state' role='status'>Loading</span></p>"
          "<p>Outputs: <span id='output-state'>Loading</span>; ADS1115: <span id='ads-state'>Loading</span>; "
          "Ferminator OLED capture: <span id='oled-state'>Loading</span></p>"
          "<table><thead><tr><th>Value</th><th>F1 / Ferminator</th><th>F2 / FermZilla</th></tr></thead><tbody>"
          "<tr><th>Control enabled</th><td id='f1-enabled'></td><td id='f2-enabled'></td></tr>"
          "<tr><th>Pressure</th><td id='f1-pressure'></td><td id='f2-pressure'></td></tr>"
          "<tr><th>Maximum / hysteresis</th><td id='f1-pressure-target'></td><td id='f2-pressure-target'></td></tr>"
          "<tr><th>Pressure voltage</th><td id='f1-pressure-voltage'></td><td id='f2-pressure-voltage'></td></tr>"
          "<tr><th>Pressure sensor</th><td id='f1-pressure-valid'></td><td id='f2-pressure-valid'></td></tr>"
          "<tr><th>Temperature</th><td id='f1-temperature'></td><td id='f2-temperature'></td></tr>"
          "<tr><th>Temperature sensor</th><td id='f1-temperature-valid'></td><td id='f2-temperature-valid'></td></tr>"
          "<tr><th>Raw temperature</th><td id='f1-raw-temperature'></td><td id='f2-raw-temperature'></td></tr>"
          "<tr><th>Temperature target / hysteresis</th><td>--</td><td id='f2-temperature-target'></td></tr>"
          "<tr><th>Valve / mode</th><td id='f1-valve'></td><td id='f2-valve'></td></tr>"
          "<tr><th>Valve activity / hour</th><td id='f1-valve-activity'></td><td id='f2-valve-activity'></td></tr>"
          "<tr><th>Heater</th><td>--</td><td id='f2-heater'></td></tr>"
          "<tr><th>Calibration</th><td id='f1-calibration'></td><td id='f2-calibration'></td></tr>"
          "<tr><th>Zero calibration</th><td><button type='button' id='f1-calibrate'>Calibrate</button></td>"
          "<td><button type='button' id='f2-calibrate'>Calibrate</button></td></tr>"
          "</tbody></table>"
          "<dialog id='zero-calibration-dialog'>"
          "<p>Точно принять <input id='zero-calibration-voltage' type='number' min='0.3' max='1.0' "
          "step='0.001' required> V за 0?</p>"
          "<p id='zero-calibration-status' role='status'></p>"
          "<button type='button' id='zero-calibration-no'>Нет</button> "
          "<button type='button' id='zero-calibration-yes'>Да</button></dialog>"
          "<p>F2 heater interval: <span id='heater-interval'></span>; Ferminator power: "
          "<span id='ferminator-power'></span>; power cycle: <span id='power-cycle'></span></p>"
          "<p>Displays: I2C/F2 <span id='display1'></span>; SPI/F1 <span id='display2'></span>; "
          "device uptime: <span id='uptime'></span></p>"
          "<h2>Device restart</h2>"
          "<button type='button' id='device-restart-open'>Restart controller</button>"
          "<dialog id='device-restart-dialog'><p>Restart the ESP32 controller? Output control will pause briefly.</p>"
          "<p id='device-restart-dialog-status' role='status'></p>"
          "<form id='device-restart-form' method='post' action='/restart-device'>" +
          input("csrf", csrfToken, "hidden") +
          "<button type='submit'>Confirm restart</button> "
          "<button type='button' id='device-restart-cancel'>Cancel</button></form></dialog>"
          "<p id='device-restart-status' role='status'></p>"
          "<h2>Firmware update</h2>"
          "<form id='firmware-update-form' method='post' enctype='multipart/form-data' action='/update?csrf=" +
          csrfToken + "'>" + input("csrf", csrfToken, "hidden") +
          "<input type='file' name='firmware' accept='.bin,application/octet-stream' required> "
          "<button type='submit'>Upload firmware and restart</button></form>"
          "<p id='firmware-update-status' role='status'></p>";
  page += R"html(
<script>
const setText = (id, value) => { document.getElementById(id).textContent = value; };
const fmt = (value, digits, unit) =>
  Number.isFinite(value) ? value.toFixed(digits) + (unit ? ' ' + unit : '') : '--';
const yesNo = value => value === true ? 'Yes' : value === false ? 'No' : '--';
const zeroCalibrationDialog = document.getElementById('zero-calibration-dialog');
const zeroCalibrationVoltage = document.getElementById('zero-calibration-voltage');
const zeroCalibrationStatus = document.getElementById('zero-calibration-status');
const zeroCalibrationYes = document.getElementById('zero-calibration-yes');
const zeroCalibrationNo = document.getElementById('zero-calibration-no');
let zeroCalibrationChannel = '';
function renderChannel(name, channel) {
  setText(name + '-enabled', yesNo(channel.enabled));
  setText(name + '-pressure', fmt(channel.measuredPressureBar, 3, 'bar'));
  setText(name + '-pressure-target',
    fmt(channel.pressureBar, 3, 'bar') + ' / ' + fmt(channel.pressureHysteresisBar, 3, 'bar'));
  setText(name + '-pressure-voltage', fmt(channel.pressureVoltage, 3, 'V'));
  setText(name + '-pressure-valid',
    yesNo(channel.pressureValid) + ' / ' +
    (Number.isFinite(channel.pressureAgeMs) ? channel.pressureAgeMs + ' ms' : '--'));
  setText(name + '-temperature', fmt(channel.measuredTemperatureC, 1, 'C'));
  setText(name + '-temperature-valid',
    yesNo(channel.temperatureValid) + ' / ' +
    (Number.isFinite(channel.temperatureAgeMs) ? channel.temperatureAgeMs + ' ms' : '--'));
  setText(name + '-raw-temperature', fmt(channel.rawTemperatureC, 1, 'C'));
  setText(name + '-valve', yesNo(channel.valveOpen) + ' / ' + (channel.valveMode || '--'));
  setText(name + '-valve-activity',
    Number.isFinite(channel.valveActivationsPerHour)
      ? String(Math.max(0, Math.floor(channel.valveActivationsPerHour))) : '--');
  setText(name + '-calibration',
    yesNo(channel.calibrationValid) + '; ' +
    fmt(channel.pressureOffsetVoltage, 3, 'V') + ', ' +
    fmt(channel.pressureMaxPsi, 1, 'PSI') + ', ' +
    fmt(channel.temperatureOffsetC, 1, 'C offset'));
  const calibrateButton = document.getElementById(name + '-calibrate');
  calibrateButton.disabled = channel.pressureValid !== true ||
    !Number.isFinite(channel.pressureVoltage);
  calibrateButton.onclick = () => {
    zeroCalibrationChannel = name;
    zeroCalibrationVoltage.value = channel.pressureVoltage.toFixed(3);
    zeroCalibrationStatus.textContent = '';
    zeroCalibrationYes.disabled = false;
    zeroCalibrationNo.disabled = false;
    zeroCalibrationDialog.showModal();
  };
}
async function refreshStatus() {
  try {
    const response = await fetch('/status', { cache: 'no-store' });
    if (!response.ok) throw new Error('HTTP ' + response.status);
    const state = await response.json();
    renderChannel('f1', state.f1);
    renderChannel('f2', state.f2);
    setText('f2-temperature-target',
      fmt(state.f2.temperatureC, 1, 'C') + ' / ' +
      fmt(state.f2.temperatureHysteresisC, 1, 'C'));
    setText('f2-heater', yesNo(state.f2.heaterOn));
    setText('heater-interval',
      Number.isFinite(state.f2.heaterIntervalMs) ? state.f2.heaterIntervalMs + ' ms' : '--');
    setText('wifi-state', state.wifiConnected ? 'Connected: ' + state.wifiIp : 'Disconnected');
    setText('mqtt-state', yesNo(state.mqttConnected));
    const timeMessages = {
      waiting_wifi: 'Waiting for Wi-Fi',
      syncing: 'Waiting for NTP synchronization',
      error: 'NTP synchronization failed or timed out; retrying',
      clock_error: 'Device clock unavailable'
    };
    setText('time-state', state.timeStatus === 'synced'
      ? state.timeUtc + ' (synchronized since boot)'
      : (timeMessages[state.timeStatus] || 'Time unavailable'));
    setText('control-state', yesNo(state.controlFresh) + ', ' + state.controlStartup +
      (state.controlStartupError ? ' (code ' + state.controlStartupError + ')' : ''));
    setText('output-state',
      state.outputFault === true ? 'FAULT' : state.outputFault === false ? 'OK' : '--');
    setText('ads-state',
      state.adsFault === true ? 'FAULT' : state.adsFault === false ? 'OK' : '--');
    setText('oled-state', yesNo(state.oledReady) + ', errors ' + state.oledCaptureErrors +
      ', recovering ' + yesNo(state.oledRecovering) +
      ', age ' + (Number.isFinite(state.oledAgeMs) ? state.oledAgeMs + ' ms' : '--'));
    setText('ferminator-power', yesNo(state.ferminatorPowerOn));
    setText('power-cycle', state.powerCycleStatus || '--');
    setText('display1', yesNo(state.display1Enabled) + ', ' + state.display1Brightness);
    setText('display2', yesNo(state.display2Enabled) + ', ' + state.display2Brightness);
    setText('uptime', Number.isFinite(state.uptimeMs) ? Math.floor(state.uptimeMs / 1000) + ' s' : '--');
  } catch (error) {
    renderChannel('f1', {});
    renderChannel('f2', {});
    setText('f2-temperature-target', '--');
    setText('f2-heater', '--');
    setText('heater-interval', '--');
    setText('wifi-state', '--');
    setText('mqtt-state', '--');
    setText('time-state', 'Status unavailable');
    setText('control-state', 'Status unavailable');
    setText('output-state', '--');
    setText('ads-state', '--');
    setText('oled-state', '--');
    setText('ferminator-power', '--');
    setText('power-cycle', '--');
    setText('display1', '--');
    setText('display2', '--');
    setText('uptime', '--');
  }
}
refreshStatus();
setInterval(refreshStatus, 2000);
zeroCalibrationNo.addEventListener('click', () => zeroCalibrationDialog.close());
zeroCalibrationYes.addEventListener('click', async () => {
  if (!zeroCalibrationVoltage.reportValidity()) return;
  zeroCalibrationYes.disabled = true;
  zeroCalibrationNo.disabled = true;
  zeroCalibrationStatus.textContent = 'Saving calibration...';
  const csrf = document.querySelector('form[action="/calibration"] input[name="csrf"]').value;
  try {
    const response = await fetch('/calibrate-zero', {
      method: 'POST',
      headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
      body: new URLSearchParams({
        csrf, channel: zeroCalibrationChannel, offsetVoltage: zeroCalibrationVoltage.value
      }),
      cache: 'no-store'
    });
    const message = await response.text();
    if (!response.ok) throw new Error(message || 'Calibration failed');
    zeroCalibrationStatus.textContent = message;
  } catch (error) {
    zeroCalibrationStatus.textContent = error.message || 'Calibration failed';
    zeroCalibrationYes.disabled = false;
    zeroCalibrationNo.disabled = false;
  }
});
const deviceRestartDialog = document.getElementById('device-restart-dialog');
const deviceRestartDialogStatus = document.getElementById('device-restart-dialog-status');
const deviceRestartForm = document.getElementById('device-restart-form');
const deviceRestartOpen = document.getElementById('device-restart-open');
const deviceRestartCancel = document.getElementById('device-restart-cancel');
const deviceRestartStatus = document.getElementById('device-restart-status');
deviceRestartOpen.addEventListener('click', () => {
  deviceRestartDialogStatus.textContent = '';
  deviceRestartDialog.showModal();
});
deviceRestartCancel.addEventListener('click', () => deviceRestartDialog.close());
deviceRestartForm.addEventListener('submit', async event => {
  event.preventDefault();
  const submit = deviceRestartForm.querySelector('button[type="submit"]');
  submit.disabled = true;
  deviceRestartDialogStatus.textContent = 'Scheduling restart...';
  try {
    const response = await fetch(deviceRestartForm.action, {
      method: 'POST',
      headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
      body: new URLSearchParams({
        csrf: deviceRestartForm.querySelector('input[name="csrf"]').value
      }),
      cache: 'no-store'
    });
    const message = await response.text();
    if (!response.ok) throw new Error(message || 'Restart request failed.');
    deviceRestartStatus.textContent = message;
    deviceRestartOpen.disabled = true;
    deviceRestartDialog.close();
  } catch (error) {
    deviceRestartDialogStatus.textContent = error.message || 'Restart request failed.';
    submit.disabled = false;
  }
});
const firmwareForm = document.getElementById('firmware-update-form');
firmwareForm.addEventListener('submit', async event => {
  event.preventDefault();
  const status = document.getElementById('firmware-update-status');
  status.textContent = 'Uploading firmware...';
  try {
    const response = await fetch(firmwareForm.action, {
      method: 'POST', body: new FormData(firmwareForm), cache: 'no-store'
    });
    const result = await response.json();
    status.textContent = result.message || (response.ok ? 'Update uploaded; restarting.' : 'Update failed.');
  } catch (error) {
    status.textContent = 'Connection lost during update; the device may be restarting.';
  }
});
</script>)html";
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/html; charset=utf-8", page);
}

bool putString(Preferences& p, const char* key, const String& value) {
  if (value.isEmpty()) return !p.isKey(key) || p.remove(key);
  return p.putString(key, value) == value.length();
}

bool selectedPressureScale(const String& value, float currentScale, float& scale) {
  if (value == "30") scale = 30.0f;
  else if (value == "100") scale = 100.0f;
  else if (value == "current") scale = currentScale;
  else return false;
  return true;
}

bool selectedAdsDataRate(const String& value, uint16_t& rate) {
  if (value == "16") rate = 16;
  else if (value == "32") rate = 32;
  else if (value == "64") rate = 64;
  else if (value == "128") rate = 128;
  else if (value == "250") rate = 250;
  else if (value == "475") rate = 475;
  else if (value == "860") rate = 860;
  else return false;
  return true;
}

void saveTelemetryInterval() {
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }
  const String value = web.arg("intervalMs");
  if (value.isEmpty() || value.length() > 5) {
    web.send(400, "text/plain", "Invalid telemetry interval");
    return;
  }
  for (size_t i = 0; i < value.length(); ++i) {
    if (value[i] < '0' || value[i] > '9') {
      web.send(400, "text/plain", "Invalid telemetry interval");
      return;
    }
  }
  const uint32_t intervalMs = strtoul(value.c_str(), nullptr, 10);
  if (!Panel::validTelemetryInterval(intervalMs)) {
    web.send(400, "text/plain", "Invalid telemetry interval");
    return;
  }
  if (intervalMs == telemetryIntervalMs) {
    web.send(200, "text/plain", "Telemetry interval unchanged");
    return;
  }
  Preferences prefs;
  if (!prefs.begin("panelnet", false)) {
    web.send(500, "text/plain", "Cannot open network settings storage");
    return;
  }
  const bool saved = prefs.putUInt("telemetryMs", intervalMs) == sizeof(intervalMs);
  prefs.end();
  if (!saved) {
    web.send(500, "text/plain", "Telemetry interval save failed");
    return;
  }
  telemetryIntervalMs = intervalMs;
  web.send(200, "text/plain", "Telemetry interval saved and applied");
}

void restartDevice() {
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }
  Panel::Command command{};
  command.kind = Panel::CommandKind::RestartPanel;
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain", "Restart could not be scheduled");
    return;
  }
  web.send(202, "text/plain", "Controller restart scheduled; connection will be lost");
}

void saveAdsRate() {
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }

  uint16_t rate = 0;
  if (!selectedAdsDataRate(web.arg("adsRate"), rate) || !Panel::validAdsRate(rate)) {
    web.send(400, "text/plain", "Invalid ADS1115 sample rate");
    return;
  }
  if (rate == getAdsDataRateSps()) {
    web.send(200, "text/plain", "ADS1115 sample rate unchanged");
    return;
  }

  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  if (!snapshot.updatedAt || millis() - snapshot.updatedAt > 3000) {
    web.send(503, "text/plain", "Control is unavailable; ADS1115 rate was not saved");
    return;
  }

  Preferences prefs;
  if (!prefs.begin("panelctrl", false)) {
    web.send(500, "text/plain", "Cannot open sensor settings storage");
    return;
  }
  const bool saved = prefs.putUShort("adsRate", rate) == sizeof(rate);
  prefs.end();
  if (!saved) {
    web.send(500, "text/plain", "ADS1115 sample rate save failed");
    return;
  }

  Panel::Command command{};
  command.kind = Panel::CommandKind::RestartPanel;
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain",
             "ADS1115 rate saved, but restart could not be scheduled; restart the panel manually");
    return;
  }
  web.send(200, "text/plain", "ADS1115 rate saved; restarting to apply");
}

void saveCalibration() {
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }

  Panel::Calibration calibration[2] = {getCalibration(0), getCalibration(1)};
  float scales[2];
  if (!selectedPressureScale(web.arg("f1Scale"), calibration[0].maxPsi, scales[0]) ||
      !selectedPressureScale(web.arg("f2Scale"), calibration[1].maxPsi, scales[1])) {
    web.send(400, "text/plain", "Invalid pressure sensor scale");
    return;
  }
  const bool changed[2] = {
      scales[0] != calibration[0].maxPsi, scales[1] != calibration[1].maxPsi};
  if (!changed[0] && !changed[1]) {
    web.send(200, "text/plain", "Sensor scales unchanged");
    return;
  }

  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  if (!snapshot.updatedAt || millis() - snapshot.updatedAt > 3000) {
    web.send(503, "text/plain", "Control is unavailable; sensor scales were not saved");
    return;
  }

  Preferences prefs;
  if (!prefs.begin("panelctrl", false)) {
    web.send(500, "text/plain", "Cannot open sensor settings storage");
    return;
  }
  for (uint8_t i = 0; i < 2; ++i) calibration[i].maxPsi = scales[i];
  const bool saved1 = !changed[0] ||
      prefs.putBytes("cal1", &calibration[0], sizeof(calibration[0])) == sizeof(calibration[0]);
  const bool saved2 = !changed[1] ||
      prefs.putBytes("cal2", &calibration[1], sizeof(calibration[1])) == sizeof(calibration[1]);
  prefs.end();
  if (!saved1 || !saved2) {
    Serial.println("[NVS] Failed to save pressure sensor scale; some values may have changed");
    web.send(500, "text/plain",
             "Sensor scale save failed; some values may have changed. Check settings before retrying");
    return;
  }

  Panel::Command command{};
  command.kind = Panel::CommandKind::RestartPanel;
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain",
             "Sensor scales saved, but restart could not be scheduled; restart the panel manually");
    return;
  }
  web.send(200, "text/plain", "Sensor scales saved; restarting to apply");
}

void calibrateZero() {
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }

  const String channelName = web.arg("channel");
  const uint8_t channel = channelName == "f1" ? 0 : channelName == "f2" ? 1 : 2;
  if (channel >= 2) {
    web.send(400, "text/plain", "Invalid fermenter");
    return;
  }
  const String offsetText = web.arg("offsetVoltage");
  char* end = nullptr;
  const float offsetVoltage = strtof(offsetText.c_str(), &end);
  Panel::Calibration calibration = getCalibration(channel);
  calibration.offsetVoltage = offsetVoltage;
  if (offsetText.isEmpty() || end == offsetText.c_str() || *end != '\0' ||
      !Panel::validCalibration(calibration)) {
    web.send(400, "text/plain", "Invalid zero offset; expected 0.3 to 1.0 V");
    return;
  }

  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  if (!snapshot.updatedAt || millis() - snapshot.updatedAt > 3000 ||
      !snapshot.channel[channel].pressureValid) {
    web.send(503, "text/plain", "Fresh pressure sensor reading required; calibration was not saved");
    return;
  }

  Preferences prefs;
  if (!prefs.begin("panelctrl", false)) {
    web.send(500, "text/plain", "Cannot open sensor settings storage");
    return;
  }
  const char* key = channel ? "cal2" : "cal1";
  const bool saved = prefs.putBytes(key, &calibration, sizeof(calibration)) == sizeof(calibration);
  prefs.end();
  if (!saved) {
    Serial.printf("[NVS] Failed to save %s pressure zero offset\n", channel ? "F2" : "F1");
    web.send(500, "text/plain", "Pressure zero calibration save failed");
    return;
  }

  Panel::Command command{};
  command.kind = Panel::CommandKind::SetCalibration;
  command.channel = channel;
  command.calibration = calibration;
  if (xQueueSend(Panel::commands, &command, 0) != pdTRUE) {
    web.send(503, "text/plain",
             "Zero offset saved, but live update could not be scheduled; restart the panel manually");
    return;
  }
  web.send(200, "text/plain", "Zero offset saved; live update queued");
}

void failFirmwareUpdate(const String& message) {
  firmwareUpdateHasError = true;
  firmwareUpdateErrorMessage = message;
  if (firmwareUpdateStarted) {
    Update.abort();
    firmwareUpdateStarted = false;
  }
}

void handleFirmwareUpdateUpload() {
  HTTPUpload& upload = web.upload();
  if (upload.status == UPLOAD_FILE_START) {
    firmwareUpdateStarted = false;
    firmwareUpdateFinished = false;
    firmwareUpdateHasError = false;
    firmwareUpdateErrorMessage = "";
    if (!csrfValid()) {
      failFirmwareUpdate("Invalid request token");
      return;
    }
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
      failFirmwareUpdate("Cannot start update; error " + String(Update.getError()));
      return;
    }
    firmwareUpdateStarted = true;
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (!firmwareUpdateStarted || firmwareUpdateHasError) return;
    const size_t written = Update.write(upload.buf, upload.currentSize);
    if (written != upload.currentSize) {
      failFirmwareUpdate("Firmware write failed; error " + String(Update.getError()));
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (!firmwareUpdateStarted || firmwareUpdateHasError) return;
    if (!Update.end(true)) {
      failFirmwareUpdate("Firmware validation failed; error " + String(Update.getError()));
      return;
    }
    firmwareUpdateStarted = false;
    firmwareUpdateFinished = true;
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    failFirmwareUpdate("Firmware upload aborted");
  }
}

void handleFirmwareUpdateResult() {
  if (!csrfValid()) {
    web.send(403, "text/plain", "Invalid request token");
    return;
  }
  if (firmwareUpdateHasError || !firmwareUpdateFinished) {
    StaticJsonDocument<256> doc;
    doc["success"] = false;
    doc["message"] = firmwareUpdateErrorMessage.isEmpty()
        ? "No complete firmware image uploaded" : firmwareUpdateErrorMessage;
    String body;
    serializeJson(doc, body);
    web.sendHeader("Cache-Control", "no-store");
    web.send(400, "application/json", body);
    return;
  }

  firmwareUpdateFinished = false;
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json",
           "{\"success\":true,\"message\":\"Firmware uploaded. Rebooting...\"}");
  delay(250);
  ESP.restart();
}

void save() {
  if (!csrfValid()) { web.send(403, "text/plain", "Invalid request token"); return; }
  String newSsid = web.arg("ssid"), host = web.arg("host"), user = web.arg("user");
  String newWifiPassword = web.arg("wifiPass");
  String newMqttPassword = web.arg("mqttPass");
  String ca = web.arg("ca"), ntp = web.arg("ntp"), port = web.arg("port");
  const String wifiPower = web.arg("wifiPower");
  uint8_t newWifiTxPowerDbm = 0;
  if (wifiPower == "11") newWifiTxPowerDbm = 11;
  else if (wifiPower == "13") newWifiTxPowerDbm = 13;
  else if (wifiPower == "15") newWifiTxPowerDbm = 15;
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
      validWifiTxPower(newWifiTxPowerDbm) &&
      !port.isEmpty() && end && *end == '\0' && portNumber >= 1 && portNumber <= 65535 &&
      (!tls || !ca.isEmpty());
  if (!valid) { web.send(400, "text/plain", "Invalid settings"); return; }
  Preferences p;
  if (!p.begin("panelnet", false)) { web.send(500, "text/plain", "NVS unavailable"); return; }
  bool saved = putString(p, "ssid", newSsid) &&
      putString(p, "wifiPass", newWifiPassword) &&
      putString(p, "mqttHost", host) && p.putUShort("mqttPort", portNumber) > 0 &&
      putString(p, "mqttUser", user) && putString(p, "mqttPass", newMqttPassword) &&
      p.putBool("mqttTls", tls) > 0 && putString(p, "mqttCa", ca) &&
      putString(p, "timeServer", ntp) && p.putUChar("wifiPower", newWifiTxPowerDbm) > 0 &&
      p.putBool("configured", true) > 0;
  p.end();
  if (!saved) { web.send(500, "text/plain", "Settings save failed; some values may have changed"); return; }
  wifiTxPowerDbm = newWifiTxPowerDbm;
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
  web.send(200, "text/plain", "Connection settings saved; restarting");
}

void status() {
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  Panel::Calibration calibration[2] = {getCalibration(0), getCalibration(1)};
  OledMirror::Status mirror;
  OledMirror::getStatus(mirror);
  const uint32_t now = millis();
  const bool wifiConnected = stationConnected();
  const bool controlFresh = snapshot.updatedAt && now - snapshot.updatedAt <= 3000;
  const bool currentFrame = controlFresh && snapshot.ferminatorPowerOn && mirror.ready &&
      (!snapshot.mirrorInvalidated ||
       static_cast<int32_t>(mirror.lastUpdateMs - snapshot.mirrorValidAfter) > 0);
  StaticJsonDocument<3328> doc;
  doc["deviceId"] = deviceId;
  doc["bootId"] = bootId;
  doc["uptimeMs"] = now;
  doc["wifiConnected"] = wifiConnected;
  if (wifiConnected) doc["wifiIp"] = WiFi.localIP().toString();
  else doc["wifiIp"] = nullptr;
  doc["mqttConnected"] = mqtt.connected();
  if (timeSynchronized.load()) {
    const time_t currentTime = time(nullptr);
    struct tm utc;
    char formattedTime[21];
    if (gmtime_r(&currentTime, &utc) &&
        strftime(formattedTime, sizeof(formattedTime), "%Y-%m-%dT%H:%M:%SZ", &utc)) {
      doc["timeStatus"] = "synced";
      doc["timeUtc"] = formattedTime;
    } else {
      doc["timeStatus"] = "clock_error";
      doc["timeUtc"] = nullptr;
    }
  } else {
    doc["timeStatus"] = !wifiConnected ? "waiting_wifi"
        : stationWasConnected && now - timeSyncStartedAt >= TIME_SYNC_TIMEOUT_MS
            ? "error" : "syncing";
    doc["timeUtc"] = nullptr;
  }
  doc["controlFresh"] = controlFresh;
  doc["controlStartup"] = controlStartupStatusName(snapshot.controlStartup);
  doc["controlStartupError"] = snapshot.controlStartupError;
  if (snapshot.updatedAt) doc["controlAgeMs"] = now - snapshot.updatedAt;
  else doc["controlAgeMs"] = nullptr;
  if (controlFresh && !snapshot.outputFault) doc["ferminatorPowerOn"] = snapshot.ferminatorPowerOn;
  else doc["ferminatorPowerOn"] = nullptr;
  doc["powerCycleStatus"] = powerCycleStatus(snapshot.powerCycle);
  doc["outputFault"] = snapshot.outputFault;
  doc["pcfFault"] = snapshot.pcfFault;
  doc["adsFault"] = snapshot.adsFault;
  if (controlFresh && snapshot.displayI2cChecked)
    doc["displayI2cFault"] = snapshot.displayI2cFault;
  else doc["displayI2cFault"] = nullptr;
  doc["oledReady"] = currentFrame;
  doc["oledRecovering"] = mirror.recovering ||
      (snapshot.mirrorInvalidated && !currentFrame);
  if (currentFrame) doc["oledAgeMs"] = now - mirror.lastUpdateMs;
  else doc["oledAgeMs"] = nullptr;
  doc["oledCaptureErrors"] = mirror.captureErrors;
  doc["display1Brightness"] = snapshot.displayBrightness[0];
  doc["display1Enabled"] = snapshot.displayEnabled[0];
  doc["display2Brightness"] = snapshot.displayBrightness[1];
  doc["display2Enabled"] = snapshot.displayEnabled[1];
  for (uint8_t i = 0; i < 2; ++i) {
    const Panel::Channel& channel = snapshot.channel[i];
    const bool pressureValid = controlFresh && channel.pressureValid;
    const bool temperatureValid = controlFresh && channel.temperatureValid;
    JsonObject c = doc.createNestedObject(i ? "f2" : "f1");
    addSettings(c, channel.settings, i);
    c["calibrationValid"] = channel.calibrationValid;
    c["pressureValid"] = pressureValid;
    if (pressureValid) c["measuredPressureBar"] = channel.pressureBar;
    else c["measuredPressureBar"] = nullptr;
    if (controlFresh) c["pressureVoltage"] = channel.pressureVoltage;
    else c["pressureVoltage"] = nullptr;
    if (channel.pressureAt) c["pressureAgeMs"] = now - channel.pressureAt;
    else c["pressureAgeMs"] = nullptr;
    c["temperatureValid"] = temperatureValid;
    if (temperatureValid) {
      c["measuredTemperatureC"] = channel.temperatureC;
      c["rawTemperatureC"] = channel.rawTemperatureC;
    } else {
      c["measuredTemperatureC"] = nullptr;
      c["rawTemperatureC"] = nullptr;
    }
    if (channel.temperatureAt) c["temperatureAgeMs"] = now - channel.temperatureAt;
    else c["temperatureAgeMs"] = nullptr;
    c["pressureOffsetVoltage"] = calibration[i].offsetVoltage;
    c["pressureMaxPsi"] = calibration[i].maxPsi;
    c["temperatureOffsetC"] = calibration[i].temperatureOffset;
    if (controlFresh) c["valveActivationsPerHour"] = channel.valveActivationsPerHour;
    else c["valveActivationsPerHour"] = nullptr;
    if (controlFresh) {
      c["valveOpen"] = channel.valveOpen;
      const uint32_t elapsed = now - channel.manualValveStartedAt;
      const bool manual = FermenterControl::manualValveActive(
          channel.manualValveOpen, now, channel.manualValveStartedAt);
      c["valveMode"] = manual ? "manual_open" : "auto";
      c["valveManualRemainingMs"] =
          manual ? FermenterControl::MANUAL_VALVE_OPEN_MS - elapsed : 0;
    } else {
      c["valveOpen"] = nullptr;
      c["valveMode"] = nullptr;
      c["valveManualRemainingMs"] = nullptr;
    }
    if (i) {
      if (controlFresh) c["heaterOn"] = channel.heaterOn;
      else c["heaterOn"] = nullptr;
    }
  }
  if (doc.overflowed()) {
    web.send(500, "text/plain", "Status payload overflow");
    return;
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
      !mqtt.subscribe(topic("device/restart").c_str(), 1) ||
      !mqtt.subscribe(topic("f1/display").c_str(), 1) ||
      !mqtt.subscribe(topic("f2/display").c_str(), 1) ||
      !mqtt.publish(will.c_str(), "online", true)) {
    Serial.println("[MQTT] Subscribe or availability failed");
    mqtt.disconnect();
    return;
  }
  publishReported(0, 0, "current", true);
  publishReported(1, 0, "current", true);
  Panel::Snapshot snapshot;
  Panel::readSnapshot(snapshot);
  publishTelemetry(snapshot);
  lastTelemetry = millis();
  lastManualTelemetryMask = manualTelemetryMask(snapshot, lastTelemetry);
  faultReportPublished = false;
  faultPublishFailed = false;
  publishFaultsIfChanged();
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
  loadNetwork();
  if (!networkReady) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.setHostname(deviceId.c_str());
  startAccessPoint();
  if (!ssid.isEmpty()) {
    Serial.println("[WiFi] Connecting to configured network");
    lastWifiAttempt = millis();
    if (WiFi.begin(ssid.c_str(), wifiPassword.c_str()) == WL_CONNECT_FAILED)
      Serial.println("[WiFi] Failed to start connection");
  } else {
    Serial.println("[WiFi] No network configured; setup access point remains available");
  }
  web.on("/", HTTP_GET, root);
  web.on("/status", HTTP_GET, status);
  web.on("/save", HTTP_POST, save);
  web.on("/calibration", HTTP_POST, saveCalibration);
  web.on("/telemetry-interval", HTTP_POST, saveTelemetryInterval);
  web.on("/restart-device", HTTP_POST, restartDevice);
  web.on("/calibrate-zero", HTTP_POST, calibrateZero);
  web.on("/ads-rate", HTTP_POST, saveAdsRate);
  web.on("/update", HTTP_POST, handleFirmwareUpdateResult, handleFirmwareUpdateUpload);
  web.begin();
  sntp_set_time_sync_notification_cb(timeSyncCallback);
  configTime(0, 0, timeServer.c_str());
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
}

void networkLoop() {
  if (!networkReady) return;
  const uint32_t now = millis();
  if (apActive) dns.processNextRequest();
  web.handleClient();
  if (!stationConnected()) {
    if (stationWasConnected) Serial.println("[WiFi] Connection lost; starting setup access point");
    stationWasConnected = false;
    startAccessPoint();
    if (!ssid.isEmpty() && now - lastWifiAttempt >= 15000) {
      lastWifiAttempt = now;
      Serial.println("[WiFi] Retrying connection");
      if (!WiFi.reconnect() &&
          WiFi.begin(ssid.c_str(), wifiPassword.c_str()) == WL_CONNECT_FAILED)
        Serial.println("[WiFi] Failed to retry connection");
    }
    if (mqtt.connected()) mqtt.disconnect();
    return;
  }
  if (!stationWasConnected) {
    stationWasConnected = true;
    timeSyncStartedAt = now;
    Serial.printf("[WiFi] Connected; address %s\n", WiFi.localIP().toString().c_str());
    MDNS.end();
    if (!MDNS.begin(deviceId.c_str())) Serial.println("[WiFi] mDNS start failed");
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
  publishFaultsIfChanged();
  Result result{};
  while (xQueueReceive(results, &result, 0) == pdTRUE) {
    if (result.kind == CommandKind::Button) publishButtonResult(result.id, result.status);
    else if (result.kind == CommandKind::Valve || result.kind == CommandKind::RestartPower ||
             result.kind == CommandKind::RestartPanel ||
             result.kind == CommandKind::DisplaySettings)
      publishActionResult(result.kind, result.channel, result.id, result.status);
    else publishReported(result.channel, result.revision, result.status, !strcmp(result.status, "applied"));
  }
  Snapshot snapshot;
  readSnapshot(snapshot);
  const uint32_t telemetryNow = millis();
  const uint8_t manualMask = manualTelemetryMask(snapshot, telemetryNow);
  if (telemetryDue(telemetryNow, lastTelemetry, telemetryIntervalMs,
                   manualMask, lastManualTelemetryMask)) {
    publishTelemetry(snapshot);
    lastTelemetry = millis();
  }
  lastManualTelemetryMask = manualMask;
  publishFrame();
}
}
