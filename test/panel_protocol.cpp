#include "device/OutputExpander.h"
#include "panel/ProtocolRules.h"
#include "panel/SettingsLimits.h"

static_assert(outputMask(0xff, 0, true) == 0xfe, "PCF outputs are active-low");
static_assert(outputMask(0xff, 4, false) == 0xff, "Idle power relay must remain off");
static_assert(outputMask(0xff, 4, true) == 0xef, "Power-cycle energizes relay P4");
static_assert(outputMask(0xfe, 7, true) == 0x7e, "Channels preserve each other");
static_assert(outputMask(0x7e, 0, false) == 0x7f, "Release preserves other channels");
static_assert(Panel::validButtonSequence(1, 0), "First command is valid");
static_assert(!Panel::validButtonSequence(1, 1), "Duplicate commands are rejected");
static_assert(!Panel::validButtonSequence(0, 0), "Sequence zero is invalid");
static_assert(Panel::validButtonWindow(1000, 995, 100, 900), "Fresh command is accepted");
static_assert(!Panel::validButtonWindow(1000, 899, 200, 900), "Old connection is rejected");
static_assert(!Panel::validButtonWindow(1000, 1001, 100, 900), "Future observation is rejected");
static_assert(!Panel::validButtonWindow(1000, 995, 15001, 900), "TTL is bounded");
static_assert(Panel::validButtonWindow(10, 0xfffffff0u, 30, 0xffffff00u),
              "Uptime wrap is handled");
static_assert(!Panel::validTelemetryInterval(999) && Panel::validTelemetryInterval(1000) &&
              Panel::validTelemetryInterval(10000) && !Panel::validTelemetryInterval(10001),
              "Telemetry interval is limited to one through ten seconds");
static_assert(Panel::telemetryDue(101, 100, 5000, true, false),
              "Entering manual mode publishes immediately");
static_assert(Panel::telemetryDue(101, 100, 5000, 3, 1),
              "Opening the second valve also publishes immediately");
static_assert(!Panel::telemetryDue(101, 100, 5000, 2, 3),
              "Closing one of two manual valves keeps the 900 ms interval");
static_assert(!Panel::telemetryDue(999, 100, 5000, true, true) &&
              Panel::telemetryDue(1000, 100, 5000, true, true),
              "Manual telemetry interval is 900 ms");
static_assert(!Panel::telemetryDue(1000, 100, 5000, false, true) &&
              Panel::telemetryDue(5100, 100, 5000, false, false),
              "Automatic mode restores the configured interval");
static_assert(!Panel::telemetryDue(798, 0xffffff9bu, 5000, true, true) &&
              Panel::telemetryDue(799, 0xffffff9bu, 5000, true, true),
              "Telemetry timing handles uptime wrap");
static_assert(Panel::validPressure(1.0f, 0.035f), "Normal pressure settings are accepted");
static_assert(!Panel::validPressure(1.721f, 0.035f), "Pressure above the limit is rejected");
static_assert(!Panel::validPressure(0.04f, 0.04f), "Hysteresis cannot reach the target");
static_assert(Panel::validTemperatureSettings(30.0f, 0.5f, 10000), "Thirty is a valid target");
static_assert(!Panel::validTemperatureSettings(30.01f, 0.5f, 10000), "Temperature is capped");
static_assert(!Panel::validTemperatureSettings(20.0f, 0.5f, 9999), "Relay interval is bounded");
static_assert(Panel::validDisplayBrightness(1), "Minimum display brightness is accepted");
static_assert(Panel::validDisplayBrightness(255), "Maximum display brightness is accepted");
static_assert(!Panel::validDisplayBrightness(0), "Display brightness cannot be zero");
static_assert(!Panel::validDisplayBrightness(256), "Display brightness cannot exceed 255");
static_assert(!Panel::safeHeaterTemperature(true, 30.0f, 20.0f),
              "Calibration cannot mask the raw temperature limit");
static_assert(!Panel::safeHeaterTemperature(true, 20.0f, 30.0f),
              "Adjusted temperature is also limited");
