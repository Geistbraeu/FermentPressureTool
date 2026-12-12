#include "device/FermenterControl.h"

using namespace FermenterControl;

static_assert(pressureValve(true, true, false, 10.1f, 10.0f, 0.5f),
              "Pressure above the threshold opens the valve");
static_assert(pressureValve(true, true, true, 9.8f, 10.0f, 0.5f),
              "Pressure hysteresis keeps the valve open");
static_assert(!pressureValve(true, true, true, 9.4f, 10.0f, 0.5f),
              "Pressure below the hysteresis band closes the valve");
static_assert(!pressureValve(true, false, true, 50.0f, 10.0f, 0.5f),
              "Invalid pressure disables automatic output");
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
