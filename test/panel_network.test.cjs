'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const source = fs.readFileSync(path.join(__dirname, '..', 'src', 'panel', 'Network.cpp'), 'utf8');
const controlSource = fs.readFileSync(path.join(__dirname, '..', 'src', 'panel', 'Control.cpp'), 'utf8');
const limitsSource = fs.readFileSync(path.join(__dirname, '..', 'src', 'panel', 'SettingsLimits.h'), 'utf8');

function blockAfter(text, marker) {
  const start = text.indexOf(marker);
  assert.notEqual(start, -1, `Missing ${marker}`);
  const open = text.indexOf('{', start + marker.length);
  assert.notEqual(open, -1, `Missing block after ${marker}`);
  let depth = 1;
  for (let i = open + 1; i < text.length; i++) {
    if (text[i] === '{') depth++;
    else if (text[i] === '}' && --depth === 0) return text.slice(open + 1, i);
  }
  assert.fail(`Unclosed block after ${marker}`);
}

test('station readiness requires both Wi-Fi connection and a nonzero IP', () => {
  const ready = blockAfter(source, 'bool stationConnected()');
  assert.match(ready, /WiFi\.status\(\)\s*==\s*WL_CONNECTED/);
  assert.match(ready, /WiFi\.localIP\(\)\s*!=\s*IPAddress\(0,\s*0,\s*0,\s*0\)/);
});

test('offline branch keeps the setup AP and cannot announce a connection', () => {
  const loop = blockAfter(source, 'void networkLoop()');
  const offline = blockAfter(loop, 'if (!stationConnected())');
  assert.match(offline, /stationWasConnected\s*=\s*false/);
  assert.match(offline, /startAccessPoint\(\)/);
  assert.match(offline, /mqtt\.disconnect\(\)/);
  assert.match(offline, /return\s*;/);
  assert.doesNotMatch(offline, /Connected; address|MDNS\.begin|softAPdisconnect/);
});

test('connection announcement and mDNS initialization happen once per ready transition', () => {
  const loop = blockAfter(source, 'void networkLoop()');
  const ready = blockAfter(loop, 'if (!stationWasConnected)');
  assert.match(ready, /stationWasConnected\s*=\s*true/);
  assert.match(ready, /Connected; address/);
  assert.match(ready, /MDNS\.begin\(deviceId\.c_str\(\)\)/);
  assert.ok(loop.indexOf('if (!stationConnected())') < loop.indexOf('if (!stationWasConnected)'));
  assert.ok(loop.indexOf('if (!stationWasConnected)') < loop.indexOf('WiFi.softAPdisconnect'));
});

test('local portal is accessible without HTTP authentication, while writes retain CSRF checks', () => {
  for (const name of ['root', 'status', 'save', 'saveCalibration', 'saveAdsRate', 'saveTelemetryInterval',
    'handleFirmwareUpdateUpload', 'handleFirmwareUpdateResult']) {
    const handler = blockAfter(source, `void ${name}()`);
    assert.doesNotMatch(handler, /authorized\(|web\.authenticate\(|requestAuthentication\(/);
  }
  for (const name of ['save', 'saveCalibration', 'saveAdsRate', 'saveTelemetryInterval', 'handleFirmwareUpdateUpload',
    'handleFirmwareUpdateResult']) {
    assert.match(blockAfter(source, `void ${name}()`), /csrfValid\(\)/);
  }
  assert.match(blockAfter(source, 'void startAccessPoint()'),
    /WiFi\.softAP\(name\.c_str\(\),\s*setupApPassword\.c_str\(\)\)/);
});

test('portal restart requires confirmation and a CSRF-protected POST', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(root, /id='device-restart-open'/);
  assert.match(root, /<dialog id='device-restart-dialog'/);
  assert.match(root, /id='device-restart-cancel'/);
  assert.match(root, /deviceRestartDialog\.showModal\(\)/);
  assert.match(root, /new URLSearchParams\(\{[\s\S]*?csrf: deviceRestartForm\.querySelector/);

  const handler = blockAfter(source, 'void restartDevice()');
  assert.match(handler, /csrfValid\(\)/);
  assert.match(handler, /CommandKind::RestartPanel/);
  assert.match(handler, /xQueueSend\(Panel::commands/);
  assert.match(source, /web\.on\("\/restart-device", HTTP_POST, restartDevice\)/);
});

test('MQTT device restart requires confirmation and reports its scheduled result', () => {
  const action = blockAfter(source, 'void handleAction(');
  assert.match(action, /action, "restart"[\s\S]*?obj\["confirm"\]\.is<bool>\(\)[\s\S]*?obj\["confirm"\]\.as<bool>\(\)/);
  assert.match(source, /topic\("device\/restart"\) == name[\s\S]*?handleAction\(Panel::CommandKind::RestartPanel/);
  assert.match(blockAfter(source, 'void connectMqtt()'), /subscribe\(topic\("device\/restart"\)/);
  assert.match(source, /"device\/restart\/result"/);
  const restart = blockAfter(controlSource, 'command.kind == CommandKind::RestartPanel');
  assert.match(restart, /result\(command, "expired"\)/);
  assert.match(restart, /result\(command, "busy"\)/);
  assert.match(restart, /result\(command, "scheduled"\)/);
});

test('telemetry interval is persisted and manual mode changes scheduling for both valves', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(root, /action='\/telemetry-interval'/);
  assert.match(root, /min='1000' max='10000'/);
  assert.match(root, /String\(telemetryIntervalMs\)/);
  const save = blockAfter(source, 'void saveTelemetryInterval()');
  assert.match(save, /Panel::validTelemetryInterval\(intervalMs\)/);
  assert.match(save, /prefs\.putUInt\("telemetryMs", intervalMs\)/);
  assert.ok(save.indexOf('if (!saved)') < save.indexOf('telemetryIntervalMs = intervalMs'));
  assert.doesNotMatch(save, /RestartPanel/);
  assert.match(blockAfter(source, 'void loadNetwork()'),
    /getUInt\("telemetryMs", Panel::DEFAULT_TELEMETRY_INTERVAL_MS\)/);
  assert.match(source, /web\.on\("\/telemetry-interval", HTTP_POST, saveTelemetryInterval\)/);
  const manual = blockAfter(source, 'uint8_t manualTelemetryMask(');
  assert.match(manual, /snapshot\.channel\[i\]/);
  assert.match(manual, /mask \|= 1u << i/);
  assert.match(manual, /manualValveActive\(channel\.manualValveOpen/);
  assert.match(manual, /snapshot\.outputFault/);
  const loop = blockAfter(source, 'void networkLoop()');
  assert.match(loop, /telemetryDue\(telemetryNow, lastTelemetry, telemetryIntervalMs,\s*manualMask, lastManualTelemetryMask\)/);
  assert.match(loop, /lastManualTelemetryMask = manualMask/);
  const connect = blockAfter(source, 'void connectMqtt()');
  assert.match(connect, /publishTelemetry\(snapshot\)/);
  assert.match(connect, /lastManualTelemetryMask = manualTelemetryMask\(snapshot, lastTelemetry\)/);
});

test('portal displays the firmware version from build metadata', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(source, /#include "build_info\.h"/);
  assert.match(root, /Firmware: /);
  assert.match(root, /htmlEscape\(buildinfo::kFirmwareVersion\)/);
});

test('pressure sensor scales are independently selectable and saved with a restart', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(root, /Pressure sensor scales/);
  assert.match(root, /pressureScaleSelect\("f1Scale", calibration\[0\]\.maxPsi\)/);
  assert.match(root, /pressureScaleSelect\("f2Scale", calibration\[1\]\.maxPsi\)/);
  const scaleSelect = blockAfter(source, 'String pressureScaleSelect(');
  assert.match(scaleSelect, /30/);
  assert.match(scaleSelect, /100/);

  const saveCalibration = blockAfter(source, 'void saveCalibration()');
  assert.match(saveCalibration, /csrfValid\(\)/);
  assert.match(saveCalibration, /selectedPressureScale\(web\.arg\("f1Scale"\)/);
  assert.match(saveCalibration, /selectedPressureScale\(web\.arg\("f2Scale"\)/);
  assert.match(saveCalibration, /prefs\.putBytes\("cal1"/);
  assert.match(saveCalibration, /prefs\.putBytes\("cal2"/);
  assert.match(saveCalibration, /CommandKind::RestartPanel/);
  assert.match(source, /web\.on\("\/calibration", HTTP_POST, saveCalibration\)/);
});

test('portal calibrates each pressure zero from an editable confirmed voltage', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(root, /id='f1-calibrate'>Calibrate/);
  assert.match(root, /id='f2-calibrate'>Calibrate/);
  assert.match(root, /Точно принять <input id='zero-calibration-voltage'/);
  assert.match(root, /zeroCalibrationVoltage\.value = channel\.pressureVoltage\.toFixed\(3\)/);
  assert.match(root, /zeroCalibrationDialog\.showModal\(\)/);
  assert.match(root, /zeroCalibrationNo\.addEventListener\('click'/);
  assert.match(root, /zeroCalibrationYes\.addEventListener\('click'/);
  assert.match(root, /fetch\('\/calibrate-zero'/);

  const calibrateZero = blockAfter(source, 'void calibrateZero()');
  assert.match(calibrateZero, /csrfValid\(\)/);
  assert.match(calibrateZero, /channelName == "f1"[\s\S]*channelName == "f2"/);
  assert.match(calibrateZero, /strtof\(offsetText\.c_str\(\), &end\)/);
  assert.match(calibrateZero, /Panel::validCalibration\(calibration\)/);
  assert.match(calibrateZero, /snapshot\.channel\[channel\]\.pressureValid/);
  assert.match(calibrateZero, /prefs\.putBytes\(key, &calibration, sizeof\(calibration\)\)/);
  assert.match(calibrateZero, /CommandKind::SetCalibration/);
  assert.match(calibrateZero, /command\.calibration = calibration/);
  assert.doesNotMatch(calibrateZero, /CommandKind::RestartPanel/);
  assert.match(source, /web\.on\("\/calibrate-zero", HTTP_POST, calibrateZero\)/);

  const control = blockAfter(controlSource, 'command.kind == CommandKind::SetCalibration');
  assert.match(control, /calibration\[command\.channel\] = command\.calibration/);
  assert.match(control, /pressureBarFromVoltage\(/);
  assert.match(control, /channel\.pressureValid = false/);
});

test('ADS1115 sample rate is configurable, validated, stored and applied on restart', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(root, /ADS1115 conversion rate/);
  assert.match(root, /adsDataRateSelect\(adsRate\)/);
  assert.match(blockAfter(source, 'String adsDataRateSelect('),
    /const uint16_t rates\[\] = \{16, 32, 64, 128, 250, 475, 860\}/);
  assert.match(limitsSource, /DEFAULT_ADS_RATE_SPS = 32/);
  assert.match(blockAfter(source, 'uint16_t getAdsDataRateSps()'),
    /DEFAULT_ADS_RATE_SPS/);

  const saveAdsRate = blockAfter(source, 'void saveAdsRate()');
  assert.match(saveAdsRate, /csrfValid\(\)/);
  assert.match(saveAdsRate, /selectedAdsDataRate\(web\.arg\("adsRate"\)/);
  assert.match(saveAdsRate, /prefs\.putUShort\("adsRate", rate\)/);
  assert.match(saveAdsRate, /CommandKind::RestartPanel/);
  assert.match(source, /web\.on\("\/ads-rate", HTTP_POST, saveAdsRate\)/);

  assert.match(controlSource, /getUShort\("adsRate", Panel::DEFAULT_ADS_RATE_SPS\)/);
  assert.match(controlSource, /0xc103u \| \(adsChannel << 12\) \| adsDataRateBits\(adcDataRateSps\)/);
  assert.match(controlSource, /0x4103u \| \(adsChannel << 12\) \| adsDataRateBits\(adcDataRateSps\)/);
});

test('valve activity counter tracks open control samples and is published per fermenter', () => {
  const activity = blockAfter(controlSource, 'void updateValveActivity(');
  assert.match(activity, /elapsedSeconds >= kValveActivityWindowSeconds/);
  assert.match(activity, /window\.count -= window\.buckets\[window\.currentBucket\]/);
  assert.match(activity, /if \(valveOpen\)[\s\S]*\+\+window\.buckets\[window\.currentBucket\][\s\S]*\+\+window\.count/);
  assert.match(controlSource, /updateValveActivity\(valveActivity\[i\], state\.channel\[i\]\.valveOpen/);
  assert.match(controlSource, /uint16_t buckets\[kValveActivityWindowSeconds\]/);
  assert.match(blockAfter(source, 'void publishTelemetry('),
    /doc\["valveActivationsPerHour"\] = c\.valveActivationsPerHour/);
  assert.match(blockAfter(source, 'void status()'),
    /c\["valveActivationsPerHour"\] = channel\.valveActivationsPerHour/);
  assert.match(blockAfter(source, 'function renderChannel(name, channel)'),
    /channel\.valveActivationsPerHour/);
  assert.match(source, /Valve activity \/ hour/);
});

test('chip and cabinet temperatures are sampled and published with validity and age', () => {
  const telemetry = blockAfter(source, 'void publishTelemetry(');
  for (const field of ['chipTemperatureValid', 'chipTemperatureC', 'chipTemperatureAgeMs',
    'cabinetTemperatureValid', 'cabinetTemperatureC', 'cabinetTemperatureAgeMs']) {
    assert.match(telemetry, new RegExp(`doc\\["${field}"\\]`));
  }
  assert.match(telemetry, /controlFresh && snapshot\.chipTemperatureValid/);
  assert.match(telemetry, /controlFresh && snapshot\.cabinetTemperatureValid/);
  assert.match(controlSource,
    /const float chipTemperatureC = temperatureRead\(\);[\s\S]*state\.chipTemperatureC = chipTemperatureC/);
  assert.match(controlSource,
    /state\.cabinetTemperatureC = cabinetTemperatureC;[\s\S]*state\.cabinetTemperatureAt = millis\(\)/);
});

test('Wi-Fi transmit power choices are saved and applied after starting the access point', () => {
  const accessPoint = blockAfter(source, 'void startAccessPoint()');
  assert.ok(accessPoint.indexOf('WiFi.softAP(') < accessPoint.indexOf('WiFi.setTxPower('));
  assert.match(accessPoint, /WiFi\.setTxPower\(configuredWifiTxPower\(\)\)/);
  assert.match(accessPoint, /Failed to set transmit power to %u dBm/);
  assert.match(blockAfter(source, 'wifi_power_t configuredWifiTxPower()'),
    /WIFI_POWER_15dBm[\s\S]*WIFI_POWER_13dBm[\s\S]*WIFI_POWER_11dBm/);
  assert.match(blockAfter(source, 'String wifiTxPowerSelect()'),
    /const uint8_t levels\[\] = \{11, 13, 15\}/);
  assert.match(blockAfter(source, 'void loadNetwork()'), /getUChar\("wifiPower", 11\)/);
  const save = blockAfter(source, 'void save()');
  assert.match(save, /web\.arg\("wifiPower"\)/);
  assert.match(save, /putUChar\("wifiPower", newWifiTxPowerDbm\)/);
});

test('time status follows NTP callbacks and reports a timeout without blocking', () => {
  const start = blockAfter(source, 'void startNetwork()');
  assert.ok(start.indexOf('sntp_set_time_sync_notification_cb(timeSyncCallback)') <
    start.indexOf('configTime(0, 0, timeServer.c_str())'));
  assert.match(blockAfter(source, 'void timeSyncCallback('), /timeSynchronized\.store\(true\)/);
  const status = blockAfter(source, 'void status()');
  assert.match(status, /timeSynchronized\.load\(\)/);
  assert.match(status, /gmtime_r\(&currentTime, &utc\)/);
  assert.match(status, /strftime\(formattedTime,[\s\S]*?"%Y-%m-%dT%H:%M:%SZ"/);
  assert.match(status, /!wifiConnected \? "waiting_wifi"/);
  assert.match(status, /now - timeSyncStartedAt >= TIME_SYNC_TIMEOUT_MS/);
  assert.match(status, /\? "error" : "syncing"/);
  assert.match(status, /doc\["timeUtc"\] = nullptr/);
  assert.match(source, /TIME_SYNC_TIMEOUT_MS = 30000/);
  assert.match(blockAfter(blockAfter(source, 'void networkLoop()'), 'if (!stationWasConnected)'),
    /timeSyncStartedAt = now/);
});

test('portal renders device time, synchronization states and status failures', async () => {
  const script = source.slice(source.indexOf('const setText = '),
    source.indexOf('refreshStatus();'));
  const elements = new Map();
  let state;
  const context = vm.createContext({
    document: {
      getElementById(id) {
        if (!elements.has(id)) elements.set(id, { textContent: '' });
        return elements.get(id);
      }
    },
    fetch: async () => {
      if (state === null) throw new Error('offline');
      return { ok: true, json: async () => ({ f1: {}, f2: {}, ...state }) };
    }
  });
  vm.runInContext(script, context);
  for (const [status, utc, expected] of [
    ['waiting_wifi', null, 'Waiting for Wi-Fi'],
    ['syncing', null, 'Waiting for NTP synchronization'],
    ['error', null, 'NTP synchronization failed or timed out; retrying'],
    ['clock_error', null, 'Device clock unavailable'],
    ['synced', '2026-12-27T19:58:17Z', '2026-12-27T19:58:17Z (synchronized since boot)']
  ]) {
    state = { timeStatus: status, timeUtc: utc };
    await context.refreshStatus();
    assert.equal(elements.get('time-state').textContent, expected);
  }
  state = null;
  await context.refreshStatus();
  assert.equal(elements.get('time-state').textContent, 'Status unavailable');
});

test('fault state is retained, republished on reconnect and retried after publish failure', () => {
  const publish = blockAfter(source, 'void publishFaultsIfChanged()');
  for (const field of ['controlFresh', 'controlStartup', 'controlStartupError',
    'outputFault', 'pcfFault', 'adsFault', 'displayI2cFault']) {
    assert.match(publish, new RegExp(`doc\\["${field}"\\]`));
  }
  assert.match(publish, /publishJson\(topic\("faults"\), doc, true\)/);
  assert.match(publish, /if \(report\.controlFresh\)/);
  assert.match(publish, /doc\["adsFault"\] = nullptr/);
  assert.match(publish, /report\.controlFresh && report\.displayI2cChecked/);
  assert.match(publish, /faultPublishFailed && now - lastFaultAttempt < 1000/);
  assert.match(publish, /lastFaultReport = report/);
  const connect = blockAfter(source, 'void connectMqtt()');
  assert.match(connect, /faultReportPublished = false/);
  assert.match(connect, /publishFaultsIfChanged\(\)/);
  assert.match(blockAfter(source, 'void networkLoop()'), /publishFaultsIfChanged\(\)/);
});
