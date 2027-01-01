#include "device/FermenterControl.h"
#include "panel/SettingsLimits.h"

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
static_assert(heaterMeasurementValid(false, true, 2999, 1000),
              "A running heater tolerates a brief failed reading");
static_assert(heaterMeasurementValid(false, true, 3000, 1000),
              "The last good temperature is usable for two seconds");
static_assert(!heaterMeasurementValid(false, true, 3001, 1000),
              "Repeated failures expire two seconds after the last good reading");
static_assert(!heaterMeasurementValid(false, false, 1001, 1000),
              "An invalid reading cannot start the heater");
static_assert(heaterMeasurementValid(true, false, 3001, 3001),
              "A recovered sensor can start the heater normally");
static_assert(heaterMeasurementValid(false, true, 1899, 0xffffff9bu),
              "The heater grace period survives timer wrap");
static_assert(!heaterMeasurementValid(false, true, 1900, 0xffffff9bu),
              "The heater grace period expires across timer wrap");
static_assert(heater(true,
                     Panel::safeHeaterTemperature(
                         heaterMeasurementValid(false, true, 2500, 1000), 18.0f, 18.0f),
                     true, 18.0f, 20.0f, 0.5f, false),
              "A failed reading preserves an active heater during the grace period");
static_assert(!heater(true,
                      Panel::safeHeaterTemperature(
                          heaterMeasurementValid(false, true, 3001, 1000), 18.0f, 18.0f),
                      true, 18.0f, 20.0f, 0.5f, false),
              "An expired reading stops the heater even during its switching interval");
static_assert(!heater(true,
                      Panel::safeHeaterTemperature(
                          heaterMeasurementValid(true, true, 1000, 1000), 30.0f, 29.0f),
                      true, 29.0f, 30.0f, 0.5f, false),
              "Raw overtemperature stops the heater immediately");
static_assert(!heater(true,
                      Panel::safeHeaterTemperature(
                          heaterMeasurementValid(true, true, 1000, 1000), 29.0f, 30.0f),
                      true, 30.0f, 30.0f, 0.5f, false),
              "Adjusted overtemperature stops the heater immediately");
static_assert(!heater(false,
                      Panel::safeHeaterTemperature(
                          heaterMeasurementValid(false, true, 1001, 1000), 18.0f, 18.0f),
                      true, 18.0f, 20.0f, 0.5f, false),
              "Disabling control stops the heater despite the grace period");
static_assert(fresh(true, 5, 0xfffffff0u, 21),
              "Measurement age must survive timer wrap");
static_assert(!fresh(true, 6, 0xfffffff0u, 21),
              "Expired measurements are invalid");
static_assert(!fresh(false, 0, 0, 100), "A failed reading is never fresh");
