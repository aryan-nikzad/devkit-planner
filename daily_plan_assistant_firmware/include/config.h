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
constexpr uint8_t LCD_BACKLIGHT = 5; // Active LOW: LOW = ON, HIGH = OFF
constexpr uint8_t LCD_CONTRAST = 4;
constexpr uint32_t LCD_PWM_HZ = 36000;
constexpr uint8_t LCD_PWM_BITS = 10;
constexpr uint8_t LCD_BACKLIGHT_PWM_BITS = 8; // 36 kHz from RC_FAST needs 8 bits.
constexpr uint8_t LCD_CONTRAST_PERCENT = 60;
constexpr uint32_t LCD_BACKLIGHT_PWM_HZ = 36000; // Above audible range to avoid amplifier whine.
constexpr uint8_t LCD_BACKLIGHT_PERCENT = 100;
constexpr uint8_t LCD_PEEK_BACKLIGHT_PERCENT = 20; // Locked-screen dim flash on a non-unlock key.
constexpr uint16_t LCD_PEEK_MS = 5000;             // Duration of the locked-screen dim flash.
constexpr uint32_t STARTUP_SCREEN_MAX_MS = 60000;  // Never keep boot UI lit forever.

// TTP223 touch-module outputs are LOW at rest and HIGH while touched.
constexpr uint8_t BUTTON_Y = 12;  // Yes / main action.
constexpr uint8_t BUTTON_Z = 13;  // No / alternate / back.
constexpr uint8_t BUTTON_CTRL = 14; // Ctrl/navigation and torch modifier.
constexpr uint8_t BUTTON_C = BUTTON_Z; // Internal compatibility alias for Z.
constexpr uint8_t BUTTON_D = BUTTON_Y; // Internal compatibility alias for Y.
constexpr uint8_t BUTTON_E = BUTTON_CTRL; // Internal compatibility alias for Ctrl.
constexpr uint8_t BUTTON_ACTIVE_LEVEL = HIGH;
constexpr uint8_t BUTTON_3 = BUTTON_CTRL; // Internal compatibility alias for Ctrl.
constexpr uint16_t BUTTON_DEBOUNCE_MS = 35;
constexpr uint16_t BUTTON_CHORD_WINDOW_MS = 180;
constexpr uint16_t BUTTON_TAP_MAX_MS = 650;
constexpr uint16_t REDO_CHORD_HOLD_MS = 2000;
constexpr uint32_t SOFT_RAMP_PWM_HZ = 50000; // Above hearing; works with RC_FAST.
constexpr uint16_t AMP_OFF_SETTLE_MS = 400; // Relay release and amplifier discharge.
constexpr uint16_t FLASHLIGHT_HOLD_MS = 5000;
constexpr uint16_t FLASHLIGHT_KEEP_HOLD_MS = 10000; // Keep holding: no auto-off.
constexpr uint16_t NO_SLEEP_CHORD_HOLD_MS = 3000; // Z+Y+Ctrl must all be held this long.
constexpr uint32_t FLASHLIGHT_AUTO_OFF_MS = 10UL * 60UL * 1000UL;
constexpr uint8_t HISTORY_CAPACITY = 24;
constexpr bool LIGHT_SLEEP_DEFAULT = true;
constexpr uint8_t LCD_BACKLIGHT_DEFAULT_PERCENT = 100;
constexpr uint8_t BUTTON_RGB_BRIGHTNESS = 32;
constexpr uint8_t BUTTON_RGB_LED_PIN = 48; // ESP32-S3 DevKitC-1 built-in addressable RGB LED.
constexpr bool LCD_CONTRAST_PWM_ENABLED = false;
// PWM remains available as an explicit runtime mode; direct GPIO mode is the
// persistent default and uses no LCD PWM peripheral.
constexpr bool LCD_BACKLIGHT_PWM_ENABLED = true;
constexpr uint8_t BUTTON_RGB_DEFAULT_Z_R = 0;
constexpr uint8_t BUTTON_RGB_DEFAULT_Z_G = 32;
constexpr uint8_t BUTTON_RGB_DEFAULT_Z_B = 32;

// Both relays are active LOW. One powers the amplifier, the other the wake light / flashlight.
constexpr uint8_t RELAY_AMP = 2;   // Active LOW amplifier power relay.
constexpr uint8_t RELAY_LIGHT = 42; // Active LOW wake-light relay.
constexpr uint8_t RELAY_LEFT = RELAY_AMP; // Compatibility alias.
constexpr uint8_t RELAY_RIGHT = RELAY_LIGHT; // Compatibility alias.

// GPIO 1 is the existing tested PWM tone output connected to the amplifier AUX input.
constexpr uint8_t SPEAKER = 1;
constexpr uint8_t SPEAKER_PWM_BITS = 10;
constexpr uint8_t SPEAKER_VOLUME_PERCENT = 30; // Default AUX input amplitude; adjustable from UART.
constexpr bool AUDIO_SAFEGUARD_DEFAULT = false; // Development night guard; off by default, persisted in Preferences.
constexpr uint8_t AUDIO_SAFEGUARD_MAX_PERCENT = 1;
constexpr uint16_t DIDIDI_FREQUENCY_HZ = 1600;
constexpr uint16_t DIDIDI_REPEAT_COUNT = 12;
constexpr uint16_t DIDIDI_TONE_MS = 100;
constexpr uint16_t DIDIDI_SHORT_PAUSE_MS = 25;
constexpr uint8_t DIDIDI_VOLUME_PERCENT = 30;
constexpr uint16_t DIDIDI_LONG_EVERY = 3; // Insert one long pause after every three short pauses.
constexpr uint16_t DIDIDI_LONG_PAUSE_MS = 500;

// Time and locale.
// Prayer times are calculated on the device. Set true to use pre-made CSV files
// instead: copy them from prayer_csv_backup/ to data/ and run "uploadfs".
constexpr bool USE_PREMADE_CSV = false;
constexpr uint8_t PRAYER_YEARS_KEPT = 5; // Current year plus the next four.

// Default place until you choose another one over UART.
constexpr char DEFAULT_CITY[] = "Shahr-e Kord";
constexpr char DEFAULT_COUNTRY[] = "IR";
constexpr char DEFAULT_TIMEZONE[] = "<+0330>-3:30";
constexpr double DEFAULT_LATITUDE = 32.3261;
constexpr double DEFAULT_LONGITUDE = 50.8572;
// Iran, Asia, and independent international NTP fallback groups.
constexpr char NTP_IR_1[] = "0.ir.pool.ntp.org";
constexpr char NTP_IR_2[] = "1.ir.pool.ntp.org";
constexpr char NTP_IR_3[] = "2.ir.pool.ntp.org";
constexpr char NTP_ASIA_1[] = "0.asia.pool.ntp.org";
constexpr char NTP_ASIA_2[] = "1.asia.pool.ntp.org";
constexpr char NTP_ASIA_3[] = "2.asia.pool.ntp.org";
constexpr char NTP_WORLD_1[] = "time.google.com";
constexpr char NTP_WORLD_2[] = "time.cloudflare.com";
constexpr char NTP_WORLD_3[] = "time.windows.com";
constexpr char NTP_WORLD_ALT_1[] = "time.apple.com";
constexpr char NTP_WORLD_ALT_2[] = "ntp.ubuntu.com";
constexpr char NTP_WORLD_ALT_3[] = "pool.ntp.org";
constexpr uint8_t WIFI_RETRIES_BEFORE_PROMPT = 3;
constexpr uint8_t NTP_ROUNDS_BEFORE_PROMPT = 3;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 12000;
constexpr uint32_t NTP_GROUP_TIMEOUT_MS = 6000;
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
constexpr uint8_t DAY_LOG_SIZE = 10; // Dates on which the device was used.

constexpr uint32_t STATE_MAGIC = 0x44504134; // "DPA4"
constexpr uint16_t STATE_VERSION = 2;
}
