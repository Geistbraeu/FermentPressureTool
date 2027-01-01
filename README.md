🌐 **English** | [Русский](README.ru.md)

# FermentPressureTool

ESP32-S3 firmware for monitoring and controlling two fermentation vessels. The
device runs its control loops locally and exchanges telemetry, setpoints and
commands over MQTT. The application using MQTT is a separate project.

<p align="center">
   <img src="device.jpg" alt="FermentPressureTool device" width="560"><img src="Portal.jpg" alt="FermentPressureTool web portal" width="560">
</p>

> The photos show an earlier version of the device and portal.

## What it does

- **F1 — Ferminator:** measures pressure and temperature and controls a pressure
  relief solenoid. Temperature is controlled by the Ferminator itself; its four
  physical buttons can be actuated individually over MQTT. The Ferminator's
  own OLED is captured passively and its frame is published over MQTT.
- **F2 — FermZilla:** measures pressure and temperature and controls a pressure
  relief solenoid and heating belt.
- Displays both vessels on separate SH1107 128×128 OLEDs. The F1 display also
  shows the controller and cabinet temperatures when available.
- Retains accepted settings in NVS and continues local regulation without Wi-Fi
  or MQTT. A control loop without configured setpoints is disabled.
- Provides a local setup and status portal, pressure sensor calibration and
  firmware updates over the network.

The current default firmware is `esp32-s3-panel`. The old standalone firmware
remains in `esp32-s3-mini`; its wiring and cloud integrations do not describe
the current panel. The panel firmware has been built and connected hardware
has been tested; perform the complete bench checks in [hardware.en.md](hardware.en.md)
before using it with live equipment.

## Hardware

The panel uses an ESP32-S3 Mini, two pressure sensors connected through an
ADS1115, DS18B20 temperature sensors, a PCF8574 output expander, relays and
two displays.

| Connection | Function |
| --- | --- |
| GPIO1 / GPIO2 | DS18B20 for F1 / F2; the cabinet sensor shares GPIO2 |
| GPIO4 / GPIO5 | Local I²C SCL / SDA |
| GPIO6 | Hardware output enable |
| GPIO7, 10–13 | F1 SPI OLED |
| GPIO8 / GPIO9 | Passive Ferminator OLED capture, SCL / SDA |
| ADS1115 A1 / A0 | F1 / F2 pressure |
| PCF8574 P0–P3 | F2 valve, F1 valve, Ferminator power, F2 heater |
| PCF8574 P4–P7 | Ferminator Temp+, Temp−, Start/Stop and Fan buttons |

The F2 OLED uses I²C; the F1 OLED uses SPI. The cabinet sensor is identified
by its saved ROM address. The ADS1115 uses 5 V and a 3.3 V ↔ 5 V I²C level
shifter; the PCF8574 uses 3.3 V. See [hardware.en.md](hardware.en.md) for the full
wiring, electrical constraints, output-enable circuit and acceptance checks.

### Safety

- Bench-test the wiring and outputs before connecting powered loads. Software
  safeguards are not a substitute for independent safety devices.
- Normally closed solenoids cannot relieve pressure when unpowered: fit an
  independent mechanical pressure relief valve to **each** vessel. Protect
  the F2 heater with an independent normally closed thermal cutoff.
- After an F2 sensor error, an already running heater continues for at most
  2 seconds after the last valid measurement; it cannot start without one.
  Stale readings or a temperature of 30 °C disable heating. Detected invalid pressure
  disables automatic control of the affected valve; not every sensor fault
  can be detected. A manual MQTT command can open a valve for 10 seconds even
  with an invalid pressure reading or automatic control disabled.
- The output-enable circuit must block drivers during reset and I²C faults.
  The task watchdog is not an independent hardware protection.
- A commanded Ferminator power cycle lasts 5 seconds. The Ferminator does not
  restore its settings after power loss; restore them manually.

## Build and first setup

Install [PlatformIO](https://platformio.org/) and connect the ESP32-S3 by USB.
From the project directory:

```powershell
platformio run -e esp32-s3-panel
platformio run -e esp32-s3-panel --target upload
platformio device monitor -e esp32-s3-panel
```

The monitor runs at 115200 baud. `esp32-s3-panel` is the default environment,
so `platformio run` also builds it.

1. On first startup, connect to the `Ferment-<last 6 device ID characters>`
   access point. Its generated password is printed in Serial.
2. Open `http://192.168.4.1/` and configure Wi-Fi and the MQTT broker. The
   portal supports broker credentials and TLS with CA certificate verification;
   certificate validation requires a working NTP server.
3. After connecting to Wi-Fi, use the IP printed in Serial or
   `http://<deviceId>.local/` if mDNS is available.
4. Configure each pressure sensor's scale and zero calibration in the portal,
   then provide valid setpoints through MQTT. The portal also configures the
   ADS1115 sample rate, Wi-Fi transmit power and MQTT telemetry interval.

The portal and `/status` show measurements, setpoints, output states and
faults. Setpoints and actuator commands are not edited locally. The clock is
shown in UTC after NTP synchronization; without a response for 30 seconds the
portal reports an error while synchronization continues. Time can drift after
the connection is lost.

**Network security:** the local portal and OTA update have no authentication
or encryption. Use only a trusted network. Protect the MQTT broker with
credentials and access controls; use TLS where possible.

The panel uses the `min_spiffs.csv` partition layout with two OTA slots. Install
the first firmware using this layout over USB when migrating from an older
partition table; OTA does not migrate the table.

## MQTT

The device ID is `ferment-` followed by 12 hexadecimal MAC digits. Its topic
prefix is `ferment/<deviceId>/`; messages use JSON version `v: 1`, pressure in
bar, temperature in °C and time in milliseconds.

| Topic suffix | Purpose |
| --- | --- |
| `availability` | Retained online/offline state |
| `f1/telemetry`, `f2/telemetry` | Measurements, validity, output state and faults |
| `faults` | Retained control and hardware fault state |
| `f1/desired`, `f2/desired` | Setpoints with revisions |
| `f1/reported`, `f2/reported` | Accepted settings or rejection |
| `f1/button`, `f1/button/result` | Individual Ferminator button and result |
| `f1/valve`, `f2/valve` and `/result` | Manual valve opening or return to automatic control |
| `f1/display`, `f2/display` and `/result` | Display brightness and on/off state |
| `f1/power`, `f1/power/result` | Explicit Ferminator power cycle and result |
| `device/restart`, `device/restart/result` | Confirmed controller reboot command |
| `f1/oled` | Captured Ferminator OLED frame and metadata |

Telemetry for both fermenters is sent on connection and at the portal's
configured interval of 1–10 seconds (default: 5 seconds). Opening either valve
manually sends telemetry immediately and then every 900 ms; the configured
interval resumes once both valves return to automatic mode.

The device subscribes with QoS 1 and publishes with QoS 0. Desired setpoints
are retained; one-shot commands must not be retained or retried automatically.
Button and output acknowledgements confirm the command, not the physical
response. Returning a valve to automatic mode does not necessarily close it.
See [hardware.en.md](hardware.en.md) for additional MQTT details.

## Other firmware environments

| Environment | Purpose |
| --- | --- |
| `esp32-s3-mini` | Legacy standalone controller; incompatible with the panel wiring |
| `esp32-s3-bootstrap` | Safe-output startup test; no sensors, regulation or MQTT |
| `esp32-s3-hardware-test` | Display test with controller and cabinet temperature readings; no load control |

For source layout, panel control is in [src/panel/Control.cpp](src/panel/Control.cpp),
networking is in [src/panel/Network.cpp](src/panel/Network.cpp), and the hardware
constants are in [src/config.h](src/config.h).
