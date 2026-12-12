#include "device/FermenterControl.h"

using namespace FermenterControl;

static_assert(!powerCycleElapsed(5999, 1000), "Power must stay off for five seconds");
static_assert(powerCycleElapsed(6000, 1000), "The relay is released after five seconds");
static_assert(!powerCycleElapsed(4898, 0xffffff9bu), "Power-off timing survives timer wrap");
static_assert(powerCycleElapsed(4899, 0xffffff9bu), "Wrapped timeout expires at five seconds");
static_assert(fresh(true, 4000, 1000, FERMINATOR_POWER_REQUEST_MAX_AGE_MS),
              "A power-cycle request is valid for three seconds");
static_assert(!fresh(true, 4001, 1000, FERMINATOR_POWER_REQUEST_MAX_AGE_MS),
              "A delayed power-cycle request must not execute");
static_assert(manualValveActive(true, 10999, 1000), "Manual opening lasts ten seconds");
static_assert(!manualValveActive(true, 11000, 1000), "Manual opening returns to automatic");
static_assert(!manualValveActive(false, 1001, 1000), "Auto cancels manual opening immediately");
static_assert(manualValveActive(true, 9898, 0xffffff9bu), "Manual timer survives wrap");
static_assert(!manualValveActive(true, 9899, 0xffffff9bu), "Wrapped manual timer expires");
static_assert(pressureValve(true, true, false, 10.1f, 10.0f, 0.5f),
              "Pressure above the threshold opens the valve");
static_assert(pressureValve(true, true, true, 9.8f, 10.0f, 0.5f),
              "Pressure hysteresis keeps the valve open");
static_assert(!pressureValve(true, true, true, 9.4f, 10.0f, 0.5f),
              "Pressure below the hysteresis band closes the valve");
static_assert(!pressureValve(true, false, true, 50.0f, 10.0f, 0.5f),
              "Invalid pressure disables automatic output");
static_assert(pressureValveWithManualOpen(true, false, false, false, 0, 10.0f, 0.5f),
              "Manual opening is independent of automatic pressure control");
static_assert(pressureValveWithManualOpen(false, true, true, true, 10.1f, 10.0f, 0.5f),
              "Returning to auto does not close a valve when pressure remains high");
static_assert(!pressureValveWithManualOpen(false, true, true, true, 9.0f, 10.0f, 0.5f),
              "Returning to auto closes the valve below the hysteresis threshold");
static_assert(heater(true, true, false, 18.0f, 20.0f, 0.5f, true),
              "A cold fermenter starts heating");
static_assert(heater(true, true, true, 19.8f, 20.0f, 0.5f, true),
              "Temperature hysteresis keeps the heater on");
static_assert(!heater(true, true, true, 20.0f, 20.0f, 0.5f, true),
              "Heating stops at the target");
static_assert(heater(true, true, true, 20.0f, 20.0f, 0.5f, false),
              "Normal switching respects the minimum interval");
static_assert(!heater(true, false, true, 18.0f, 20.0f, 0.5f, false),
              "A sensor fault turns heating off immediately");
static_assert(fresh(true, 5, 0xfffffff0u, 21),
              "Measurement age must survive timer wrap");
static_assert(!fresh(true, 6, 0xfffffff0u, 21),
              "Expired measurements are invalid");
static_assert(!fresh(false, 0, 0, 100), "A failed reading is never fresh");
