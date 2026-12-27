#ifndef CONFIG_H
#define CONFIG_H

#include <cstddef>
#include <cstdint>

#include <freertos/FreeRTOS.h>

/**
 * FermentPreassureTool - Centralized Configuration
 * All hardware, sensor, and system constants in one place
 */

// ==================== HARDWARE PINS ====================
// Target two-fermenter wiring. The legacy firmware below still uses its own pins.
namespace PanelHardwareConfig {
  constexpr int TEMP_F1_PIN = 1;
  constexpr int TEMP_F2_PIN = 2;
  constexpr int I2C_SCL_PIN = 4;
  constexpr int I2C_SDA_PIN = 5;
  constexpr uint32_t I2C_CLOCK_HZ = 50000;
  constexpr int OUTPUT_ENABLE_PIN = 6;
  constexpr int OLED_F1_RESET_PIN = 7;
  constexpr int MIRROR_SCL_PIN = 8;
  constexpr int MIRROR_SDA_PIN = 9;
  constexpr int OLED_F1_CS_PIN = 10;
  constexpr int OLED_F1_MOSI_PIN = 11;
  constexpr int OLED_F1_SCK_PIN = 12;
  constexpr int OLED_F1_DC_PIN = 13;
  constexpr uint8_t PCF8574_ADDRESS = 0x20;
  constexpr uint8_t ADS1115_ADDRESS = 0x48;
  constexpr uint8_t FERMZILLA_SOLENOID_CHANNEL = 0;
  constexpr uint8_t FERMINATOR_SOLENOID_CHANNEL = 1;
  constexpr uint8_t FERMINATOR_POWER_CHANNEL = 2;
  constexpr uint8_t HEATER_CHANNEL = 3;
  constexpr uint8_t FERMINATOR_TEMP_UP_CHANNEL = 4;
  constexpr uint8_t FERMINATOR_TEMP_DOWN_CHANNEL = 5;
  constexpr uint8_t FERMINATOR_START_STOP_CHANNEL = 6;
  constexpr uint8_t FERMINATOR_FAN_CHANNEL = 7;
  constexpr uint8_t PRESSURE_F1_CHANNEL = 1;
  constexpr uint8_t PRESSURE_F2_CHANNEL = 0;
  constexpr uint32_t WATCHDOG_TIMEOUT_SECONDS = 5;
}

namespace PanelTemperatureConfig {
  constexpr char NVS_NAMESPACE[] = "temp-sensors";
  constexpr char INTERNAL_SENSOR_ADDRESS_KEY[] = "internal";
}

namespace HardwareConfig {
  // Solenoid relay control
  constexpr int SOLENOID_PIN = 6;

  // Pressure sensor (ADC)
  constexpr int ADC_PRESSURE_PIN = 1;  // ESP32-S3 ADC1_CH0

  // Temperature sensor (DS18B20 OneWire)
  constexpr int TEMP_SENSOR_PIN = 2;
}

// ==================== DISPLAY (OLED SSD1306) ====================
namespace DisplayConfig {
  constexpr int SCREEN_WIDTH = 128;
  constexpr int SCREEN_HEIGHT = 64;
  constexpr int OLED_RESET_PIN = -1;
  constexpr uint8_t OLED_I2C_ADDRESS = 0x3C;
  constexpr int OLED_I2C_SDA_PIN = 5;
  constexpr int OLED_I2C_SCL_PIN = 4;

  // Display layout coordinates (Y positions)
  constexpr int LAYOUT_Y_HOSTNAME = 0;
  constexpr int LAYOUT_Y_STATUS = 15;
  constexpr int LAYOUT_Y_IP = 20;
  constexpr int LAYOUT_Y_PRESSURE = 28;
  constexpr int LAYOUT_Y_TEMP = 35;
  constexpr int LAYOUT_Y_VOLTAGE = 42;
  constexpr int LAYOUT_Y_MANUAL = 52;

  // Display layout coordinates (X positions)
  constexpr int LAYOUT_X_LEFT = 0;
  constexpr int LAYOUT_X_CENTER = 85;
}

// Passive I2C monitor for the independent Ferminator OLED controller.
namespace OledMirrorConfig {
  constexpr bool SHOW_DEBUG_INFO = false;
  constexpr int I2C_SDA_PIN = 9;
  constexpr int I2C_SCL_PIN = 8;
  constexpr size_t CAPTURE_BUFFER_SIZE = 8192;
  constexpr unsigned int TASK_STACK_SIZE = 4096;
  constexpr int TASK_PRIORITY = 1;
  constexpr int TASK_CORE = 0;
}

namespace FerminatorButtonConfig {
  constexpr int TEMP_UP_PIN = 10;
  constexpr int TEMP_DOWN_PIN = 11;
  constexpr int START_STOP_PIN = 12;
  constexpr int FAN_SPEED_PIN = 13;
  constexpr uint32_t PRESS_MS = 200;
  constexpr uint32_t RELEASE_MS = 200;
}

// ==================== SENSOR CALIBRATION ====================
namespace SensorConfig {
  constexpr uint8_t PRESSURE_ADC_ESP32 = 0;
  constexpr uint8_t PRESSURE_ADC_ADS1115 = 1;

  constexpr uint8_t ADS1115_I2C_ADDRESS = 0x48;
  constexpr uint8_t ADS1115_PRESSURE_CHANNEL = 0;

  // DS18B20 disconnect sentinel handling
  constexpr float TEMP_DISCONNECTED_C = -127.0;
  constexpr float PRESSURE_DISCONNECTED_THRESHOLD_V = 0.3f;

  // Pressure sensor calibration
  constexpr float PRESSURE_OFFSET_DEFAULT = 0.515;  // Volts
  constexpr float PRESSURE_VOLTAGE_RANGE = 4.0;      // Volts (4.5V - 0.5V)
  constexpr float PRESSURE_MAX_PSI_DEFAULT = 100.0f; // PSI

  // Voltage divider
  constexpr float ADC_VOLTAGE_DIVIDER = 1.4545455;

  // Unit conversions
  constexpr float PSI_TO_BAR = 0.0689476;

  // ADC settings
  // Note: ADC types don't support constexpr, use direct enum values
  // ADC_ATTEN_DB_12 and ADC_WIDTH_BIT_12 are defined in ESP32 Arduino framework
  constexpr uint32_t ADC_VREF = 1100;  // mV
}

// ==================== SAMPLING & CONTROL ====================
namespace ControlConfig {
  // Median filter
  constexpr unsigned int MAX_MEDIAN_SAMPLES = 31;
  constexpr unsigned int MIN_MEDIAN_SAMPLES = 3;

  // Adaptive pressure filter defaults
  constexpr float DEFAULT_ADAPTIVE_ALPHA_MIN = 0.03f;
  constexpr float DEFAULT_ADAPTIVE_ALPHA_MAX = 0.70f;
  constexpr float DEFAULT_ADAPTIVE_DELTA_REF_PSI = 1.0f;
  constexpr float DEFAULT_ADAPTIVE_JITTER_DEADBAND_PSI = 0.05f;

  // Manual solenoid override timeout
  constexpr unsigned long MANUAL_OVERRIDE_TIMEOUT_MS = 10000;  // 10 seconds

  // Default sampling intervals (configurable via web UI)
  constexpr unsigned long DEFAULT_UPDATE_INTERVAL_MS = 200;
  constexpr unsigned int DEFAULT_MEDIAN_SAMPLE_COUNT = 5;
  constexpr unsigned long DEFAULT_MEDIAN_SAMPLE_DELAY_MS = 10;
  constexpr unsigned long DEFAULT_OLED_METRIC_SWITCH_SECONDS = 3;
}

// ==================== NETWORK & mDNS ====================
namespace NetworkConfig {
  constexpr const char* HOSTNAME = "ferment01";
    // HOSTNAME will be used as: WiFi.setHostname(HOSTNAME) and MDNS.begin(HOSTNAME)
  constexpr int WEBSERVER_PORT = 80;
  constexpr int MDNS_PORT = 53;

  // Serial communication
  constexpr unsigned long SERIAL_BAUD_RATE = 115200;
}

// ==================== CLOUD INTEGRATION ====================
namespace CloudConfig {
  // ThingSpeak
  constexpr const char* THINGSPEAK_SERVER = "api.thingspeak.com";
  constexpr int THINGSPEAK_PORT = 443;  // HTTPS
  constexpr unsigned long THINGSPEAK_DEFAULT_INTERVAL_SEC = 120;

  // Brewfather
  constexpr const char* BREWFATHER_SERVER = "log.brewfather.net";
  constexpr int BREWFATHER_PORT = 443;  // HTTPS
  constexpr unsigned long BREWFATHER_DEFAULT_INTERVAL_MIN = 15;

  // Custom HTTP
  constexpr int CUSTOM_HTTP_PORT_HTTP = 80;
  constexpr int CUSTOM_HTTP_PORT_HTTPS = 443;
  constexpr unsigned long CUSTOM_HTTP_DEFAULT_INTERVAL_SEC = 60;
  constexpr size_t CUSTOM_HTTP_MAX_SERVER_LEN = 64;
  constexpr size_t CUSTOM_HTTP_MAX_PATH_LEN = 128;
  constexpr size_t CUSTOM_HTTP_MAX_BODY_LEN = 512;
  constexpr size_t CUSTOM_HTTP_MAX_KEY_LEN = 128;
}

// ==================== FREERTOS TASK CONFIGURATION ====================
namespace TaskConfig {
  // Keep ADC/OneWire interrupt-masking work away from the capture ISR on core 1.
  constexpr int SENSOR_TASK_STACK_SIZE = 4096;
  constexpr int SENSOR_TASK_PRIORITY = 1;
  constexpr int SENSOR_TASK_CORE = 0;

  // Network task (Core 0)
  constexpr int NETWORK_TASK_STACK_SIZE = 8192;
  constexpr int NETWORK_TASK_PRIORITY = 1;
  constexpr int NETWORK_TASK_CORE = 0;

  // Mutex timeout
  const TickType_t MUTEX_TIMEOUT_TICKS = pdMS_TO_TICKS(100);
}

// ==================== PREFERENCES (NVS) ====================
namespace PreferencesConfig {
  constexpr const char* NVS_NAMESPACE_CONFIG = "config";
  constexpr const char* NVS_NAMESPACE_WIFI = "wifi";
  constexpr size_t NVS_MAX_KEY_LENGTH = 15;
}

#endif // CONFIG_H
