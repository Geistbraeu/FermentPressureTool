🌐 **English** | [Русский](hardware.md)

# Fermentation panel: wiring and firmware plan

The main `esp32-s3-panel` environment targets an ESP32-S3 Mini with the pin header shown in the board photo: GPIO14/15 are not exposed. The firmware has been built and the connected hardware has been tested.

Current board schematic: [Hardware/ferment_controllerr.fzz](Hardware/ferment_controllerr.fzz).

- **F1 — Ferminator.** The panel measures pressure and temperature, controls a solenoid and mirrors the original OLED. Temperature is controlled by the Ferminator itself. Ferminator buttons and setpoints are controlled via MQTT; the local firmware has no Ferminator Control switch.
- **F2 — fermenter in an insulating jacket.** The panel regulates pressure with a solenoid and temperature with a heating belt. F2 uses an I²C 128×128 OLED.
- Regulation does not depend on Wi-Fi, MQTT or portal availability. The application using MQTT is a separate project.

## ESP32-S3 Mini pinout

| GPIO | Signal | Purpose |
| --- | --- | --- |
| 1 | F1 1-Wire | Ferminator DS18B20, pull-up to 3.3 V |
| 2 | F2 1-Wire | FermZilla DS18B20 and cabinet sensor; the cabinet ROM is stored in NVS `temp-sensors/internal` |
| 4 | I²C SCL | Local bus: F2 OLED, PCF8574 and ADS1115 via a level shifter |
| 5 | I²C SDA | Same local bus |
| 6 | OUTPUT ENABLE | Hardware enable for relay and optocoupler drivers; outputs are inhibited on reset |
| 7 | SPI RESET | F1 OLED, 128×128 |
| 8 | Sniffer SCL | ISO1540, ESP32 side; input only |
| 9 | Sniffer SDA | ISO1540, ESP32 side; input only |
| 10 | SPI CS | F1 OLED |
| 11 | SPI MOSI | F1 OLED |
| 12 | SPI SCK | F1 OLED |
| 13 | SPI DC | F1 OLED |

GPIO0/3 and TX/RX are unused in this wiring. The display does not need MISO. The F2 OLED is a 1.5″ SH1107 128×128 on the local I²C bus at `0x3C`, with no separate reset pin. The F1 OLED is a GME128128-01-SPI with an SH1107; verify supply and logic levels for the actual module. Check the I²C display's actual resolution and address; if the address differs from `0x3C`, configure the module or change the firmware.

The local I²C bus operates at 50 kHz, as in the original bench test.

The sniffer uses the tested GPIO8/9 pins. The Ferminator bus is isolated via ISO1540 and is not joined to the local I²C bus; the firmware does not transmit or acknowledge transactions on it. When Ferminator power is disconnected, the panel and its side of the isolator remain powered. Check on the bench that the unpowered Ferminator is not back-fed through the signal lines.

### PCF8574: buttons and relays

Supply: **3.3 V**, address **`0x20`** with A0–A2 connected to GND.

| Pin | Purpose |
| --- | --- |
| P0 | FermZilla solenoid relay, COM–NO contacts |
| P1 | Ferminator solenoid relay, COM–NO contacts |
| P2 | Ferminator power-cycle relay, COM–NC contacts |
| P3 | Heater relay, COM–NO contacts |
| P4 | `Temp+` Ferminator button optocoupler |
| P5 | `Temp−` Ferminator button optocoupler |
| P6 | `Start/Stop` Ferminator button optocoupler |
| P7 | `Fan` Ferminator button optocoupler |

- Drivers are active LOW: the PCF8574's startup HIGH means released buttons and de-energized relays. Do not connect relay coils directly to the PCF8574. GPIO6 must be held externally in the inhibited state during reset; enable drivers only after successfully writing the safe mask.
- Ferminator power is connected through normally closed COM–NC contacts, so power passes through when the coil is de-energized. In the main firmware P2 energizes the coil only on an explicit user command, interrupting power for 5 seconds. **The Ferminator does not restore its previous settings after power loss**: use this only when it has hung, then restore settings manually. On panel reset or driver disable, a working NC relay restores Ferminator power.
- The `esp32-s3-hardware-test` bench firmware only tests display output and holds GPIO6 LOW; it does not initialize the PCF8574. Safe load states depend on the external driver inhibit circuit.
- On a PCF8574 write error, the main firmware makes up to two retries with a 10 ms pause; the I²C timeout is 50 ms per operation. Outputs may retain their last state during retries. If all attempts fail, GPIO6 removes enable independently of I²C writes; firmware retries initialization every 500 ms and only restores enable after successful initialization with all outputs off. `pcfFault` clears after communication with the PCF is restored. The circuit must enable drivers on HIGH and inhibit them on LOW and Hi-Z, with a firm external pull to the inhibited state.
- If the subscribed task hangs, the built-in Task WDT triggers a fault reset after a 5-second timeout; there is no external heartbeat detector. This is not independent hardware protection: shutdown depends on the WDT, reset and switch functioning, and may take the timeout plus fault-handling time. Every future control loop must subscribe to the WDT and service it only after completing its work.
- Normally closed solenoids cannot relieve pressure when unpowered: each vessel needs an independent mechanical pressure relief valve. The F2 heater must also be disconnected by an independent NC KSD301 rated at 45–50 °C, wired in series with the heater circuit; verify installation and trip temperature on the bench.

### Suppressing solenoid and relay interference

Strong interference was observed during relay and solenoid switching, up to and including OLED disconnection and I²C bus faults. Disconnect equipment from power and verify it is de-energized before installation.

1. **Flyback diode on each 12 V DC solenoid.** Connect a `1N4007` directly across each coil's terminals: **striped cathode to `+12V`, unstriped anode to `−12V`**. The diode suppresses the turn-off transient and reduces arcing at the relay contacts. Verify polarity and that the diode's ratings suit the coil current; reversed polarity shorts the supply. Do not use this connection on AC coils or when coil polarity is reversed. The diode can slow solenoid closure; verify the operating response. Separately check that the relay module's own coils have suitable flyback protection; the solenoid diodes do not replace it.
2. **Supply capacitors.** Install two pairs across the supply, as close to the loads as possible: one at the board's `J2` power input between `+5V` and `GND`, and one at the MOSFET output / relay module power input between `+5V` and `GND` after checking the connection below. Each pair consists of a **470–1000 µF** electrolytic and a **100 nF (`104`)** ceramic capacitor. Observe electrolytic polarity. For a 5 V rail, electrolytics rated **10–16 V** are suitable; for any other voltage select a rating with suitable margin, for example **at least 25 V on a 12 V rail**. The voltage rating must exceed possible transients. A capacitor on a switched rail can delay relay release: verify the release time and the GPIO6 hardware inhibit.

**Relay and optocoupler power protection:** both terminals of the `to rele & opto` connector are intentionally connected to the same switched `Q3` pin. GPIO6 keeps this rail disabled until startup and safe PCF8574 initialization are complete, then enables it. Both connector terminals are on the switched rail; they are not a `+5V` and `GND` pair. Connect the second capacitor pair between the verified switched `+5V` and its corresponding `GND`, not between these two terminals.

**Separate relay-coil supply:** if the particular relay module's schematic supports separate supplies via a `JD-VCC / VCC` jumper, remove it. Connect the power supply's `+5V` directly to `JD-VCC` and the module's `GND` directly to the supply's `GND`, bypassing the electronics board. Connect `VCC` next to the relay control inputs to the switched supply from the `to rele & opto` terminal. An additional 470–1000 µF + 100 nF pair can decouple the coil supply between `JD-VCC` and `GND` near the module. This separates the relay-coil and electronics current paths and may reduce interference; it does not by itself guarantee galvanic isolation.

With this arrangement `JD-VCC` remains powered independently of GPIO6. When inhibited, `VCC` power to the relay module's optocoupler inputs is removed, so the optocouplers cannot control the relays. Relay module circuits vary, so first check the module schematic for pin functions, shared grounds and control-input compatibility with the drivers and 3.3 V logic. Verify that 5 V cannot reach a GPIO or the PCF8574 and that current cannot back-feed the disabled control rail. Before connecting loads, test the actual module to ensure all relays reliably switch off and remain off during startup, reset, loss of board power and GPIO6 disable; do not use this wiring if they do not.

**Verification:** compare radio interference and I²C errors before and after fitting the diodes while switching each solenoid; then check whether the OLEDs stop flickering or dimming when relays switch. These components alone do not guarantee interference-free operation: retest with the actual equipment, including recovery after faults.

### Startup bench firmware

The `esp32-s3-bootstrap` environment tests startup only: GPIO6 LOW → I²C → safe PCF8574 mask `0xff` → GPIO6 HIGH → Task WDT, then periodically writes the safe mask. On I²C or WDT error, GPIO6 is set LOW. All relay coils remain de-energized; with Ferminator power connected through COM–NC the circuit remains closed. Sensors, displays, regulation, networking and MQTT are not implemented in this build.

Build: `platformio run -e esp32-s3-bootstrap`. The default is now `esp32-s3-panel`. The old `esp32-s3-mini` environment is retained separately and is **incompatible with the new wiring**. Do not connect powered loads or use any build for fermentation control before bench acceptance.

### ADS1115: external ADC only

Supply: **5 V**, address **`0x48`** with ADDR tied to GND. SDA/SCL go through a bidirectional 3.3 ↔ 5 V level shifter; pull-ups on each side go to their respective supply. The ADS1115, sensors and ESP32 share ground.

| Pin | Purpose |
| --- | --- |
| A0 | F2 (FermZilla) analog pressure signal |
| A1 | F1 (Ferminator) analog pressure signal |
| A2, A3 | Spare |

Dividers are not needed for 0.5–4.5 V sensor outputs if the signal remains within ADS1115 input limits. Keep `GAIN_TWOTHIRDS` (±6.144 V); the PGA range does not override the input voltage limit. Do not connect pressure sensor outputs to ESP32 GPIO.

## Firmware and initial setup

- The main loop and control outputs are in [Control.cpp](src/panel/Control.cpp); network, MQTT and the local web panel are in [Network.cpp](src/panel/Network.cpp). Both OLEDs are SH1107 128×128: I²C shows F2 and SPI shows F1. Pressure and temperature are shown simultaneously; F2 also shows target temperature and a heating indicator. The SPI display shows controller temperature at top right and cabinet temperature at bottom right, using the saved ROM address. Capture of the original Ferminator display is in [OledMirror.cpp](src/device/OledMirror.cpp).
- At startup outputs are inhibited until `0xff` has been written to the PCF8574 and GPIO6 enabled. If all PCF8574 write attempts fail, GPIO6 goes LOW and outputs remain inhibited until reboot. If the PCF8574 is unavailable at startup, the panel continues showing measurements and both working OLEDs show `PCF ERROR`; outputs are not re-enabled before reboot. Regulation runs in a separate WDT-subscribed task and does not wait for Wi-Fi or MQTT.
- On startup errors `/status` reports `controlStartup`: `i2c_init_failed`, `pcf_init_failed`, `pcf_arm_failed`, `watchdog_init_failed` or `watchdog_subscribe_failed`. `controlStartupError` contains the I²C code for PCF errors or the ESP-IDF code for WDT errors; `-1` for PCF means a byte write error. On I²C or WDT initialization failure the control task stops and OLEDs may not start.
- On ADS1115 failure both pressure readings become invalid and automatic control of both valves is disabled, while other functions continue. The ADS1115 connection is retried and automatic control resumes after valid readings return. Working displays show `ADS ERROR`.
- Lack of response from the F2 I²C OLED does not stop control: the F1 SPI OLED shows `I2C OLED ERROR`. The display address is checked once per second and reinitialized after recovery. An address response does not prove that the image is correct; a disconnected or faulty SPI OLED cannot be detected over SPI. Multiple error messages alternate. If the I²C connection itself fails or the bus is held LOW, operation of other devices on that bus and the error message on the I²C OLED are not guaranteed.
- For initial setup the `Ferment-<last 6 ID characters>` access point is protected by a device-generated password printed to Serial at boot. Connect and open `http://192.168.4.1/`. After connecting to Wi-Fi the address is printed to Serial; `http://<deviceId>.local/` is also available if mDNS works on the network. The web portal has no password or encryption: anyone on the network can change settings or upload firmware. Use only a trusted network.
- The local portal shows the firmware version, configures Wi-Fi and the MQTT broker, updates firmware and displays current readings, setpoints, calibrations, output states and faults. Status updates automatically; pressure sensor scales and zero calibration can be changed locally, but setpoints, displays and relays cannot. Setpoints and commands arrive via MQTT. An empty password field keeps the old password; the Clear checkbox removes it. TLS verifies the broker certificate; a reachable NTP server is needed for time verification.
- Without configured setpoints the corresponding control loop is disabled. Only valid old settings are migrated automatically to F1, and only if ADS1115 was previously selected; built-in ADC calibration is not migrated. F2 is disabled by default. Subsequent setpoints and revisions are saved in NVS before acknowledgement.
- F1 pressure is read from ADS1115 AIN1, F2 from AIN0. If the ADC is absent both pressure readings are invalid; on a detected sensor fault automatic control closes its valve. An explicit MQTT manual open lasts 10 seconds even with an invalid sensor or disabled automatic control. Returning to automatic mode does not guarantee closure at high pressure. Voltage checks cannot detect every disconnection or fault: a floating input or incorrect signal can appear valid. After an F2 sensor error, an already running heater continues for at most 2 seconds after the last valid reading, but cannot start without a valid reading. The controller limits F2 to 30 °C using both raw and adjusted readings; KSD301 and relief valves are still mandatory.
- Ferminator power cycling is available only as a confirmed MQTT command. `powerCycleStatus` and the assumed relay state `ferminatorPowerOn` are visible in `/status`; this is not a voltage measurement. After power returns the mirror waits for a fresh frame.
- OTA `.bin` upload is available in the local portal without authentication; the request checks a CSRF token. The `min_spiffs.csv` table contains two OTA slots. Install the first firmware with the new partition table over USB; OTA does not migrate an old layout.

The following implementation plan and limitations must be checked on the bench:

1. **Safe outputs first.** Update the [pinout](src/config.h). At [startup](src/main.cpp), inhibit drivers, start local I²C and initialize the PCF8574 with the safe mask. Give outputs a single owner: maintain the full P0–P7 mask and apply changes sequentially so button commands and controllers do not overwrite adjacent bits. Bound I²C waits; on a write failure remove the GPIO6 enable, report a fault and do not assume the output changed. After bus recovery, write the safe mask again first.
2. **Separate sensors and state.** In [SensorManager.cpp](src/device/SensorManager.cpp), remove the built-in ADC and source selector. Read A0/A1 with separate calibrations, filters, validity flags and timestamps. Bound ADS1115 conversion waits and do not block the common loop on DS18B20 conversions. Separate settings and state in [Settings.h](src/Settings.h) and [RuntimeState.h](src/RuntimeState.h). During NVS migration move compatible settings to F1, but do not blindly migrate built-in ADC calibration; leave F2 automatic control disabled until configured. Remove ADC selection from the [web form and API](src/web_server.cpp).
3. **Start local loops before networking.** In [SolenoidController.cpp](src/device/SolenoidController.cpp), move to two independent instances with their own hysteresis and state. Add F2 heating control with hysteresis and minimum switching intervals; emergency shutdown must not wait for the interval. Disconnection of one pressure sensor stops automatic control only for that channel; ADS1115 failure stops both. An F2 temperature error permits an already running heater to continue for at most 2 seconds after the last valid reading. Do not replace invalid readings with zero. Network startup and reconnection must not delay local loops.
4. **Move buttons and add a display.** In [FerminatorButtons.cpp](src/device/FerminatorButtons.cpp), replace direct GPIO with non-blocking pulses through PCF8574: one request is one press, without overlapping pulses. Retain [OledMirror.cpp](src/device/OledMirror.cpp) and the full-frame format with metadata; show frame age and do not present an old frame as new. Do not recognize the display or calculate button presses on the ESP32. Separate local displays by fermenter in [DisplayManager.cpp](src/device/DisplayManager.cpp). F1 power cycling is an explicit service command only: restore power after the bounded pulse and wait for a fresh frame.
5. **Connect MQTT.** The network client runs separately from the control loops. Use an authenticated broker with ACLs, preferably TLS.

### MQTT contract

Prefix: `ferment/<deviceId>/`.

| Topic | Purpose |
| --- | --- |
| `f1/desired` | Pressure setpoint and revision only; QoS 1, retained |
| `f2/desired` | Pressure and temperature setpoints and revision; QoS 1, retained |
| `f1/reported`, `f2/reported` | Accepted revision and applied settings or rejection reason |
| `f1/telemetry`, `f2/telemetry` | Readings, validity and age, output state and faults |
| `faults` | Current hardware and control task fault state, retained |
| `f1/button` | Single press: button, ID and expiry; not retained |
| `f1/button/result` | Whether the pulse completed, with request ID; does not confirm Ferminator response |
| `f1/valve`, `f2/valve` | Explicit manual opening or return to automatic control |
| `f1/valve/result`, `f2/valve/result` | Valve command result with ID |
| `f1/power`, `f1/power/result` | Explicit emergency power cycle and result |
| `device/restart`, `device/restart/result` | Confirmed controller reboot; not retained |
| `f1/oled` | SH1106 frame and metadata in one message, published on change |
| `availability` | Online/offline, retained Last Will for offline |

Validate setpoints locally and save the last accepted revision and values; a repeated or stale revision does not change outputs. Connection loss does not reset setpoints. Reject expired and duplicate button requests and do not replay queued presses after reconnecting.

`ferment/<deviceId>/faults` is published when state changes and again when connecting to the broker: `v`, `bootId`, `connectionId`, `uptimeMs`, `controlFresh`, `controlStartup`, `controlStartupError`, `outputFault`, `pcfFault`, `adsFault`, `displayI2cFault`. Faults are `true` on failure and `false` when communication is healthy; `null` means the state is unknown (for example the control task has stopped updating data or the display has not yet been checked). `outputFault` can indicate a WDT failure as well as a PCF fault; `pcfFault` reflects current PCF communication state and clears after communication recovers. State is also included in telemetry, and `pcfFault` and `displayI2cFault` are available in `/status`. Retained QoS 0 is used: this is current state, not an event log; account for `availability` on connection loss, and note that brief faults while disconnected may not be delivered.

## Bench acceptance

1. Without powered loads, check SDA/SCL, addresses, 3.3/5 V levels, output mask, ESP32 startup and reset. Verify that a LOW held on PCF8574 cannot switch on a load while the hardware inhibit is active.
2. Check A0/A1 and both DS18B20 sensors separately: changing one channel must not affect the other. Simulate disconnection of each sensor, ADS1115 failure and a stuck I²C bus while heating is on. Check output states and fault indications.
3. Check both pressure loops, heating control and startup without Wi-Fi. Disconnect the broker during regulation and restore it; verify that regulation continues and old commands are not repeated.
4. Check all four buttons through MQTT and mirror updates under real I²C/SPI load. A repeated MQTT message must produce only one press. Without powered loads, check COM–NC: on startup, reset, WDT and loss of panel power the contact remains closed; a 5-second interruption occurs only on an explicit command. Keep the [oled_mirror.test.cjs](test/oled_mirror.test.cjs) regression test; verify sniffer electrical timing on hardware.
5. Without powered loads, check both valves and MQTT `open`/`auto` commands, the ten-second timer and continued automatic control on connection loss. Check the power cycle only on an explicit MQTT command, rejection of duplicate and stale messages, and recovery after an output fault.
6. Check dimensions, address and orientation of both screens, simultaneous temperature and pressure display, and the F2 setpoint and `HEAT` indicator. Check control and command latency during I²C display updates, and behavior on display disconnection or a stuck bus.
