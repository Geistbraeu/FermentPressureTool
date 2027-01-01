'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const test = require('node:test');

function read(name) {
  return fs.readFileSync(path.join(__dirname, '..', 'src', 'panel', name), 'utf8');
}

const control = read('Control.cpp');
const network = read('Network.cpp');
const state = read('PanelState.cpp');

test('startup failures disarm outputs and publish their diagnostic', () => {
  const start = control.indexOf('void recordStartupFailure(');
  const end = control.indexOf('[[noreturn]] void haltControl(', start);
  assert.ok(start >= 0 && end > start);
  const halt = control.slice(start, end);
  assert.match(halt, /outputs\.disarm\(\)/);
  assert.match(halt, /state\.outputFault\s*=\s*true/);
  assert.match(halt, /state\.controlStartup\s*=\s*status/);
  assert.match(halt, /state\.controlStartupError\s*=\s*error/);
  assert.match(halt, /publishSnapshot\(state\)/);
  assert.match(control, /haltControl\([\s\S]*?recordStartupFailure\(state, status, error\)/);
});

test('each startup prerequisite has a distinct diagnostic exposed by status', () => {
  for (const [status, label] of [
    ['I2cInitFailed', 'i2c_init_failed'],
    ['ExpanderInitFailed', 'pcf_init_failed'],
    ['ExpanderArmFailed', 'pcf_arm_failed'],
    ['WatchdogInitFailed', 'watchdog_init_failed'],
    ['WatchdogSubscribeFailed', 'watchdog_subscribe_failed'],
  ]) {
    const handler = status.startsWith('Expander') ? 'recordStartupFailure' : 'haltControl';
    assert.match(control, new RegExp(`${handler}\\(state, ControlStartupStatus::${status},`));
    assert.match(state, new RegExp(`ControlStartupStatus::${status}: return "${label}"`));
  }
  assert.match(network, /doc\["controlStartup"\]\s*=\s*controlStartupStatusName/);
  assert.match(network, /doc\["controlStartupError"\]\s*=\s*snapshot\.controlStartupError/);
});

test('PCF startup failures continue with outputs disarmed and display a fault', () => {
  assert.match(control, /if \(!outputs\.initialize\(\)\)\s*recordStartupFailure/);
  assert.match(control, /else if \(!outputs\.arm\(\)\)\s*recordStartupFailure/);
  assert.match(control, /if \(outputs\.armed\(\)\) state\.controlStartup = ControlStartupStatus::Running/);
  assert.match(control, /state\.ferminatorPowerOn = outputs\.armed\(\)/);
  const display = read('PanelDisplay.h');
  assert.match(display, /if \(snapshot\.outputFault\)/);
  assert.match(display, /"PCF ERROR"/);
});

test('PCF recovery is retried while disarmed and outputs are re-armed after return', () => {
  const start = control.indexOf('if (now - lastOutputCheck >= 500)');
  const end = control.indexOf('state.pcfFault = pcfFaultLatched;', start);
  assert.ok(start >= 0 && end > start);
  const recovery = control.slice(start, end);
  assert.match(recovery, /if \(outputs\.armed\(\)\)/);
  assert.match(recovery, /else if \(outputRecoveryAllowed && !panelRestartPending\)/);
  assert.match(recovery, /outputs\.initialize\(\) && outputs\.arm\(\)/);
  assert.match(recovery, /state\.outputFault = false/);
  assert.match(recovery, /state\.controlStartup = ControlStartupStatus::Running/);
  assert.match(control, /outputRecoveryAllowed = false/);
});

test('ADS communication failures invalidate both pressures without disarming other outputs', () => {
  const start = control.indexOf('const bool previousAdsFault = state.adsFault;');
  const end = control.indexOf('if (now - tempStarted >= 800)', start);
  assert.ok(start >= 0 && end > start);
  const adc = control.slice(start, end);
  assert.match(adc, /if \(!adcPending\)[\s\S]*?state\.adsFault = true;[\s\S]*?state\.channel\[0\]\.pressureValid = state\.channel\[1\]\.pressureValid = false/);
  assert.match(adc, /state\.adsFault = false/);
  assert.match(adc, /adcPending = false;[\s\S]*?state\.adsFault = true;[\s\S]*?state\.channel\[0\]\.pressureValid = state\.channel\[1\]\.pressureValid = false/);
  assert.doesNotMatch(adc, /outputs\.disarm|haltControl/);
  assert.match(control, /pressureValveWithManualOpen\([\s\S]*?c\.pressureValid/);
});

test('I2C display loss does not stop control and recovery reinitializes it', () => {
  const start = control.indexOf('if (now - lastDisplayCheck >= 1000)');
  const end = control.indexOf('state.updatedAt = millis()', start);
  assert.ok(start >= 0 && end > start);
  const check = control.slice(start, end);
  assert.match(check, /probeI2cDisplay\(\)/);
  assert.match(check, /!detected && display1[\s\S]*?display1 = false/);
  assert.match(check, /detected && !display1[\s\S]*?initializeI2cDisplay\(\)/);
  assert.match(check, /applyDisplaySettings\(state, true, false\)/);
  assert.match(check, /state\.displayI2cFault = !display1/);
  assert.doesNotMatch(check, /outputs\.disarm|haltControl/);
  assert.match(control, /oled1\.~Adafruit_SH1107\(\);[\s\S]*?new \(&oled1\) Adafruit_SH1107/);
});

test('simultaneous I2C faults each have a rotating display message', () => {
  const display = read('PanelDisplay.h');
  for (const message of ['PCF ERROR', 'ADS ERROR', 'I2C OLED ERROR'])
    assert.ok(display.includes(`"${message}"`));
  assert.match(display, /millis\(\) \/ 3000\) % faultCount/);
  const demo = fs.readFileSync(path.join(__dirname, '..', 'src', 'hardware_test', 'main.cpp'), 'utf8');
  assert.match(demo, /sample\.adsFault = false/);
});
