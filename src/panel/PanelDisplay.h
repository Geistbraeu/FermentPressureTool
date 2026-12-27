#ifndef PANEL_DISPLAY_H
#define PANEL_DISPLAY_H

#include "panel/PanelState.h"
#include <Adafruit_SH110X.h>
#include <Fonts/FreeMono9pt7b.h>
#include <math.h>
#include <stdio.h>

namespace PanelDisplay {
constexpr int16_t WIDTH = 128;
constexpr int16_t HEIGHT = 128;
constexpr int16_t STATUS_ROW_HEIGHT = 16;
constexpr int16_t METRIC_COLUMN_WIDTH = WIDTH / 2;

inline void drawHeaterIcon(Adafruit_SH1107& oled) {
  constexpr int16_t kWaveX[] = {108, 112, 116};
  constexpr int16_t kWaveOffset[] = {0, 1, 1, 0, -1, -1, 0};
  for (int16_t baseX : kWaveX) {
    for (int16_t segment = 0; segment < 6; ++segment) {
      const int16_t y = 2 + segment * 2;
      oled.drawLine(baseX + kWaveOffset[segment], y,
                    baseX + kWaveOffset[segment + 1], y + 2, SH110X_WHITE);
    }
  }
}

inline void drawCentered(Adafruit_SH1107& oled, int16_t columnX, int16_t y,
                         const String& text) {
  int16_t x1, y1;
  uint16_t width, height;
  oled.getTextBounds(text, 0, y, &x1, &y1, &width, &height);
  oled.setCursor(columnX + (METRIC_COLUMN_WIDTH - static_cast<int16_t>(width)) / 2 - x1, y);
  oled.print(text);
}

inline void drawMetric(Adafruit_SH1107& oled, int16_t columnX, const char* label,
                       const char* unit, bool showSetpoint, bool enabled, float setpoint,
                       bool valid, float current, unsigned int precision) {
  oled.setTextSize(1);
  oled.setCursor(columnX + 2, STATUS_ROW_HEIGHT + 4);
  oled.print(label);
  if (showSetpoint) {
    oled.setFont(&FreeMono9pt7b);
    drawCentered(oled, columnX, STATUS_ROW_HEIGHT + 31,
                 enabled ? String(setpoint, precision) : String("--"));
    oled.setFont(nullptr);
  }
  oled.setTextSize(2);
  drawCentered(oled, columnX, STATUS_ROW_HEIGHT + 40,
               valid ? String(current, precision) : String("--"));
  oled.setTextSize(1);
  oled.setFont(&FreeMono9pt7b);
  drawCentered(oled, columnX, STATUS_ROW_HEIGHT + 75, String(unit));
  oled.setFont(nullptr);
}

inline void draw(Adafruit_SH1107& oled, const Panel::Snapshot& snapshot, uint8_t channel,
                 uint8_t displayIndex, const String& ipAddress, float controllerTemperatureC,
                 float cabinetTemperatureC, bool cabinetTemperatureValid) {
  if (!snapshot.displayEnabled[displayIndex]) return;
  const auto& c = snapshot.channel[channel];
  oled.clearDisplay();
  oled.setTextColor(SH110X_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 4);
  oled.print(channel ? "Fermenter 2" : "Fermenter 1");
  if (channel) {
    if (c.heaterOn) drawHeaterIcon(oled);
  } else {
    char text[16];
    if (isfinite(controllerTemperatureC))
      snprintf(text, sizeof(text), "MCU %.1fC", controllerTemperatureC);
    else snprintf(text, sizeof(text), "MCU --");
    int16_t x1, y1;
    uint16_t width, height;
    oled.getTextBounds(text, 0, 4, &x1, &y1, &width, &height);
    oled.setCursor(WIDTH - width, 4);
    oled.print(text);
  }
  oled.drawFastHLine(0, STATUS_ROW_HEIGHT - 1, WIDTH, SH110X_WHITE);
  drawMetric(oled, 0, "TEMP C", "C", channel != 0, c.settings.enabled,
             c.settings.temperatureC, c.temperatureValid, c.temperatureC, 1);
  drawMetric(oled, METRIC_COLUMN_WIDTH, "PRESS bar", "bar", true, c.settings.enabled,
             c.settings.pressureBar, c.pressureValid, c.pressureBar, 2);
  oled.drawFastVLine(METRIC_COLUMN_WIDTH - 1, STATUS_ROW_HEIGHT,
                     HEIGHT - 2 * STATUS_ROW_HEIGHT, SH110X_WHITE);
  const char* faults[3];
  uint8_t faultCount = 0;
  if (snapshot.outputFault)
    faults[faultCount++] = snapshot.pcfFault ? "PCF ERROR" : "OUTPUT FAULT";
  if (snapshot.adsFault) faults[faultCount++] = "ADS ERROR";
  if (snapshot.displayI2cChecked && snapshot.displayI2cFault)
    faults[faultCount++] = "I2C OLED ERROR";
  if (faultCount) {
    const char* message = faults[(millis() / 3000) % faultCount];
    oled.fillRect(0, 96, WIDTH, 15, SH110X_WHITE);
    oled.setTextSize(1);
    oled.setTextColor(SH110X_BLACK);
    drawCentered(oled, 32, 100, String(message));
    oled.setTextColor(SH110X_WHITE);
  }
  oled.drawFastHLine(0, HEIGHT - STATUS_ROW_HEIGHT, WIDTH, SH110X_WHITE);
  oled.setCursor(0, HEIGHT - STATUS_ROW_HEIGHT + 4);
  oled.print(ipAddress);
  if (!channel) {
    char text[8];
    if (!cabinetTemperatureValid) snprintf(text, sizeof(text), "--.-C");
    else if (cabinetTemperatureC < -9.9f || cabinetTemperatureC >= 99.95f)
      snprintf(text, sizeof(text), "%.0fC", cabinetTemperatureC);
    else snprintf(text, sizeof(text), "%.1fC", cabinetTemperatureC);
    int16_t x1, y1;
    uint16_t width, height;
    oled.getTextBounds(text, 0, 0, &x1, &y1, &width, &height);
    oled.setCursor(WIDTH - width, HEIGHT - STATUS_ROW_HEIGHT + 4);
    oled.print(text);
  }
  oled.display();
}
}

#endif
