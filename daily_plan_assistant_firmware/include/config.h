#pragma once
#include <Arduino.h>

namespace Config {
// LCD: 16x2 HD44780, based on the uploaded hardware test sketch.
constexpr uint8_t LCD_RS = 17;
constexpr uint8_t LCD_EN = 18;
constexpr uint8_t LCD_D4 = 16;
constexpr uint8_t LCD_D5 = 15;
constexpr uint8_t LCD_D6 = 7;
constexpr uint8_t LCD_D7 = 6;
constexpr uint8_t LCD_BACKLIGHT = 5;
constexpr uint8_t LCD_CONTRAST = 4;
constexpr uint32_t LCD_PWM_HZ = 36000;
constexpr uint8_t LCD_PWM_BITS = 10;
constexpr uint8_t LCD_CONTRAST_PERCENT = 40;

// Buttons are wired GPIO -> button -> GND (active LOW).
constexpr uint8_t BUTTON_C = 9;
constexpr uint8_t BUTTON_D = 10;
constexpr uint16_t BUTTON_DEBOUNCE_MS = 35;

// Both relays are active LOW and are driven together as redundant wake-light outputs.
constexpr uint8_t RELAY_LEFT = 2;
constexpr uint8_t RELAY_RIGHT = 42;

// GPIO 1 is the existing tested PWM tone output connected to the amplifier AUX input.
constexpr uint8_t SPEAKER = 1;
constexpr uint8_t SPEAKER_PWM_BITS = 8;

// Time and locale.
constexpr char POSIX_TIMEZONE[] = "IRST-3:30"; // Shahrekord / Iran standard time, UTC+03:30
constexpr char NTP_1[] = "pool.ntp.org";
constexpr char NTP_2[] = "time.google.com";
constexpr char NTP_3[] = "time.cloudflare.com";
constexpr char WIFI_HOSTNAME[] = "daily-plan-assistant";


// Daily schedule, in minutes after midnight.
constexpr uint16_t WORK_CUTOFF = 16 * 60 + 5;
constexpr uint16_t RELAXATION_CUTOFF = 16 * 60 + 20;
constexpr uint16_t FLOW_B_START = 16 * 60 + 20;
constexpr uint16_t FLOW_C_START = 18 * 60 + 30;
constexpr uint16_t GYM_GATE = 16 * 60 + 30;
constexpr uint16_t HOME_TRIP_MINUTES = 30;
constexpr uint16_t START_BEFORE_FAJR = 30;
constexpr uint16_t RELAXATION_MINUTES = 90;
constexpr uint16_t POMODORO_MINUTES = 25;
constexpr uint16_t SHORT_BREAK_MINUTES = 5;
constexpr uint16_t LONG_BREAK_MINUTES = 25;
constexpr uint16_t CALL_LIMIT = 2;
constexpr uint16_t CALL_MINUTES = 25;
constexpr uint16_t MEAL_RECOMMENDED_MINUTES = 25;
constexpr uint16_t WAKE_STAGE_MINUTES = 5;

constexpr uint32_t STATE_MAGIC = 0x44504134; // "DPA4"
constexpr uint16_t STATE_VERSION = 1;
}
