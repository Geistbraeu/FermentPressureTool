'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');

const source = fs.readFileSync(path.join(__dirname, '..', 'src', 'panel', 'Network.cpp'), 'utf8');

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
  for (const name of ['root', 'status', 'save', 'handleFirmwareUpdateUpload',
    'handleFirmwareUpdateResult']) {
    const handler = blockAfter(source, `void ${name}()`);
    assert.doesNotMatch(handler, /authorized\(|web\.authenticate\(|requestAuthentication\(/);
  }
  for (const name of ['save', 'handleFirmwareUpdateUpload', 'handleFirmwareUpdateResult']) {
    assert.match(blockAfter(source, `void ${name}()`), /csrfValid\(\)/);
  }
  assert.match(blockAfter(source, 'void startAccessPoint()'),
    /WiFi\.softAP\(name\.c_str\(\),\s*setupApPassword\.c_str\(\)\)/);
});

test('portal displays the firmware version from build metadata', () => {
  const root = blockAfter(source, 'void root()');
  assert.match(source, /#include "build_info\.h"/);
  assert.match(root, /Firmware: /);
  assert.match(root, /htmlEscape\(buildinfo::kFirmwareVersion\)/);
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
