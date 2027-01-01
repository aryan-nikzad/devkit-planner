#include <Arduino.h>
#include <LiquidCrystal.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <esp_sleep.h>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/usb_serial_jtag_reg.h>
#include <esp32-hal-periman.h>
#include <math.h>
#include <time.h>
#include <sys/time.h>
#include <vector>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

#include <cstring>
#include <algorithm>
#include "config.h"
#include "prayer_times.h"
#include "prayer_service.h"
#include "prayer_calc.h"
#include "cities.h"
#include "music.h"
#include "pc_audio.h"
#include "plan.h"
#include <esp_rom_crc.h>

#if __has_include("secrets.h")
  #include "secrets.h"
#else
  #define WIFI_SSID ""
  #define WIFI_PASSWORD ""
#endif

// -----------------------------------------------------------------------------
// Hardware
// -----------------------------------------------------------------------------
LiquidCrystal lcd(Config::LCD_RS, Config::LCD_EN,
                  Config::LCD_D4, Config::LCD_D5,
                  Config::LCD_D6, Config::LCD_D7);
Preferences preferences;
PrayerService prayerTimes;
bool travelMode = false;       // No alarms, no steps; shows the time.
uint8_t menuPage = 0;          // UART setup menu page, 0 = closed.
uint32_t lastUartInputMs = 0;
bool uartUsed = false;
bool powerSave = true;         // Experimental power saving (saved setting).
uint32_t loopRestMs();
bool timerBlocksSleep();
bool clockOnlyMode = false;    // Routine paused, the device is only a clock.
bool persistentClock = false;  // Big clock until the next event.
bool dimAlways = false;        // Z+Y hold: backlight stays at 20 %.
bool dimApplied = false;
bool dimChordFired = false;
uint32_t dimHoldSinceMs = 0;
uint8_t panelShown = 0;        // Clock / message / finger animation on screen.
void endPersistentClock();
void servicePanel();
void loadCustomCharacters();
String longDate(int32_t key);
void setTravelMode(bool enabled);
void startGateWait();
void printDayPlan(int32_t dateKey);

// Settings and runtime flags added on top of V4.
enum ClockScreen : uint8_t { CLOCK_SCREEN_DIM = 0, CLOCK_SCREEN_FULL, CLOCK_SCREEN_OFF };
uint8_t clockScreenMode = CLOCK_SCREEN_DIM;
bool clockAutoEnd = false;
uint8_t wakeOrder[5] = {0, 1, 2, 3, 4};
bool softStartEnabled = true; // GPIO 1 slides between 0 V and mid-level around music.
bool riseEnabled = true;      // Morning alarm dididi gets louder gradually.
uint8_t riseMinPercent = 5;
uint8_t riseMaxPercent = 30;
uint16_t riseSeconds = 120;
bool wakeMusicFailed = false;
bool musicTestActive = false;
constexpr uint32_t ROUTINE_ALARM_MS = 5UL * 60UL * 1000UL;
bool routineAlarmSilenced = false;
uint32_t routineAlarmStartMs = 0;
uint32_t sleepRoutineSinceEpoch = 0;
bool settingsOpen = false;
constexpr uint32_t SETTINGS_TIMEOUT_MS = 30000;
constexpr uint16_t SETTINGS_HOLD_MS = 5000;
constexpr uint16_t DONE_MS = 700;
constexpr char MUSIC_PATH[] = "/music.mp3";
uint32_t doneUntilMs = 0;  // "Done" confirmation on screen.
bool inputLocked = false;  // Ignore pads until all are released.
uint32_t lastTouchMs = 0;
uint32_t settingsHoldSinceMs = 0;
bool watchdogArmed = false;
void openSettingsMenu();
void closeSettingsMenu();
void serviceSettingsMenu();
void stopMusic();
void onClockCorrected(time_t previous);
bool requestClockSync();
void wakeAlarmStart(uint32_t elapsedSeconds);
void runStartupSystemTest();

// PC speaker mode (speaker.inc).
bool speakerMode = false;    // This start is a USB sound card, without serial port.
bool speakerAlarms = true;   // Saved: the routine and alarms run in speaker mode.
bool pcOwnsPin = false;      // PC audio holds GPIO 1.
uint32_t deviceSoundMs = 0;  // Last time a device sound needed the pin.
uint32_t pcAmpOffMs = 0;
void enterSpeakerMode();
void exitSpeakerMode();
void setSpeakerAlarms(bool enabled);
void writeSpeakerScreen();
void releasePcAudio();
bool routinePaused() { return speakerMode && !speakerAlarms; }
uint32_t baseCpuMhz() { return speakerMode ? 160 : 80; }

void feedWatchdog() {
  if (watchdogArmed) esp_task_wdt_reset();
}

// Restarts a frozen device after 30 s; progress is restored as after a power cut.
void startWatchdog() {
  esp_task_wdt_config_t config{};
  config.timeout_ms = 30000;
  config.idle_core_mask = 1;
  config.trigger_panic = true;
  if (esp_task_wdt_reconfigure(&config) == ESP_OK && esp_task_wdt_add(nullptr) == ESP_OK) watchdogArmed = true;
  else Serial.println("[watchdog] Could not be started.");
}

// The RGB LED is written only when its colour changes.
void setRgb(uint8_t r, uint8_t g, uint8_t b) {
  static uint32_t shown = UINT32_MAX;
  const uint32_t wanted = (static_cast<uint32_t>(r) << 16) | (g << 8) | b;
  if (wanted == shown) return;
  shown = wanted;
  rgbLedWrite(Config::BUTTON_RGB_LED_PIN, r, g, b);
}

// Arduino-ESP32 2.x and 3.x LEDC compatibility.
constexpr uint8_t LCD_PWM_CHANNEL = 0;
constexpr uint8_t SPEAKER_PWM_CHANNEL = 1;
constexpr uint8_t BACKLIGHT_PWM_CHANNEL = 2;
bool speakerAttached = false;
bool speakerPinQuiet = true;
bool amplifierOn = false;
uint32_t amplifierShutdownAtMs = 0;
uint8_t speakerVolumePercent = Config::SPEAKER_VOLUME_PERCENT;
constexpr uint8_t NO_AUDIO_VOLUME_OVERRIDE = 255;
uint8_t speakerVolumeOverridePercent = NO_AUDIO_VOLUME_OVERRIDE;
bool audioSafeguardEnabled = Config::AUDIO_SAFEGUARD_DEFAULT;
uint16_t speakerCurrentFrequency = 0;

uint8_t effectiveAudioVolumePercent() {
  uint8_t requested = speakerVolumeOverridePercent == NO_AUDIO_VOLUME_OVERRIDE
      ? speakerVolumePercent : speakerVolumeOverridePercent;
  if (audioSafeguardEnabled && requested > Config::AUDIO_SAFEGUARD_MAX_PERCENT) {
    requested = Config::AUDIO_SAFEGUARD_MAX_PERCENT;
  }
  return requested;
}

bool pwmAttachPin(uint8_t pin, uint8_t channel, uint32_t frequency, uint8_t resolution) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  return ledcAttach(pin, frequency, resolution);
#else
  double actualFrequency = ledcSetup(channel, frequency, resolution);
  if (actualFrequency <= 0.0) return false;
  ledcAttachPin(pin, channel);
  return true;
#endif
}

void pwmWriteDuty(uint8_t pin, uint8_t channel, uint32_t duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  ledcWrite(pin, duty);
#else
  (void)pin;
  ledcWrite(channel, duty);
#endif
}

void pwmWriteToneCompat(uint8_t pin, uint8_t channel, uint32_t frequency) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  ledcWriteTone(pin, frequency);
#else
  (void)pin;
  ledcWriteTone(channel, frequency);
#endif
}

uint32_t pwmChangeFrequencyCompat(uint8_t pin, uint8_t channel, uint32_t frequency, uint8_t resolution) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  return ledcChangeFrequency(pin, frequency, resolution);
#else
  (void)pin;
  return ledcChangeFrequency(channel, frequency, resolution);
#endif
}

void pwmDetachPin(uint8_t pin, uint8_t channel) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  ledcWrite(pin, 0);
  ledcDetach(pin);
#else
  (void)pin;
  ledcWrite(channel, 0);
  ledcDetachPin(pin);
#endif
}

void wakeLight(bool enabled) {
  const uint8_t level = enabled ? LOW : HIGH; // Both relay modules are active LOW.
  digitalWrite(Config::RELAY_LIGHT, level);
}

void setWakeRelay(uint8_t pin, bool enabled) {
  digitalWrite(pin, enabled ? LOW : HIGH); // Relay modules are active LOW.
  if (pin == Config::RELAY_AMP) amplifierOn = enabled;
}

// Start the 2 s amplifier-off delay once; repeated calls must not postpone it.
void scheduleAmplifierOff() {
  if (amplifierOn && amplifierShutdownAtMs == 0) {
    amplifierShutdownAtMs = millis() + 2000;
    if (amplifierShutdownAtMs == 0) amplifierShutdownAtMs = 1;
  }
}

void serviceAmplifierShutdown() {
  if (amplifierShutdownAtMs != 0 &&
      static_cast<int32_t>(millis() - amplifierShutdownAtMs) >= 0) {
    setWakeRelay(Config::RELAY_AMP, false);
    amplifierShutdownAtMs = 0;
  }
}

// Apply the requested amplitude by varying PWM pulse width. The AUX input is
// AC-coupled; this attenuates the tone's fundamental before it reaches the amp.
void speakerApplyVolume() {
  Music::setVolume(effectiveAudioVolumePercent());
  if (!speakerAttached || speakerCurrentFrequency == 0) return;
  const uint32_t maxDuty = (1UL << Config::SPEAKER_PWM_BITS) - 1UL;
  const uint8_t effectiveVolume = effectiveAudioVolumePercent();
  if (effectiveVolume == 0) {
    pwmWriteDuty(Config::SPEAKER, SPEAKER_PWM_CHANNEL, 0);
    return;
  }

  const float amplitude = static_cast<float>(effectiveVolume) / 100.0f;
  const float dutyRatio = asinf(amplitude) / 3.14159265358979323846f;
  uint32_t duty = static_cast<uint32_t>(dutyRatio * maxDuty + 0.5f);
  if (duty > maxDuty / 2UL) duty = maxDuty / 2UL;
  pwmWriteDuty(Config::SPEAKER, SPEAKER_PWM_CHANNEL, duty);
}

void speakerSilence() {
  speakerCurrentFrequency = 0;
  if (pcOwnsPin) return;  // Nothing of ours is sounding.
  if (speakerAttached) pwmWriteDuty(Config::SPEAKER, SPEAKER_PWM_CHANNEL, 0);
  else digitalWrite(Config::SPEAKER, LOW);
  scheduleAmplifierOff();
}

void releaseSpeakerTone() {
  if (speakerAttached) {
    pwmWriteDuty(Config::SPEAKER, SPEAKER_PWM_CHANNEL, 0);
    pwmDetachPin(Config::SPEAKER, SPEAKER_PWM_CHANNEL);
    speakerAttached = false;
  }
  speakerCurrentFrequency = 0;
}

// Cuts amplifier power and waits for it to die, so the level step on GPIO 1
// when audio stops or starts is not amplified (it caused restarts).
void cutAmplifier() {
  amplifierShutdownAtMs = 0;
  if (!amplifierOn) return;
  setWakeRelay(Config::RELAY_AMP, false);
  delay(Config::AMP_OFF_SETTLE_MS);
}

// Moves GPIO 1 between 0 V and about 1.65 V (the PDM silence level) in 0.5 s.
void rampSpeakerLevel(bool up) {
  if (!ledcAttach(Config::SPEAKER, Config::SOFT_RAMP_PWM_HZ, 8)) return;
  for (int step = 0; step <= 50; ++step) {
    ledcWrite(Config::SPEAKER, 128 * (up ? step : 50 - step) / 50);
    delay(10);
  }
  ledcDetach(Config::SPEAKER);
}

void rampSpeakerUp() { rampSpeakerLevel(true); }

// Gives GPIO 1 back. The amplifier is off before the level changes.
void releasePcAudio() {
  deviceSoundMs = millis() == 0 ? 1 : millis();
  if (!pcOwnsPin) return;
  cutAmplifier();
  // It may have been switched off only a moment ago.
  while (millis() - pcAmpOffMs < Config::AMP_OFF_SETTLE_MS) delay(10);
  PcAudio::closeOutput();
  if (softStartEnabled) rampSpeakerLevel(false);
  else gpio_reset_pin(static_cast<gpio_num_t>(Config::SPEAKER));
  pinMode(Config::SPEAKER, OUTPUT);
  digitalWrite(Config::SPEAKER, LOW);
  speakerPinQuiet = true;
  pcOwnsPin = false;
}

void acquirePcAudio() {
  static uint32_t failedMs = 0;
  if (failedMs != 0 && millis() - failedMs < 5000) return;
  cutAmplifier();
  releaseSpeakerTone();
  if (!PcAudio::openOutput(Config::SPEAKER, softStartEnabled ? rampSpeakerUp : nullptr)) {
    pinMode(Config::SPEAKER, OUTPUT);
    digitalWrite(Config::SPEAKER, LOW);
    failedMs = millis();
    return;
  }
  failedMs = 0;
  pcOwnsPin = true;
  speakerPinQuiet = false;
  pcAmpOffMs = millis();
}

void stopMusic() {
  musicTestActive = false;
  if (!Music::active()) return;
  Music::setVolume(0);
  cutAmplifier();
  Music::stop();
  if (softStartEnabled) rampSpeakerLevel(false);
  else gpio_reset_pin(static_cast<gpio_num_t>(Config::SPEAKER));
  pinMode(Config::SPEAKER, OUTPUT);
  digitalWrite(Config::SPEAKER, LOW);
  speakerPinQuiet = true;
  setCpuFrequencyMhz(baseCpuMhz());
}

bool startMusic() {
  releasePcAudio();
  cutAmplifier();
  releaseSpeakerTone();
  setCpuFrequencyMhz(240); // Decoding needs headroom; back to 80 MHz afterwards.
  if (!Music::start(Config::SPEAKER, MUSIC_PATH, effectiveAudioVolumePercent(),
                    softStartEnabled ? rampSpeakerUp : nullptr)) {
    setCpuFrequencyMhz(baseCpuMhz());
    return false;
  }
  speakerPinQuiet = false;
  delay(150); // Let the output level settle before the amplifier is powered.
  setWakeRelay(Config::RELAY_AMP, true);
  return true;
}

bool startMusicTest() {
  if (!startMusic()) return false;
  musicTestActive = true;
  return true;
}

void speakerTone(uint16_t frequency) {
  stopMusic(); // Only one sound at a time.
  if (frequency == 0 || effectiveAudioVolumePercent() == 0) {
    speakerSilence();
    return;
  }
  releasePcAudio();
  setWakeRelay(Config::RELAY_AMP, true);
  amplifierShutdownAtMs = 0;
  speakerPinQuiet = false;
  if (!speakerAttached) {
    if (!pwmAttachPin(Config::SPEAKER, SPEAKER_PWM_CHANNEL, frequency, Config::SPEAKER_PWM_BITS)) {
      pinMode(Config::SPEAKER, OUTPUT);
      digitalWrite(Config::SPEAKER, LOW);
      Serial.println("[audio] PWM attach failed on speaker GPIO.");
      return;
    }
    speakerAttached = true;
  } else if (pwmChangeFrequencyCompat(Config::SPEAKER, SPEAKER_PWM_CHANNEL,
                                      frequency, Config::SPEAKER_PWM_BITS) == 0) {
    speakerSilence();
    Serial.println("[audio] PWM frequency change failed.");
    return;
  }

  speakerCurrentFrequency = frequency;
  speakerApplyVolume();
}

void speakerStop() {
  if (pcOwnsPin) {  // No tone or music can be active; leave the PC audio alone.
    speakerVolumeOverridePercent = NO_AUDIO_VOLUME_OVERRIDE;
    return;
  }
  stopMusic();
  cutAmplifier(); // Does nothing when the amplifier is already off.
  releaseSpeakerTone();
  speakerVolumeOverridePercent = NO_AUDIO_VOLUME_OVERRIDE;
  // Startup/idle states call speakerStop() from the scheduler. Keep the quiet
  // GPIO configuration idempotent so it does not reconfigure GPIO 1 every loop
  // and inject switching noise into the amplifier input.
  if (!speakerPinQuiet) {
    pinMode(Config::SPEAKER, OUTPUT);
    digitalWrite(Config::SPEAKER, LOW);
    speakerPinQuiet = true;
  }
}

void setAudioSafeguard(bool enabled) {
  audioSafeguardEnabled = enabled; // The cap is applied on output, so your volume is kept.
  speakerApplyVolume();

  const size_t written = preferences.putBool("audio_guard_v2", enabled);
  if (written == 0) {
    Serial.printf("[audio] Safeguard %s in RAM, but saving to Preferences failed.\n",
                  enabled ? "enabled" : "disabled");
  } else {
    Serial.printf("[audio] Safeguard %s and saved. Maximum output: %u%%.\n",
                  enabled ? "ENABLED" : "DISABLED",
                  enabled ? Config::AUDIO_SAFEGUARD_MAX_PERCENT : 100);
  }
}

// -----------------------------------------------------------------------------
// Application state and persisted data
// -----------------------------------------------------------------------------
enum class State : uint16_t {
  SLEEP_SCREEN = 0,
  START_PROMPT,
  RESUME_PROMPT,
  RESUME_STEP,
  WAKE_ALARM,

  SHOWER,
  GET_READY,
  WAIT_FAJR,
  FAJR_PRAYER,
  GYM_CLOTHES_RECHECK,
  GO_NATURE,
  RELAX_TIMER,
  RELAX_ALARM,
  RETURN_HOME_AFTER_RELAX,

  ORG_QUESTION,
  ORG_START,
  MASTER_ENTRY,
  MASTER_REVIEW_GOAL,
  MASTER_REVIEW_HORIZONS,
  MASTER_REVIEW_HORIZON_CURRENT,
  MASTER_MARK_HORIZON_DONE,
  MASTER_MILESTONES,
  MASTER_WRITE_MILESTONES,
  MASTER_REVIEW_MILESTONE_CURRENT,
  MASTER_MARK_MILESTONE_DONE,
  MASTER_TASKS,
  MASTER_WRITE_TASKS,
  MASTER_BUILD_0,
  MASTER_BUILD_1,
  MASTER_BUILD_2,
  MASTER_BUILD_3,
  MASTER_BUILD_4,
  MASTER_BUILD_5,
  MASTER_BUILD_6,
  MASTER_BUILD_7,
  MASTER_SUCCESS,
  MASTER_WALL_1,
  MASTER_WALL_2,
  MASTER_WALL_3,

  WORK_PRECHECK,
  WORK_START,
  POMO_TIMER,
  POMO_ALARM,
  POMO_BREAK,

  PRAYER_PROMPT,
  LUNCH_ASK,
  LUNCH_FOOD,
  LUNCH_COOK,
  LUNCH_START_EAT,
  LUNCH_EAT,

  FLOWB_HOME_OUTSIDE,
  FLOWB_GYM_CLOTHES,
  FLOWB_CHANGE_GYM,
  PREP_BATH,
  PREP_CLOTHES,
  GO_PARK,
  WAIT_GATE,
  CALL_ASK,
  CALL_TIMER,
  CALL_BREAK,
  CALL_ALARM,
  CALL_AGAIN,
  VENUE_START,
  GYM_TIMER,
  GYM_ALARM,
  GYM_BREAK,
  GYM_CONTINUE,
  RETURN_HOME_AFTER_GYM,

  EVENING_HOME,
  EVENING_PRAY_QUESTION,
  DINNER_ASK,
  DINNER_FOOD,
  DINNER_COOK,
  DINNER_START_EAT,
  DINNER_EAT,

  SLEEP_STEP_1,
  SLEEP_STEP_2,
  SLEEP_STEP_3,
  SLEEP_STEP_4,
  SLEEP_STEP_5,
  SLEEP_STEP_6,
  FINAL_PRAYER_WAIT,
  DONE_SLEEP,
  CHECKLIST  // A step of a list in the plan.
};

enum class Location : uint8_t { HOME = 0, OUTSIDE = 1 };
enum class WorkContext : uint8_t { ORGANIZE = 0, NORMAL_WORK = 1 };
enum class MealContext : uint8_t { NONE = 0, LUNCH = 1, DINNER = 2 };
enum class TimerMode : uint8_t { NONE = 0, COUNTDOWN, COUNT_UP, CLOCK_WAIT };

enum ProgressFlag : uint32_t {
  PF_DAY_STARTED       = 1UL << 0,
  PF_WAKE_COMPLETE     = 1UL << 1,
  PF_RELAX_COMPLETE    = 1UL << 2,
  PF_RETURNED_HOME_AM  = 1UL << 3,
  PF_ORGANIZE_COMPLETE = 1UL << 4,
  PF_MASTER_COMPLETE   = 1UL << 5,
  PF_WORK_OVER         = 1UL << 6,
  PF_GYMLIB_COMPLETE   = 1UL << 7,
  PF_RETURNED_HOME_PM  = 1UL << 8,
  PF_SLEEP_COMPLETE    = 1UL << 9,
  PF_SHOWER_COMPLETE   = 1UL << 10,
  PF_LIST_BEFORE_WORK  = 1UL << 11,
  PF_LIST_EVENING      = 1UL << 12
};

struct SavedState {
  uint32_t magic;
  uint16_t version;
  uint16_t state;
  uint16_t nextD;
  uint16_t nextC;
  uint16_t interruptedState;
  uint16_t interruptedNextD;
  uint32_t dateKey;
  uint32_t flags;
  uint32_t lastSavedEpoch;
  uint8_t prayerDone;
  uint8_t callsDone;
  uint8_t workSessionsDone;
  uint8_t location;
  uint8_t lunchDecision;  // 0 unknown, 1 no, 2 yes
  uint8_t lunchEaten;
  uint8_t dinnerDecision; // 0 unknown, 1 no, 2 yes
  uint8_t dinnerEaten;
  uint8_t reserved[6];
};

SavedState saved{};
State state = State::SLEEP_SCREEN;
State prayerReturnState = State::SLEEP_SCREEN;
State afterPomodoroBreak = State::WORK_PRECHECK;
State recoveryState = State::SLEEP_SCREEN;
State recoveryNextD = State::SLEEP_SCREEN;
Location locationState = Location::HOME;
WorkContext workContext = WorkContext::NORMAL_WORK;
MealContext mealContext = MealContext::NONE;
TimerMode timerMode = TimerMode::NONE;

bool clockReady = false;
bool wifiReady = false;
bool wifiAutoShutdown = true; // Persisted: power Wi-Fi off after boot-time clock sync.
bool preferencesReady = false;
bool lightSleepEnabled = Config::LIGHT_SLEEP_DEFAULT;
bool bootedBeforeFajr = false;
bool wakeAlarmActive = false;
bool startWindowCountdown = false;
bool pendingEveningResume = false;
State pendingEveningResumeTarget = State::DINNER_ASK;
bool eveningPrayerAllowed = false; // RAM-only by specification
bool prayerCheckActive = false;
bool inFlowB = false;
bool callEndedDuringBreak = false;
bool callWasForcedToStop = false;
bool relaxWillSkipHome = false;
bool wakeClothesAreGymSuit = false;
bool displayDirty = true;
bool timerDisplayDirty = true;

uint8_t currentPrayerIndex = 0;
uint8_t prayerScanIndex = 0;
uint8_t wakeAlarmStage = 0;
uint8_t masterBuildIndex = 0;
uint8_t sleepStepIndex = 0;
uint8_t callsAtStartOfToday = 0;
uint8_t lastShownMinute = 255;
uint32_t lastClockSaveMs = 0;
uint32_t lastTimerDisplayMs = 0;
uint32_t timerStartMs = 0;
uint32_t timerDurationMs = 0;
uint32_t timerLastRenderedMinute = UINT32_MAX;
uint32_t timerLastRenderedSecond = UINT32_MAX;
uint32_t wakeStageStartMs = 0;
uint32_t audioPatternStartMs = 0;
uint32_t audioPatternIndex = 0;
uint32_t lastWakeBlinkMs = 0;
bool wakeBlinkOn = false;
uint32_t relaxEndEpoch = 0;
uint32_t gateEpoch = 0;
uint32_t mealElapsedSeconds = 0;
uint32_t timerDisplayStartMs = 0;
uint8_t alarmBeepIndex = 0;
uint32_t alarmPatternMs = 0;

String lcdLines[2] = {"", ""};
String currentMessage;

// UART debug console. Simulation is volatile and never written to flash.
bool debugClockEnabled = false;
bool debugSessionActive = false;
time_t debugClockBaseEpoch = 0;
uint32_t debugClockBaseMillis = 0;
uint16_t debugSpeedFactor = 1;
bool uartScreenTrace = false;
char uartLineBuffer[160] = {0};
uint8_t uartLineLength = 0;
uint8_t uartCursorPosition = 0;
uint8_t uartRenderedLineLength = 0;
constexpr uint8_t UART_HISTORY_SIZE = 10;
char uartHistory[UART_HISTORY_SIZE][160] = {{0}};
char uartDraft[160] = {0};
uint8_t uartHistoryCount = 0;
uint8_t uartHistoryNext = 0;
int8_t uartHistoryOffset = -1;
uint8_t uartEscapeState = 0;
bool uartIgnoreNextLineFeed = false;
bool debugToneActive = false;
uint32_t debugToneStopMillis = 0;
bool debugDididiActive = false;
uint16_t debugDididiRemaining = 0;
uint16_t debugDididiToneDurationMs = Config::DIDIDI_TONE_MS;
uint16_t debugDididiShortPauseMs = Config::DIDIDI_SHORT_PAUSE_MS;
uint16_t debugDididiFrequency = Config::DIDIDI_FREQUENCY_HZ;
uint16_t debugDididiLongEvery = Config::DIDIDI_LONG_EVERY;
uint16_t debugDididiLongPauseMs = Config::DIDIDI_LONG_PAUSE_MS;
uint16_t debugDididiShortPausesSinceLong = 0;
uint32_t debugDididiNextStepMs = 0;
bool debugDididiToneOn = false;
bool debugRelayPulseActive = false;
uint32_t debugRelayPulseStopMillis = 0;
uint8_t lcdContrastPercent = Config::LCD_CONTRAST_PERCENT;
bool lcdContrastEnabled = true;
uint32_t lcdContrastFrequency = Config::LCD_PWM_HZ;
enum class LcdBacklightMode : uint8_t { PWM, ON, OFF };
uint8_t lcdBacklightPercent = Config::LCD_BACKLIGHT_PERCENT;
LcdBacklightMode lcdBacklightMode = LcdBacklightMode::ON;
bool lcdBacklightPwmMode = false;
bool lcdBacklightPwmAttached = false;
uint32_t lcdBacklightFrequency = Config::LCD_BACKLIGHT_PWM_HZ;
uint8_t lcdBacklightPercentBeforePeek = Config::LCD_BACKLIGHT_PERCENT;
bool lcdBacklightPeekChangedPercent = false;
bool setLcdBacklightMode(LcdBacklightMode mode);
void setLcdBacklightPwmMode(bool enabled, bool persist);
uint32_t lastUserActivityMs = 0;
bool lcdIdleOff = false;
uint8_t lcdWakePatternIndex = 0;
bool lcdPeekActive = false;
uint32_t lcdPeekStartMs = 0;
bool noSleepMode = false; // Z+Y+Ctrl chord: screen never auto-dims.
uint32_t noSleepHoldSinceMs = 0;
bool suppressZRelease = false;
bool suppressYRelease = false;
bool suppressCtrlRelease = false;
bool noSleepChordFired = false;
bool ctrlZChordActive = false;
bool ctrlYChordActive = false;
uint32_t lcdNoticeUntilMs = 0;
uint32_t menuOpenedMs = 0;                  // Timeout picker / undo prompt opening time.
constexpr uint32_t MENU_TIMEOUT_MS = 20000; // Unanswered menus close themselves.
uint32_t unlockTapMs = 0;
bool clockResyncActive = false;
bool clockVerified = false;                 // True after NTP or a manual confirmation.
void showLcdNotice(const String &first, const String &second);
void serviceLcdNotice();
uint32_t lcdIdleTimeoutMs = 15000; // Live idle timeout; boot picker may change it.
constexpr uint16_t LCD_TIMEOUT_OPTIONS_S[] = {5, 15, 30, 45, 60, 120};
constexpr size_t LCD_TIMEOUT_OPTION_COUNT = 6;
bool buttonFeedbackEnabled = true;
bool buttonFeedbackComboEnabled = false;
uint8_t savedLcdPowerPercent = Config::LCD_BACKLIGHT_DEFAULT_PERCENT;
uint32_t lightSleepBlockedUntilMs = 0;
bool lightSleepFailureReported = false;
void beginLcdPeek();
void endLcdPeek();
void serviceLightSleep();
bool litSleepAllowed();
void keepBacklightAwake();
void updateButtonFeedback();
bool isAlarmState();

// Button input and gesture state. TTP223 outputs are active HIGH.
struct ButtonInput {
  uint8_t pin;
  bool stablePressed;
  bool lastRawPressed;
  uint32_t lastChangeMs;
  uint32_t pressedSinceMs;
  bool longGestureFired;
  explicit ButtonInput(uint8_t inputPin)
      : pin(inputPin), stablePressed(false), lastRawPressed(false), lastChangeMs(0),
        pressedSinceMs(0), longGestureFired(false) {}
};
ButtonInput buttonZ(Config::BUTTON_Z);
ButtonInput buttonY(Config::BUTTON_Y);
ButtonInput buttonCtrl(Config::BUTTON_CTRL);
// Compatibility aliases for older state-machine references. The public
// vocabulary is Z, Y, and Ctrl.
ButtonInput &buttonC = buttonZ;
ButtonInput &buttonD = buttonY;
ButtonInput &buttonE = buttonCtrl;

enum class Button : uint8_t {
  NONE, Z, Y, CTRL,
  C = Z, D = Y, E = CTRL
};
enum class InputAction : uint8_t {
  NONE, Z, Y, UNDO_REQUEST, REDO_REQUEST, FLASHLIGHT_TOGGLE,
  C = Z, D = Y
};

// The undo/redo history is deliberately volatile. Normal daily progress still
// uses the existing Preferences checkpoint, but this history is cleared on reboot.
struct AppSnapshot {
  SavedState saved;
  State state;
  State prayerReturnState;
  State afterPomodoroBreak;
  State recoveryState;
  State recoveryNextD;
  State pendingEveningResumeTarget;
  Location locationState;
  WorkContext workContext;
  MealContext mealContext;
  TimerMode timerMode;
  bool bootedBeforeFajr;
  bool wakeAlarmActive;
  bool startWindowCountdown;
  bool pendingEveningResume;
  bool eveningPrayerAllowed;
  bool prayerCheckActive;
  bool inFlowB;
  bool callEndedDuringBreak;
  bool callWasForcedToStop;
  bool relaxWillSkipHome;
  bool wakeClothesAreGymSuit;
  uint8_t listId, listPos, listNext;
  uint8_t currentPrayerIndex;
  uint8_t prayerScanIndex;
  uint8_t wakeAlarmStage;
  uint8_t masterBuildIndex;
  uint8_t sleepStepIndex;
  uint8_t callsAtStartOfToday;
  uint8_t lastShownMinute;
  uint32_t lastClockSaveMs;
  uint32_t lastTimerDisplayMs;
  uint32_t timerStartMs;
  uint32_t timerDurationMs;
  uint32_t timerLastRenderedMinute;
  uint32_t wakeStageStartMs;
  uint32_t audioPatternStartMs;
  uint32_t audioPatternIndex;
  uint32_t lastWakeBlinkMs;
  bool wakeBlinkOn;
  uint32_t relaxEndEpoch;
  uint32_t gateEpoch;
  uint32_t mealElapsedSeconds;
  uint32_t timerDisplayStartMs;
  uint8_t alarmBeepIndex;
  uint32_t alarmPatternMs;
  char currentMessage[160];
  char lcdLines[2][17];
};

enum class HistoryOperation : uint8_t { NONE, UNDO, REDO };
AppSnapshot undoHistory[Config::HISTORY_CAPACITY];
AppSnapshot redoHistory[Config::HISTORY_CAPACITY];
uint8_t undoHistoryCount = 0;
uint8_t redoHistoryCount = 0;
HistoryOperation historyPromptOperation = HistoryOperation::NONE;
bool historyPromptActive = false;
bool flashlightActive = false;
uint32_t flashlightStartedMs = 0;
bool flashlightKeepOn = false; // Ctrl held 10 s: no auto-off.

// -----------------------------------------------------------------------------
// Time helpers
// -----------------------------------------------------------------------------
time_t nowEpoch() {
  if (!debugClockEnabled) return time(nullptr);
  const uint64_t elapsedRealMs = static_cast<uint32_t>(millis() - debugClockBaseMillis);
  const uint64_t elapsedSimSeconds = (elapsedRealMs * debugSpeedFactor) / 1000ULL;
  return debugClockBaseEpoch + static_cast<time_t>(elapsedSimSeconds);
}

void setDebugClockEpoch(time_t epoch) {
  debugSessionActive = true;
  debugClockBaseEpoch = epoch;
  debugClockBaseMillis = millis();
  debugClockEnabled = true;
}

uint64_t scaledElapsedMs(uint32_t startMillis) {
  const uint32_t elapsed = static_cast<uint32_t>(millis() - startMillis);
  return static_cast<uint64_t>(elapsed) * debugSpeedFactor;
}

void changeDebugSpeed(uint16_t newSpeed) {
  if (newSpeed == 0) return;
  const uint32_t nowMs = millis();
  const uint16_t oldSpeed = debugSpeedFactor;
  if (timerMode != TimerMode::NONE) {
    const uint64_t elapsedScaled = static_cast<uint64_t>(static_cast<uint32_t>(nowMs - timerStartMs)) * oldSpeed;
    timerStartMs = nowMs - static_cast<uint32_t>(elapsedScaled / newSpeed);
  }
  if (wakeAlarmActive) {
    const uint64_t elapsedScaled = static_cast<uint64_t>(static_cast<uint32_t>(nowMs - wakeStageStartMs)) * oldSpeed;
    wakeStageStartMs = nowMs - static_cast<uint32_t>(elapsedScaled / newSpeed);
  }
  debugSpeedFactor = newSpeed;
}

bool getLocalTimeSafe(tm &out) {
  time_t now = nowEpoch();
  if (now < 1767225600) return false; // 2026-01-01 UTC; prevents treating epoch zero as a valid clock.
  localtime_r(&now, &out);
  return true;
}

int32_t makeDateKey(const tm &value) {
  return (value.tm_year + 1900) * 10000 + (value.tm_mon + 1) * 100 + value.tm_mday;
}

bool isGymDay(const tm &value);

// The step list being shown (State::CHECKLIST), and where to go after it.
uint8_t listId = 0;
uint8_t listPos = 0;
uint8_t listNext = 0;

// From the daily plan (dayplan.inc).
int wakeMinute(int32_t dateKey);
int startLeadMinutes(int32_t dateKey);
int workCutoff();
void startList(uint8_t id, State next);

uint16_t currentMinuteOfDay(const tm &value) {
  return static_cast<uint16_t>(value.tm_hour * 60 + value.tm_min);
}

#include "day.inc"
String firstNumberIn(const String &text);
String mealProgressLine(const String &text);
String formatClock(uint16_t minuteOfDay);
#include "dayplan.inc"

bool todayIsGymDay() {
  tm local{};
  return getLocalTimeSafe(local) && isGymDay(routineDate(local));
}

bool isFlowBState(State s) {
  switch (s) {
    case State::FLOWB_HOME_OUTSIDE: case State::FLOWB_GYM_CLOTHES:
    case State::FLOWB_CHANGE_GYM: case State::PREP_BATH:
    case State::PREP_CLOTHES: case State::GO_PARK: case State::WAIT_GATE:
    case State::CALL_ASK: case State::CALL_TIMER: case State::CALL_BREAK:
    case State::CALL_ALARM: case State::CALL_AGAIN: case State::VENUE_START:
    case State::GYM_TIMER: case State::GYM_ALARM: case State::GYM_BREAK:
    case State::GYM_CONTINUE: case State::RETURN_HOME_AFTER_GYM:
      return true;
    default: return false;
  }
}

bool isFlowCResumeState(State s) {
  switch (s) {
    case State::DINNER_ASK: case State::DINNER_FOOD: case State::DINNER_COOK:
    case State::DINNER_START_EAT: case State::DINNER_EAT:
    case State::SLEEP_STEP_1: case State::SLEEP_STEP_2: case State::SLEEP_STEP_3:
    case State::SLEEP_STEP_4: case State::SLEEP_STEP_5: case State::SLEEP_STEP_6:
    case State::FINAL_PRAYER_WAIT: case State::DONE_SLEEP:
      return true;
    case State::CHECKLIST: return listId == PlanData::L_BEDTIME;
    default: return false;
  }
}

uint32_t secondsSinceLocalMidnight(const tm &value) {
  return static_cast<uint32_t>(value.tm_hour * 3600 + value.tm_min * 60 + value.tm_sec);
}

String twoDigits(int value) {
  return value < 10 ? "0" + String(value) : String(value);
}

String formatClock(uint16_t minuteOfDay) {
  return twoDigits(minuteOfDay / 60) + ":" + twoDigits(minuteOfDay % 60);
}

// A sport day: gym clothes and the matching questions apply.
bool isGymDay(const tm &value) { return activityOn(value.tm_wday).sport; }

String selectedActivity() {
  tm local{};
  if (!getLocalTimeSafe(local)) return "ACTIVITY";
  return todayActivity().name;
}

bool getTodayPrayerDay(PrayerDay &day) {
  tm local{};
  if (!getLocalTimeSafe(local)) return false;
  return prayerFor(workingDateKey(local), day);
}

bool prayerArrived(uint8_t index, const PrayerDay &day, int32_t minuteNow) {
  uint16_t at = index == 0 ? day.fajrMinute : (index == 1 ? day.dhuhrMinute : day.maghribMinute);
  return minuteNow >= at;
}

uint16_t prayerMinute(uint8_t index, const PrayerDay &day) {
  return index == 0 ? day.fajrMinute : (index == 1 ? day.dhuhrMinute : day.maghribMinute);
}

String prayerName(uint8_t index) {
  if (index == 0) return "FAJR";
  if (index == 1) return "DHUHR + ASR";
  return "MAGHRIB + ISHA";
}

String prayerMessage(uint8_t index) {
  if (index == 0) return "DO FAJR PRAYER / PRESS Y WHEN DONE";
  if (index == 1) return "DO DUHR PRAYER, THEN ASR / PRESS Y WHEN DONE";
  return "DO MAGHRIB PRAYER, THEN ISHA / PRESS Y WHEN DONE";
}

bool hasPendingArrivedPrayer() {
  PrayerDay day{};
  tm local{};
  if (!getLocalTimeSafe(local) || !prayerFor(workingDateKey(local), day)) return false;
  const int32_t minuteNow = routineMinute(local);
  for (uint8_t i = 0; i < 3; ++i) {
    if (!(saved.prayerDone & (1U << i)) && prayerArrived(i, day, minuteNow)) return true;
  }
  return false;
}

bool workCanFit(uint16_t minutesNeeded) {
  tm local{};
  if (!getLocalTimeSafe(local)) return false;
  return routineSeconds(local) + static_cast<int32_t>(minutesNeeded) * 60L <=
         static_cast<int32_t>(workCutoff()) * 60L;
}

// -----------------------------------------------------------------------------
// LCD display: every screen is composed to fit the physical 16x2 display.
// Full wording remains available over UART with the SCREEN command.
// -----------------------------------------------------------------------------
String fitLcdLine(String value) {
  value.trim();
  if (value.length() > 16) value = value.substring(0, 15) + "~";
  while (value.length() < 16) value += ' ';
  return value;
}

bool overlayActive() {
  return settingsOpen || doneUntilMs != 0 || historyPromptActive || lcdNoticeUntilMs != 0 || panelShown != 0;
}

// What the LCD should be showing, to put it back after a re-initialisation.
uint8_t screenRows[2][16];
bool screenRowsValid = false;

void writeLcd(const String &first, const String &second) {
  const String rows[2] = {fitLcdLine(first), fitLcdLine(second)};
  for (uint8_t r = 0; r < 2; ++r) {
    lcd.setCursor(0, r);
    lcd.print(rows[r]);
    for (uint8_t c = 0; c < 16; ++c) screenRows[r][c] = c < rows[r].length() ? rows[r][c] : ' ';
  }
  screenRowsValid = true;
}

void renderLcd() {
  displayDirty = false;
  if (overlayActive()) return; // The real screen returns when the overlay closes.
  const bool passiveProgress = clockOnlyMode || travelMode || timerMode != TimerMode::NONE ||
                               (state == State::SLEEP_SCREEN) ||
                               state == State::WAIT_FAJR || state == State::WAIT_GATE ||
                               state == State::FINAL_PRAYER_WAIT ||
                               (state == State::START_PROMPT && startWindowCountdown);
  if (!passiveProgress) lastUserActivityMs = millis();
  if (speakerMode) writeSpeakerScreen();
  else writeLcd(lcdLines[0], lcdLines[1]);
}

void setLcdRows(const String &first, const String &second) {
  const bool changed = first != lcdLines[0] || second != lcdLines[1];
  lcdLines[0] = first;
  lcdLines[1] = second;
  if (changed) lcdNoticeUntilMs = 0; // A new instruction always beats a temporary notice.
  renderLcd();
}

// Light the screen when something happens on its own and needs attention.
void wakeScreen() {
  endPersistentClock();
  panelShown = 0;
  if (lcdIdleOff || lcdBacklightMode == LcdBacklightMode::OFF) {
    setLcdBacklightMode(LcdBacklightMode::ON);
    lcdIdleOff = false;
  }
  lcdPeekActive = false;
  lcdWakePatternIndex = 0;
  lastUserActivityMs = millis();
}

// Close menus and notices so an alarm or a new step is never hidden.
void dismissOverlays() {
  if (!overlayActive() && !persistentClock) return;
  endPersistentClock();
  panelShown = 0;
  settingsOpen = false;
  if (musicTestActive) stopMusic();
  doneUntilMs = 0;
  historyPromptActive = false;
  historyPromptOperation = HistoryOperation::NONE;
  lcdNoticeUntilMs = 0;
  renderLcd();
}

void serviceBacklightIdle() {
  if (isAlarmState()) {
    if (lcdIdleOff || lcdBacklightMode == LcdBacklightMode::OFF) {
      setLcdBacklightMode(LcdBacklightMode::ON);
      lcdIdleOff = false;
    }
    lcdPeekActive = false;
    lastUserActivityMs = millis();
    return;
  }
  if (settingsOpen) {
    if (lcdIdleOff || dimApplied || lcdBacklightMode == LcdBacklightMode::OFF) {
      setLcdBacklightMode(LcdBacklightMode::ON);
      lcdIdleOff = false;
      dimApplied = false;
    }
    lastUserActivityMs = millis();
    return;
  }
  if (clockOnlyMode && clockScreenMode == CLOCK_SCREEN_FULL) {
    if (dimApplied || lcdIdleOff || lcdBacklightMode == LcdBacklightMode::OFF) {
      setLcdBacklightMode(LcdBacklightMode::ON);
      dimApplied = false;
    }
    lcdIdleOff = false;
    lcdPeekActive = false;
    return;
  }
  if (dimAlways || (clockOnlyMode && clockScreenMode == CLOCK_SCREEN_DIM)) {
    if (!dimApplied || lcdBacklightMode != LcdBacklightMode::PWM) {
      const uint8_t normal = lcdBacklightPercent;
      lcdBacklightPercent = Config::LCD_PEEK_BACKLIGHT_PERCENT;
      dimApplied = setLcdBacklightMode(LcdBacklightMode::PWM);
      lcdBacklightPercent = normal;
    }
    lcdIdleOff = false;
    lcdPeekActive = false;
    return;
  }
  if (dimApplied) setLcdBacklightMode(LcdBacklightMode::ON);
  dimApplied = false;
  if (noSleepMode) {
    // Chord-enabled: keep the backlight lit regardless of idle timers.
    if (lcdIdleOff || lcdBacklightMode == LcdBacklightMode::OFF) {
      setLcdBacklightMode(LcdBacklightMode::ON);
      lcdIdleOff = false;
    }
    lcdPeekActive = false;
    return;
  }
  if (lcdIdleOff) {
    // Expire the dim flash from a non-unlock key and return to a dark lock screen.
    if (lcdPeekActive && static_cast<uint32_t>(millis() - lcdPeekStartMs) >= Config::LCD_PEEK_MS) {
      setLcdBacklightMode(LcdBacklightMode::OFF);
      lcdPeekActive = false;
    }
    if (lightSleepEnabled && !noSleepMode &&
        !isAlarmState() && !timerBlocksSleep() &&
        !debugToneActive && !debugDididiActive && !debugRelayPulseActive && !flashlightActive &&
        !buttonC.stablePressed && !buttonD.stablePressed && !buttonE.stablePressed) {
      serviceLightSleep();
    }
    return;
  }
  if (static_cast<uint32_t>(millis() - lastUserActivityMs) >= lcdIdleTimeoutMs) {
    setLcdBacklightMode(LcdBacklightMode::OFF);
    lcdIdleOff = true;
    lcdPeekActive = false;
  }
}

constexpr uint16_t LCD_NOTICE_MS = 4000;

void showLcdNotice(const String &first, const String &second) {
  lcdNoticeUntilMs = millis() + LCD_NOTICE_MS;
  if (lcdNoticeUntilMs == 0) lcdNoticeUntilMs = 1;
  writeLcd(first, second);
}

void serviceLcdNotice() {
  if (lcdNoticeUntilMs == 0) return;
  if (static_cast<int32_t>(millis() - lcdNoticeUntilMs) < 0) return;
  lcdNoticeUntilMs = 0;
  renderLcd();
}

String firstNumberIn(const String &text) {
  String number;
  bool found = false;
  for (size_t i = 0; i < text.length(); ++i) {
    char c = text[i];
    if (c >= '0' && c <= '9') {
      number += c;
      found = true;
    } else if (found) {
      break;
    }
  }
  return number;
}

String mealProgressLine(const String &text) {
  int separator = text.indexOf(" / ");
  if (separator < 0) return "0m/25m";
  String progress = text.substring(separator + 3);
  int space = progress.indexOf(' ');
  if (space >= 0) progress = progress.substring(0, space);
  int slash = progress.indexOf('/');
  if (slash > 0) return progress.substring(0, slash) + " / " + progress.substring(slash + 1) + " goal";
  return progress;
}

// Which plan screen (or activity screen) belongs to each built-in message.
struct ScreenRule { const char *prefix; const char *contains; const char *key; int8_t activity; };
const ScreenRule SCREEN_RULES[] = {
  {"SLEEP TILL FAJR / REMAINING:", "", "sleeping", -1},
  {"SLEEP TILL FAJR ", "PRESS Y TO START", "start_soon", -1},
  {"PRESS Y TO START YOUR DAY", "", "start", -1},
  {"WAKEUP!!!", "", "wake_alarm", -1},
  {"SHOWER", "", "shower", -1},
  {"1. WEAR OUTSIDE CLOTHES", "", "dress_out", -1},
  {"1. WEAR YOUR GYM SUIT", "", "dress_sport", -1},
  {"WAIT ", "FOR FAJR AZAN", "wait_fajr", -1},
  {"DO FAJR PRAYER", "", "pray_fajr", -1},
  {"DO DUHR PRAYER", "", "pray_dhuhr", -1},
  {"DO MAGHRIB PRAYER", "", "pray_maghrib", -1},
  {"CHANGE INTO YOUR GYM SUIT", "", "", PlanData::A_WEAR},
  {"GO TO NATURE:", "", "to_nature", -1},
  {"RELAX FOR ", "", "relax", -1},
  {"RELAXED ENOUGH!", "", "relax_done", -1},
  {"1. GET BACK HOME", "", "return_home", -1},
  {"DOES YOUR ROOM NEED", "", "organize_ask", -1},
  {"1. START ORGANIZING", "", "organize_start", -1},
  {"GRAB YOUR MASTERPLAN", "", "mp_have", -1},
  {"IS YOUR BIGGEST LIFE GOAL", "", "mp_goal", -1},
  {"DO YOUR HORIZONS", "", "mp_edit_stages", -1},
  {"IS THE HORIZON MARKED", "", "mp_stage_current", -1},
  {"IS THE CURRENT HORIZON'S MILESTONE", "", "mp_steps_ok", -1},
  {"IS THE MILESTONE MARKED", "", "mp_step_current", -1},
  {"DO YOU HAVE A TASK LIST", "", "mp_tasks_ok", -1},
  {"WRITE DONE!", "HORIZON", "mp_stage_done", -1},
  {"WRITE DONE!", "", "mp_step_done", -1},
  {"PREPARE A PEN", "", "mp_pen", -1},
  {"WRITE 'MASTERPLAN'", "", "mp_title", -1},
  {"WRITE YOUR BIGGEST GOAL", "", "mp_main_goal", -1},
  {"WRITE YOUR HORIZONS", "", "mp_stages", -1},
  {"MARK THE CURRENT HORIZON", "", "mp_mark_stage", -1},
  {"WRITE OR UPDATE THE MILESTONES", "", "mp_write_steps", -1},
  {"WRITE THE MILESTONES", "", "mp_key_steps", -1},
  {"MARK THE CURRENT MILESTONE", "", "mp_mark_step", -1},
  {"WRITE THE TASK LIST", "", "mp_write_tasks", -1},
  {"COMPILE THE TASK LIST", "", "mp_task_list", -1},
  {"Well Done! Now you have a map", "", "mp_ready", -1},
  {"PUT A4 PAPER 1", "", "mp_wall_1", -1},
  {"PUT A4 PAPER 2", "", "mp_wall_2", -1},
  {"PUT A4 PAPER 3", "", "mp_wall_3", -1},
  {"1. START WORKING", "", "work_start", -1},
  {"ORGANIZE FOR ", "", "organizing", -1},
  {"WORK FOR ", "", "work", -1},
  {"Well Done! Ok You've Worked Enough", "", "work_over", -1},
  {"TIME FOR '", "", "work_over", -1},
  {"POMO COMPLETE", "", "work_alarm", -1},
  {"SESSION COMPLETE", "", "", PlanData::A_DONE},
  {"POMO BREAK !!!", "", "break", -1},
  {"DO YOU WANT TO EAT LUNCH", "", "lunch_ask", -1},
  {"ARE YOU HUNGRY", "", "dinner_ask", -1},
  {"DO YOU HAVE FOOD READY", "", "food_ready", -1},
  {"PRESS Y WHEN YOU STARTED DINNER", "", "dinner_start", -1},
  {"PRESS Y WHEN YOU STARTED EATING", "", "lunch_start", -1},
  {"COOKING LUNCH", "", "lunch_cook", -1},
  {"EATING LUNCH", "", "lunch_eat", -1},
  {"COOKING DINNER", "", "dinner_cook", -1},
  {"EATING DINNER", "", "dinner_eat", -1},
  {"ARE YOU HOME OR OUTSIDE", "", "ask_home", -1},
  {"ARE YOU WEARING YOUR GYM CLOTHES", "", "", PlanData::A_ASK_CLOTHES},
  {"GO HOME, CHANGE INTO GYM SUIT", "", "", PlanData::A_CHANGE},
  {"GO TO BATH", "", "bathroom", -1},
  {"WEAR YOUR GYM SUIT", "", "", PlanData::A_WEAR},
  {"WEAR YOUR FORMAL OUTFIT", "", "", PlanData::A_WEAR},
  {"GO TO GRASS PARK", "", "", PlanData::A_GO},
  {"GO TO LIBRARY PARK", "", "", PlanData::A_GO},
  {"WAIT TILL ", "", "wait_gate", -1},
  {"TALK WITH HER AGAIN", "", "call_again", -1},
  {"DO YOU WANT TO TALK WITH HER TODAY", "", "call_ask", -1},
  {"TALK WITH HER FOR", "", "call", -1},
  {"CALL BREAK", "", "call_break", -1},
  {"END THE CALL NOW", "", "call_alarm", -1},
  {"GET INSIDE THE", "", "", PlanData::A_ENTER},
  {"DO YOU WANT TO CONTINUE", "", "continue_ask", -1},
  {"GO BACK HOME / CHANGE YOUR CLOTHES", "", "back_home", -1},
  {"GO HOME. PRESS Y WHEN HOME", "", "go_home", -1},
  {"CAN YOU PRAY TONIGHT", "", "can_pray", -1},
  {"WAIT ", "PRAY BEFORE SLEEP", "wait_prayer", -1},
};

void makeCompactDisplay(const String &raw, String &first, String &second) {
  String text = raw;
  text.trim();
  first = "Daily plan ready";
  second = "Y = Continue";

  const PlanData::Screen *found = state == State::CHECKLIST && text.startsWith("STEP ") ? listStep() : nullptr;
  for (const ScreenRule &rule : SCREEN_RULES) {
    if (found) break;
    if (!text.startsWith(rule.prefix) || (rule.contains[0] && text.indexOf(rule.contains) < 0)) continue;
    found = rule.activity >= 0 ? &todayActivity().screens[rule.activity] : planScreen(rule.key);
    break;
  }
  if (found) {
    first = fillPlanText(found->line1, text);
    second = fillPlanText(found->line2, text);
    return;
  }

  // System messages, which are not part of the plan.
  if (text.startsWith("YOUR DAY IS IN PROGRESS")) {
    first = "Resume your day?";
    second = "Y=Resume Z=Reset";
  } else if (text.startsWith("POWER WAS LOST DURING")) {
    first = "Did you finish?";
    second = "Y=Yes Z=Repeat";
  } else if (text.startsWith("TIME OR PRAYER CSV") || text.startsWith("NO PRAYER DATA")) {
    first = "No prayer data";
    second = "Check CSV + date";
  } else if (text.startsWith("FILESYSTEM ERROR")) {
    first = "Storage error";
    second = "Check LittleFS";
  } else if (text.startsWith("TIME NOT SET")) {
    first = "Clock not set";
    if (WiFi.status() == WL_CONNECTED) second = "Waiting for NTP";
    else second = state == State::START_PROMPT ? "Y = set clock" : "Hold Ctrl+Z: set";
  } else {
    // Unknown messages are word-wrapped rather than cut in the middle of a word.
    String compact = text;
    compact.replace("PRESS Y WHEN DONE", "Y when finished");
    compact.replace("PRESS Y WHEN READY", "Y when ready");
    compact.replace("PRESS Y WHEN STARTED", "Y when started");
    compact.replace("PRESS Y FOR YES, Z FOR NO", "Y=Yes Z=No");
    compact.replace("PRESS Z FOR YES, Y FOR NO", "Z=Yes Y=No");
    compact.replace("MINUTES", "min");
    compact.replace("MINS", "min");
    int split = compact.lastIndexOf(' ', 16);
    if (compact.length() <= 16) {
      first = compact;
      second = "";
    } else {
      if (split < 1) split = 16;
      first = compact.substring(0, split);
      String remainder = compact.substring(split);
      remainder.trim();
      second = remainder;
      if (second.length() > 16) second = second.substring(0, 15) + "~";
    }
  }
}

void showMessage(const String &text) {
  currentMessage = text;
  String first, second;
  // Compact-display matching uses the legacy source templates, while all
  // resulting LCD/UART text is normalized to the physical Y/Z/Ctrl labels.
  makeCompactDisplay(text, first, second);
  setLcdRows(first, second);
  if (uartScreenTrace) Serial.printf("[LCD] %s\n", text.c_str());
}

void refreshDisplayIfNeeded() {
  if (displayDirty) renderLcd();
}

void showRemaining(const String &label, uint32_t seconds, uint16_t recommended = 0) {
  String title = label;
  if (label == "WORK FOR") title = planTitle("work", "Focus on work");
  else if (label == "ORGANIZE") title = planTitle("organizing", "Organize");
  else if (label == "POMO BREAK") title = planTitle("break", "Take a break");
  else if (label == "TALK WITH HER FOR" || label == "TALK WITH HER") title = planTitle("call", "Phone call");
  else if (label == "CALL BREAK") title = planTitle("call_break", "Call break");
  else if (label == "ACTIVITY") title = todayActivity().screens[PlanData::A_DOING].line1;
  else if (label == "RELAX FOR") title = planTitle("relax", "Relax");
  else if (label == "COOKING LUNCH") title = planTitle("lunch_cook", "Cook lunch");
  else if (label == "EATING LUNCH") title = planTitle("lunch_eat", "Eat lunch");
  else if (label == "COOKING DINNER") title = planTitle("dinner_cook", "Cook dinner");
  else if (label == "EATING DINNER") title = planTitle("dinner_eat", "Eat dinner");

  const String minutesLeft = String((seconds + 59) / 60);
  String second;
  if (label == "CALL BREAK") {
    second = (callEndedDuringBreak ? "Ended, wait " : "Y=ended, ") + minutesLeft + "m";
  } else if (recommended > 0) {
    // Count-up meal timer: "seconds" is the elapsed time.
    second = String(seconds / 60) + "/" + String(recommended) + "m  Y=done";
  } else {
    second = minutesLeft + " min left";
  }
  currentMessage = title + " / " + second;
  setLcdRows(title, second);
}

// -----------------------------------------------------------------------------
// Persistence
// Writes happen at state transitions / activity checkpoints, never every second.
// The last saved timestamp is updated only when a state checkpoint is saved.
// -----------------------------------------------------------------------------
void saveProgress() {
  saved.reserved[0] = static_cast<uint8_t>(workContext);
  saved.reserved[1] = static_cast<uint8_t>(afterPomodoroBreak);
  saved.reserved[2] = currentPrayerIndex;
  saved.reserved[3] = prayerScanIndex;
  saved.reserved[4] = static_cast<uint8_t>(prayerReturnState);
  saved.reserved[5] = (inFlowB ? 0x01 : 0x00) | (prayerCheckActive ? 0x02 : 0x00);
  saved.magic = Config::STATE_MAGIC;
  saved.version = Config::STATE_VERSION;
  saved.state = static_cast<uint16_t>(state);
  if (!debugSessionActive) saved.lastSavedEpoch = static_cast<uint32_t>(time(nullptr));
  saved.location = static_cast<uint8_t>(locationState);
  if (!debugSessionActive && preferencesReady) { // The list position, when it changes.
    static uint32_t storedList = UINT32_MAX;
    const uint32_t list = listId | (static_cast<uint32_t>(listPos) << 8) | (static_cast<uint32_t>(listNext) << 16);
    if (list != storedList) { preferences.putUInt("list", list); storedList = list; }
  }
  if (!debugSessionActive && preferencesReady &&
      preferences.putBytes("day", &saved, sizeof(saved)) != sizeof(saved)) {
    Serial.println("[persist] ERROR: Could not save daily state to NVS.");
  }
}

void stopAllAlarmOutputs();
void startRepeatingAlarm();

void copySnapshotText(char *destination, size_t capacity, const String &source) {
  if (capacity == 0) return;
  source.toCharArray(destination, capacity);
  destination[capacity - 1] = '\0';
}

void captureAppSnapshot(AppSnapshot &snapshot) {
  memset(&snapshot, 0, sizeof(snapshot));
  snapshot.saved = saved;
  snapshot.state = state;
  snapshot.prayerReturnState = prayerReturnState;
  snapshot.afterPomodoroBreak = afterPomodoroBreak;
  snapshot.recoveryState = recoveryState;
  snapshot.recoveryNextD = recoveryNextD;
  snapshot.pendingEveningResumeTarget = pendingEveningResumeTarget;
  snapshot.locationState = locationState;
  snapshot.workContext = workContext;
  snapshot.mealContext = mealContext;
  snapshot.timerMode = timerMode;
  snapshot.bootedBeforeFajr = bootedBeforeFajr;
  snapshot.wakeAlarmActive = wakeAlarmActive;
  snapshot.startWindowCountdown = startWindowCountdown;
  snapshot.pendingEveningResume = pendingEveningResume;
  snapshot.eveningPrayerAllowed = eveningPrayerAllowed;
  snapshot.prayerCheckActive = prayerCheckActive;
  snapshot.inFlowB = inFlowB;
  snapshot.callEndedDuringBreak = callEndedDuringBreak;
  snapshot.callWasForcedToStop = callWasForcedToStop;
  snapshot.relaxWillSkipHome = relaxWillSkipHome;
  snapshot.wakeClothesAreGymSuit = wakeClothesAreGymSuit;
  snapshot.listId = listId;
  snapshot.listPos = listPos;
  snapshot.listNext = listNext;
  snapshot.currentPrayerIndex = currentPrayerIndex;
  snapshot.prayerScanIndex = prayerScanIndex;
  snapshot.wakeAlarmStage = wakeAlarmStage;
  snapshot.masterBuildIndex = masterBuildIndex;
  snapshot.sleepStepIndex = sleepStepIndex;
  snapshot.callsAtStartOfToday = callsAtStartOfToday;
  snapshot.lastShownMinute = lastShownMinute;
  snapshot.lastClockSaveMs = lastClockSaveMs;
  snapshot.lastTimerDisplayMs = lastTimerDisplayMs;
  snapshot.timerStartMs = timerStartMs;
  snapshot.timerDurationMs = timerDurationMs;
  snapshot.timerLastRenderedMinute = timerLastRenderedMinute;
  snapshot.wakeStageStartMs = wakeStageStartMs;
  snapshot.audioPatternStartMs = audioPatternStartMs;
  snapshot.audioPatternIndex = audioPatternIndex;
  snapshot.lastWakeBlinkMs = lastWakeBlinkMs;
  snapshot.wakeBlinkOn = wakeBlinkOn;
  snapshot.relaxEndEpoch = relaxEndEpoch;
  snapshot.gateEpoch = gateEpoch;
  snapshot.mealElapsedSeconds = mealElapsedSeconds;
  snapshot.timerDisplayStartMs = timerDisplayStartMs;
  snapshot.alarmBeepIndex = alarmBeepIndex;
  snapshot.alarmPatternMs = alarmPatternMs;
  copySnapshotText(snapshot.currentMessage, sizeof(snapshot.currentMessage), currentMessage);
  copySnapshotText(snapshot.lcdLines[0], sizeof(snapshot.lcdLines[0]), lcdLines[0]);
  copySnapshotText(snapshot.lcdLines[1], sizeof(snapshot.lcdLines[1]), lcdLines[1]);
}

bool snapshotsDiffer(const AppSnapshot &left, const AppSnapshot &right) {
  AppSnapshot a = left;
  AppSnapshot b = right;
  // The checkpoint timestamp is expected to change when a button action saves
  // progress; it is not a user-visible state change for history purposes.
  a.saved.lastSavedEpoch = 0;
  b.saved.lastSavedEpoch = 0;
  return memcmp(&a, &b, sizeof(AppSnapshot)) != 0;
}

void clearHistory() {
  undoHistoryCount = 0;
  redoHistoryCount = 0;
  historyPromptOperation = HistoryOperation::NONE;
  historyPromptActive = false;
}

void pushSnapshot(AppSnapshot *stack, uint8_t &count, const AppSnapshot &snapshot) {
  if (count >= Config::HISTORY_CAPACITY) {
    memmove(stack, stack + 1, (Config::HISTORY_CAPACITY - 1) * sizeof(AppSnapshot));
    count = Config::HISTORY_CAPACITY - 1;
  }
  stack[count++] = snapshot;
}

AppSnapshot popSnapshot(AppSnapshot *stack, uint8_t &count) {
  AppSnapshot snapshot{};
  if (count == 0) return snapshot;
  snapshot = stack[--count];
  return snapshot;
}

bool historyStateIsRoutineAlarm(State candidate) {
  return candidate == State::RELAX_ALARM || candidate == State::POMO_ALARM ||
         candidate == State::CALL_ALARM || candidate == State::GYM_ALARM;
}

void applySnapshotFields(const AppSnapshot &snapshot) {
  saved = snapshot.saved;
  state = snapshot.state;
  prayerReturnState = snapshot.prayerReturnState;
  afterPomodoroBreak = snapshot.afterPomodoroBreak;
  recoveryState = snapshot.recoveryState;
  recoveryNextD = snapshot.recoveryNextD;
  pendingEveningResumeTarget = snapshot.pendingEveningResumeTarget;
  locationState = snapshot.locationState;
  workContext = snapshot.workContext;
  mealContext = snapshot.mealContext;
  timerMode = snapshot.timerMode;
  bootedBeforeFajr = snapshot.bootedBeforeFajr;
  wakeAlarmActive = snapshot.wakeAlarmActive;
  startWindowCountdown = snapshot.startWindowCountdown;
  pendingEveningResume = snapshot.pendingEveningResume;
  eveningPrayerAllowed = snapshot.eveningPrayerAllowed;
  prayerCheckActive = snapshot.prayerCheckActive;
  inFlowB = snapshot.inFlowB;
  callEndedDuringBreak = snapshot.callEndedDuringBreak;
  callWasForcedToStop = snapshot.callWasForcedToStop;
  relaxWillSkipHome = snapshot.relaxWillSkipHome;
  wakeClothesAreGymSuit = snapshot.wakeClothesAreGymSuit;
  listId = snapshot.listId;
  listPos = snapshot.listPos;
  listNext = snapshot.listNext;
  currentPrayerIndex = snapshot.currentPrayerIndex;
  prayerScanIndex = snapshot.prayerScanIndex;
  wakeAlarmStage = snapshot.wakeAlarmStage;
  masterBuildIndex = snapshot.masterBuildIndex;
  sleepStepIndex = snapshot.sleepStepIndex;
  callsAtStartOfToday = snapshot.callsAtStartOfToday;
  lastShownMinute = snapshot.lastShownMinute;
  lastClockSaveMs = snapshot.lastClockSaveMs;
  lastTimerDisplayMs = snapshot.lastTimerDisplayMs;
  timerStartMs = snapshot.timerStartMs;
  timerDurationMs = snapshot.timerDurationMs;
  timerLastRenderedMinute = snapshot.timerLastRenderedMinute;
  wakeStageStartMs = snapshot.wakeStageStartMs;
  audioPatternStartMs = snapshot.audioPatternStartMs;
  audioPatternIndex = snapshot.audioPatternIndex;
  lastWakeBlinkMs = snapshot.lastWakeBlinkMs;
  wakeBlinkOn = snapshot.wakeBlinkOn;
  relaxEndEpoch = snapshot.relaxEndEpoch;
  gateEpoch = snapshot.gateEpoch;
  mealElapsedSeconds = snapshot.mealElapsedSeconds;
  timerDisplayStartMs = snapshot.timerDisplayStartMs;
  alarmBeepIndex = snapshot.alarmBeepIndex;
  alarmPatternMs = snapshot.alarmPatternMs;
  currentMessage = String(snapshot.currentMessage);
  lcdLines[0] = String(snapshot.lcdLines[0]);
  lcdLines[1] = String(snapshot.lcdLines[1]);
}

void restoreAppSnapshot(const AppSnapshot &snapshot) {
  const bool keepFlashlight = flashlightActive;
  speakerStop();
  wakeLight(false);
  applySnapshotFields(snapshot);
  displayDirty = true;
  timerDisplayDirty = true;
  timerLastRenderedMinute = UINT32_MAX;
  lastTimerDisplayMs = 0;
  if (wakeAlarmActive) wakeStageStartMs = millis();

  // Re-arm software alarm cadence without replaying the state entry action.
  if (state == State::WAKE_ALARM && wakeAlarmActive) {
    speakerStop();
  } else if (historyStateIsRoutineAlarm(state)) {
    startRepeatingAlarm();
  }
  saveProgress();
  renderLcd();

  if (keepFlashlight && !wakeAlarmActive && !historyStateIsRoutineAlarm(state)) {
    wakeLight(true);
  } else if (wakeAlarmActive || historyStateIsRoutineAlarm(state)) {
    flashlightActive = false;
  }
}

void applyUndo() {
  if (undoHistoryCount == 0) return;
  AppSnapshot current{};
  captureAppSnapshot(current);
  const AppSnapshot previous = popSnapshot(undoHistory, undoHistoryCount);
  pushSnapshot(redoHistory, redoHistoryCount, current);
  restoreAppSnapshot(previous);
  Serial.printf("[history] Undo applied; %u undo / %u redo entries remain.\n",
                undoHistoryCount, redoHistoryCount);
}

void applyRedo() {
  if (redoHistoryCount == 0) return;
  AppSnapshot current{};
  captureAppSnapshot(current);
  const AppSnapshot next = popSnapshot(redoHistory, redoHistoryCount);
  pushSnapshot(undoHistory, undoHistoryCount, current);
  restoreAppSnapshot(next);
  Serial.printf("[history] Redo applied; %u undo / %u redo entries remain.\n",
                undoHistoryCount, redoHistoryCount);
}

void restoreHistoryPromptDisplay() {
  historyPromptActive = false;
  renderLcd();
}

void requestHistoryOperation(HistoryOperation operation) {
  const bool available = operation == HistoryOperation::UNDO
                           ? undoHistoryCount > 0 : redoHistoryCount > 0;
  if (!available) {
    showLcdNotice(operation == HistoryOperation::UNDO ? "Nothing to undo" : "Nothing to redo", "");
    return;
  }

  historyPromptOperation = operation;
  historyPromptActive = true;
  lcdNoticeUntilMs = 0;
  menuOpenedMs = millis();
  lastUserActivityMs = millis();
  writeLcd(operation == HistoryOperation::UNDO ? "Confirm undo?" : "Confirm redo?",
           "Y=Yes Z=No");
  Serial.printf("[history] %s requested; waiting for Y=confirm or Z=cancel.\n",
                operation == HistoryOperation::UNDO ? "Undo" : "Redo");
}

void serviceMenuTimeout() {
  if (!historyPromptActive) return;
  if (static_cast<uint32_t>(millis() - menuOpenedMs) >= MENU_TIMEOUT_MS) dismissOverlays();
}

void resolveHistoryPrompt(Button button) {
  if (!historyPromptActive) return;
  if (button == Button::C) {
    historyPromptOperation = HistoryOperation::NONE;
    restoreHistoryPromptDisplay();
    Serial.println("[history] Operation cancelled.");
    return;
  }
  if (button != Button::D) return;

  const HistoryOperation operation = historyPromptOperation;
  historyPromptOperation = HistoryOperation::NONE;
  historyPromptActive = false;
  if (operation == HistoryOperation::UNDO) applyUndo();
  else if (operation == HistoryOperation::REDO) applyRedo();
}

bool recordButtonHistory(const AppSnapshot &before, const AppSnapshot &after) {
  if (!snapshotsDiffer(before, after)) return false;
  pushSnapshot(undoHistory, undoHistoryCount, before);
  redoHistoryCount = 0;
  return true;
}

void resetDailyState(int32_t dateKey) {
  clearHistory();
  flashlightActive = false;
  flashlightStartedMs = 0;
  memset(&saved, 0, sizeof(saved));
  saved.magic = Config::STATE_MAGIC;
  saved.version = Config::STATE_VERSION;
  saved.dateKey = static_cast<uint32_t>(dateKey);
  saved.state = static_cast<uint16_t>(State::SLEEP_SCREEN);
  saved.nextD = static_cast<uint16_t>(State::SLEEP_SCREEN);
  saved.nextC = static_cast<uint16_t>(State::SLEEP_SCREEN);
  saved.location = static_cast<uint8_t>(Location::HOME);

  state = State::SLEEP_SCREEN;
  timerMode = TimerMode::NONE;
  timerStartMs = 0;
  timerDurationMs = 0;
  timerLastRenderedMinute = UINT32_MAX;
  timerLastRenderedSecond = UINT32_MAX;
  locationState = Location::HOME;
  workContext = WorkContext::NORMAL_WORK;
  afterPomodoroBreak = State::WORK_START;
  prayerReturnState = State::SLEEP_SCREEN;
  currentPrayerIndex = 0;
  prayerScanIndex = 0;
  wakeAlarmStage = 0;
  masterBuildIndex = 0;
  sleepStepIndex = 0;
  listId = listPos = listNext = 0;
  mealContext = MealContext::NONE;
  inFlowB = false;
  prayerCheckActive = false;
  eveningPrayerAllowed = false;
  wakeAlarmActive = false;
  startWindowCountdown = false;
  pendingEveningResume = false;
  pendingEveningResumeTarget = State::DINNER_ASK;
  callEndedDuringBreak = false;
  callWasForcedToStop = false;
  relaxWillSkipHome = false;
  wakeClothesAreGymSuit = false;
  relaxEndEpoch = 0;
  gateEpoch = 0;
  alarmBeepIndex = 0;
  speakerStop();
  wakeLight(false);
  showMessage("SLEEP TILL FAJR / REMAINING: --h--m");
  lastTimerDisplayMs = millis();
  saveProgress();
}

bool loadProgress() {
  if (!preferencesReady) return false;
  size_t size = preferences.isKey("day") ? preferences.getBytesLength("day") : 0;
  if (size != sizeof(saved)) return false;
  if (preferences.getBytes("day", &saved, sizeof(saved)) != sizeof(saved)) return false;
  if (saved.magic != Config::STATE_MAGIC || saved.version != Config::STATE_VERSION) return false;
  if (saved.state > static_cast<uint16_t>(State::CHECKLIST) ||
      saved.nextD > static_cast<uint16_t>(State::CHECKLIST) ||
      saved.nextC > static_cast<uint16_t>(State::CHECKLIST) ||
      saved.interruptedState > static_cast<uint16_t>(State::CHECKLIST) ||
      saved.interruptedNextD > static_cast<uint16_t>(State::CHECKLIST) ||
      saved.location > static_cast<uint8_t>(Location::OUTSIDE) ||
      saved.reserved[0] > static_cast<uint8_t>(WorkContext::NORMAL_WORK) ||
      saved.reserved[1] > static_cast<uint8_t>(State::CHECKLIST) ||
      saved.reserved[2] >= 3 || saved.reserved[3] > 3 ||
      saved.reserved[4] > static_cast<uint8_t>(State::CHECKLIST) ||
      saved.prayerDone > 0x07 || saved.location > 1) {
    Serial.println("[persist] Ignoring invalid saved state record.");
    memset(&saved, 0, sizeof(saved));
    return false;
  }
  state = static_cast<State>(saved.state);
  locationState = static_cast<Location>(saved.location);
  workContext = static_cast<WorkContext>(saved.reserved[0]);
  afterPomodoroBreak = static_cast<State>(saved.reserved[1]);
  currentPrayerIndex = saved.reserved[2];
  prayerScanIndex = saved.reserved[3];
  prayerReturnState = static_cast<State>(saved.reserved[4]);
  inFlowB = (saved.reserved[5] & 0x01) != 0;
  prayerCheckActive = (saved.reserved[5] & 0x02) != 0;
  const uint32_t list = preferences.getUInt("list", 0);
  listId = list & 0xFF;
  listPos = (list >> 8) & 0xFF;
  listNext = (list >> 16) & 0xFF;
  return true;
}

bool hasAnyProgress() {
  return saved.flags != 0 || saved.prayerDone != 0 || saved.callsDone != 0 || saved.workSessionsDone != 0 ||
         saved.lunchDecision != 0 || saved.dinnerDecision != 0;
}

void saveClockFallback() {
  // Deliberately called only at a progress checkpoint, not periodically.
  saveProgress();
}

// -----------------------------------------------------------------------------
// Button handling
// -----------------------------------------------------------------------------
enum class ButtonEdge : uint8_t { NONE, PRESSED, RELEASED };

bool isButtonPressed(uint8_t pin) {
  return digitalRead(pin) == Config::BUTTON_ACTIVE_LEVEL;
}

ButtonEdge updateButtonInput(ButtonInput &button, uint32_t now) {
  const bool rawPressed = isButtonPressed(button.pin);
  if (rawPressed != button.lastRawPressed) {
    button.lastRawPressed = rawPressed;
    button.lastChangeMs = now;
  }
  if (rawPressed == button.stablePressed ||
      static_cast<uint32_t>(now - button.lastChangeMs) < Config::BUTTON_DEBOUNCE_MS) {
    return ButtonEdge::NONE;
  }

  button.stablePressed = rawPressed;
  if (rawPressed) {
    button.pressedSinceMs = now;
    button.longGestureFired = false;
    return ButtonEdge::PRESSED;
  }
  return ButtonEdge::RELEASED;
}

bool cdChordCandidate = false;
bool cdChordAborted = false;
bool cdChordRedoFired = false;
uint32_t cdChordStartMs = 0;

void beginLcdPeek() {
  // A touch on the locked screen shows it at 20 % for 5 s. It stays locked.
  if (!lcdIdleOff) return;
  const uint8_t normal = lcdBacklightPercent;
  lcdBacklightPercent = Config::LCD_PEEK_BACKLIGHT_PERCENT;
  lcdPeekActive = setLcdBacklightMode(LcdBacklightMode::PWM);
  lcdBacklightPercent = normal;
  lcdPeekStartMs = millis();
}

void endLcdPeek() {
  if (lcdBacklightPeekChangedPercent) {
    lcdBacklightPercent = lcdBacklightPercentBeforePeek;
    lcdBacklightPeekChangedPercent = false;
  }
  lcdPeekActive = false;
}

void updateButtonFeedback() {
  if (!buttonFeedbackEnabled) {
    setRgb(0, 0, 0);
    return;
  }
  if (buttonD.stablePressed) {
    setRgb(0, Config::BUTTON_RGB_BRIGHTNESS, 0);
  } else if (buttonC.stablePressed) {
    setRgb(Config::BUTTON_RGB_DEFAULT_Z_R,
                Config::BUTTON_RGB_DEFAULT_Z_G, Config::BUTTON_RGB_DEFAULT_Z_B);
  } else if (buttonE.stablePressed) {
    setRgb(0, Config::BUTTON_RGB_BRIGHTNESS,
                Config::BUTTON_RGB_BRIGHTNESS);
  } else {
    setRgb(0, 0, 0);
  }
}

#include "lockui.inc"

void lockInput() { inputLocked = true; }

#include "menu_hooks.inc"

InputAction readInputAction() {
  const uint32_t now = millis();
  const ButtonEdge zEdge = updateButtonInput(buttonC, now);
  const ButtonEdge yEdge = updateButtonInput(buttonD, now);
  const ButtonEdge ctrlEdge = updateButtonInput(buttonE, now);
  updateButtonFeedback();

  if (buttonC.lastRawPressed || buttonD.lastRawPressed || buttonE.lastRawPressed) lastTouchMs = now;

  // After "Done" or opening the menu: nothing counts until every pad is released.
  if (inputLocked) {
    pads.active = false;
    ctrlZChordActive = ctrlYChordActive = false;
    noSleepHoldSinceMs = dimHoldSinceMs = 0;
    if (doneUntilMs == 0 && !buttonC.stablePressed && !buttonD.stablePressed && !buttonE.stablePressed &&
        !buttonC.lastRawPressed && !buttonD.lastRawPressed && !buttonE.lastRawPressed) {
      inputLocked = false;
      suppressZRelease = suppressYRelease = suppressCtrlRelease = false;
      noSleepChordFired = dimChordFired = false;
    }
    return InputAction::NONE;
  }
  if (settingsOpen) {
    menuInput(zEdge, yEdge, ctrlEdge, now);
    return InputAction::NONE;
  }
  // Ctrl+Z held 5 s while unlocked opens the settings. A shorter one is still undo.
  if (!lcdIdleOff && !isAlarmState() && buttonC.stablePressed && buttonE.stablePressed && !buttonD.stablePressed &&
      !noSleepChordFired) {
    if (settingsHoldSinceMs == 0) settingsHoldSinceMs = now == 0 ? 1 : now;
    buttonE.longGestureFired = true; // This Ctrl press can no longer become the torch.
    lastUserActivityMs = now;
    if (now - settingsHoldSinceMs >= SETTINGS_HOLD_MS) {
      settingsHoldSinceMs = 0;
      openSettingsMenu();
      lockInput();
      return InputAction::NONE;
    }
  } else {
    settingsHoldSinceMs = 0;
  }

  // Locked screen: its own gestures, no answers can leak through.
  if (lcdIdleOff && !clockOnlyMode) return panelInput(zEdge, yEdge, ctrlEdge, now);

  serviceDimChord(now);

  // Holding Z+Y+Ctrl together for at least three seconds toggles no-sleep mode.
  // A normal (shorter) hold can never fire it, so Ctrl+Z / Ctrl+Y undo/redo
  // chords stay untouched; the releases of the firing press are swallowed so
  // they cannot leak into history actions either.
  const bool allThreePressed = buttonC.stablePressed && buttonD.stablePressed && buttonE.stablePressed;
  if (allThreePressed) {
    if (noSleepHoldSinceMs == 0) noSleepHoldSinceMs = now;
    suppressZRelease = true;
    suppressYRelease = true;
    suppressCtrlRelease = true;
    if (!noSleepChordFired &&
        static_cast<uint32_t>(now - noSleepHoldSinceMs) >= Config::NO_SLEEP_CHORD_HOLD_MS) {
      noSleepChordFired = true;
      noSleepMode = !noSleepMode;
      lastUserActivityMs = now;
      if (noSleepMode) dimAlways = false;
      else setLcdBacklightMode(LcdBacklightMode::ON);
      if (noSleepMode) {
        if (lcdIdleOff) {
          endLcdPeek();
          setLcdBacklightMode(LcdBacklightMode::ON);
          lcdIdleOff = false;
          lcdPeekActive = false;
          lcdWakePatternIndex = 0;
        }
        Serial.println("[lcd] No-sleep mode ON (3-second Z+Y+Ctrl hold): backlight stays on.");
        showLcdNotice("NO-SLEEP ON", "SCREEN STAYS ON");
      } else {
        Serial.println("[lcd] No-sleep mode OFF (3-second Z+Y+Ctrl hold): idle dim timeout restored.");
        showLcdNotice("NO-SLEEP OFF", "IDLE DIM RESUMED");
      }
    }
  } else {
    noSleepHoldSinceMs = 0;
    // Keep the chord suppression through the release edges. Clear it on the
    // following idle scan so the final chord release cannot leak as a key.
    if (!buttonC.stablePressed && !buttonD.stablePressed && !buttonE.stablePressed &&
        zEdge == ButtonEdge::NONE && yEdge == ButtonEdge::NONE && ctrlEdge == ButtonEdge::NONE) {
      suppressZRelease = false;
      suppressYRelease = false;
      suppressCtrlRelease = false;
      noSleepChordFired = false;
    }
  }

  const bool anyRelease = (zEdge == ButtonEdge::RELEASED && !suppressZRelease) ||
                          (yEdge == ButtonEdge::RELEASED && !suppressYRelease) ||
                          (ctrlEdge == ButtonEdge::RELEASED && !suppressCtrlRelease);

  if (clockOnlyMode) return panelInput(zEdge, yEdge, ctrlEdge, now);
  pads.active = false; // A gesture cannot carry over from the locked screen.

  // A normal key press restarts the idle screen timeout.
  if (anyRelease) lastUserActivityMs = now;

  // E long press is deliberately checked while the button is still held. A
  // release after this event never creates a second action. The torch never
  // fires while the no-sleep three-button chord is active.
  const bool torchAllowed = !buttonC.stablePressed && !buttonD.stablePressed &&
                            !suppressZRelease && !suppressYRelease;
  if (torchAllowed && !buttonC.lastRawPressed && !buttonD.lastRawPressed &&
      buttonE.stablePressed && !buttonE.longGestureFired &&
      static_cast<uint32_t>(now - buttonE.pressedSinceMs) >= Config::FLASHLIGHT_HOLD_MS) {
    buttonE.longGestureFired = true;
    return InputAction::FLASHLIGHT_TOGGLE;
  }

  if (buttonE.stablePressed && buttonC.stablePressed) ctrlZChordActive = true;
  if (buttonE.stablePressed && buttonD.stablePressed) ctrlYChordActive = true;
  if (zEdge == ButtonEdge::RELEASED && !suppressZRelease) {
    if (ctrlZChordActive) {
      ctrlZChordActive = false;
      return InputAction::UNDO_REQUEST;
    }
    if (!buttonE.stablePressed) return InputAction::C;
  }
  if (yEdge == ButtonEdge::RELEASED && !suppressYRelease) {
    if (ctrlYChordActive) {
      ctrlYChordActive = false;
      return InputAction::REDO_REQUEST;
    }
    if (!buttonE.stablePressed) return InputAction::D;
  }
  if (!buttonC.stablePressed && !buttonD.stablePressed && !buttonE.stablePressed &&
      zEdge == ButtonEdge::NONE && yEdge == ButtonEdge::NONE && ctrlEdge == ButtonEdge::NONE) {
    ctrlZChordActive = false;
    ctrlYChordActive = false;
  }
  (void)ctrlEdge;

  return InputAction::NONE;
}

void handleButton(Button button);

void toggleFlashlight() {
  // Guard at the effect site: Ctrl alone is the only way to reach the torch.
  if (buttonC.stablePressed || buttonD.stablePressed ||
      buttonC.lastRawPressed || buttonD.lastRawPressed) {
    Serial.println("[flashlight] Blocked: another touch pad is held with Ctrl.");
    return;
  }
  if (wakeAlarmActive || (historyStateIsRoutineAlarm(state) && !routineAlarmSilenced)) {
    showLcdNotice("Alarm is active", "Light is busy");
    Serial.println("[flashlight] Ignored while an alarm owns the relays.");
    return;
  }

  flashlightActive = !flashlightActive;
  flashlightKeepOn = false;
  flashlightStartedMs = flashlightActive ? millis() : 0;
  wakeLight(flashlightActive);
  showLcdNotice(flashlightActive ? "Flashlight ON" : "Flashlight OFF",
                flashlightActive ? "10m, hold=stay" : "");
  Serial.printf("[flashlight] %s (light relay).\n", flashlightActive ? "ON" : "OFF");
}

void updateFlashlight() {
  if (!flashlightActive) return;
  // The same Ctrl press that lit the torch, held to 10 s, removes the time limit.
  if (!flashlightKeepOn && buttonE.stablePressed && !buttonC.stablePressed && !buttonD.stablePressed &&
      static_cast<int32_t>(flashlightStartedMs - buttonE.pressedSinceMs) >= 0 &&
      millis() - buttonE.pressedSinceMs >= Config::FLASHLIGHT_KEEP_HOLD_MS) {
    flashlightKeepOn = true;
    lastUserActivityMs = millis();
    showLcdNotice("Flashlight ON", "No time limit");
    Serial.println("[flashlight] Stays on until switched off.");
  }
  if (flashlightKeepOn) return;
  if (static_cast<uint32_t>(millis() - flashlightStartedMs) < Config::FLASHLIGHT_AUTO_OFF_MS) return;
  flashlightActive = false;
  flashlightStartedMs = 0;
  wakeLight(false);
  Serial.println("[flashlight] Automatic 10-minute shutoff.");
}

// Returns true when the press changed something.
bool processButtonCommand(Button button) {
  if (clockOnlyMode || routinePaused()) return false;
  if (travelMode) {
    if (button == Button::D) setTravelMode(false);
    return false;
  }
  if (historyPromptActive) {
    resolveHistoryPrompt(button);
    return false;
  }

  AppSnapshot before{};
  captureAppSnapshot(before);
  handleButton(button);
  AppSnapshot after{};
  captureAppSnapshot(after);
  return recordButtonHistory(before, after);
}

// A short "Done", so a double tap cannot answer the next question too.
void showDone() {
  if (isAlarmState() || historyPromptActive) return;
  doneUntilMs = millis() + DONE_MS;
  if (doneUntilMs == 0) doneUntilMs = 1;
  lcdNoticeUntilMs = 0;
  lockInput();
  writeLcd("      Done", "");
}

void serviceDone() {
  if (doneUntilMs == 0 || static_cast<int32_t>(millis() - doneUntilMs) < 0) return;
  doneUntilMs = 0;
  drawnValid = false;
  renderLcd();
}

void processInputAction(InputAction action) {
  if ((travelMode || clockOnlyMode || routinePaused()) && (action == InputAction::UNDO_REQUEST || action == InputAction::REDO_REQUEST)) return;
  switch (action) {
    case InputAction::C:
      processButtonCommand(Button::C);
      break;
    case InputAction::D:
      if (processButtonCommand(Button::D)) showDone();
      break;
    case InputAction::UNDO_REQUEST:
      if (!historyPromptActive) requestHistoryOperation(HistoryOperation::UNDO);
      break;
    case InputAction::REDO_REQUEST:
      if (!historyPromptActive) requestHistoryOperation(HistoryOperation::REDO);
      break;
    case InputAction::FLASHLIGHT_TOGGLE:
      if (!historyPromptActive) toggleFlashlight();
      break;
    case InputAction::NONE:
      break;
  }
}

// -----------------------------------------------------------------------------
// State-machine declarations
// -----------------------------------------------------------------------------
String stateName(State s);
void finalPrayerWait(bool saveCheckpoint = true);
void timerExpired();
void renderTimerForState(uint32_t secondsLeft);
void renderStopwatchForState(uint32_t secondsElapsed);
void beginFlowBFromOutside();
bool todayIsGymDay();
bool isFlowBState(State s);
void enterState(State next);
void transition(State next);
void beginFlowA();
void beginFlowB();
void beginFlowC();
void beginSelectedFlow();
void startPrayerCheck(State continuation);
void continuePrayerCheck();
void startRelaxation();
void afterRelaxation();
void startOrganizeQuestion();
void startMasterplan();
void startWorkPrecheck();
void startWorkPomodoro();
void workOver();
void startGymLibrary();
void startGateWait();
void startCallTimer(bool countCall = true);
void startGymTimer();
void startEvening();
void startDinnerFlow();
void startSleepRoutine();
void resumeInterrupted(bool finished);
uint8_t diagnosticPressedMask();
bool needsNoConfirmation(State s);
const char *shortStepName(State s);
void afterOrganizePomodoro();
void afterNormalWorkPomodoro();
void startAppropriateWorkBreak();
bool selectManualClock();
void chooseStartScreen();
void finishSleep();
void serviceUartConsole();
void serviceMenuTimeout();
void startMealTimer(State timerState, const String &label);
void updateTimer();
void handleButton(Button button);
void stopAllAlarmOutputs();

void transition(State next) {
  if (next == State::SLEEP_STEP_1) sleepRoutineSinceEpoch = static_cast<uint32_t>(nowEpoch());
  state = next;
  saved.state = static_cast<uint16_t>(next);
  enterState(next);
  saveProgress(); // Saves the step we ended on (alarms and waits included).
}

void prompt(State id, const String &message, State onD, State onC) {
  state = id;
  saved.state = static_cast<uint16_t>(id);
  saved.nextD = static_cast<uint16_t>(onD);
  saved.nextC = static_cast<uint16_t>(onC);
  saveProgress();
  showMessage(message);
}

void setLocation(Location location) {
  locationState = location;
  saved.location = static_cast<uint8_t>(location);
  saveProgress();
}

bool flagSet(ProgressFlag flag) { return (saved.flags & static_cast<uint32_t>(flag)) != 0; }
void setFlag(ProgressFlag flag) { saved.flags |= static_cast<uint32_t>(flag); saveProgress(); }

// -----------------------------------------------------------------------------
// Timers and alarms
// -----------------------------------------------------------------------------
void startCountdown(State timerState, uint32_t durationSeconds, const String &label) {
  state = timerState;
  saved.state = static_cast<uint16_t>(timerState);
  timerMode = TimerMode::COUNTDOWN;
  timerStartMs = millis();
  timerDurationMs = durationSeconds * 1000UL;
  timerLastRenderedMinute = UINT32_MAX;
  timerLastRenderedSecond = UINT32_MAX;
  saved.nextC = static_cast<uint16_t>(timerState);
  switch (timerState) {
    case State::RELAX_TIMER: saved.nextD = static_cast<uint16_t>(State::RELAX_ALARM); break;
    case State::POMO_TIMER: saved.nextD = static_cast<uint16_t>(State::POMO_ALARM); break;
    case State::POMO_BREAK: saved.nextD = static_cast<uint16_t>(afterPomodoroBreak); break;
    case State::CALL_TIMER: saved.nextD = static_cast<uint16_t>(State::CALL_BREAK); break;
    case State::CALL_BREAK: saved.nextD = static_cast<uint16_t>(callEndedDuringBreak ? State::VENUE_START : State::CALL_ALARM); break;
    case State::GYM_TIMER: saved.nextD = static_cast<uint16_t>(State::GYM_ALARM); break;
    case State::GYM_BREAK: saved.nextD = static_cast<uint16_t>(State::GYM_CONTINUE); break;
    default: saved.nextD = static_cast<uint16_t>(timerState); break;
  }
  saveProgress();
  showRemaining(label, durationSeconds);
}

void startStopwatch(State timerState, const String &label, uint16_t recommended) {
  state = timerState;
  saved.state = static_cast<uint16_t>(timerState);
  timerMode = TimerMode::COUNT_UP;
  timerStartMs = millis();
  timerDurationMs = static_cast<uint32_t>(recommended) * 60UL * 1000UL;
  timerLastRenderedMinute = UINT32_MAX;
  timerLastRenderedSecond = UINT32_MAX;
  if (timerState == State::LUNCH_COOK) saved.nextD = static_cast<uint16_t>(State::LUNCH_START_EAT);
  else if (timerState == State::LUNCH_EAT) saved.nextD = static_cast<uint16_t>(State::PRAYER_PROMPT);
  else if (timerState == State::DINNER_COOK) saved.nextD = static_cast<uint16_t>(State::DINNER_START_EAT);
  else if (timerState == State::DINNER_EAT) saved.nextD = static_cast<uint16_t>(State::SLEEP_STEP_1);
  saved.nextC = static_cast<uint16_t>(timerState);
  saveProgress();
  showRemaining(label, 0, recommended);
}

#include "alarms.inc"

void updateTimer() {
  if (timerMode == TimerMode::NONE) return;
  uint64_t elapsedMs = scaledElapsedMs(timerStartMs);
  if (timerMode == TimerMode::COUNTDOWN) {
    if (elapsedMs >= timerDurationMs) {
      timerMode = TimerMode::NONE;
      timerExpired();
      return;
    }
    uint32_t secondsLeft = (timerDurationMs - elapsedMs + 999) / 1000;
    uint32_t minutes = (secondsLeft + 59) / 60;
    if (minutes != timerLastRenderedMinute) {
      timerLastRenderedMinute = minutes;
      lastTimerDisplayMs = millis();
      timerDisplayDirty = true;
      renderTimerForState(secondsLeft);
    }
  } else if (timerMode == TimerMode::COUNT_UP) {
    uint32_t secondsElapsed = elapsedMs / 1000;
    uint32_t minutes = secondsElapsed / 60;
    if (minutes != timerLastRenderedMinute) {
      timerLastRenderedMinute = minutes;
      lastTimerDisplayMs = millis();
      renderStopwatchForState(secondsElapsed);
    }
  }
}

// -----------------------------------------------------------------------------
// Prayer checks. Azan does not interrupt an active timer; this is called only
// from explicit routine boundaries.
// -----------------------------------------------------------------------------
void startPrayerCheck(State continuation) {
  prayerReturnState = continuation;
  prayerCheckActive = true;
  prayerScanIndex = 0;
  if (locationState != Location::HOME || (inFlowB && !flagSet(PF_RETURNED_HOME_PM))) {
    prayerCheckActive = false;
    transition(continuation);
    return;
  }
  if (!eveningPrayerAllowed && (state == State::EVENING_PRAY_QUESTION || state == State::DINNER_ASK ||
      state == State::DINNER_FOOD || state == State::DINNER_COOK || state == State::DINNER_START_EAT ||
      state == State::DINNER_EAT || state == State::SLEEP_STEP_1 || state == State::SLEEP_STEP_2 ||
      state == State::SLEEP_STEP_3 || state == State::SLEEP_STEP_4 || state == State::SLEEP_STEP_5 ||
      state == State::SLEEP_STEP_6 || state == State::FINAL_PRAYER_WAIT ||
      (state == State::CHECKLIST && listId == PlanData::L_BEDTIME))) {
    prayerCheckActive = false;
    transition(continuation);
    return;
  }
  continuePrayerCheck();
}

void continuePrayerCheck() {
  PrayerDay day{};
  tm local{};
  if (!getLocalTimeSafe(local) || !prayerFor(workingDateKey(local), day)) {
    prayerCheckActive = false;
    transition(prayerReturnState);
    return;
  }
  const int32_t minuteNow = routineMinute(local);
  while (prayerScanIndex < 3) {
    uint8_t index = prayerScanIndex;
    if (!(saved.prayerDone & (1U << index)) && prayerArrived(index, day, minuteNow)) {
      currentPrayerIndex = index;
      prompt(State::PRAYER_PROMPT, prayerMessage(index), State::PRAYER_PROMPT, State::PRAYER_PROMPT);
      return;
    }
    ++prayerScanIndex;
  }
  prayerCheckActive = false;
  transition(prayerReturnState);
}

void afterPrayerDone() {
  saved.prayerDone |= static_cast<uint8_t>(1U << currentPrayerIndex);
  saveProgress();
  ++prayerScanIndex;

  // Lunch is offered immediately after Dhuhr+Asr, if at least 25 minutes remain.
  tm local{};
  if (blockOn(PlanData::B_LUNCH) && currentPrayerIndex == 1 && saved.lunchDecision == 0 && getLocalTimeSafe(local)) {
    if (routineSeconds(local) + planMinutes(PlanData::M_MEAL) * 60L <= workCutoff() * 60L) {
      prompt(State::LUNCH_ASK, "DO YOU WANT TO EAT LUNCH? PRESS Y FOR YES, Z FOR NO",
             State::LUNCH_FOOD, State::PRAYER_PROMPT);
      return;
    }
  }
  continuePrayerCheck();
}

// -----------------------------------------------------------------------------
// Flow helpers
// -----------------------------------------------------------------------------
void beginFlowA() {
  inFlowB = false;
  eveningPrayerAllowed = true;
  saved.flags |= PF_DAY_STARTED;
  saveProgress();
  if (!flagSet(PF_WAKE_COMPLETE)) {
    transition(State::SHOWER);
  } else if (!flagSet(PF_RELAX_COMPLETE)) {
    startRelaxation();
  } else if (!flagSet(PF_RETURNED_HOME_AM) && !flagSet(PF_GYMLIB_COMPLETE)) {
    afterRelaxation();
  } else if (flagSet(PF_GYMLIB_COMPLETE)) {
    startEvening();
  } else if (flagSet(PF_WORK_OVER)) {
    startGymLibrary();
  } else if (!flagSet(PF_ORGANIZE_COMPLETE)) {
    startPrayerCheck(State::ORG_QUESTION);
  } else if (!flagSet(PF_MASTER_COMPLETE)) {
    startMasterplan();
  } else {
    startWorkPrecheck();
  }
}

void beginFlowB() {
  inFlowB = true;
  eveningPrayerAllowed = true;
  saved.flags |= PF_DAY_STARTED;
  saveProgress();
  if (flagSet(PF_GYMLIB_COMPLETE)) { startEvening(); return; }
  prompt(State::FLOWB_HOME_OUTSIDE,
         "ARE YOU HOME OR OUTSIDE? PRESS Y FOR HOME, Z FOR OUTSIDE",
         State::PREP_BATH, State::FLOWB_GYM_CLOTHES);
}

void showEveningResumeQuestion(State target) {
  inFlowB = false;
  pendingEveningResume = true;
  pendingEveningResumeTarget = target;
  eveningPrayerAllowed = false;
  transition(State::EVENING_PRAY_QUESTION);
  saved.nextD = static_cast<uint16_t>(target);
  saved.nextC = static_cast<uint16_t>(target);
  saveProgress();
}

// ---- Step lists from the plan ----------------------------------------------
void finishList() {
  if (listId == PlanData::L_BEFORE_WORK) setFlag(PF_LIST_BEFORE_WORK);
  if (listId == PlanData::L_EVENING) setFlag(PF_LIST_EVENING);
  // Bedtime looks for a due prayer between steps; the others just go on.
  if (listId == PlanData::L_BEDTIME) startPrayerCheck(static_cast<State>(listNext));
  else transition(static_cast<State>(listNext));
}

void startList(uint8_t id, State next) {
  listId = id;
  listNext = static_cast<uint8_t>(next);
  const int first = listStepFrom(id, 0);
  listPos = first < 0 ? 0 : first;
  if (first < 0) finishList();
  else transition(State::CHECKLIST);
}

void listStepDone() {
  const int next = listStepFrom(listId, listPos + 1);
  if (next < 0) { finishList(); return; }
  listPos = next;
  if (listId == PlanData::L_BEDTIME) startPrayerCheck(State::CHECKLIST);
  else transition(State::CHECKLIST);
}

void startEveningQuestions() {
  if (!flagSet(PF_LIST_EVENING)) startList(PlanData::L_EVENING, State::EVENING_PRAY_QUESTION);
  else transition(State::EVENING_PRAY_QUESTION);
}

void beginFlowC() {
  pendingEveningResume = false;
  pendingEveningResumeTarget = State::DINNER_ASK;
  inFlowB = false;
  eveningPrayerAllowed = false;
  saved.flags |= PF_DAY_STARTED;
  saveProgress();
  if (locationState == Location::OUTSIDE) {
    prompt(State::EVENING_HOME, "GO HOME. PRESS Y WHEN HOME", State::EVENING_PRAY_QUESTION,
           State::EVENING_HOME);
  } else {
    startEveningQuestions();
  }
}

void beginSelectedFlow() {
  startWindowCountdown = false;
  if (flagSet(PF_SLEEP_COMPLETE)) { transition(State::SLEEP_SCREEN); return; }
  tm local{};
  if (!getLocalTimeSafe(local)) {
    showMessage("TIME NOT SET / CONNECT WIFI OR CHECK CLOCK");
    return;
  }
  const int32_t minuteNow = routineMinute(local);
  // The source specification overlaps exactly 16:20. Deterministic choice:
  // Flow B starts at 16:20; this threshold is centralized in config.h.
  if (minuteNow >= eveningStart()) beginFlowC();
  else if (minuteNow >= afternoonStart()) beginFlowB();
  else beginFlowA();
}

void beginFlowAAfterBootResume() {
  // Re-enter Flow A using the durable stage flags, which skip completed stages.
  beginFlowA();
}

void beginFlowBFromOutside() {
  if (todayIsGymDay()) {
    prompt(State::FLOWB_GYM_CLOTHES,
           "ARE YOU WEARING YOUR GYM CLOTHES? PRESS Y FOR YES, Z FOR NO",
           State::GO_PARK, State::FLOWB_CHANGE_GYM);
  } else {
    transition(State::GO_PARK);
  }
}

void startRelaxation() {
  if (!blockOn(PlanData::B_RELAX)) { setFlag(PF_RELAX_COMPLETE); afterRelaxation(); return; }
  tm local{};
  if (!getLocalTimeSafe(local)) { afterRelaxation(); return; }
  time_t now = nowEpoch();
  time_t cutoff = now - routineSeconds(local) + relaxationCutoff() * 60L;
  if (now >= cutoff) {
    setFlag(PF_RELAX_COMPLETE);
    afterRelaxation();
    return;
  }
  uint32_t duration = planMinutes(PlanData::M_RELAX) * 60UL;
  uint32_t available = static_cast<uint32_t>(cutoff - now);
  if (duration > available) duration = available;
  relaxEndEpoch = now + duration;
  startCountdown(State::RELAX_TIMER, duration, "RELAX FOR");
}

void afterRelaxation() {
  setFlag(PF_RELAX_COMPLETE);
  tm local{};
  if (!getLocalTimeSafe(local)) { startGymLibrary(); return; }
  bool enoughForHomeTrip = routineSeconds(local) + planMinutes(PlanData::M_HOME_TRIP) * 60L <= workCutoff() * 60L;
  if (enoughForHomeTrip) {
    locationState = Location::OUTSIDE;
    prompt(State::RETURN_HOME_AFTER_RELAX,
           "1. GET BACK HOME 2. CHANGE CLOTHES / PRESS Y WHEN DONE",
           State::ORG_QUESTION, State::RETURN_HOME_AFTER_RELAX);
  } else {
    relaxWillSkipHome = true;
    locationState = Location::OUTSIDE;
    saveProgress();
    startGymLibrary();
  }
}

void startOrganizeQuestion() {
  if (locationState != Location::HOME) {
    startGymLibrary();
    return;
  }
  startPrayerCheck(State::ORG_QUESTION);
}

void startMasterplan() {
  if (!blockOn(PlanData::B_MASTERPLAN)) setFlag(PF_MASTER_COMPLETE);
  if (flagSet(PF_MASTER_COMPLETE)) { startWorkPrecheck(); return; }
  startPrayerCheck(State::MASTER_ENTRY);
}

void startWorkPrecheck() {
  if (flagSet(PF_WORK_OVER)) { startGymLibrary(); return; }
  if (!blockOn(PlanData::B_WORK)) { workOver(); return; }
  if (!flagSet(PF_LIST_BEFORE_WORK)) { startList(PlanData::L_BEFORE_WORK, State::WORK_PRECHECK); return; }
  startPrayerCheck(State::WORK_START);
}

void startWorkPomodoro() {
  if (!workCanFit(planMinutes(PlanData::M_WORK))) {
    workOver();
    return;
  }
  State timerState = State::POMO_TIMER;
  startCountdown(timerState, planMinutes(PlanData::M_WORK) * 60UL,
                 workContext == WorkContext::ORGANIZE ? "ORGANIZE" : "WORK FOR");
}

void workOver() {
  timerMode = TimerMode::NONE;
  setFlag(PF_WORK_OVER);
  if (saved.workSessionsDone > 0) {
    showMessage("Well Done! Ok You've Worked Enough For Today! Your next activity is '" +
                selectedActivity() + "'");
  } else {
    showMessage("TIME FOR '" + selectedActivity() + "'");
  }
  state = State::WORK_PRECHECK;
  saved.state = static_cast<uint16_t>(state);
  saveProgress();
  // Keep the work-over message visible briefly, then enter the outing routine.
  timerMode = TimerMode::CLOCK_WAIT;
  timerStartMs = millis();
  timerDurationMs = 3500;
}

void startGymLibrary() {
  timerMode = TimerMode::NONE;
  if (flagSet(PF_GYMLIB_COMPLETE)) { startEvening(); return; }
  if (locationState == Location::HOME) {
    if (!inFlowB) startPrayerCheck(State::PREP_BATH);
    else transition(State::PREP_BATH);
  } else {
    transition(State::GO_PARK);
  }
}

void startGateWait() {
  tm local{};
  if (!getLocalTimeSafe(local)) { showMessage("TIME NOT SET / WAITING FOR CLOCK"); return; }
  time_t now = nowEpoch();
  const int32_t minuteNow = routineMinute(local);
  if (minuteNow >= gymGate()) {
    transition(State::CALL_ASK);
  } else {
    const int32_t remaining = gymGate() - minuteNow;
    gateEpoch = now + remaining * 60UL - local.tm_sec;
    state = State::WAIT_GATE;
    saved.state = static_cast<uint16_t>(state);
    saveProgress();
    showMessage("WAIT TILL GATE / NOW: " + formatClock(currentMinuteOfDay(local)));
  }
}

void startCallTimer(bool countCall) {
  if (countCall) {
    if (saved.callsDone >= dayPlan.callLimit) { transition(State::VENUE_START); return; }
    ++saved.callsDone;
    callEndedDuringBreak = false;
    callWasForcedToStop = false;
    saveProgress();
  }
  startCountdown(State::CALL_TIMER, planMinutes(PlanData::M_CALL) * 60UL, "TALK WITH HER FOR");
}

void startGymTimer() {
  startCountdown(State::GYM_TIMER, planMinutes(PlanData::M_SESSION) * 60UL, "ACTIVITY");
}

void startEvening() {
  pendingEveningResume = false;
  pendingEveningResumeTarget = State::DINNER_ASK;
  locationState = Location::HOME;
  saved.location = static_cast<uint8_t>(Location::HOME);
  saveProgress();
  startEveningQuestions();
}

void startDinnerFlow() {
  if (!blockOn(PlanData::B_DINNER) || saved.dinnerEaten || saved.dinnerDecision == 1) {
    startPrayerCheck(State::SLEEP_STEP_1);
    return;
  }
  if (saved.dinnerDecision == 2) {
    transition(State::DINNER_FOOD);
    return;
  }
  prompt(State::DINNER_ASK, "ARE YOU HUNGRY? PRESS Y FOR YES, Z FOR NO",
         State::DINNER_FOOD, State::SLEEP_STEP_1);
}

void startSleepRoutine() {
  sleepStepIndex = 0;
  transition(State::SLEEP_STEP_1);
}

void finishSleep() {
  setFlag(PF_SLEEP_COMPLETE);
  transition(State::DONE_SLEEP);
}

void startMealTimer(State timerState, const String &label) {
  startStopwatch(timerState, label, planMinutes(PlanData::M_MEAL));
}

// -----------------------------------------------------------------------------
// Entry actions for each state
// -----------------------------------------------------------------------------
void enterState(State next) {
  switch (next) {
    case State::SLEEP_SCREEN:
      timerMode = TimerMode::NONE;
      stopAllAlarmOutputs();
      showMessage("SLEEP TILL FAJR / REMAINING: --h--m");
      break;
    case State::START_PROMPT: {
      timerMode = TimerMode::NONE;
      showMessage("PRESS Y TO START YOUR DAY");
      {
        PrayerDay day{};
        tm local{};
        if (getLocalTimeSafe(local) && !prayerTimes.find(makeDateKey(local), day)) {
          setLcdRows("No prayer data", "Y=Start day");
        }
      }
      break;
    }
    case State::RESUME_PROMPT:
      prompt(State::RESUME_PROMPT,
             "YOUR DAY IS IN PROGRESS. PRESS Y TO CONTINUE, PRESS Z FOR A FRESH START",
             State::RESUME_STEP, State::START_PROMPT);
      break;
    case State::RESUME_STEP: {
      String stepName = stateName(static_cast<State>(saved.interruptedState));
      prompt(State::RESUME_STEP,
             "POWER WAS LOST DURING: " + stepName + ". DID YOU FINISH IT? PRESS Y FOR YES, Z TO REPEAT IT",
             State::START_PROMPT, State::START_PROMPT);
      setLcdRows(shortStepName(static_cast<State>(saved.interruptedState)), "Done? Y=Yes Z=No");
      break;
    }
    case State::SHOWER:
      if (!blockOn(PlanData::B_SHOWER)) { setFlag(PF_SHOWER_COMPLETE); transition(State::GET_READY); break; }
      prompt(State::SHOWER, "SHOWER / COME BACK / GET DRY / PRESS Y WHEN DONE",
             State::GET_READY, State::SHOWER);
      break;
    case State::GET_READY: {
      tm local{};
      int32_t predictedEndSeconds = static_cast<int32_t>(relaxationCutoff()) * 60L;
      if (getLocalTimeSafe(local)) {
        const int32_t afterNinetyMinutes = routineSeconds(local) + planMinutes(PlanData::M_RELAX) * 60L;
        predictedEndSeconds = std::min<int32_t>(predictedEndSeconds, afterNinetyMinutes);
      }
      const int32_t lastHomeTripStart = (workCutoff() - planMinutes(PlanData::M_HOME_TRIP)) * 60L;
      relaxWillSkipHome = predictedEndSeconds > lastHomeTripStart;
      tm today{};
      wakeClothesAreGymSuit = getLocalTimeSafe(today) && isGymDay(routineDate(today)) && relaxWillSkipHome;
      String first = wakeClothesAreGymSuit ? "WEAR YOUR GYM SUIT" : "WEAR OUTSIDE CLOTHES";
      prompt(State::GET_READY,
             "1. " + first + " 2. GO TO BATH 3. GET WUDU / PRESS Y WHEN READY",
             State::WAIT_FAJR, State::GET_READY);
      break;
    }
    case State::WAIT_FAJR: {
      PrayerDay day{};
      tm local{};
      if (!getLocalTimeSafe(local) || !prayerFor(workingDateKey(local), day)) {
        currentMessage = "No Fajr time / Y=Continue";
        setLcdRows("No Fajr time", "Y=Continue");
        break;
      }
      const int32_t nowMinute = routineMinute(local);
      if (nowMinute >= day.fajrMinute) {
        transition(State::FAJR_PRAYER);
      } else {
        const int32_t remaining = day.fajrMinute - nowMinute;
        showMessage("WAIT " + String(remaining) + "M FOR FAJR AZAN / " + formatClock(day.fajrMinute));
      }
      break;
    }
    case State::FAJR_PRAYER:
      prompt(State::FAJR_PRAYER, "DO FAJR PRAYER / PRESS Y WHEN DONE",
             State::GYM_CLOTHES_RECHECK, State::FAJR_PRAYER);
      break;
    case State::GYM_CLOTHES_RECHECK: {
      if (!blockOn(PlanData::B_RELAX)) { // No outing in the morning.
        setFlag(static_cast<ProgressFlag>(PF_WAKE_COMPLETE | PF_RELAX_COMPLETE | PF_RETURNED_HOME_AM));
        startPrayerCheck(State::ORG_QUESTION);
        break;
      }
      tm local{};
      if (getLocalTimeSafe(local) && isGymDay(routineDate(local))) {
        const int32_t afterNinetyMinutes = routineSeconds(local) + planMinutes(PlanData::M_RELAX) * 60L;
        const int32_t endSeconds = std::min<int32_t>(relaxationCutoff() * 60L, afterNinetyMinutes);
        const int32_t lastHomeTripStart = (workCutoff() - planMinutes(PlanData::M_HOME_TRIP)) * 60L;
        bool noHome = endSeconds > lastHomeTripStart;
        if (noHome && !wakeClothesAreGymSuit) {
          prompt(State::GYM_CLOTHES_RECHECK,
                 "CHANGE INTO YOUR GYM SUIT NOW. YOU WILL NOT COME BACK HOME BEFORE THE GYM. PRESS Y WHEN DONE",
                 State::GO_NATURE, State::GYM_CLOTHES_RECHECK);
          break;
        }
      }
      transition(State::GO_NATURE);
      break;
    }
    case State::GO_NATURE:
      prompt(State::GO_NATURE,
             "GO TO NATURE: 1. PUT ON YOUR SHOES 2. GO TO A GRASSY PLACE / PRESS Y ONLY WHEN YOUR SHOES TOUCH THE GRASS",
             State::RELAX_TIMER, State::GO_NATURE);
      break;
    case State::RELAX_TIMER:
      startRelaxation();
      break;
    case State::RELAX_ALARM:
      startRepeatingAlarm();
      showMessage("RELAXED ENOUGH! / PRESS Y TO SILENCE THIS ALARM AND CONTINUE");
      break;
    case State::RETURN_HOME_AFTER_RELAX:
      prompt(State::RETURN_HOME_AFTER_RELAX,
             "1. GET BACK HOME 2. CHANGE CLOTHES / PRESS Y WHEN DONE",
             State::ORG_QUESTION, State::RETURN_HOME_AFTER_RELAX);
      break;
    case State::ORG_QUESTION:
      if (!blockOn(PlanData::B_ORGANIZE)) { setFlag(PF_ORGANIZE_COMPLETE); startMasterplan(); break; }
      prompt(State::ORG_QUESTION, "DOES YOUR ROOM NEED ORGANIZATION? PRESS Y FOR YES, Z FOR NO",
             State::ORG_START, State::MASTER_ENTRY);
      break;
    case State::ORG_START:
      if (!workCanFit(planMinutes(PlanData::M_WORK))) { workOver(); break; }
      prompt(State::ORG_START, "1. START ORGANIZING 2. YOUR ROOM / PRESS Y WHEN STARTED",
             State::POMO_TIMER, State::ORG_START);
      break;
    case State::MASTER_ENTRY:
      if (!blockOn(PlanData::B_MASTERPLAN)) { setFlag(PF_MASTER_COMPLETE); startWorkPrecheck(); break; }
      prompt(State::MASTER_ENTRY, "GRAB YOUR MASTERPLAN AND PRESS Y. IF YOU DIDN'T MAKE IT OR LOST IT, PRESS Z",
             State::MASTER_REVIEW_GOAL, State::MASTER_BUILD_0);
      break;
    case State::MASTER_REVIEW_GOAL:
      prompt(State::MASTER_REVIEW_GOAL, "IS YOUR BIGGEST LIFE GOAL STILL YOUR GOAL? PRESS Y YES, Z NO",
             State::MASTER_REVIEW_HORIZONS, State::MASTER_BUILD_0);
      break;
    case State::MASTER_REVIEW_HORIZONS:
      prompt(State::MASTER_REVIEW_HORIZONS, "DO YOUR HORIZONS NEED TO CHANGE? PRESS Y YES, Z NO",
             State::MASTER_BUILD_0, State::MASTER_REVIEW_HORIZON_CURRENT);
      break;
    case State::MASTER_REVIEW_HORIZON_CURRENT:
      prompt(State::MASTER_REVIEW_HORIZON_CURRENT, "IS THE HORIZON MARKED WITH A LINE STILL CURRENT? PRESS Y YES, Z IT IS DONE",
             State::MASTER_MILESTONES, State::MASTER_MARK_HORIZON_DONE);
      break;
    case State::MASTER_MARK_HORIZON_DONE:
      prompt(State::MASTER_MARK_HORIZON_DONE, "WRITE DONE! BESIDE IT. DO NOT CROSS IT OUT. MARK THE NEW CURRENT HORIZON. PRESS Y WHEN DONE",
             State::MASTER_MILESTONES, State::MASTER_MARK_HORIZON_DONE);
      break;
    case State::MASTER_MILESTONES:
      prompt(State::MASTER_MILESTONES, "IS THE CURRENT HORIZON'S MILESTONE LIST UP TO DATE? PRESS Y YES, Z NO",
             State::MASTER_REVIEW_MILESTONE_CURRENT, State::MASTER_WRITE_MILESTONES);
      break;
    case State::MASTER_WRITE_MILESTONES:
      prompt(State::MASTER_WRITE_MILESTONES, "WRITE OR UPDATE THE MILESTONES FOR THIS HORIZON. PRESS Y WHEN DONE",
             State::MASTER_REVIEW_MILESTONE_CURRENT, State::MASTER_WRITE_MILESTONES);
      break;
    case State::MASTER_REVIEW_MILESTONE_CURRENT:
      prompt(State::MASTER_REVIEW_MILESTONE_CURRENT, "IS THE MILESTONE MARKED WITH A LINE STILL CURRENT? PRESS Y YES, Z IT IS DONE",
             State::MASTER_TASKS, State::MASTER_MARK_MILESTONE_DONE);
      break;
    case State::MASTER_MARK_MILESTONE_DONE:
      prompt(State::MASTER_MARK_MILESTONE_DONE, "WRITE DONE! BESIDE IT. DO NOT CROSS IT OUT. MARK THE NEW CURRENT MILESTONE. PRESS Y WHEN DONE",
             State::MASTER_TASKS, State::MASTER_MARK_MILESTONE_DONE);
      break;
    case State::MASTER_TASKS:
      prompt(State::MASTER_TASKS, "DO YOU HAVE A TASK LIST FOR THE CURRENT MILESTONE? PRESS Y YES, Z NO",
             State::MASTER_SUCCESS, State::MASTER_WRITE_TASKS);
      break;
    case State::MASTER_WRITE_TASKS:
      prompt(State::MASTER_WRITE_TASKS, "WRITE THE TASK LIST FOR THE CURRENT MILESTONE. PRESS Y WHEN DONE",
             State::MASTER_SUCCESS, State::MASTER_WRITE_TASKS);
      break;
    case State::MASTER_BUILD_0:
      prompt(State::MASTER_BUILD_0, "PREPARE A PEN, PAPER AND A CLEAN, SEMI-QUIET PLACE. PRESS Y WHEN READY",
             State::MASTER_BUILD_1, State::MASTER_BUILD_0);
      break;
    case State::MASTER_BUILD_1:
      prompt(State::MASTER_BUILD_1, "WRITE 'MASTERPLAN' AT THE TOP OF THE PAGE. PRESS Y WHEN DONE",
             State::MASTER_BUILD_2, State::MASTER_BUILD_1);
      break;
    case State::MASTER_BUILD_2:
      prompt(State::MASTER_BUILD_2, "WRITE YOUR BIGGEST GOAL. PRESS Y WHEN DONE",
             State::MASTER_BUILD_3, State::MASTER_BUILD_2);
      break;
    case State::MASTER_BUILD_3:
      prompt(State::MASTER_BUILD_3, "WRITE YOUR HORIZONS, EACH WITH A START DATE AND DURATION. PRESS Y WHEN DONE",
             State::MASTER_BUILD_4, State::MASTER_BUILD_3);
      break;
    case State::MASTER_BUILD_4:
      prompt(State::MASTER_BUILD_4, "MARK THE CURRENT HORIZON WITH A LINE. PRESS Y WHEN DONE",
             State::MASTER_BUILD_5, State::MASTER_BUILD_4);
      break;
    case State::MASTER_BUILD_5:
      prompt(State::MASTER_BUILD_5, "WRITE THE MILESTONES FOR THE CURRENT HORIZON. PRESS Y WHEN DONE",
             State::MASTER_BUILD_6, State::MASTER_BUILD_5);
      break;
    case State::MASTER_BUILD_6:
      prompt(State::MASTER_BUILD_6, "MARK THE CURRENT MILESTONE WITH A LINE. PRESS Y WHEN DONE",
             State::MASTER_BUILD_7, State::MASTER_BUILD_6);
      break;
    case State::MASTER_BUILD_7:
      prompt(State::MASTER_BUILD_7, "COMPILE THE TASK LIST FOR THE CURRENT MILESTONE. PRESS Y WHEN DONE",
             State::MASTER_SUCCESS, State::MASTER_BUILD_7);
      break;
    case State::MASTER_SUCCESS:
      prompt(State::MASTER_SUCCESS, "Well Done! Now you have a map. Work according to it, work on your task list daily, and finish it as soon as possible! JUST PRESS Y FOR NO REASON!",
             State::MASTER_WALL_1, State::MASTER_WALL_1);
      break;
    case State::MASTER_WALL_1:
      prompt(State::MASTER_WALL_1, "PUT A4 PAPER 1 ON WALL: MAIN GOAL AND HORIZONS. PRESS Y WHEN DONE",
             State::MASTER_WALL_2, State::MASTER_WALL_1);
      break;
    case State::MASTER_WALL_2:
      prompt(State::MASTER_WALL_2, "PUT A4 PAPER 2 ON WALL: CURRENT HORIZON MILESTONES. PRESS Y WHEN DONE",
             State::MASTER_WALL_3, State::MASTER_WALL_2);
      break;
    case State::MASTER_WALL_3:
      prompt(State::MASTER_WALL_3, "PUT A4 PAPER 3 ON WALL: CURRENT MILESTONE TASKS. PRESS Y WHEN DONE",
             State::WORK_START, State::MASTER_WALL_3);
      break;
    case State::WORK_PRECHECK:
      startWorkPrecheck();
      break;
    case State::WORK_START:
      if (!workCanFit(planMinutes(PlanData::M_WORK))) { workOver(); break; }
      prompt(State::WORK_START, "1. START WORKING / PRESS Y WHEN STARTED", State::POMO_TIMER, State::WORK_START);
      break;
    case State::POMO_TIMER:
      if (timerMode != TimerMode::COUNTDOWN) startWorkPomodoro();
      break;
    case State::POMO_ALARM:
      startRepeatingAlarm();
      showMessage("POMO COMPLETE / PRESS Y TO STOP ALARM AND START BREAK");
      break;
    case State::POMO_BREAK:
      if (timerMode != TimerMode::COUNTDOWN) {
        uint16_t breakMinutes = (saved.workSessionsDone > 0 && saved.workSessionsDone % planMinutes(PlanData::M_LONG_EVERY) == 0) ? planMinutes(PlanData::M_LONG_BREAK) : planMinutes(PlanData::M_SHORT_BREAK);
        startCountdown(State::POMO_BREAK, breakMinutes * 60UL, "POMO BREAK");
      }
      break;
    case State::PRAYER_PROMPT:
      showMessage(prayerMessage(currentPrayerIndex));
      break;
    case State::LUNCH_ASK:
      if (!blockOn(PlanData::B_LUNCH)) { continuePrayerCheck(); break; }
      prompt(State::LUNCH_ASK, "DO YOU WANT TO EAT LUNCH? PRESS Y FOR YES, Z FOR NO",
             State::LUNCH_FOOD, State::PRAYER_PROMPT);
      break;
    case State::LUNCH_FOOD:
      prompt(State::LUNCH_FOOD, "DO YOU HAVE FOOD READY? PRESS Y: I HAVE FOOD, Z: I MUST COOK",
             State::LUNCH_START_EAT, State::LUNCH_COOK);
      break;
    case State::LUNCH_COOK:
      if (timerMode != TimerMode::COUNT_UP) startStopwatch(State::LUNCH_COOK, "COOKING LUNCH", planMinutes(PlanData::M_MEAL));
      break;
    case State::LUNCH_START_EAT:
      prompt(State::LUNCH_START_EAT, "PRESS Y WHEN YOU STARTED EATING",
             State::LUNCH_EAT, State::LUNCH_START_EAT);
      break;
    case State::LUNCH_EAT:
      if (timerMode != TimerMode::COUNT_UP) startStopwatch(State::LUNCH_EAT, "EATING LUNCH", planMinutes(PlanData::M_MEAL));
      break;
    case State::FLOWB_HOME_OUTSIDE:
      prompt(State::FLOWB_HOME_OUTSIDE, "ARE YOU HOME OR OUTSIDE? PRESS Y FOR HOME, Z FOR OUTSIDE",
             State::PREP_BATH, State::FLOWB_GYM_CLOTHES);
      break;
    case State::FLOWB_GYM_CLOTHES:
      beginFlowBFromOutside();
      break;
    case State::FLOWB_CHANGE_GYM:
      prompt(State::FLOWB_CHANGE_GYM,
             "GO HOME, CHANGE INTO GYM SUIT, THEN GO TO THE GRASS PARK. PRESS Y WHEN AT THE GRASS",
             State::GO_PARK, State::FLOWB_CHANGE_GYM);
      break;
    case State::PREP_BATH:
      prompt(State::PREP_BATH, "GO TO BATH / PRESS Y WHEN DONE", State::PREP_CLOTHES, State::PREP_BATH);
      break;
    case State::PREP_CLOTHES:
      prompt(State::PREP_CLOTHES,
             todayIsGymDay()
               ? "WEAR YOUR GYM SUIT / PRESS Y WHEN DONE"
               : "WEAR YOUR FORMAL OUTFIT / PRESS Y WHEN DONE",
             State::GO_PARK, State::PREP_CLOTHES);
      break;
    case State::GO_PARK:
      prompt(State::GO_PARK,
             todayIsGymDay()
               ? "GO TO GRASS PARK NEAR GYM / PRESS Y WHEN YOU REACHED THERE"
               : "GO TO LIBRARY PARK / PRESS Y WHEN YOU REACHED THERE",
             State::WAIT_GATE, State::GO_PARK);
      break;
    case State::WAIT_GATE:
      startGateWait();
      break;
    case State::CALL_ASK:
      if (!blockOn(PlanData::B_CALL)) { transition(State::VENUE_START); break; }
      prompt(State::CALL_ASK, "DO YOU WANT TO TALK WITH HER TODAY? PRESS Y FOR YES, Z FOR NO",
             State::CALL_TIMER, State::VENUE_START);
      break;
    case State::CALL_TIMER:
      if (timerMode != TimerMode::COUNTDOWN) startCallTimer(false);
      break;
    case State::CALL_BREAK:
      if (timerMode != TimerMode::COUNTDOWN) startCountdown(State::CALL_BREAK, planMinutes(PlanData::M_CALL_BREAK) * 60UL, "CALL BREAK");
      break;
    case State::CALL_ALARM:
      startRepeatingAlarm();
      showMessage("END THE CALL NOW / PRESS Y TO STOP ALARM");
      break;
    case State::CALL_AGAIN:
      prompt(State::CALL_AGAIN, "TALK WITH HER AGAIN? PRESS Y FOR YES, Z FOR NO",
             State::CALL_TIMER, State::VENUE_START);
      break;
    case State::VENUE_START:
      prompt(State::VENUE_START,
             "GET INSIDE THE " + selectedActivity() + ". PRESS Y WHEN YOU STARTED " +
             (todayIsGymDay() ? "WORKOUT" : "THE SESSION"),
             State::GYM_TIMER, State::VENUE_START);
      break;
    case State::GYM_TIMER:
      if (timerMode != TimerMode::COUNTDOWN) startGymTimer();
      break;
    case State::GYM_ALARM:
      startRepeatingAlarm();
      showMessage("SESSION COMPLETE / PRESS Y TO STOP ALARM AND START BREAK");
      break;
    case State::GYM_BREAK:
      if (timerMode != TimerMode::COUNTDOWN) startCountdown(State::GYM_BREAK, planMinutes(PlanData::M_SHORT_BREAK) * 60UL, "POMO BREAK");
      break;
    case State::GYM_CONTINUE:
      prompt(State::GYM_CONTINUE, "DO YOU WANT TO CONTINUE? PRESS Y FOR YES, Z FOR NO",
             State::GYM_TIMER, State::RETURN_HOME_AFTER_GYM);
      break;
    case State::RETURN_HOME_AFTER_GYM:
      prompt(State::RETURN_HOME_AFTER_GYM,
             "GO BACK HOME / CHANGE YOUR CLOTHES / PRESS Y WHEN CHANGED CLOTHES",
             State::EVENING_PRAY_QUESTION, State::RETURN_HOME_AFTER_GYM);
      break;
    case State::EVENING_HOME:
      prompt(State::EVENING_HOME, "GO HOME. PRESS Y WHEN HOME",
             State::EVENING_PRAY_QUESTION, State::EVENING_HOME);
      break;
    case State::EVENING_PRAY_QUESTION:
      prompt(State::EVENING_PRAY_QUESTION,
             "CAN YOU PRAY TONIGHT? PRESS Y FOR YES, Z IF YOU NEED A SHOWER (GHUSL) FIRST",
             State::DINNER_ASK, State::DINNER_ASK);
      break;
    case State::DINNER_ASK:
      startDinnerFlow();
      break;
    case State::DINNER_FOOD:
      prompt(State::DINNER_FOOD, "DO YOU HAVE FOOD READY? PRESS Y: I HAVE FOOD, Z: I MUST COOK",
             State::DINNER_START_EAT, State::DINNER_COOK);
      break;
    case State::DINNER_COOK:
      if (timerMode != TimerMode::COUNT_UP) startStopwatch(State::DINNER_COOK, "COOKING DINNER", planMinutes(PlanData::M_MEAL));
      break;
    case State::DINNER_START_EAT:
      prompt(State::DINNER_START_EAT, "PRESS Y WHEN YOU STARTED DINNER",
             State::DINNER_EAT, State::DINNER_START_EAT);
      break;
    case State::DINNER_EAT:
      if (timerMode != TimerMode::COUNT_UP) startStopwatch(State::DINNER_EAT, "EATING DINNER", planMinutes(PlanData::M_MEAL));
      break;
    case State::SLEEP_STEP_1: case State::SLEEP_STEP_2: case State::SLEEP_STEP_3:
    case State::SLEEP_STEP_4: case State::SLEEP_STEP_5: case State::SLEEP_STEP_6:
      startList(PlanData::L_BEDTIME, State::FINAL_PRAYER_WAIT); // Older saves land here too.
      break;
    case State::CHECKLIST:
      if (listStep()) prompt(State::CHECKLIST, "STEP " + String(dayPlan.lists[listId][listPos].screen.name),
                             State::CHECKLIST, State::CHECKLIST);
      else finishList();
      break;
    case State::FINAL_PRAYER_WAIT:
      finalPrayerWait();
      break;
    case State::DONE_SLEEP:
      setFlag(PF_SLEEP_COMPLETE);
      transition(State::SLEEP_SCREEN);
      break;
    default:
      break;
  }
}

// -----------------------------------------------------------------------------
// Timer callback and display renderers
// -----------------------------------------------------------------------------
void timerExpired() {
  dismissOverlays();
  switch (state) {
    case State::RELAX_TIMER:
      transition(State::RELAX_ALARM);
      break;
    case State::POMO_TIMER:
      ++saved.workSessionsDone;
      saveProgress();
      transition(State::POMO_ALARM);
      break;
    case State::POMO_BREAK:
      startPrayerCheck(afterPomodoroBreak);
      break;
    case State::CALL_TIMER:
      startCountdown(State::CALL_BREAK, planMinutes(PlanData::M_CALL_BREAK) * 60UL, "CALL BREAK");
      break;
    case State::CALL_BREAK:
      if (callEndedDuringBreak) {
        transition(State::VENUE_START);
      } else {
        transition(State::CALL_ALARM);
      }
      break;
    case State::GYM_TIMER:
      transition(State::GYM_ALARM);
      break;
    case State::GYM_BREAK:
      transition(State::GYM_CONTINUE);
      break;
    case State::WAIT_GATE:
      transition(State::CALL_ASK);
      break;
    default:
      timerMode = TimerMode::NONE;
      break;
  }
}

void renderTimerForState(uint32_t secondsLeft) {
  switch (state) {
    case State::RELAX_TIMER:
      showRemaining("RELAX FOR", secondsLeft);
      break;
    case State::POMO_TIMER:
      showRemaining(workContext == WorkContext::ORGANIZE ? "ORGANIZE" : "WORK FOR", secondsLeft);
      break;
    case State::POMO_BREAK:
      showRemaining("POMO BREAK", secondsLeft);
      break;
    case State::CALL_TIMER:
      showRemaining("TALK WITH HER", secondsLeft);
      break;
    case State::CALL_BREAK:
      showRemaining("CALL BREAK", secondsLeft);
      break;
    case State::GYM_TIMER:
      showRemaining("ACTIVITY", secondsLeft);
      break;
    case State::GYM_BREAK:
      showRemaining("POMO BREAK", secondsLeft);
      break;
    default:
      break;
  }
}

void renderStopwatchForState(uint32_t secondsElapsed) {
  String label;
  if (state == State::LUNCH_COOK) label = "COOKING LUNCH";
  else if (state == State::LUNCH_EAT) label = "EATING LUNCH";
  else if (state == State::DINNER_COOK) label = "COOKING DINNER";
  else label = "EATING DINNER";
  showRemaining(label, secondsElapsed, planMinutes(PlanData::M_MEAL));
}

// -----------------------------------------------------------------------------
// Work and routine transitions
// -----------------------------------------------------------------------------
void afterOrganizePomodoro() {
  workContext = WorkContext::ORGANIZE;
  afterPomodoroBreak = State::ORG_QUESTION;
  saveProgress();
}

void afterNormalWorkPomodoro() {
  workContext = WorkContext::NORMAL_WORK;
  afterPomodoroBreak = State::WORK_START;
  saveProgress();
}

void startAppropriateWorkBreak() {
  uint16_t breakMinutes = (saved.workSessionsDone > 0 && saved.workSessionsDone % planMinutes(PlanData::M_LONG_EVERY) == 0)
                            ? planMinutes(PlanData::M_LONG_BREAK) : planMinutes(PlanData::M_SHORT_BREAK);
  if (!workCanFit(breakMinutes + planMinutes(PlanData::M_WORK))) {
    workOver();
    return;
  }
  startCountdown(State::POMO_BREAK, breakMinutes * 60UL, "POMO BREAK");
}

void beginCurrentWorkPomodoro() {
  if (!workCanFit(planMinutes(PlanData::M_WORK))) { workOver(); return; }
  startWorkPomodoro();
}

void startLunch() {
  prompt(State::LUNCH_ASK, "DO YOU WANT TO EAT LUNCH? PRESS Y FOR YES, Z FOR NO",
         State::LUNCH_FOOD, State::PRAYER_PROMPT);
}

void afterLunch() {
  saved.lunchDecision = saved.lunchDecision == 0 ? 2 : saved.lunchDecision;
  saveProgress();
  if (prayerCheckActive) continuePrayerCheck();
  else startPrayerCheck(State::WORK_PRECHECK);
}

void afterDinner() {
  startPrayerCheck(State::SLEEP_STEP_1);
}

void finalPrayerWait(bool saveCheckpoint) {
  if (!eveningPrayerAllowed) {
    finishSleep();
    return;
  }
  PrayerDay day{};
  tm local{};
  if (!getLocalTimeSafe(local) || !prayerFor(workingDateKey(local), day)) {
    finishSleep();
    return;
  }
  const int32_t nowMinute = routineMinute(local);
  int nextIndex = -1;
  int32_t nextMinute = 100000;
  for (uint8_t i = 0; i < 3; ++i) {
    if (!(saved.prayerDone & (1U << i))) {
      uint16_t pmin = prayerMinute(i, day);
      if (pmin > nowMinute && pmin < nextMinute) {
        nextMinute = pmin;
        nextIndex = i;
      }
    }
  }
  if (nextIndex < 0) {
    startPrayerCheck(State::DONE_SLEEP);
    return;
  }
  state = State::FINAL_PRAYER_WAIT;
  saved.state = static_cast<uint16_t>(state);
  if (saveCheckpoint) saveProgress();
  showMessage("WAIT " + String(nextMinute - nowMinute) + "M FOR " + prayerName(nextIndex) + " / PRAY BEFORE SLEEP");
}

// Questions, waits and "press when you start" screens are simply shown again.
bool needsNoConfirmation(State s) {
  switch (s) {
    case State::SLEEP_SCREEN: case State::START_PROMPT: case State::RESUME_PROMPT:
    case State::RESUME_STEP: case State::WAKE_ALARM: case State::WAIT_FAJR:
    case State::ORG_QUESTION: case State::ORG_START: case State::MASTER_ENTRY:
    case State::MASTER_REVIEW_GOAL: case State::MASTER_REVIEW_HORIZONS:
    case State::MASTER_REVIEW_HORIZON_CURRENT: case State::MASTER_MILESTONES:
    case State::MASTER_REVIEW_MILESTONE_CURRENT: case State::MASTER_TASKS:
    case State::WORK_PRECHECK: case State::WORK_START: case State::LUNCH_ASK:
    case State::LUNCH_FOOD: case State::LUNCH_START_EAT: case State::FLOWB_HOME_OUTSIDE:
    case State::FLOWB_GYM_CLOTHES: case State::WAIT_GATE: case State::CALL_ASK:
    case State::CALL_AGAIN: case State::VENUE_START: case State::GYM_CONTINUE:
    case State::EVENING_PRAY_QUESTION: case State::DINNER_ASK: case State::DINNER_FOOD:
    case State::DINNER_START_EAT: case State::FINAL_PRAYER_WAIT: case State::DONE_SLEEP:
      return true;
    default: return false;
  }
}

// Step names that fit one LCD row.
const char *builtInStepName(State s) {
  switch (s) {
    case State::SHOWER: return "Shower";
    case State::GET_READY: return "Dress + wudu";
    case State::FAJR_PRAYER: return "Fajr prayer";
    case State::GYM_CLOTHES_RECHECK: return "Change clothes";
    case State::GO_NATURE: return "Go to grass";
    case State::RELAX_TIMER: case State::RELAX_ALARM: return "Relaxation";
    case State::RETURN_HOME_AFTER_RELAX: return "Return home";
    case State::MASTER_MARK_HORIZON_DONE: return "Mark stage done";
    case State::MASTER_WRITE_MILESTONES: return "Write key steps";
    case State::MASTER_MARK_MILESTONE_DONE: return "Mark step done";
    case State::MASTER_WRITE_TASKS: return "Write task list";
    case State::MASTER_BUILD_0: return "Get pen + paper";
    case State::MASTER_BUILD_1: return "Plan title";
    case State::MASTER_BUILD_2: return "Write main goal";
    case State::MASTER_BUILD_3: return "List time stages";
    case State::MASTER_BUILD_4: return "Mark stage";
    case State::MASTER_BUILD_5: return "Write key steps";
    case State::MASTER_BUILD_6: return "Mark key step";
    case State::MASTER_BUILD_7: return "Write task list";
    case State::MASTER_SUCCESS: return "Plan is ready";
    case State::MASTER_WALL_1: return "Wall paper 1";
    case State::MASTER_WALL_2: return "Wall paper 2";
    case State::MASTER_WALL_3: return "Wall paper 3";
    case State::POMO_TIMER: case State::POMO_ALARM: return "Work session";
    case State::POMO_BREAK: return "Work break";
    case State::PRAYER_PROMPT: return "Prayer";
    case State::LUNCH_COOK: return "Cook lunch";
    case State::LUNCH_EAT: return "Eat lunch";
    case State::FLOWB_CHANGE_GYM: return "Change clothes";
    case State::PREP_BATH: return "Bathroom";
    case State::PREP_CLOTHES: return "Get dressed";
    case State::GO_PARK: return "Go to park";
    case State::CALL_TIMER: case State::CALL_BREAK: case State::CALL_ALARM: return "Phone call";
    case State::GYM_TIMER: case State::GYM_ALARM: return "Session";
    case State::GYM_BREAK: return "Session break";
    case State::RETURN_HOME_AFTER_GYM: return "Home + change";
    case State::EVENING_HOME: return "Go home";
    case State::DINNER_COOK: return "Cook dinner";
    case State::DINNER_EAT: return "Eat dinner";
    case State::SLEEP_STEP_1: return "Shut down PC";
    case State::SLEEP_STEP_2: return "Water + teeth";
    case State::SLEEP_STEP_3: return "Bathroom";
    case State::SLEEP_STEP_4: return "Make bed";
    case State::SLEEP_STEP_5: return "Plug in device";
    case State::SLEEP_STEP_6: return "Lights off";
    case State::CHECKLIST: return listStep() ? dayPlan.lists[listId][listPos].screen.name : "Last step";
    default: return "Last step";
  }
}

// The plan's short name for a step, if it has one.
const char *planNameKey(State s) {
  switch (s) {
    case State::RELAX_ALARM: return "relax";
    case State::POMO_ALARM: return "work";
    case State::CALL_BREAK: case State::CALL_ALARM: return "call";
    case State::SHOWER: return "shower";
    case State::GET_READY: return "dress_out";
    case State::FAJR_PRAYER: return "pray_fajr";
    case State::GO_NATURE: return "to_nature";
    case State::RELAX_TIMER: return "relax";
    case State::RETURN_HOME_AFTER_RELAX: return "return_home";
    case State::MASTER_MARK_HORIZON_DONE: return "mp_stage_done";
    case State::MASTER_WRITE_MILESTONES: return "mp_write_steps";
    case State::MASTER_MARK_MILESTONE_DONE: return "mp_step_done";
    case State::MASTER_WRITE_TASKS: return "mp_write_tasks";
    case State::MASTER_BUILD_0: return "mp_pen";
    case State::MASTER_BUILD_1: return "mp_title";
    case State::MASTER_BUILD_2: return "mp_main_goal";
    case State::MASTER_BUILD_3: return "mp_stages";
    case State::MASTER_BUILD_4: return "mp_mark_stage";
    case State::MASTER_BUILD_5: return "mp_key_steps";
    case State::MASTER_BUILD_6: return "mp_mark_step";
    case State::MASTER_BUILD_7: return "mp_task_list";
    case State::MASTER_SUCCESS: return "mp_ready";
    case State::MASTER_WALL_1: return "mp_wall_1";
    case State::MASTER_WALL_2: return "mp_wall_2";
    case State::MASTER_WALL_3: return "mp_wall_3";
    case State::POMO_TIMER: return "work";
    case State::POMO_BREAK: return "break";
    case State::PRAYER_PROMPT: return "pray_dhuhr";
    case State::LUNCH_COOK: return "lunch_cook";
    case State::LUNCH_EAT: return "lunch_eat";
    case State::PREP_BATH: return "bathroom";
    case State::CALL_TIMER: return "call";
    case State::RETURN_HOME_AFTER_GYM: return "back_home";
    case State::EVENING_HOME: return "go_home";
    case State::DINNER_COOK: return "dinner_cook";
    case State::DINNER_EAT: return "dinner_eat";
    default: return nullptr;
  }
}

const char *shortStepName(State s) {
  const char *key = planNameKey(s);
  const PlanData::Screen *screen = key ? planScreen(key) : nullptr;
  return screen && screen->name[0] ? screen->name : builtInStepName(s);
}

void resumeInterrupted(bool isD) {
      State interrupted = static_cast<State>(saved.interruptedState);
      if (isD) {
        switch (interrupted) {
          case State::SHOWER: saved.flags |= PF_SHOWER_COMPLETE; break;
          case State::FAJR_PRAYER: saved.prayerDone |= 0x01; break;
          case State::PRAYER_PROMPT: saved.prayerDone |= static_cast<uint8_t>(1U << currentPrayerIndex); break;
          case State::GO_NATURE: saved.flags |= PF_WAKE_COMPLETE; saved.location = static_cast<uint8_t>(Location::OUTSIDE); locationState = Location::OUTSIDE; break;
          case State::RELAX_TIMER: case State::RELAX_ALARM: saved.flags |= PF_RELAX_COMPLETE; break;
          case State::RETURN_HOME_AFTER_RELAX: saved.flags |= PF_RETURNED_HOME_AM; saved.location = static_cast<uint8_t>(Location::HOME); locationState = Location::HOME; break;
          case State::RETURN_HOME_AFTER_GYM: saved.flags |= PF_GYMLIB_COMPLETE | PF_RETURNED_HOME_PM; saved.location = static_cast<uint8_t>(Location::HOME); locationState = Location::HOME; break;
          case State::EVENING_HOME: saved.location = static_cast<uint8_t>(Location::HOME); locationState = Location::HOME; break;
          case State::GO_PARK: case State::FLOWB_CHANGE_GYM: saved.location = static_cast<uint8_t>(Location::OUTSIDE); locationState = Location::OUTSIDE; break;
          case State::ORG_QUESTION: saved.flags |= PF_ORGANIZE_COMPLETE; break;
          case State::MASTER_WALL_3: saved.flags |= PF_MASTER_COMPLETE; break;
          case State::POMO_TIMER: ++saved.workSessionsDone; break;
          case State::LUNCH_EAT: saved.lunchEaten = 1; saved.lunchDecision = 2; break;
          case State::DINNER_EAT: saved.dinnerEaten = 1; saved.dinnerDecision = 2; break;
          case State::EVENING_PRAY_QUESTION: eveningPrayerAllowed = true; break;
          default: break;
        }
      }
      if (interrupted == State::WAKE_ALARM || interrupted == State::START_PROMPT ||
          interrupted == State::SLEEP_SCREEN || interrupted == State::RESUME_PROMPT ||
          interrupted == State::RESUME_STEP) {
        beginSelectedFlow();
        return;
      }
      if (interrupted == State::CHECKLIST && isD) { // That step is done.
        const int next = listStepFrom(listId, listPos + 1);
        if (next >= 0) listPos = next;
        else {
          if (listId == PlanData::L_BEFORE_WORK) saved.flags |= PF_LIST_BEFORE_WORK;
          if (listId == PlanData::L_EVENING) saved.flags |= PF_LIST_EVENING;
          saved.interruptedNextD = listNext;
        }
      }
      State target = isD ? static_cast<State>(saved.interruptedNextD) : interrupted;
      if (interrupted == State::CALL_BREAK) {
        callEndedDuringBreak = static_cast<State>(saved.interruptedNextD) == State::VENUE_START;
      }
      saveProgress();
      tm local{};
      if (getLocalTimeSafe(local)) {
        const int32_t m = routineMinute(local);
        if (m >= eveningStart() && interrupted == State::EVENING_PRAY_QUESTION &&
            static_cast<State>(saved.interruptedNextD) != State::DINNER_ASK) {
          showEveningResumeQuestion(static_cast<State>(saved.interruptedNextD));
        }
        else if (m >= eveningStart() && isFlowCResumeState(interrupted)) {
          showEveningResumeQuestion(target);
        }
        else if (m >= eveningStart()) beginFlowC();
        else if (m >= afternoonStart() && flagSet(PF_GYMLIB_COMPLETE)) startEvening();
        else if (m >= afternoonStart() && !isFlowBState(interrupted)) beginFlowB();
        else if (interrupted == State::PRAYER_PROMPT && isD) afterPrayerDone();
        else if (interrupted == State::FAJR_PRAYER && isD) startList(PlanData::L_MORNING, State::GYM_CLOTHES_RECHECK);
        else if (isD && (interrupted == State::RELAX_TIMER || interrupted == State::RELAX_ALARM)) { speakerStop(); afterRelaxation(); }
        else if (isD && (interrupted == State::POMO_TIMER || interrupted == State::POMO_ALARM)) {
          speakerStop();
          if (workContext == WorkContext::ORGANIZE) afterOrganizePomodoro();
          else afterNormalWorkPomodoro();
          startAppropriateWorkBreak();
        }
        else if (isD && interrupted == State::POMO_BREAK) startPrayerCheck(afterPomodoroBreak);
        else if (isD && (interrupted == State::GYM_TIMER || interrupted == State::GYM_ALARM)) { speakerStop(); startCountdown(State::GYM_BREAK, planMinutes(PlanData::M_SHORT_BREAK) * 60UL, "POMO BREAK"); }
        else if (isD && interrupted == State::GYM_BREAK) transition(State::GYM_CONTINUE);
        else if (isD && interrupted == State::CALL_TIMER) transition(State::CALL_BREAK);
        else if (isD && (interrupted == State::CALL_BREAK || interrupted == State::CALL_ALARM)) {
          speakerStop();
          transition(saved.callsDone >= dayPlan.callLimit ? State::VENUE_START : State::CALL_AGAIN);
        }
        else if (interrupted == State::FLOWB_CHANGE_GYM && isD) { setLocation(Location::OUTSIDE); startGateWait(); }
        else if (interrupted == State::RETURN_HOME_AFTER_RELAX && isD) startPrayerCheck(State::ORG_QUESTION);
        else if (interrupted == State::LUNCH_EAT && isD) startPrayerCheck(prayerReturnState);
        else if (interrupted == State::DINNER_EAT && isD) startPrayerCheck(State::SLEEP_STEP_1);
        else if (interrupted == State::MASTER_WALL_3 && isD) startWorkPrecheck();
        else if (interrupted == State::ORG_QUESTION && isD) startMasterplan();
        else if (m >= afternoonStart() && isFlowBState(interrupted)) transition(target);
        else if (target == State::START_PROMPT || target == State::RESUME_STEP || target == State::SLEEP_SCREEN) beginFlowA();
        else transition(target);
      } else transition(State::START_PROMPT);
}

// -----------------------------------------------------------------------------
// Button state transitions
// -----------------------------------------------------------------------------
void handleButton(Button button) {
  if (button == Button::NONE) return;
  bool isD = button == Button::D;

  if (state == State::WAKE_ALARM) {
    if (isD) {
      stopAllAlarmOutputs();
      saved.flags |= PF_DAY_STARTED;
      saveProgress();
      beginFlowA();
    }
    return;
  }

  switch (state) {
    case State::START_PROMPT:
      if (isD) {
        tm local{};
        if (!getLocalTimeSafe(local)) {
          if (selectManualClock()) chooseStartScreen();
          else showMessage("TIME NOT SET / CHECK SETUP");
        } else beginSelectedFlow();
      }
      break;
    case State::RESUME_PROMPT:
      if (isD) {
        if (needsNoConfirmation(static_cast<State>(saved.interruptedState))) resumeInterrupted(false);
        else transition(State::RESUME_STEP);
      }
      else {
        resetDailyState(saved.dateKey);
        transition(State::START_PROMPT);
      }
      break;
    case State::RESUME_STEP:
      resumeInterrupted(isD);
      break;
    case State::SHOWER:
      if (isD) { saved.flags |= PF_SHOWER_COMPLETE; saveProgress(); transition(State::GET_READY); }
      break;
    case State::GET_READY:
      if (isD) transition(State::WAIT_FAJR);
      break;
    case State::WAIT_FAJR: {
      PrayerDay day{};
      tm local{};
      if (isD && (!getLocalTimeSafe(local) || !prayerFor(workingDateKey(local), day))) {
        transition(State::FAJR_PRAYER);
      }
      break;
    }
    case State::FAJR_PRAYER:
      if (isD) {
        saved.prayerDone |= 0x01;
        saveProgress();
        startList(PlanData::L_MORNING, State::GYM_CLOTHES_RECHECK);
      }
      break;
    case State::GYM_CLOTHES_RECHECK:
      if (isD) transition(State::GO_NATURE);
      break;
    case State::GO_NATURE:
      if (isD) {
        setLocation(Location::OUTSIDE);
        setFlag(PF_WAKE_COMPLETE);
        tm local{};
        if (!getLocalTimeSafe(local)) {
          showMessage("TIME NOT SET / CHECK WIFI AND CLOCK");
          break;
        }
        if (routineMinute(local) >= relaxationCutoff()) {
          setFlag(PF_RELAX_COMPLETE);
          afterRelaxation();
        } else {
          startRelaxation();
        }
      }
      break;
    case State::RELAX_ALARM:
      if (isD) { speakerStop(); afterRelaxation(); }
      break;
    case State::RETURN_HOME_AFTER_RELAX:
      if (isD) {
        setLocation(Location::HOME);
        setFlag(PF_RETURNED_HOME_AM);
        startPrayerCheck(State::ORG_QUESTION);
      }
      break;
    case State::ORG_QUESTION:
      if (!isD) { setFlag(PF_ORGANIZE_COMPLETE); startMasterplan(); }
      else {
        if (!workCanFit(planMinutes(PlanData::M_WORK))) workOver();
        else { workContext = WorkContext::ORGANIZE; transition(State::ORG_START); }
      }
      break;
    case State::ORG_START:
      if (isD) { workContext = WorkContext::ORGANIZE; beginCurrentWorkPomodoro(); }
      break;
    case State::MASTER_ENTRY:
      if (isD) transition(State::MASTER_REVIEW_GOAL);
      else transition(State::MASTER_BUILD_0);
      break;
    case State::MASTER_REVIEW_GOAL:
      transition(isD ? State::MASTER_REVIEW_HORIZONS : State::MASTER_BUILD_0);
      break;
    case State::MASTER_REVIEW_HORIZONS:
      transition(isD ? State::MASTER_BUILD_0 : State::MASTER_REVIEW_HORIZON_CURRENT);
      break;
    case State::MASTER_REVIEW_HORIZON_CURRENT:
      transition(isD ? State::MASTER_MILESTONES : State::MASTER_MARK_HORIZON_DONE);
      break;
    case State::MASTER_MARK_HORIZON_DONE:
      if (isD) transition(State::MASTER_MILESTONES);
      break;
    case State::MASTER_MILESTONES:
      transition(isD ? State::MASTER_REVIEW_MILESTONE_CURRENT : State::MASTER_WRITE_MILESTONES);
      break;
    case State::MASTER_WRITE_MILESTONES:
      if (isD) transition(State::MASTER_REVIEW_MILESTONE_CURRENT);
      break;
    case State::MASTER_REVIEW_MILESTONE_CURRENT:
      transition(isD ? State::MASTER_TASKS : State::MASTER_MARK_MILESTONE_DONE);
      break;
    case State::MASTER_MARK_MILESTONE_DONE:
      if (isD) transition(State::MASTER_TASKS);
      break;
    case State::MASTER_TASKS:
      transition(isD ? State::MASTER_SUCCESS : State::MASTER_WRITE_TASKS);
      break;
    case State::MASTER_WRITE_TASKS:
      if (isD) transition(State::MASTER_SUCCESS);
      break;
    case State::MASTER_BUILD_0: if (isD) transition(State::MASTER_BUILD_1); break;
    case State::MASTER_BUILD_1: if (isD) transition(State::MASTER_BUILD_2); break;
    case State::MASTER_BUILD_2: if (isD) transition(State::MASTER_BUILD_3); break;
    case State::MASTER_BUILD_3: if (isD) transition(State::MASTER_BUILD_4); break;
    case State::MASTER_BUILD_4: if (isD) transition(State::MASTER_BUILD_5); break;
    case State::MASTER_BUILD_5: if (isD) transition(State::MASTER_BUILD_6); break;
    case State::MASTER_BUILD_6: if (isD) transition(State::MASTER_BUILD_7); break;
    case State::MASTER_BUILD_7: if (isD) transition(State::MASTER_SUCCESS); break;
    case State::MASTER_SUCCESS: if (isD) transition(State::MASTER_WALL_1); break;
    case State::MASTER_WALL_1: if (isD) transition(State::MASTER_WALL_2); break;
    case State::MASTER_WALL_2: if (isD) transition(State::MASTER_WALL_3); break;
    case State::MASTER_WALL_3:
      if (isD) { setFlag(PF_MASTER_COMPLETE); startWorkPrecheck(); }
      break;
    case State::WORK_START:
      if (isD) { workContext = WorkContext::NORMAL_WORK; beginCurrentWorkPomodoro(); }
      break;
    case State::POMO_ALARM:
      if (isD) {
        speakerStop();
        if (workContext == WorkContext::ORGANIZE) afterOrganizePomodoro();
        else afterNormalWorkPomodoro();
        uint16_t breakMins = (saved.workSessionsDone > 0 && saved.workSessionsDone % planMinutes(PlanData::M_LONG_EVERY) == 0)
                               ? planMinutes(PlanData::M_LONG_BREAK) : planMinutes(PlanData::M_SHORT_BREAK);
        if (workCanFit(breakMins + planMinutes(PlanData::M_WORK))) {
          startCountdown(State::POMO_BREAK, breakMins * 60UL, "POMO BREAK");
        } else workOver();
      }
      break;
    case State::PRAYER_PROMPT:
      if (isD) afterPrayerDone();
      break;
    case State::LUNCH_ASK:
      if (isD) { saved.lunchDecision = 2; saveProgress(); transition(State::LUNCH_FOOD); }
      else { saved.lunchDecision = 1; saveProgress(); continuePrayerCheck(); }
      break;
    case State::LUNCH_FOOD:
      if (isD) transition(State::LUNCH_START_EAT);
      else transition(State::LUNCH_COOK);
      break;
    case State::LUNCH_COOK:
      if (isD) { timerMode = TimerMode::NONE; transition(State::LUNCH_START_EAT); }
      break;
    case State::LUNCH_START_EAT:
      if (isD) { startMealTimer(State::LUNCH_EAT, "EATING LUNCH"); }
      break;
    case State::LUNCH_EAT:
      if (isD) {
        timerMode = TimerMode::NONE;
        saved.lunchEaten = 1;
        if (!saved.lunchDecision) saved.lunchDecision = 2;
        saveProgress();
        afterLunch();
      }
      break;
    case State::FLOWB_HOME_OUTSIDE:
      if (isD) { setLocation(Location::HOME); transition(State::PREP_BATH); }
      else { setLocation(Location::OUTSIDE); beginFlowBFromOutside(); }
      break;
    case State::FLOWB_GYM_CLOTHES:
      if (isD) transition(State::GO_PARK);
      else transition(State::FLOWB_CHANGE_GYM);
      break;
    case State::FLOWB_CHANGE_GYM:
      if (isD) { setLocation(Location::OUTSIDE); transition(State::WAIT_GATE); }
      break;
    case State::PREP_BATH:
      if (isD) transition(State::PREP_CLOTHES);
      break;
    case State::PREP_CLOTHES:
      if (isD) transition(State::GO_PARK);
      break;
    case State::GO_PARK:
      if (isD) { setLocation(Location::OUTSIDE); startGateWait(); }
      break;
    case State::CALL_ASK:
      if (isD) startCallTimer();
      else transition(State::VENUE_START);
      break;
    case State::CALL_BREAK:
      if (isD) {
        callEndedDuringBreak = true;
        saved.nextD = static_cast<uint16_t>(State::VENUE_START);
        saveProgress();
        if (timerMode == TimerMode::COUNTDOWN) {
          const uint64_t elapsed = scaledElapsedMs(timerStartMs);
          showRemaining("CALL BREAK", elapsed >= timerDurationMs ? 0
                        : static_cast<uint32_t>((timerDurationMs - elapsed + 999) / 1000));
        }
      } // Timer continues to the end of the 5-minute break.
      break;
    case State::CALL_ALARM:
      if (isD) {
        speakerStop(); callWasForcedToStop = true;
        if (saved.callsDone >= dayPlan.callLimit) transition(State::VENUE_START);
        else transition(State::CALL_AGAIN);
      }
      break;
    case State::CALL_AGAIN:
      if (isD && saved.callsDone < dayPlan.callLimit) startCallTimer();
      else transition(State::VENUE_START);
      break;
    case State::VENUE_START:
      if (isD) startGymTimer();
      break;
    case State::GYM_ALARM:
      if (isD) {
        speakerStop();
        startCountdown(State::GYM_BREAK, planMinutes(PlanData::M_SHORT_BREAK) * 60UL, "POMO BREAK");
      }
      break;
    case State::GYM_CONTINUE:
      if (isD) startGymTimer();
      else transition(State::RETURN_HOME_AFTER_GYM);
      break;
    case State::RETURN_HOME_AFTER_GYM:
      if (isD) {
        setLocation(Location::HOME);
        setFlag(PF_GYMLIB_COMPLETE);
        setFlag(PF_RETURNED_HOME_PM);
        startEvening();
      }
      break;
    case State::EVENING_HOME:
      if (isD) { setLocation(Location::HOME); startEveningQuestions(); }
      break;
    case State::EVENING_PRAY_QUESTION:
      if (pendingEveningResume ||
          static_cast<State>(saved.nextD) != State::DINNER_ASK ||
          static_cast<State>(saved.nextC) != State::DINNER_ASK) {
        State resumeTarget = pendingEveningResume ? pendingEveningResumeTarget
                                                   : static_cast<State>(saved.nextD);
        pendingEveningResume = false;
        eveningPrayerAllowed = isD;
        if (isD) startPrayerCheck(resumeTarget);
        else transition(resumeTarget);
      } else {
        eveningPrayerAllowed = isD;
        if (isD) startPrayerCheck(State::DINNER_ASK);
        else startDinnerFlow();
      }
      break;
    case State::DINNER_ASK:
      if (isD) { saved.dinnerDecision = 2; saveProgress(); transition(State::DINNER_FOOD); }
      else { saved.dinnerDecision = 1; saveProgress(); startPrayerCheck(State::SLEEP_STEP_1); }
      break;
    case State::DINNER_FOOD:
      if (isD) transition(State::DINNER_START_EAT);
      else transition(State::DINNER_COOK);
      break;
    case State::DINNER_COOK:
      if (isD) { timerMode = TimerMode::NONE; transition(State::DINNER_START_EAT); }
      break;
    case State::DINNER_START_EAT:
      if (isD) startMealTimer(State::DINNER_EAT, "EATING DINNER");
      break;
    case State::DINNER_EAT:
      if (isD) {
        timerMode = TimerMode::NONE;
        saved.dinnerEaten = 1;
        if (!saved.dinnerDecision) saved.dinnerDecision = 2;
        saveProgress();
        afterDinner();
      }
      break;
    case State::CHECKLIST:
      if (isD) listStepDone();
      break;
    case State::FINAL_PRAYER_WAIT:
      // Deliberately no button action; this state waits for the next azan time.
      break;
    default:
      break;
  }
}

// -----------------------------------------------------------------------------
// State-aware entry and background updates
// -----------------------------------------------------------------------------
String stateName(State s) {
  switch (s) {
    case State::SLEEP_SCREEN: return "SLEEP SCREEN";
    case State::START_PROMPT: return "START PROMPT";
    case State::RESUME_PROMPT: return "RESUME PROMPT";
    case State::WAKE_ALARM: return "WAKE-UP ALARM";
    case State::SHOWER: return "SHOWER";
    case State::GET_READY: return "CLOTHES AND WUDU";
    case State::WAIT_FAJR: return "WAIT FOR FAJR";
    case State::FAJR_PRAYER: return "FAJR PRAYER";
    case State::GYM_CLOTHES_RECHECK: return "SPORT CLOTHING CHECK";
    case State::GO_NATURE: return "GO TO NATURE";
    case State::RELAX_TIMER: return "RELAXATION";
    case State::RELAX_ALARM: return "RELAXATION ALARM";
    case State::RETURN_HOME_AFTER_RELAX: return "RETURN HOME AFTER RELAXATION";
    case State::ORG_QUESTION: return "ROOM ORGANIZATION QUESTION";
    case State::ORG_START: return "ORGANIZE ROOM";
    case State::MASTER_ENTRY: return "MASTERPLAN REVIEW";
    case State::MASTER_REVIEW_GOAL: return "REVIEW LIFE GOAL";
    case State::MASTER_REVIEW_HORIZONS: return "REVIEW HORIZONS";
    case State::MASTER_REVIEW_HORIZON_CURRENT: return "REVIEW CURRENT HORIZON";
    case State::MASTER_MARK_HORIZON_DONE: return "MARK HORIZON DONE";
    case State::MASTER_MILESTONES: return "REVIEW MILESTONES";
    case State::MASTER_WRITE_MILESTONES: return "WRITE MILESTONES";
    case State::MASTER_REVIEW_MILESTONE_CURRENT: return "REVIEW CURRENT MILESTONE";
    case State::MASTER_MARK_MILESTONE_DONE: return "MARK MILESTONE DONE";
    case State::MASTER_TASKS: return "REVIEW TASK LIST";
    case State::MASTER_WRITE_TASKS: return "WRITE TASK LIST";
    case State::MASTER_BUILD_0: return "MASTERPLAN PREPARATION";
    case State::MASTER_BUILD_1: return "WRITE MASTERPLAN TITLE";
    case State::MASTER_BUILD_2: return "WRITE BIGGEST GOAL";
    case State::MASTER_BUILD_3: return "WRITE HORIZONS";
    case State::MASTER_BUILD_4: return "MARK CURRENT HORIZON";
    case State::MASTER_BUILD_5: return "WRITE HORIZON MILESTONES";
    case State::MASTER_BUILD_6: return "MARK CURRENT MILESTONE";
    case State::MASTER_BUILD_7: return "WRITE MILESTONE TASK LIST";
    case State::MASTER_SUCCESS: return "MASTERPLAN COMPLETE";
    case State::MASTER_WALL_1: return "WALL PAPER 1";
    case State::MASTER_WALL_2: return "WALL PAPER 2";
    case State::MASTER_WALL_3: return "WALL PAPER 3";
    case State::WORK_PRECHECK: return "WORK CUTOFF CHECK";
    case State::WORK_START: return "START WORK";
    case State::POMO_TIMER: return "POMODORO WORK SESSION";
    case State::POMO_ALARM: return "POMODORO ALARM";
    case State::POMO_BREAK: return "POMODORO BREAK";
    case State::PRAYER_PROMPT: return "PRAYER";
    case State::LUNCH_ASK: return "LUNCH DECISION";
    case State::LUNCH_FOOD: return "LUNCH FOOD CHECK";
    case State::LUNCH_COOK: return "COOK LUNCH";
    case State::LUNCH_START_EAT: return "START LUNCH";
    case State::LUNCH_EAT: return "EAT LUNCH";
    case State::FLOWB_HOME_OUTSIDE: return "FLOW B LOCATION CHECK";
    case State::FLOWB_GYM_CLOTHES: return "SPORT CLOTHING CHECK";
    case State::FLOWB_CHANGE_GYM: return "CHANGE INTO GYM CLOTHES";
    case State::PREP_BATH: return "GO TO BATH";
    case State::PREP_CLOTHES: return "CHANGE CLOTHES";
    case State::GO_PARK: return "GO TO PARK";
    case State::WAIT_GATE: return "WAIT FOR GATE TIME";
    case State::CALL_ASK: return "CALL DECISION";
    case State::CALL_TIMER: return "CALL";
    case State::CALL_BREAK: return "CALL BREAK";
    case State::CALL_ALARM: return "CALL END ALARM";
    case State::CALL_AGAIN: return "SECOND CALL DECISION";
    case State::VENUE_START: return "START GYM / LIBRARY";
    case State::GYM_TIMER: return "ACTIVITY SESSION";
    case State::GYM_ALARM: return "SESSION ALARM";
    case State::GYM_BREAK: return "ACTIVITY BREAK";
    case State::GYM_CONTINUE: return "CONTINUE SESSION?";
    case State::RETURN_HOME_AFTER_GYM: return "RETURN HOME AND CHANGE";
    case State::EVENING_HOME: return "RETURN HOME";
    case State::EVENING_PRAY_QUESTION: return "EVENING PRAYER DECISION";
    case State::DINNER_ASK: return "DINNER DECISION";
    case State::DINNER_FOOD: return "DINNER FOOD CHECK";
    case State::DINNER_COOK: return "COOK DINNER";
    case State::DINNER_START_EAT: return "START DINNER";
    case State::DINNER_EAT: return "EAT DINNER";
    case State::SLEEP_STEP_1: return "SLEEP ROUTINE: ELECTRONICS";
    case State::SLEEP_STEP_2: return "SLEEP ROUTINE: TEETH";
    case State::SLEEP_STEP_3: return "SLEEP ROUTINE: BATHROOM";
    case State::SLEEP_STEP_4: return "SLEEP ROUTINE: MAKE BED";
    case State::SLEEP_STEP_5: return "SLEEP ROUTINE: DEVICE";
    case State::SLEEP_STEP_6: return "SLEEP ROUTINE: LIGHTS";
    case State::FINAL_PRAYER_WAIT: return "WAIT FOR FINAL PRAYER";
    case State::DONE_SLEEP: return "SLEEP COMPLETE";
    case State::CHECKLIST: return listStep() ? String("STEP: ") + dayPlan.lists[listId][listPos].screen.name : String("STEP");
    default: return "DAILY ROUTINE";
  }
}

// -----------------------------------------------------------------------------
// UART debug console (115200 baud). Commands are non-blocking and volatile.
// Use a virtual clock for time-travel tests; it never changes the saved RTC/NVS.
// -----------------------------------------------------------------------------
bool isAlarmState() {
  if (travelMode || clockOnlyMode || routinePaused()) return false;
  if (wakeAlarmActive) return true;
  return !routineAlarmSilenced && (state == State::RELAX_ALARM || state == State::POMO_ALARM ||
                                   state == State::CALL_ALARM || state == State::GYM_ALARM);
}

// -----------------------------------------------------------------------------
// Wi-Fi controls
// -----------------------------------------------------------------------------
void printWifiStatus() {
  const bool radioEnabled = WiFi.getMode() != WIFI_OFF;
  wifiReady = WiFi.status() == WL_CONNECTED;

  Serial.printf("[wifi] Radio: %s | Link: %s | Auto shutdown after startup: %s\n",
                radioEnabled ? "ON" : "OFF",
                wifiReady ? "CONNECTED" : (radioEnabled ? "NOT CONNECTED" : "OFF"),
                wifiAutoShutdown ? "ON" : "OFF");
  if (wifiReady) {
    Serial.printf("[wifi] IP address: %s\n", WiFi.localIP().toString().c_str());
  } else if (strlen(WIFI_SSID) == 0) {
    Serial.println("[wifi] No SSID/password configured in secrets.h.");
  }
}

void wifiPowerOn() {
  if (strlen(WIFI_SSID) == 0) {
    Serial.println("[wifi] Cannot connect: configure credentials in secrets.h first.");
    return;
  }
  if (WiFi.status() == WL_CONNECTED) {
    wifiReady = true;
    Serial.println("[wifi] Already connected.");
    printWifiStatus();
    return;
  }

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(Config::WIFI_HOSTNAME);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  wifiReady = false;
  Serial.println("[wifi] Connection started. Use 'wifi status' to check progress.");
}

void wifiPowerOff() {
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  wifiReady = false;
  Serial.println("[wifi] Radio powered OFF.");
}

void setWifiAutoShutdown(bool enabled) {
  wifiAutoShutdown = enabled;
  const size_t written = preferences.putBool("wifi_auto_off", enabled);
  if (written != sizeof(bool)) {
    Serial.println("[wifi] ERROR: Could not save the setting to NVS.");
  } else {
    Serial.printf("[wifi] Auto shutdown after startup: %s (saved).\n",
                  enabled ? "ON" : "OFF");
  }

  // Apply the selected policy immediately as well as on the next boot.
  if (enabled) wifiPowerOff();
  else wifiPowerOn();
}

void setLightSleepEnabled(bool enabled) {
  lightSleepEnabled = enabled;
  if (!preferencesReady || preferences.putBool("light_sleep", enabled) != sizeof(bool)) {
    Serial.printf("[power] Light sleep %s in RAM, but saving to Preferences failed.\n",
                  enabled ? "enabled" : "disabled");
  } else {
    Serial.printf("[power] Light sleep %s and saved.\n", enabled ? "ENABLED" : "DISABLED");
  }
}

// Sleep at most 60 s, and never past the next scheduled event.
#include "power.inc"

uint32_t lightSleepSeconds() {
  tm local{};
  if (!getLocalTimeSafe(local)) return 60;
  const int32_t now = static_cast<int32_t>(secondsSinceLocalMidnight(local));
  int32_t best = 60;
  auto consider = [&](int32_t at) { if (at > now && at - now < best) best = at - now; };
  consider(86400);
  PrayerDay day{};
  if (prayerTimes.find(makeDateKey(local), day)) {
    const int32_t today = makeDateKey(local);
    consider((wakeMinute(today) - startLeadMinutes(today)) * 60);
    consider(wakeMinute(today) * 60);
    consider(day.fajrMinute * 60);
    consider(day.dhuhrMinute * 60);
    consider(day.maghribMinute * 60);
  }
  if (state == State::WAIT_GATE) consider(now + static_cast<int32_t>(static_cast<time_t>(gateEpoch) - nowEpoch()));
  return static_cast<uint32_t>(best < 1 ? 1 : best);
}

bool lightSleepSafeToEnter() {
  if (speakerMode) return false;  // USB audio needs the chip awake.
  if (amplifierShutdownAtMs != 0 || clockResyncActive) return false;
  // The clock panel may stay on a lit screen while sleeping; other overlays may not.
  if (historyPromptActive || lcdNoticeUntilMs != 0 || (panelShown != PANEL_NONE && panelShown != PANEL_CLOCK)) return false;
  if (lcdPeekActive || menuPage != 0 || settingsOpen || doneUntilMs != 0 || Music::active()) return false;
  // Sleeping drops the USB console, so stay awake while it is in use.
  // In sleep debug mode the console only holds the chip awake for 30 s.
  if (uartUsed && millis() - lastUartInputMs < (sleepDebugActive() ? 30000UL : 10UL * 60UL * 1000UL)) return false;
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT && ESP_ARDUINO_VERSION_MAJOR >= 3
  if (!sleepDebugActive() && HWCDC::isPlugged()) return false; // Connected to a computer.
#endif
  if (static_cast<int32_t>(millis() - lightSleepBlockedUntilMs) < 0) return false;
  const bool dark = lcdIdleOff && lcdBacklightMode == LcdBacklightMode::OFF;
  if (!lightSleepEnabled || (!dark && !litSleepAllowed())) return false;
  if (noSleepMode || isAlarmState() || wakeAlarmActive || debugToneActive || debugDididiActive ||
      debugRelayPulseActive || flashlightActive || timerBlocksSleep()) return false;
  if (buttonC.stablePressed || buttonD.stablePressed || buttonE.stablePressed ||
      buttonC.lastRawPressed || buttonD.lastRawPressed || buttonE.lastRawPressed) return false;
  if (Serial.available() > 0) return false;
  return true;
}

// Always-dim and the lit clock-only screens also sleep, a few seconds after a touch.
bool litSleepAllowed() {
  if (lcdIdleOff || millis() - lastTouchMs < 5000UL) return false;
  if (clockOnlyMode && clockScreenMode == CLOCK_SCREEN_FULL) return lcdBacklightMode != LcdBacklightMode::OFF;
  return (dimAlways || (clockOnlyMode && clockScreenMode == CLOCK_SCREEN_DIM)) &&
         lcdBacklightMode == LcdBacklightMode::PWM;
}

void serviceLightSleep() {
  if (!lightSleepSafeToEnter()) return;
  setRgb(0, 0, 0);
  const esp_err_t yWake = gpio_wakeup_enable(static_cast<gpio_num_t>(Config::BUTTON_Y), GPIO_INTR_HIGH_LEVEL);
  const esp_err_t zWake = gpio_wakeup_enable(static_cast<gpio_num_t>(Config::BUTTON_Z), GPIO_INTR_HIGH_LEVEL);
  const esp_err_t ctrlWake = gpio_wakeup_enable(static_cast<gpio_num_t>(Config::BUTTON_CTRL), GPIO_INTR_HIGH_LEVEL);
  const esp_err_t gpioWake = esp_sleep_enable_gpio_wakeup();
  if (yWake != ESP_OK || zWake != ESP_OK || ctrlWake != ESP_OK || gpioWake != ESP_OK) {
    lightSleepBlockedUntilMs = millis() + 5000;
    if (!lightSleepFailureReported) {
      Serial.printf("[power] Light sleep wake setup failed: Y=%s Z=%s Ctrl=%s GPIO=%s\n",
                    esp_err_to_name(yWake), esp_err_to_name(zWake),
                    esp_err_to_name(ctrlWake), esp_err_to_name(gpioWake));
      lightSleepFailureReported = true;
    }
    return;
  }
  uint64_t sleepUs = limitSleepToTimer(static_cast<uint64_t>(lightSleepSeconds()) * 1000000ULL);
  const bool lit = !lcdIdleOff;
  const bool pwm = lit && lcdBacklightMode == LcdBacklightMode::PWM;
  if (lit) {
    // Wake when the minute on screen changes.
    tm local{};
    if (getLocalTimeSafe(local)) sleepUs = std::min<uint64_t>(sleepUs, (60 - local.tm_sec % 60) * 1000000ULL);
    if (timerMode == TimerMode::COUNTDOWN && !clockOnlyMode) {
      const uint64_t elapsed = scaledElapsedMs(timerStartMs);
      if (elapsed < timerDurationMs) {
        sleepUs = std::min<uint64_t>(sleepUs, ((timerDurationMs - elapsed) % 60000 + 20) * 1000ULL);
      }
    }
    gpio_sleep_sel_dis(static_cast<gpio_num_t>(Config::LCD_BACKLIGHT));
    if (pwm) {
      keepBacklightAwake();
      esp_sleep_pd_config(ESP_PD_DOMAIN_RC_FAST, ESP_PD_OPTION_ON);
    }
  }
  feedWatchdog();
  esp_sleep_enable_timer_wakeup(sleepUs);
  if (sleepDebug) {
    char note[64];
    snprintf(note, sizeof(note), "[sleep] entering (up to %lu s)", static_cast<unsigned long>(sleepUs / 1000000ULL));
    sleepNote(note);
  }
  const uint32_t sleptFrom = millis();
  const esp_err_t result = esp_light_sleep_start();
  if (pwm) esp_sleep_pd_config(ESP_PD_DOMAIN_RC_FAST, ESP_PD_OPTION_OFF);
  feedWatchdog();
  const bool byTouch = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_GPIO;
  if (result == ESP_OK) recordSleep(millis() - sleptFrom, byTouch);
  // After a touch, stay awake long enough for the unlock taps.
  lightSleepBlockedUntilMs = millis() +
      (byTouch ? (sleepDebug ? 20000UL : 5000UL) : (powerSave ? 30UL : 250UL));
  if (result != ESP_OK) {
    lightSleepBlockedUntilMs = millis() + 5000;
    if (!lightSleepFailureReported) {
      Serial.printf("[power] Light sleep failed: %s; retrying in 5 seconds.\n",
                    esp_err_to_name(result));
      lightSleepFailureReported = true;
    }
  } else {
    lightSleepFailureReported = false;
  }
}

void printUartHelp() {
  Serial.println("\n=== DAILY PLAN DEBUG CONSOLE ===");
  Serial.println("help                         Show this command list");
  Serial.println("status                       State, location, progress and memory");
  Serial.println("buttons                      Explain Y/Z/Ctrl gestures and history controls");
  Serial.println("clock                        Show local clock and simulation mode");
  Serial.println("wifi | wifi status           Show Wi-Fi radio, link and shutdown policy");
  Serial.println("wifi on | wifi off           Connect or power down Wi-Fi now");
  Serial.println("wifi shutdown on|off         Save automatic post-startup Wi-Fi shutdown");
  Serial.println("light sleep                 Show persistent Light Sleep setting");
  Serial.println("light sleep on|off          Enable/disable persistent Light Sleep");
  Serial.println("night guard [on|off]       Persistent 1% audio safeguard (default OFF)");
  Serial.println("pwm status                 Show speaker/LCD/backlight PWM state");
  Serial.println("button feedback on|off      Enable/disable RGB button feedback (default OFF)");
  Serial.println("button feedback combo on|off Enable/disable combo colors (default OFF)");
  Serial.println("clock set YYYY-MM-DD HH:MM:SS  Set simulated local time");
  Serial.println("clock advance <minutes>      Advance simulated clock");
  Serial.println("test start                   Clear RAM test-day state and show START screen");
  Serial.println("clock real                   Return to NTP/system clock (test progress stays RAM-only)");
  Serial.println("debug reboot                 Discard test state and reboot to saved progress");
  Serial.println("speed <1|2|5|10|30|60|300>   Set clock + countdown speed");
  Serial.println("button Y | button Z          Simulate a physical Y/Z press");
  Serial.println("undo | redo                  Request the confirmed history action");
  Serial.println("next                         Finish current timer / jump to next time gate");
  Serial.println("prayers                      Show today's prayer times and completion flags");
  Serial.println("csv reload                   Reload all CSV files from LittleFS root");
  Serial.println("screen                       Print the full current screen text");
  Serial.println("lcd LINE1|LINE2              Test a two-line LCD message");
  Serial.println("contrast                      External resistor contrast; PWM disabled");
  Serial.println("backlight on|off             Direct GPIO backlight control");
  Serial.println("backlight mode direct|pwm   Select and save backlight mode");
  Serial.println("                               (hold Z+Y+Ctrl 3s to toggle no-sleep mode)");
  Serial.println("night guard [on|off]         Persistently cap ALL audio output at 1% (default OFF)");
  Serial.println("night guard on|off           Persistently cap audio at 1% (default OFF)");
  Serial.println("volume <0-100>               Set speaker/AUX signal amplitude");
  Serial.println("beep [hz] [ms] [volume]      Play one test tone; optional volume 0-100");
  Serial.println("dididi [count] [tone_ms] [short_pause_ms] [volume] [freq_hz] [long_every] [long_pause_ms]");
  Serial.println("                              Default: dididi 12 100 25 20 1600 3 500");
  Serial.println("stop                         Stop a debug audio test");
  Serial.println("freq <hz> / duty <pct>       Legacy LCD contrast controls");
  Serial.println("pwm / freq / duty / on / off Legacy contrast commands; PWM disabled");
  Serial.println("relay pulse [ms] or tr [ms]  Pulse both relays together (sleep/start only)");
  Serial.println("verbose on|off               Print LCD text and physical Y/Z/Ctrl presses");
  Serial.println("Terminal: echo | Backspace | Delete | arrows edit / browse command history");
  Serial.println("================================\n");
}

void printClockStatus() {
  tm local{};
  if (!getLocalTimeSafe(local)) {
    Serial.println("[clock] Not synchronized / no valid saved time.");
    return;
  }
  Serial.printf("[clock] %04d-%02d-%02d %02d:%02d:%02d | %s | speed=%ux\n",
    local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
    local.tm_hour, local.tm_min, local.tm_sec,
    debugClockEnabled ? "SIMULATED" : "SYSTEM/NTP", debugSpeedFactor);
}

void printDebugStatus() {
  tm local{};
  Serial.println("\n--- DEVICE STATUS ---");
  printWifiStatus();
  Serial.printf("State: %s (%u)\n", stateName(state).c_str(), static_cast<unsigned>(state));
  Serial.printf("Location: %s | Activity: %s\n",
    locationState == Location::HOME ? "HOME" : "OUTSIDE", selectedActivity().c_str());
  printClockStatus();
  Serial.printf("LCD: [%-16s] [%-16s]\n", lcdLines[0].c_str(), lcdLines[1].c_str());
  Serial.printf("Test session: %s (RAM only)\n", debugSessionActive ? "ACTIVE" : "OFF");
  uint32_t timerSeconds = 0;
  if (timerMode == TimerMode::COUNTDOWN || timerMode == TimerMode::CLOCK_WAIT) {
    const uint64_t elapsed = scaledElapsedMs(timerStartMs);
    timerSeconds = elapsed >= timerDurationMs ? 0 : static_cast<uint32_t>((timerDurationMs - elapsed + 999ULL) / 1000ULL);
  } else if (timerMode == TimerMode::COUNT_UP) {
    timerSeconds = static_cast<uint32_t>(scaledElapsedMs(timerStartMs) / 1000ULL);
  }
  Serial.printf("Timer mode: %u | Remaining/elapsed: %lu s | Work sessions: %u\n",
    static_cast<unsigned>(timerMode), static_cast<unsigned long>(timerSeconds), saved.workSessionsDone);
  Serial.printf("Prayer done mask: 0x%02X | Calls: %u/%u\n", saved.prayerDone, saved.callsDone, dayPlan.callLimit);
  Serial.printf("Daily flags: 0x%08lX | Working date: %lu\n",
    static_cast<unsigned long>(saved.flags), static_cast<unsigned long>(saved.dateKey));
  Serial.printf("Prayer days cached: %u | Free heap: %lu | PSRAM free: %lu\n",
    static_cast<unsigned>(prayerTimes.size()), static_cast<unsigned long>(ESP.getFreeHeap()),
    static_cast<unsigned long>(ESP.getFreePsram()));
  Serial.printf("Relays: %s | Amplifier: %s\n",
    debugRelayPulseActive ? "DEBUG PULSE" : (wakeAlarmActive ? "WAKE SEQUENCE" : "IDLE/APP CONTROL"),
    debugToneActive ? "DEBUG TONE" :
      (debugDididiActive ? "DEBUG DIDIDI" : (isAlarmState() ? "ALARM" : "IDLE")));
  Serial.printf("Audio volume: %u%% requested, %u%% effective | Safeguard: %s\n",
                speakerVolumePercent, effectiveAudioVolumePercent(),
                audioSafeguardEnabled ? "ON (1% maximum)" : "OFF");
  if (getLocalTimeSafe(local)) {
    Serial.printf("Weekday: %d (0=Sun) | NTP: %s | Debug clock: %s\n",
      local.tm_wday, wifiReady ? "connected" : "offline", debugClockEnabled ? "ON" : "OFF");
  }
  Serial.println("---------------------\n");
}

void printPrayerStatus() {
  PrayerDay day{};
  tm local{};
  if (!getLocalTimeSafe(local) || !prayerTimes.find(makeDateKey(local), day)) {
    Serial.println("[prayer] No data for current simulated date.");
    return;
  }
  const uint16_t nowMinute = currentMinuteOfDay(local);
  const char *names[] = {"FAJR", "DHUHR+ASR", "MAGHRIB+ISHA"};
  for (uint8_t i = 0; i < 3; ++i) {
    const uint16_t at = prayerMinute(i, day);
    const bool arrived = nowMinute >= at;
    const bool done = (saved.prayerDone & (1U << i)) != 0;
    Serial.printf("%-13s %s | %s | %s\n", names[i], formatClock(at).c_str(),
      arrived ? "ARRIVED" : "WAITING", done ? "DONE" : "PENDING");
  }
}

bool parseDebugDateTime(const String &command, time_t &epoch) {
  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  if (sscanf(command.c_str(), "clock set %d-%d-%d %d:%d:%d",
      &year, &month, &day, &hour, &minute, &second) != 6) return false;
  if (year < 2026 || year > 2050 || month < 1 || month > 12 || day < 1 || day > 31 ||
      hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return false;
  tm target{};
  target.tm_year = year - 1900;
  target.tm_mon = month - 1;
  target.tm_mday = day;
  target.tm_hour = hour;
  target.tm_min = minute;
  target.tm_sec = second;
  target.tm_isdst = -1;
  epoch = mktime(&target);
  if (epoch <= 0) return false;
  tm verified{};
  localtime_r(&epoch, &verified);
  return verified.tm_year == year - 1900 && verified.tm_mon == month - 1 &&
         verified.tm_mday == day && verified.tm_hour == hour &&
         verified.tm_min == minute && verified.tm_sec == second;
}

void applyLcdContrast() {
  const uint32_t maximum = (1UL << Config::LCD_PWM_BITS) - 1UL;
  // LCD contrast control is active LOW: ON time is the LOW portion.
  const uint32_t activeLowDuty = (static_cast<uint32_t>(lcdContrastPercent) * maximum) / 100UL;
  const uint32_t duty = lcdContrastEnabled ? (maximum - activeLowDuty) : maximum;
  pwmWriteDuty(Config::LCD_CONTRAST, LCD_PWM_CHANNEL, duty);
}

void applyLcdBacklight() {
  if (lcdBacklightMode != LcdBacklightMode::PWM || !lcdBacklightPwmAttached) return;

  const uint32_t maximum = (1UL << Config::LCD_BACKLIGHT_PWM_BITS) - 1UL;
  // Active LOW: a smaller duty means more time at the backlight-on level.
  const uint32_t duty = ((100UL - lcdBacklightPercent) * maximum) / 100UL;
  pwmWriteDuty(Config::LCD_BACKLIGHT, BACKLIGHT_PWM_CHANNEL, duty);
}

// Lets the running backlight PWM continue while the chip light-sleeps.
bool backlightSleepReady = false;
void keepBacklightAwake() {
  if (backlightSleepReady) return;
  ledc_channel_handle_t *bus = static_cast<ledc_channel_handle_t *>(
      perimanGetPinBus(Config::LCD_BACKLIGHT, ESP32_BUS_TYPE_LEDC));
  if (!bus) return;
  ledc_channel_config_t channel{};
  channel.speed_mode = static_cast<ledc_mode_t>(bus->channel / SOC_LEDC_CHANNEL_NUM);
  channel.channel = static_cast<ledc_channel_t>(bus->channel % SOC_LEDC_CHANNEL_NUM);
  channel.timer_sel = static_cast<ledc_timer_t>(bus->timer_num);
  channel.gpio_num = Config::LCD_BACKLIGHT;
  channel.duty = ledc_get_duty(channel.speed_mode, channel.channel);
  channel.sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE;
  backlightSleepReady = ledc_channel_config(&channel) == ESP_OK;
}

// Interference can garble the LCD controller, even out of 4-bit sync. This runs
// the full start-up sequence again (about 60 ms) and rewrites the same text.
void reinitializeLcd() {
  lcd.begin(16, 2);
  loadCustomCharacters();
  if (!screenRowsValid) return;
  for (uint8_t r = 0; r < 2; ++r) {
    lcd.setCursor(0, r);
    for (uint8_t c = 0; c < 16; ++c) lcd.write(screenRows[r][c]);
  }
}

bool setLcdBacklightMode(LcdBacklightMode mode) {
  // Coming out of the dark: reset the LCD first, so nothing wrong is ever shown.
  if (lcdBacklightMode == LcdBacklightMode::OFF && mode != LcdBacklightMode::OFF && screenRowsValid) {
    reinitializeLcd();
  }
  // "On" means the chosen brightness.
  if (mode == LcdBacklightMode::ON && lcdBacklightPwmMode && lcdBacklightPercent < 100) mode = LcdBacklightMode::PWM;
  if (mode == LcdBacklightMode::PWM) {
    if (!lcdBacklightPwmAttached) {
      if (!pwmAttachPin(Config::LCD_BACKLIGHT, BACKLIGHT_PWM_CHANNEL,
                        lcdBacklightFrequency, Config::LCD_BACKLIGHT_PWM_BITS)) {
        Serial.println("[lcd] Backlight PWM attachment failed.");
        return false;
      }
      lcdBacklightPwmAttached = true;
      backlightSleepReady = false;
    }

    lcdBacklightMode = LcdBacklightMode::PWM;
    applyLcdBacklight();
    return true;
  }

  // Stop LEDC before using GPIO 5 as a normal digital output.
  if (lcdBacklightPwmAttached) {
    pwmDetachPin(Config::LCD_BACKLIGHT, BACKLIGHT_PWM_CHANNEL);
    lcdBacklightPwmAttached = false;
  }

  pinMode(Config::LCD_BACKLIGHT, OUTPUT);
  // Active-LOW direct mode: LOW = ON, HIGH = OFF.
  digitalWrite(Config::LCD_BACKLIGHT, mode == LcdBacklightMode::ON ? LOW : HIGH);
  lcdBacklightMode = mode;
  return true;
}

void setLcdBacklightPwmMode(bool enabled, bool persist) {
  lcdBacklightPwmMode = enabled;
  if (persist && preferencesReady) preferences.putBool("lcd_pwm_mode", enabled);
  if (lcdBacklightMode == LcdBacklightMode::OFF) {
    Serial.printf("[lcd] Backlight mode saved: %s; output remains OFF.\n",
                  enabled ? "PWM" : "DIRECT");
    return;
  }
  const bool applied = setLcdBacklightMode(enabled ? LcdBacklightMode::PWM : LcdBacklightMode::ON);
  Serial.printf("[lcd] Backlight mode: %s%s\n", enabled ? "PWM" : "DIRECT",
                applied ? " (saved)" : " (save applied, output unchanged)");
}

bool parsePercentValue(const String &value, long &percent) {
  if (value.length() == 0) return false;
  for (size_t i = 0; i < value.length(); ++i) {
    if (!isdigit(static_cast<unsigned char>(value[i]))) return false;
  }
  percent = value.toInt();
  return percent >= 0 && percent <= 100;
}

void jumpToNextTimeGate() {
  if (state == State::WAKE_ALARM && wakeAlarmActive) {
    const uint32_t stageMs = Config::WAKE_STAGE_MINUTES * 60UL * 1000UL;
    wakeStageStartMs = millis() - (stageMs / debugSpeedFactor) - 2UL;
    Serial.println("[next] Wake-up escalation advanced by one stage.");
    return;
  }
  if (historyStateIsRoutineAlarm(state)) {
    Serial.println("[next] Acknowledging the active alarm with simulated Y.");
    processButtonCommand(Button::D);
    return;
  }
  tm local{};
  if (!getLocalTimeSafe(local)) {
    Serial.println("[next] Clock is not valid.");
    return;
  }

  if (timerMode == TimerMode::COUNTDOWN || timerMode == TimerMode::CLOCK_WAIT) {
    const uint32_t realDuration = (timerDurationMs / debugSpeedFactor) + 2UL;
    timerStartMs = millis() - realDuration;
    Serial.println("[next] Current countdown completed.");
    return;
  }
  if (timerMode == TimerMode::COUNT_UP) {
    Serial.println("[next] Completing the current manual step with simulated Y press.");
    processButtonCommand(Button::D);
    return;
  }
  if (state == State::WAIT_GATE) {
    setDebugClockEpoch(gateEpoch);
    Serial.println("[next] Clock jumped to the gate time.");
    return;
  }

  PrayerDay day{};
  if (!prayerTimes.find(makeDateKey(local), day)) {
    Serial.println("[next] No prayer data for this date.");
    return;
  }
  time_t targetEpoch = 0;
  tm target = local;
  const int wake = wakeMinute(makeDateKey(local));
  if (state == State::WAIT_FAJR ||
      (state == State::START_PROMPT && bootedBeforeFajr && !flagSet(PF_DAY_STARTED))) {
    const int at = state == State::WAIT_FAJR ? day.fajrMinute : wake;
    target.tm_hour = at / 60;
    target.tm_min = at % 60;
    target.tm_sec = 0;
    targetEpoch = mktime(&target);
  } else if (state == State::SLEEP_SCREEN) {
    target.tm_hour = wake / 60;
    target.tm_min = wake % 60;
    target.tm_sec = 0;
    targetEpoch = mktime(&target) - startLeadMinutes(makeDateKey(local)) * 60L;
  } else if (state == State::FINAL_PRAYER_WAIT) {
    const uint16_t nowMinute = currentMinuteOfDay(local);
    uint16_t bestMinute = 1441;
    for (uint8_t i = 0; i < 3; ++i) {
      if (!(saved.prayerDone & (1U << i))) {
        uint16_t candidate = prayerMinute(i, day);
        if (candidate > nowMinute && candidate < bestMinute) bestMinute = candidate;
      }
    }
    if (bestMinute <= 1440) {
      target.tm_hour = bestMinute / 60;
      target.tm_min = bestMinute % 60;
      target.tm_sec = 0;
      targetEpoch = mktime(&target);
    }
  }
  if (targetEpoch > nowEpoch()) {
    setDebugClockEpoch(targetEpoch);
    Serial.println("[next] Clock moved to the next scheduled time gate.");
  } else {
    Serial.println("[next] No future time gate for the current state. Use BUTTON Y/Z.");
  }
}

#include "features.inc"
#include "menu.inc"
#include "transfer.inc"

void processUartCommand(String command) {
  command.trim();
  if (!command.length()) return;
  String lower = command;
  lower.toLowerCase();

  if (menuPage == 0 && handleTransferCommand(lower)) return;
  if (menuPage == 0 && handleSettingCommand(lower)) return;
  if (handleFeatureCommand(command, lower)) return;

  if (lower == "help" || lower == "?") {
    printUartHelp();
    printFeatureHelp();
    printSettingHelp();
  } else if (lower == "wifi" || lower == "wifi status") {
    printWifiStatus();
  } else if (lower == "wifi on") {
    wifiPowerOn();
  } else if (lower == "wifi off") {
    wifiPowerOff();
  } else if (lower == "wifi shutdown on") {
    setWifiAutoShutdown(true);
  } else if (lower == "wifi shutdown off") {
    setWifiAutoShutdown(false);
  } else if (lower == "light sleep") {
    Serial.printf("[power] Light sleep: %s (default ON; sleeps after LCD lock).\n",
                  lightSleepEnabled ? "ON" : "OFF");
  } else if (lower == "light sleep on") {
    setLightSleepEnabled(true);
  } else if (lower == "light sleep off") {
    setLightSleepEnabled(false);
  } else if (lower == "button feedback") {
    Serial.printf("[buttons] RGB feedback: %s; combo colors: %s.\n",
                  buttonFeedbackEnabled ? "ON" : "OFF",
                  buttonFeedbackComboEnabled ? "ON" : "OFF");
  } else if (lower == "button feedback on") {
    buttonFeedbackEnabled = true;
    if (preferencesReady) preferences.putBool("button_rgb_v2", true);
    Serial.println("[buttons] RGB feedback ENABLED and saved.");
  } else if (lower == "button feedback off") {
    buttonFeedbackEnabled = false;
    if (preferencesReady) preferences.putBool("button_rgb_v2", false);
    updateButtonFeedback();
    Serial.println("[buttons] RGB feedback DISABLED and saved.");
  } else if (lower == "button feedback combo on") {
    buttonFeedbackComboEnabled = true;
    if (preferencesReady) preferences.putBool("button_combo", true);
    Serial.println("[buttons] RGB combo colors ENABLED and saved.");
  } else if (lower == "button feedback combo off") {
    buttonFeedbackComboEnabled = false;
    if (preferencesReady) preferences.putBool("button_combo", false);
    Serial.println("[buttons] RGB combo colors DISABLED and saved.");
  } else if (lower == "buttons") {
    Serial.println("Y = YES/DONE/CONTINUE (GPIO 12); Z = NO/ALT/BACK (GPIO 13).");
    Serial.println("Ctrl=GPIO 14; Ctrl+Z undo; hold Ctrl+Z 5s=settings; Ctrl+Y redo; hold Ctrl 5s=torch (10s=stays on).");
    Serial.println("In settings: Ctrl=next, Y=select, Z=back.");
    Serial.println("Food: Y = I HAVE FOOD; Z = I MUST COOK.");
  } else if (lower == "status" || lower == "test") {
    printDebugStatus();
  } else if (lower == "clock") {
    printClockStatus();
  } else if (lower.startsWith("clock set ")) {
    time_t epoch = 0;
    if (!parseDebugDateTime(lower, epoch)) {
      Serial.println("Usage: clock set YYYY-MM-DD HH:MM:SS");
    } else {
      const time_t previous = nowEpoch();
      setDebugClockEpoch(epoch);
      if (previous - epoch >= 12L * 3600L && saved.dateKey != 0) {
        tm now{};
        if (getLocalTimeSafe(now)) saved.dateKey = planDateKey(now);
      }
      Serial.println("[clock] Simulated local clock set.");
      printClockStatus();
    }
  } else if (lower == "debug reboot") {
    Serial.println("[debug] Rebooting; RAM-only test progress will be discarded.");
    Serial.flush();
    delay(100);
    ESP.restart();
  } else if (lower == "test start") {
    tm local{};
    if (!getLocalTimeSafe(local)) {
      Serial.println("[test] Set a valid clock first: clock set YYYY-MM-DD HH:MM:SS");
    } else {
      debugSessionActive = true;
      PrayerDay testDay{};
      bootedBeforeFajr = prayerTimes.find(makeDateKey(local), testDay) &&
                         currentMinuteOfDay(local) < wakeMinute(makeDateKey(local));
      resetDailyState(planDateKey(local));
      transition(State::START_PROMPT);
      Serial.println("[test] Fresh RAM-only test day. Press Y or inject: button Y.");
    }
  } else if (lower == "clock real") {
    changeDebugSpeed(1);
    debugClockEnabled = false;
    Serial.println("[clock] Returned to the ESP32 system/NTP clock. Test progress remains RAM-only until reboot.");
    printClockStatus();
  } else if (lower.startsWith("clock advance ")) {
    long minutes = lower.substring(14).toInt();
    if (minutes <= 0 || minutes > 525600) {
      Serial.println("Usage: clock advance <positive minutes>");
    } else {
      setDebugClockEpoch(nowEpoch() + static_cast<time_t>(minutes) * 60);
      Serial.printf("[clock] Advanced %ld minute(s).\n", minutes);
      printClockStatus();
    }
  } else if (lower.startsWith("speed ")) {
    long value = lower.substring(6).toInt();
    if (value != 1 && value != 2 && value != 5 && value != 10 && value != 30 && value != 60 && value != 300) {
      Serial.println("Allowed speeds: 1, 2, 5, 10, 30, 60, 300");
    } else {
      setDebugClockEpoch(nowEpoch());
      changeDebugSpeed(static_cast<uint16_t>(value));
      Serial.printf("[debug] Time and countdown speed set to %ldx.\n", value);
      printClockStatus();
    }
  } else if (lower == "button z" || lower == "press z" || lower == "button c" || lower == "press c") {
    debugSessionActive = true;
    Serial.println("[button] Simulated Z press.");
    processButtonCommand(Button::Z);
  } else if (lower == "button y" || lower == "press y" || lower == "button d" || lower == "press d") {
    debugSessionActive = true;
    Serial.println("[button] Simulated Y press.");
    processButtonCommand(Button::Y);
  } else if (lower == "undo") {
    requestHistoryOperation(HistoryOperation::UNDO);
  } else if (lower == "redo") {
    requestHistoryOperation(HistoryOperation::REDO);
  } else if (lower == "next") {
    debugSessionActive = true;
    jumpToNextTimeGate();
  } else if (lower == "prayers") {
    printPrayerStatus();
  } else if (lower == "csv reload") {
    const bool ok = prayerTimes.load();
    Serial.printf("[prayer] Reload %s; %u date(s) available.\n", ok ? "OK" : "FAILED",
                  static_cast<unsigned>(prayerTimes.size()));
  } else if (lower == "screen") {
    Serial.printf("[screen] %s\n", currentMessage.c_str());
  } else if (lower.startsWith("lcd ")) {
    String payload = command.substring(4);
    int split = payload.indexOf('|');
    if (split < 0) {
      Serial.println("Usage: lcd LINE1|LINE2");
    } else {
      String first = payload.substring(0, split);
      String second = payload.substring(split + 1);
      currentMessage = first + " / " + second;
      setLcdRows(first, second);
      Serial.println("[lcd] Test text displayed (16 columns per row).");
    }
  } else if (lower == "backlight mode direct") {
    setLcdBacklightPwmMode(false, true);
  } else if (lower == "backlight mode pwm") {
    setLcdBacklightPwmMode(true, true);
  } else if (lower == "backlight") {
    if (lcdBacklightMode == LcdBacklightMode::PWM) {
      Serial.printf("[lcd] Backlight: PWM, %u%% at %lu Hz.\n", lcdBacklightPercent,
                    static_cast<unsigned long>(lcdBacklightFrequency));
    } else if (lcdBacklightMode == LcdBacklightMode::ON) {
      Serial.println("[lcd] Backlight: ON (GPIO LOW, PWM detached).");
    } else {
      Serial.println("[lcd] Backlight: OFF (GPIO HIGH, PWM detached).");
    }
  } else if (lower.startsWith("backlight hz ")) {
    long frequency = lower.substring(13).toInt();
    if (frequency < 500 || frequency > 40000) {
      Serial.println("Backlight frequency must be 500..40000 Hz.");
    } else {
      const uint32_t previousFrequency = lcdBacklightFrequency;
      const bool pwmWasActive = lcdBacklightMode == LcdBacklightMode::PWM;
      if (pwmWasActive && lcdBacklightPwmAttached) {
        pwmDetachPin(Config::LCD_BACKLIGHT, BACKLIGHT_PWM_CHANNEL);
        lcdBacklightPwmAttached = false;
      }

      lcdBacklightFrequency = static_cast<uint32_t>(frequency);
      if (pwmWasActive && !setLcdBacklightMode(LcdBacklightMode::PWM)) {
        lcdBacklightFrequency = previousFrequency;
        setLcdBacklightMode(LcdBacklightMode::PWM);
        Serial.println("[lcd] Backlight frequency change failed; previous frequency restored.");
      } else if (pwmWasActive) {
        Serial.printf("[lcd] Backlight PWM: %lu Hz.\n",
                      static_cast<unsigned long>(lcdBacklightFrequency));
      } else {
        Serial.printf("[lcd] Backlight PWM frequency saved: %lu Hz (select 'backlight pwm' to activate).\n",
                      static_cast<unsigned long>(lcdBacklightFrequency));
      }
    }
  } else if (lower.startsWith("backlight ")) {
    String value = lower.substring(10);
    if (value == "on") {
      if (setLcdBacklightMode(LcdBacklightMode::ON)) {
        Serial.println("[lcd] Backlight ON (GPIO LOW; PWM detached).");
      }
    } else if (value == "off") {
      if (setLcdBacklightMode(LcdBacklightMode::OFF)) {
        Serial.println("[lcd] Backlight OFF (GPIO HIGH; PWM detached).");
      }
    } else if (value == "pwm") {
      Serial.println("[lcd] Backlight PWM is disabled; use on or off.");
    } else {
      long percent = 0;
      if (!parsePercentValue(value, percent)) {
        Serial.println("Usage: backlight <pwm|on|off|0..100>");
      } else {
        lcdBacklightPercent = static_cast<uint8_t>(percent);
        if (percent == 0) setLcdBacklightMode(LcdBacklightMode::OFF);
        else setLcdBacklightMode(LcdBacklightMode::ON);
        Serial.printf("[lcd] Backlight power request %ld%% mapped to %s.\n",
                      percent, percent == 0 ? "OFF" : "ON");
      }
    }
  } else if (lower.startsWith("pwm ")) {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower.startsWith("freq ")) {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower.startsWith("duty ")) {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower == "on") {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower == "off") {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower == "audio safeguard" || lower == "night guard") {
    Serial.printf("[audio] Safeguard: %s (maximum %u%%).\n",
                  audioSafeguardEnabled ? "ON" : "OFF",
                  audioSafeguardEnabled ? Config::AUDIO_SAFEGUARD_MAX_PERCENT : 100);
  } else if (lower == "audio safeguard on" || lower == "night guard on") {
    setAudioSafeguard(true);
  } else if (lower == "audio safeguard off" || lower == "night guard off") {
    setAudioSafeguard(false);
  } else if (lower == "pwm status") {
    Serial.printf("[pwm] speaker: %s, frequency: %u Hz, duty source active: %s\n",
                  speakerAttached ? "ATTACHED" : "OFF",
                  speakerCurrentFrequency,
                  speakerAttached && speakerCurrentFrequency != 0 ? "YES" : "NO");
    Serial.printf("[pwm] LCD contrast: DISABLED; backlight mode: %s; output: %s\n",
                  lcdBacklightPwmMode ? "PWM" : "DIRECT",
                  lcdBacklightMode == LcdBacklightMode::ON ? "ON" :
                  lcdBacklightMode == LcdBacklightMode::PWM ? "PWM" : "OFF");
  } else if (lower.startsWith("audio safeguard ") || lower.startsWith("night guard ")) {
    Serial.println("Usage: night guard [on|off]");
  } else if (lower == "volume" || lower.startsWith("volume ")) {
    if (lower == "volume") {
      Serial.printf("[audio] Volume: %u%% requested, %u%% effective.\n",
                    speakerVolumePercent, effectiveAudioVolumePercent());
    } else {
      long percent = 0;
      if (!parsePercentValue(lower.substring(7), percent)) {
        Serial.println("Usage: volume <0..100>");
      } else {
        setVolume(static_cast<uint8_t>(percent));
        Serial.printf("[audio] AUX signal amplitude: %u%% requested, %u%% effective.\n",
                      speakerVolumePercent, effectiveAudioVolumePercent());
      }
    }
  } else if (lower == "dididi" || lower.startsWith("dididi ")) {
    unsigned long values[7] = {
      Config::DIDIDI_REPEAT_COUNT,
      Config::DIDIDI_TONE_MS,
      Config::DIDIDI_SHORT_PAUSE_MS,
      Config::DIDIDI_VOLUME_PERCENT,
      Config::DIDIDI_FREQUENCY_HZ,
      Config::DIDIDI_LONG_EVERY,
      Config::DIDIDI_LONG_PAUSE_MS
    };
    bool valid = true;
    if (lower != "dididi") {
      String parameters = lower.substring(7);
      parameters.trim();
      char argsBuffer[96] = {0};
      parameters.toCharArray(argsBuffer, sizeof(argsBuffer));
      char *savePointer = nullptr;
      uint8_t argumentCount = 0;
      for (char *token = strtok_r(argsBuffer, " \t", &savePointer);
           token != nullptr; token = strtok_r(nullptr, " \t", &savePointer)) {
        if (argumentCount >= 7) { valid = false; break; }
        char *endPointer = nullptr;
        unsigned long parsedValue = strtoul(token, &endPointer, 10);
        if (endPointer == token || *endPointer != '\0') { valid = false; break; }
        values[argumentCount++] = parsedValue;
      }
      if (argumentCount == 0) valid = false;
    }

    if (isAlarmState() || debugToneActive || debugDididiActive) {
      Serial.println("[audio] Refused while an application alarm or audio test is active.");
    } else if (!valid || values[0] < 1 || values[0] > 255 ||
               values[1] < 10 || values[1] > 5000 ||
               values[2] > 5000 || values[3] > 100 ||
               values[4] < 100 || values[4] > 5000 ||
               values[5] < 1 || values[5] > 255 ||
               values[6] > 10000) {
      Serial.println("Usage: dididi <count> <tone_ms> <short_pause_ms> <volume> <freq_hz> <long_every> <long_pause_ms>");
    } else {
      speakerVolumeOverridePercent = static_cast<uint8_t>(values[3]);
      if (audioSafeguardEnabled &&
          speakerVolumeOverridePercent > Config::AUDIO_SAFEGUARD_MAX_PERCENT) {
        speakerVolumeOverridePercent = Config::AUDIO_SAFEGUARD_MAX_PERCENT;
      }
      debugDididiActive = true;
      debugDididiRemaining = static_cast<uint16_t>(values[0]);
      debugDididiToneDurationMs = static_cast<uint16_t>(values[1]);
      debugDididiShortPauseMs = static_cast<uint16_t>(values[2]);
      debugDididiFrequency = static_cast<uint16_t>(values[4]);
      debugDididiLongEvery = static_cast<uint16_t>(values[5]);
      debugDididiLongPauseMs = static_cast<uint16_t>(values[6]);
      debugDididiShortPausesSinceLong = 0;
      debugDididiToneOn = false;
      debugDididiNextStepMs = millis();
      Serial.printf("[audio] DI-DI-DI: %lu beeps, %lu ms tone, %lu ms short pause, %u%% volume, %u Hz; every %u beeps use a %u ms long pause.\n",
                    values[0], values[1], values[2], effectiveAudioVolumePercent(),
                    debugDididiFrequency, debugDididiLongEvery, debugDididiLongPauseMs);
    }
  } else if (lower == "stop") {
    if (isAlarmState()) {
      Serial.println("[audio] Active application alarm cannot be stopped from the debug console.");
    } else {
      debugToneActive = false;
      debugDididiActive = false;
      debugDididiRemaining = 0;
      debugDididiToneOn = false;
      speakerStop();
      Serial.println("[audio] Debug audio stopped.");
    }
  } else if (lower == "ts" || lower.startsWith("ts ")) {
    float seconds = 0.01f;
    unsigned long frequency = 1000;
    if (lower != "ts") {
      int parsed = sscanf(lower.c_str(), "ts %f %lu", &seconds, &frequency);
      if (parsed < 1) seconds = 0.01f;
      if (parsed < 2) frequency = 1000;
    }
    int durationMs = static_cast<int>(seconds * 1000.0f + 0.5f);
    if (isAlarmState() || debugToneActive || debugDididiActive) Serial.println("[audio] Refused while an application alarm or audio test is active.");
    else if (durationMs < 10 || durationMs > 10000 || frequency < 100 || frequency > 5000) {
      Serial.println("Usage: ts [0.01..10 seconds] [100..5000 Hz]");
    } else {
      speakerTone(static_cast<uint16_t>(frequency));
      debugToneActive = true;
      debugToneStopMillis = millis() + static_cast<uint32_t>(durationMs);
      Serial.printf("[audio] %lu Hz for %d ms\n", frequency, durationMs);
    }
  } else if (lower == "tr" || lower.startsWith("tr ")) {
    int duration = 300;
    if (lower != "tr") sscanf(lower.c_str(), "tr %d", &duration);
    if ((state != State::SLEEP_SCREEN && state != State::START_PROMPT) || isAlarmState() || debugRelayPulseActive) {
      Serial.println("[relay] TR test allowed only on SLEEP/START screen.");
    } else if (duration < 50 || duration > 2000) {
      Serial.println("Usage: tr [50..2000 ms]");
    } else {
      wakeLight(true); debugRelayPulseActive = true;
      debugRelayPulseStopMillis = millis() + static_cast<uint32_t>(duration);
      Serial.println("[relay] Both relays pulsed together.");
    }
  } else if (lower.startsWith("contrast hz ")) {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower.startsWith("contrast ")) {
    Serial.println("[lcd] Contrast PWM is disabled; contrast uses the external resistor.");
  } else if (lower.startsWith("beep")) {
    if (isAlarmState() || debugToneActive || debugDididiActive) {
      Serial.println("[audio] Refused: an application alarm/audio pattern is active.");
    } else {
      int frequency = 1000;
      int duration = 250;
      int volume = -1;
      int parsed = sscanf(lower.c_str(), "beep %d %d %d", &frequency, &duration, &volume);
      const bool validVolume = parsed < 3 || (volume >= 0 && volume <= 100);
      if (frequency < 100 || frequency > 5000 || duration < 50 || duration > 10000 || !validVolume) {
        Serial.println("Usage: beep [100..5000 Hz] [50..10000 ms] [0..100 volume]");
      } else {
        if (parsed >= 3) {
          speakerVolumeOverridePercent = static_cast<uint8_t>(volume);
        }
        speakerTone(static_cast<uint16_t>(frequency));
        debugToneActive = true;
        debugToneStopMillis = millis() + static_cast<uint32_t>(duration);
        Serial.printf("[audio] %d Hz for %d ms at %u%% effective volume.\n",
                      frequency, duration, effectiveAudioVolumePercent());
      }
    }
  } else if (lower.startsWith("relay pulse")) {
    int duration = 300;
    sscanf(lower.c_str(), "relay pulse %d", &duration);
    if ((state != State::SLEEP_SCREEN && state != State::START_PROMPT) || isAlarmState() || debugRelayPulseActive) {
      Serial.println("[relay] Pulse allowed only on SLEEP/START screen while app outputs are idle.");
    } else if (duration < 50 || duration > 2000) {
      Serial.println("Usage: relay pulse [50..2000 ms]");
    } else {
      wakeLight(true); // Light relay only; the other relay powers the amplifier.
      debugRelayPulseActive = true;
      debugRelayPulseStopMillis = millis() + static_cast<uint32_t>(duration);
      Serial.printf("[relay] Light relay ON for %d ms.\n", duration);
    }
  } else if (lower == "verbose on") {
    uartScreenTrace = true;
    Serial.println("[uart] Full LCD messages will be mirrored here.");
  } else if (lower == "verbose off") {
    uartScreenTrace = false;
    Serial.println("[uart] LCD mirroring disabled.");
  } else {
    Serial.println("Unknown command. Type HELP.");
  }
}

void redrawUartInputLine() {
  const uint8_t length = static_cast<uint8_t>(strlen(uartLineBuffer));
  if (uartCursorPosition > length) uartCursorPosition = length;

  // Use only basic CR, printable spaces and BS characters. This avoids
  // sending ANSI escape sequences that some serial-monitor terminals display
  // literally instead of interpreting.
  const uint8_t clearTo = uartRenderedLineLength > length
      ? uartRenderedLineLength : length;

  Serial.print("\r> ");
  Serial.print(uartLineBuffer);
  for (uint8_t i = length; i < clearTo; ++i) Serial.print(' ');
  for (uint8_t i = uartCursorPosition; i < clearTo; ++i) Serial.write('\b');

  uartRenderedLineLength = length;
}

void rememberUartCommand(const char *command) {
  if (!command || !command[0]) return;
  if (uartHistoryCount > 0) {
    uint8_t previous = (uartHistoryNext + UART_HISTORY_SIZE - 1) % UART_HISTORY_SIZE;
    if (strcmp(uartHistory[previous], command) == 0) return;
  }
  strncpy(uartHistory[uartHistoryNext], command, sizeof(uartHistory[0]) - 1);
  uartHistory[uartHistoryNext][sizeof(uartHistory[0]) - 1] = '\0';
  uartHistoryNext = (uartHistoryNext + 1) % UART_HISTORY_SIZE;
  if (uartHistoryCount < UART_HISTORY_SIZE) ++uartHistoryCount;
}

void recallUartHistory(int direction) {
  if (uartHistoryCount == 0) return;
  if (direction < 0) {
    if (uartHistoryOffset < 0) {
      strncpy(uartDraft, uartLineBuffer, sizeof(uartDraft) - 1);
      uartDraft[sizeof(uartDraft) - 1] = '\0';
      uartHistoryOffset = 0;
    } else if (uartHistoryOffset + 1 < static_cast<int8_t>(uartHistoryCount)) {
      ++uartHistoryOffset;
    }
  } else {
    if (uartHistoryOffset < 0) return;
    if (uartHistoryOffset == 0) {
      uartHistoryOffset = -1;
      strncpy(uartLineBuffer, uartDraft, sizeof(uartLineBuffer) - 1);
      uartLineBuffer[sizeof(uartLineBuffer) - 1] = '\0';
    } else {
      --uartHistoryOffset;
    }
  }
  if (uartHistoryOffset >= 0) {
    int index = static_cast<int>(uartHistoryNext) - 1 - uartHistoryOffset;
    while (index < 0) index += UART_HISTORY_SIZE;
    strncpy(uartLineBuffer, uartHistory[index], sizeof(uartLineBuffer) - 1);
    uartLineBuffer[sizeof(uartLineBuffer) - 1] = '\0';
  }
  uartLineLength = static_cast<uint8_t>(strlen(uartLineBuffer));
  uartCursorPosition = uartLineLength;
  redrawUartInputLine();
}

void submitUartLine() {
  uartCursorPosition = uartLineLength;
  redrawUartInputLine();
  Serial.println();
  uartLineBuffer[uartLineLength] = '\0';
  rememberUartCommand(uartLineBuffer);
  uartHistoryOffset = -1;
  uartDraft[0] = '\0';
  processUartCommand(String(uartLineBuffer));
  uartLineLength = 0;
  uartCursorPosition = 0;
  uartLineBuffer[0] = '\0';
  uartRenderedLineLength = 0;
  Serial.print("> ");
}

void updateDebugDididi() {
  if (!debugDididiActive) return;
  const uint32_t now = millis();
  if (isAlarmState()) {
    // Let the application alarm take control on this loop iteration.
    debugDididiActive = false;
    debugDididiToneOn = false;
    debugDididiRemaining = 0;
    speakerStop();
    return;
  }
  if (static_cast<int32_t>(now - debugDididiNextStepMs) < 0) return;

  if (!debugDididiToneOn) {
    if (debugDididiRemaining == 0) {
      debugDididiActive = false;
      speakerStop();
      Serial.println("[audio] DI-DI-DI test finished.");
      return;
    }
    speakerTone(debugDididiFrequency);
    debugDididiToneOn = true;
    debugDididiNextStepMs = now + debugDididiToneDurationMs;
    return;
  }

  speakerSilence();
  debugDididiToneOn = false;
  --debugDididiRemaining;
  if (debugDididiRemaining == 0) {
    debugDididiActive = false;
    speakerStop();
    Serial.println("[audio] DI-DI-DI test finished.");
  } else {
    uint16_t pauseDuration = debugDididiShortPauseMs;
    if (debugDididiShortPausesSinceLong >= debugDididiLongEvery) {
      pauseDuration = debugDididiLongPauseMs;
      debugDididiShortPausesSinceLong = 0;
    } else {
      ++debugDididiShortPausesSinceLong;
    }
    debugDididiNextStepMs = now + pauseDuration;
  }
}

void serviceUartConsole() {
  const bool received = Serial.available() > 0;
  while (Serial.available() > 0) {
    const char c = static_cast<char>(Serial.read());
    lastUartInputMs = millis();
    uartUsed = true;

    // ANSI/VT100 escape sequences from terminal arrow keys.
    if (uartEscapeState == 1) {
      if (c == '[') uartEscapeState = 2;
      else if (c == 'O') uartEscapeState = 3; // SS3 mode used by some terminals.
      else uartEscapeState = 0;
      continue;
    }
    if (uartEscapeState == 4) {
      if (c == '~' && uartCursorPosition < uartLineLength) {
        uartHistoryOffset = -1;
        memmove(uartLineBuffer + uartCursorPosition,
                uartLineBuffer + uartCursorPosition + 1,
                uartLineLength - uartCursorPosition);
        --uartLineLength;
        redrawUartInputLine();
      }
      uartEscapeState = 0;
      continue;
    }
    if (uartEscapeState == 2 || uartEscapeState == 3) {
      if (uartEscapeState == 2 && c == '3') {
        uartEscapeState = 4; // Delete key: ESC [ 3 ~
        continue;
      }
      if (c == 'A') recallUartHistory(-1);       // Arrow Up
      else if (c == 'B') recallUartHistory(1);   // Arrow Down
      else if (c == 'D' && uartCursorPosition > 0) {
        --uartCursorPosition;
        redrawUartInputLine();
      } else if (c == 'C' && uartCursorPosition < uartLineLength) {
        ++uartCursorPosition;
        redrawUartInputLine();
      }
      uartEscapeState = 0;
      continue;
    }
    if (c == 0x1B) {
      uartEscapeState = 1;
      continue;
    }

    if (c == '\r') {
      submitUartLine();
      uartIgnoreNextLineFeed = true;
      continue;
    }
    if (c == '\n') {
      if (uartIgnoreNextLineFeed) {
        uartIgnoreNextLineFeed = false;
        continue;
      }
      submitUartLine();
      continue;
    }
    uartIgnoreNextLineFeed = false;

    if (c == '\b' || c == 127) {
      uartHistoryOffset = -1;
      if (uartCursorPosition > 0) {
        memmove(uartLineBuffer + uartCursorPosition - 1,
                uartLineBuffer + uartCursorPosition,
                uartLineLength - uartCursorPosition + 1);
        --uartLineLength;
        --uartCursorPosition;
        redrawUartInputLine();
      }
    } else if (c == 21) { // Ctrl+U clears the current input line.
      uartLineLength = 0;
      uartCursorPosition = 0;
      uartLineBuffer[0] = '\0';
      uartHistoryOffset = -1;
      redrawUartInputLine();
    } else if (c >= 32 && c <= 126) {
      if (uartLineLength < sizeof(uartLineBuffer) - 1) {
        uartHistoryOffset = -1;
        memmove(uartLineBuffer + uartCursorPosition + 1,
                uartLineBuffer + uartCursorPosition,
                uartLineLength - uartCursorPosition + 1);
        uartLineBuffer[uartCursorPosition++] = c;
        ++uartLineLength;
        redrawUartInputLine();
      } else {
        Serial.write(static_cast<uint8_t>('\a'));
      }
    }
  }

  if (debugToneActive && static_cast<int32_t>(millis() - debugToneStopMillis) >= 0) {
    debugToneActive = false;
    if (!isAlarmState()) speakerStop();
    Serial.println("[audio] Debug tone stopped.");
  }
  updateDebugDididi();

  if (debugRelayPulseActive && static_cast<int32_t>(millis() - debugRelayPulseStopMillis) >= 0) {
    debugRelayPulseActive = false;
    wakeLight(false);
    Serial.println("[relay] Both relays OFF.");
  }
  if (received) Serial.flush(); // USB serial can otherwise hold back the echo.
}

void updateTimerAndClock() {
  tm local{};
  if (!getLocalTimeSafe(local)) return;

  // The planner day ends at the chosen time, exactly once per night.
  if (isSleepRoutineState(state) && sleepRoutineSinceEpoch == 0) sleepRoutineSinceEpoch = nowEpoch();
  const State current = state == State::RESUME_PROMPT || state == State::RESUME_STEP
                            ? static_cast<State>(saved.interruptedState) : state;
  if (dayShouldReset(local, current, sleepRoutineSinceEpoch)) {
    closeSettingsMenu();
    resetDailyState(planDateKey(local));
    sleepRoutineSinceEpoch = 0;
    bootedBeforeFajr = true;
  }

  if (state == State::SLEEP_SCREEN) {
    int32_t secondsToFajr = 0;
    if (!flagSet(PF_DAY_STARTED) && wakeElapsedSeconds(local) >= 0) {
      bootedBeforeFajr = true;
      transition(State::START_PROMPT); // The alarm starts below.
    } else if (secondsToNextWake(local, secondsToFajr)) {
      const uint32_t hours = secondsToFajr / 3600;
      const uint32_t minutes = (secondsToFajr % 3600) / 60;
      if (millis() - lastTimerDisplayMs >= 10000) {
        lastTimerDisplayMs = millis();
        showMessage("SLEEP TILL FAJR / REMAINING: " + String(hours) + "h" + twoDigits(minutes) + "m");
      }
      if (secondsToFajr <= startLeadMinutes(makeDateKey(local)) * 60L && !flagSet(PF_SLEEP_COMPLETE)) {
        startWindowCountdown = true;
        bootedBeforeFajr = true;
        lastTimerDisplayMs = 0;
        transition(State::START_PROMPT);
        showMessage("SLEEP TILL FAJR " + String((secondsToFajr + 59) / 60) + "m / PRESS Y TO START YOUR DAY");
        wakeScreen();
      }
    } else if (!flagSet(PF_SLEEP_COMPLETE)) {
      transition(State::START_PROMPT);
    }
  }

  if (state == State::START_PROMPT && startWindowCountdown) {
    PrayerDay windowDay{};
    if (prayerTimes.find(makeDateKey(local), windowDay)) {
      int32_t secondsToFajr = wakeMinute(makeDateKey(local)) * 60L -
                              (static_cast<int32_t>(currentMinuteOfDay(local)) * 60 + local.tm_sec);
      if (secondsToFajr > 0 && millis() - lastTimerDisplayMs >= 10000) {
        lastTimerDisplayMs = millis();
        showMessage("SLEEP TILL FAJR " + String((secondsToFajr + 59) / 60) + "m / PRESS Y TO START YOUR DAY");
      }
    }
  }

  if (state == State::START_PROMPT && bootedBeforeFajr && !flagSet(PF_DAY_STARTED)) {
    const int32_t elapsed = wakeElapsedSeconds(local);
    if (elapsed >= 0) wakeAlarmStart(elapsed);
  }

  if (state == State::WAIT_FAJR) {
    PrayerDay day{};
    if (prayerFor(workingDateKey(local), day)) {
      if (routineMinute(local) >= day.fajrMinute) { transition(State::FAJR_PRAYER); wakeScreen(); }
      else if (millis() - lastTimerDisplayMs >= 10000) {
        lastTimerDisplayMs = millis();
        showMessage("WAIT " + String(day.fajrMinute - routineMinute(local)) + "M FOR FAJR AZAN");
      }
    }
  }

  if (state == State::WAIT_GATE) {
    if (nowEpoch() >= gateEpoch) {
      transition(State::CALL_ASK);
      wakeScreen();
    } else if (millis() - lastTimerDisplayMs >= 10000) {
      lastTimerDisplayMs = millis();
      showMessage("WAIT TILL GATE / NOW: " + formatClock(currentMinuteOfDay(local)));
    }
  }

  if (state == State::FINAL_PRAYER_WAIT) {
    PrayerDay day{};
    if (prayerFor(workingDateKey(local), day)) {
      if (hasPendingArrivedPrayer()) { startPrayerCheck(State::DONE_SLEEP); wakeScreen(); }
      else if (millis() - lastTimerDisplayMs >= 10000) finalPrayerWait(false);
    } else finishSleep();
  }

  // Normal work waits for a button, but a newly arrived prayer is checked at the gap.
  if (state == State::WORK_START && locationState == Location::HOME && hasPendingArrivedPrayer()) {
    startPrayerCheck(State::WORK_START);
    wakeScreen();
  }

}

// -----------------------------------------------------------------------------
// Clock, Wi-Fi and boot
// -----------------------------------------------------------------------------
void restoreSavedClock() {
  time_t savedEpoch = static_cast<time_t>(saved.lastSavedEpoch);
  if (savedEpoch > 1767225600 && time(nullptr) < savedEpoch) {
    timeval tv{};
    tv.tv_sec = savedEpoch;
    tv.tv_usec = 0;
    settimeofday(&tv, nullptr);
    setenv("TZ", prayerTimes.place().timezone, 1);
    tzset();
  }
}

constexpr uint32_t BOOT_PROMPT_TIMEOUT_MS = 30000;

// Bounded, so a stuck touch pad cannot freeze the boot.
void waitForPinRelease(uint8_t pin) {
  const uint32_t started = millis();
  while (isButtonPressed(pin) && millis() - started < 5000) { feedWatchdog(); delay(5); }
}

Button waitForBootRetryChoice(const char *topic, const char *lcdTitle) {
  setLcdRows(lcdTitle, "Y=Retry Z=Skip");
  Serial.printf("\n[boot] %s failed. Press Y to retry press Z to skip.\n", topic);
  const uint32_t promptStarted = millis();
  while (millis() - promptStarted < BOOT_PROMPT_TIMEOUT_MS) {
    feedWatchdog();
    if (isButtonPressed(Config::BUTTON_C)) {
      delay(Config::BUTTON_DEBOUNCE_MS);
      if (isButtonPressed(Config::BUTTON_C)) {
        waitForPinRelease(Config::BUTTON_C);
        Serial.println("[boot] Z pressed: skip.");
        return Button::C;
      }
    }
    if (isButtonPressed(Config::BUTTON_D)) {
      delay(Config::BUTTON_DEBOUNCE_MS);
      if (isButtonPressed(Config::BUTTON_D)) {
        waitForPinRelease(Config::BUTTON_D);
        Serial.println("[boot] Y pressed: retry.");
        return Button::D;
      }
    }
    delay(5);
  }
  Serial.println("[boot] No answer: skip.");
  return Button::C;
}

bool selectManualClock() {
  tm value{};
  time_t current = time(nullptr);
  if (current > 1767225600) localtime_r(&current, &value);
  else { value.tm_year = 127; value.tm_mon = 0; value.tm_mday = 1; value.tm_hour = 14; value.tm_min = 0; }
  uint8_t field = 5; // Start on the confirm screen.
  bool editing = false;
  const uint8_t fieldCount = 6;
  auto draw = [&]() {
    static const char *names[] = {"Year", "Month", "Day", "Hour", "Minute"};
    char row1[64];
    snprintf(row1, sizeof(row1), "%04d-%02d-%02d %02d:%02d", value.tm_year + 1900,
             value.tm_mon + 1, value.tm_mday, value.tm_hour, value.tm_min);
    String row2 = "Clock OK? Y=Yes";
    if (field < 5) row2 = String(names[field]) + (editing ? " Z=+1" : " Y=edit");
    setLcdRows(row1, row2);
    Serial.printf("[clock] Manual %s field=%u %s\n", row1, field, editing ? "editing" : "selected");
  };
  uint32_t lastInputMs = millis();
  draw();
  for (;;) {
    feedWatchdog();
    if (diagnosticPressedMask() != 0) lastInputMs = millis();
    else if (millis() - lastInputMs >= 60000) {
      Serial.println("[clock] No answer; continuing with an unconfirmed clock.");
      return false;
    }
    if (isButtonPressed(Config::BUTTON_CTRL)) {
      delay(Config::BUTTON_DEBOUNCE_MS);
      if (isButtonPressed(Config::BUTTON_CTRL)) {
        waitForPinRelease(Config::BUTTON_CTRL);
        if (!editing) field = static_cast<uint8_t>((field + 1) % fieldCount);
        draw();
      }
    } else if (isButtonPressed(Config::BUTTON_Z)) {
      delay(Config::BUTTON_DEBOUNCE_MS);
      if (isButtonPressed(Config::BUTTON_Z)) {
        waitForPinRelease(Config::BUTTON_Z);
        if (editing) {
          if (field == 0) value.tm_year = 126 + ((value.tm_year - 126 + 1) % 25);
          else if (field == 1) value.tm_mon = (value.tm_mon + 1) % 12;
          else if (field == 2) value.tm_mday = (value.tm_mday % 31) + 1;
          else if (field == 3) value.tm_hour = (value.tm_hour + 1) % 24;
          else if (field == 4) value.tm_min = (value.tm_min + 1) % 60;
        }
        draw();
      }
    } else if (isButtonPressed(Config::BUTTON_Y)) {
      delay(Config::BUTTON_DEBOUNCE_MS);
      if (isButtonPressed(Config::BUTTON_Y)) {
        waitForPinRelease(Config::BUTTON_Y);
        if (field == fieldCount - 1 && !editing) {
          static const uint8_t lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
          const int year = value.tm_year + 1900;
          int last = lengths[value.tm_mon];
          if (value.tm_mon == 1 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) last = 29;
          if (value.tm_mday > last) value.tm_mday = last;
          value.tm_sec = 0; value.tm_isdst = -1;
          time_t epoch = mktime(&value);
          if (epoch > 0) {
            timeval tv{}; tv.tv_sec = epoch; settimeofday(&tv, nullptr);
            clockReady = true;
            clockVerified = true;
            onClockCorrected(current);
            Serial.println("[clock] Manual time saved.");
            return true;
          }
        } else editing = !editing;
        draw();
      }
    }
    delay(5);
  }
}

bool connectWifiWithUserRetry() {
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(Config::WIFI_HOSTNAME);

  for (;;) {
    for (uint8_t attempt = 1; attempt <= Config::WIFI_RETRIES_BEFORE_PROMPT; ++attempt) {
      WiFi.disconnect(false, false);
      delay(150);
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
      Serial.printf("[wifi] Attempt %u/%u", attempt, Config::WIFI_RETRIES_BEFORE_PROMPT);

      const uint32_t started = millis();
      while (WiFi.status() != WL_CONNECTED &&
             millis() - started < Config::WIFI_CONNECT_TIMEOUT_MS) {
        feedWatchdog();
        delay(250);
        Serial.print('.');
      }
      Serial.println();

      if (WiFi.status() == WL_CONNECTED) {
        wifiReady = true;
        Serial.printf("[wifi] Connected. IP: %s\n", WiFi.localIP().toString().c_str());
        return true;
      }
      Serial.println("[wifi] Attempt failed.");
    }

    wifiReady = false;
    if (waitForBootRetryChoice("Wi-Fi connection", "WiFi unavailable") != Button::D) {
      WiFi.disconnect(false, false);
      return false;
    }
  }
}

bool synchronizeNtpWithFallback() {
  struct NtpServerGroup {
    const char *first;
    const char *second;
    const char *third;
    const char *label;
  };
  static const NtpServerGroup groups[] = {
    {Config::NTP_IR_1, Config::NTP_IR_2, Config::NTP_IR_3, "Iran pool"},
    {Config::NTP_ASIA_1, Config::NTP_ASIA_2, Config::NTP_ASIA_3, "Asia pool"},
    {Config::NTP_WORLD_1, Config::NTP_WORLD_2, Config::NTP_WORLD_3, "Google / Cloudflare / Microsoft"},
    {Config::NTP_WORLD_ALT_1, Config::NTP_WORLD_ALT_2, Config::NTP_WORLD_ALT_3, "Apple / Ubuntu / global pool"}
  };

  for (;;) {
    for (uint8_t round = 1; round <= Config::NTP_ROUNDS_BEFORE_PROMPT; ++round) {
      for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        if (WiFi.status() != WL_CONNECTED) {
          wifiReady = false;
          return false;
        }
        Serial.printf("[ntp] Round %u/%u, trying %s...\n",
                      round, Config::NTP_ROUNDS_BEFORE_PROMPT, groups[i].label);
        sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
        configTzTime(prayerTimes.place().timezone, groups[i].first,
                     groups[i].second, groups[i].third);

        const uint32_t started = millis();
        while (millis() - started < Config::NTP_GROUP_TIMEOUT_MS) {
          if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
            tm local{};
            if (getLocalTimeSafe(local)) {
              clockReady = true;
              Serial.printf("[clock] NTP synchronized: %04d-%02d-%02d %02d:%02d:%02d\n",
                local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                local.tm_hour, local.tm_min, local.tm_sec);
            }
            return true;
          }
          if (WiFi.status() != WL_CONNECTED) {
            wifiReady = false;
            return false;
          }
          feedWatchdog();
          delay(200);
        }
      }
    }

    if (WiFi.status() != WL_CONNECTED) {
      wifiReady = false;
      return false;
    }
    if (waitForBootRetryChoice("NTP time synchronization", "Time unavailable") != Button::D) {
      return false;
    }
  }
}

void chooseStartScreen() {
  tm local{};
  if (travelMode || clockOnlyMode) {
    clockReady = getLocalTimeSafe(local);
    return;
  }
  if (!getLocalTimeSafe(local)) {
    transition(State::START_PROMPT);
    showMessage("TIME NOT SET / CHECK SETUP");
    return;
  }
  clockReady = true;
  const State interrupted = static_cast<State>(saved.interruptedState);
  if (sleepRoutineSinceEpoch == 0 && isSleepRoutineState(interrupted)) sleepRoutineSinceEpoch = saved.lastSavedEpoch;
  if (dayShouldReset(local, interrupted, sleepRoutineSinceEpoch)) {
    resetDailyState(planDateKey(local));
  }

  const int32_t today = makeDateKey(local);
  PrayerDay day{};
  const bool hasPrayer = prayerFor(today, day);
  const int32_t nowMinute = currentMinuteOfDay(local);
  const int wake = wakeMinute(today);
  bootedBeforeFajr = hasPrayer && nowMinute < wake + WAKE_WINDOW_S / 60;
  const bool nextDay = daysBetween(today, workingDateKey(local)) > 0; // Day ended before 00:00.
  if (!flagSet(PF_DAY_STARTED) && wakeElapsedSeconds(local) >= 0) transition(State::START_PROMPT);
  else if (flagSet(PF_SLEEP_COMPLETE)) transition(State::SLEEP_SCREEN);
  else if (hasAnyProgress()) transition(State::RESUME_PROMPT);
  else if (nextDay || (hasPrayer && nowMinute + startLeadMinutes(today) < wake)) transition(State::SLEEP_SCREEN);
  else transition(State::START_PROMPT);
}

// A clock moved backwards must not leave the loaded day in the future.
void onClockCorrected(time_t previous) {
  tm local{};
  if (saved.dateKey == 0 || previous - time(nullptr) < 12L * 3600L || !getLocalTimeSafe(local)) return;
  const int32_t plan = planDateKey(local);
  if (daysBetween(plan, saved.dateKey) > 0) { saved.dateKey = plan; saveProgress(); }
}

bool syncRequested = false;

bool requestClockSync() {
  if (strlen(WIFI_SSID) == 0) return false;
  syncRequested = true;
  return true;
}

// Quiet background NTP: three retries (5, 15, 30 min) while unconfirmed, one
// sync each night, and on request. Never touches the screen once the clock works.
void serviceClockResync() {
  static const uint32_t gapsMs[] = {5UL * 60000UL, 15UL * 60000UL, 30UL * 60000UL};
  static bool ntpStarted = false;
  static uint32_t startedMs = 0;
  static uint32_t lastEndMs = millis();
  static uint8_t retries = 0;
  static int32_t nightDone = 0;
  static bool hadClock = false;
  static bool wasRetry = false;
  static time_t before = 0;
  if (debugSessionActive || strlen(WIFI_SSID) == 0) return;
  const uint32_t now = millis();
  if (!clockResyncActive) {
    tm local{};
    hadClock = getLocalTimeSafe(local);
    const bool retry = !clockVerified && retries < 3 && now - lastEndMs >= gapsMs[retries];
    const bool night = hadClock && local.tm_hour >= 1 && local.tm_hour < 4 && nightDone != makeDateKey(local) &&
                       !isAlarmState() && timerMode == TimerMode::NONE && !settingsOpen;
    if (!retry && !night && !syncRequested) return;
    if (night) nightDone = makeDateKey(local);
    wasRetry = retry;
    syncRequested = false;
    clockResyncActive = true;
    ntpStarted = false;
    startedMs = now;
    before = time(nullptr);
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.mode(WIFI_STA);
      WiFi.setHostname(Config::WIFI_HOSTNAME);
      WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    }
    return;
  }
  if (!ntpStarted && WiFi.status() == WL_CONNECTED) {
    sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
    configTzTime(prayerTimes.place().timezone, Config::NTP_WORLD_1, Config::NTP_ASIA_1, Config::NTP_WORLD_ALT_3);
    ntpStarted = true;
  }
  const bool synced = ntpStarted && sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
  if (!synced && now - startedMs < 30000UL) return;
  clockResyncActive = false;
  lastEndMs = now;
  if (wasRetry) ++retries;
  if (wifiAutoShutdown) wifiPowerOff();
  if (!synced) return;
  clockVerified = true;
  Serial.println("[clock] Background NTP sync succeeded.");
  onClockCorrected(before);
  if (!hadClock && !travelMode && !clockOnlyMode) {
    chooseStartScreen();
    wakeScreen();
  }
}

void initializeClockAndNetwork() {
  setenv("TZ", prayerTimes.place().timezone, 1);
  tzset();
  restoreSavedClock();

  if (strlen(WIFI_SSID) == 0) {
    Serial.println("[wifi] No credentials configured; network setup skipped.");
    selectManualClock();
    return;
  }

  if (!connectWifiWithUserRetry()) {
    Serial.println("[wifi] Skipped by user; retaining saved time if available.");
    selectManualClock();
    return;
  }

  while (wifiReady) {
    if (synchronizeNtpWithFallback()) { clockVerified = true; return; }
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("[clock] NTP skipped by user; retaining saved time if present.");
      selectManualClock();
      return;
    }
    Serial.println("[wifi] Link lost during NTP setup; reconnecting.");
    wifiReady = connectWifiWithUserRetry();
  }
  Serial.println("[clock] Network setup skipped; retaining saved time if available.");
  selectManualClock();
}

void setupHardware() {
  // Always start with the LCD contrast output and backlight enabled.
  lcdContrastEnabled = true;
  lcdContrastPercent = Config::LCD_CONTRAST_PERCENT;
  lcdBacklightPercent = savedLcdPowerPercent;
  lcdBacklightMode = LcdBacklightMode::ON;
  pinMode(Config::LCD_BACKLIGHT, OUTPUT);
  digitalWrite(Config::LCD_BACKLIGHT, LOW); // Active-LOW direct mode: backlight ON, PWM detached.

  pinMode(Config::RELAY_LEFT, OUTPUT);
  pinMode(Config::RELAY_RIGHT, OUTPUT);
  digitalWrite(Config::RELAY_LEFT, HIGH);
  digitalWrite(Config::RELAY_RIGHT, HIGH);
  wakeLight(false);

  // TTP223 outputs are actively driven HIGH when touched. Pulldowns keep a
  // disconnected or unpowered module from creating random gestures.
  pinMode(Config::BUTTON_C, INPUT_PULLDOWN);
  pinMode(Config::BUTTON_D, INPUT_PULLDOWN);
  pinMode(Config::BUTTON_E, INPUT_PULLDOWN);

  lcd.begin(16, 2);
  loadCustomCharacters();
  // All LEDC timers on the S3 share one clock: RC_FAST also runs in light sleep.
  if (!ledcSetClockSource(LEDC_USE_RC_FAST_CLK)) Serial.println("[pwm] RC_FAST clock not selected.");
  // Contrast is supplied by the external resistor circuit. Keep the legacy
  // PWM implementation available, but do not claim or drive this pin.
  pinMode(Config::LCD_CONTRAST, INPUT);
  if (!setLcdBacklightMode(LcdBacklightMode::ON)) {
    Serial.println("[display] Backlight direct-ON initialization failed.");
  }
  lcd.clear();
  showMessage("DAILY PLAN / STARTING...");
}

void setupFilesystem() {
  // Formats only if it cannot be mounted. Times are calculated even without it.
  if (!LittleFS.begin(true)) Serial.println("[fs] LittleFS mount failed; prayer files are not saved.");
  prayerTimes.load();
  loadDayPlan();
}

enum class DiagnosticKey : uint8_t { NONE, C, D, E };

struct DiagnosticResults {
  uint8_t passed = 0;
  uint8_t failed = 0;
  uint8_t skipped = 0;
};

uint8_t diagnosticPressedMask() {
  uint8_t mask = 0;
  if (isButtonPressed(Config::BUTTON_C)) mask |= 0x01;
  if (isButtonPressed(Config::BUTTON_D)) mask |= 0x02;
  if (isButtonPressed(Config::BUTTON_E)) mask |= 0x04;
  return mask;
}

uint8_t diagnosticBitCount(uint8_t mask) {
  return static_cast<uint8_t>((mask & 0x01 ? 1 : 0) +
                              (mask & 0x02 ? 1 : 0) +
                              (mask & 0x04 ? 1 : 0));
}

DiagnosticKey diagnosticKeyFromMask(uint8_t mask) {
  if (mask == 0x01) return DiagnosticKey::C;
  if (mask == 0x02) return DiagnosticKey::D;
  if (mask == 0x04) return DiagnosticKey::E;
  return DiagnosticKey::NONE;
}

const char *diagnosticKeyLabel(DiagnosticKey key) {
  switch (key) {
    case DiagnosticKey::C: return "Z";
    case DiagnosticKey::D: return "Y";
    case DiagnosticKey::E: return "Ctrl";
    default: return "NONE";
  }
}

uint8_t diagnosticPin(DiagnosticKey key) {
  switch (key) {
    case DiagnosticKey::C: return Config::BUTTON_C;
    case DiagnosticKey::D: return Config::BUTTON_D;
    case DiagnosticKey::E: return Config::BUTTON_E;
    default: return 0;
  }
}

// Wait for one debounced button gesture and require all buttons to be released
// before returning. Simultaneous buttons are rejected rather than being
// interpreted as whichever GPIO happens to be checked first.
DiagnosticKey waitForDiagnosticKey(uint32_t timeoutMs) {
  const uint32_t started = millis();
  uint8_t candidateMask = diagnosticPressedMask();
  uint8_t stableMask = candidateMask;
  uint32_t candidateSince = millis();
  DiagnosticKey activeKey = diagnosticKeyFromMask(stableMask);
  if (diagnosticBitCount(stableMask) > 1) activeKey = DiagnosticKey::NONE;

  while (timeoutMs == 0 || static_cast<uint32_t>(millis() - started) < timeoutMs) {
    feedWatchdog();
    const uint32_t now = millis();
    const uint8_t readingMask = diagnosticPressedMask();

    if (readingMask != candidateMask) {
      candidateMask = readingMask;
      candidateSince = now;
    } else if (static_cast<uint32_t>(now - candidateSince) >= Config::BUTTON_DEBOUNCE_MS &&
               stableMask != candidateMask) {
      stableMask = candidateMask;
      if (stableMask == 0) {
        if (activeKey != DiagnosticKey::NONE) return activeKey;
      } else if (diagnosticBitCount(stableMask) == 1) {
        activeKey = diagnosticKeyFromMask(stableMask);
      } else {
        activeKey = DiagnosticKey::NONE;
        setLcdRows("ONE BUTTON ONLY", "RELEASE ALL");
        Serial.println("[test] Multiple buttons detected; release all buttons and try again.");
      }
    }

    delay(2);
  }
  return DiagnosticKey::NONE;
}

void waitForDiagnosticButtonsReleased() {
  bool warningShown = false;
  const uint32_t started = millis();
  while (diagnosticPressedMask() != 0 && millis() - started < 10000) {
    if (!warningShown) {
      setLcdRows("RELEASE BUTTONS", "THEN CONTINUE");
    Serial.println("[test] A button is held. Release Y, Z and Ctrl before continuing.");
      warningShown = true;
    }
    feedWatchdog();
    delay(10);
  }
  if (warningShown) delay(120);
  else delay(Config::BUTTON_DEBOUNCE_MS * 2);
}

void recordDiagnostic(DiagnosticResults &results, bool passed, const char *label) {
  if (passed) {
    ++results.passed;
    Serial.printf("[test] PASS: %s\n", label);
  } else {
    ++results.failed;
    Serial.printf("[test] FAIL: %s\n", label);
  }
}

void recordSkippedDiagnostic(DiagnosticResults &results, const char *label) {
  ++results.skipped;
  Serial.printf("[test] SKIP: %s\n", label);
}

void runPhysicalButtonDiagnostic(DiagnosticResults &results,
                                 DiagnosticKey expected,
                                 const char *label,
                                 uint8_t pin) {
  waitForDiagnosticButtonsReleased();
  const uint32_t timeoutMs = 15000;
  const uint32_t started = millis();
  const String prompt = String("PRESS BUTTON ") + label;
  Serial.printf("[test] Touch button %s on GPIO %u within 15 seconds.\n",
                label, pin);

  while (static_cast<uint32_t>(millis() - started) < timeoutMs) {
    const uint32_t elapsed = static_cast<uint32_t>(millis() - started);
    const uint32_t remaining = timeoutMs - elapsed;
    setLcdRows(prompt, String("GPIO ") + String(pin) + " / 15 SEC");
    const DiagnosticKey pressed = waitForDiagnosticKey(remaining);

    if (pressed == DiagnosticKey::NONE) break;
    if (pressed == expected) {
      const String resultLabel = String("Button ") + label;
      recordDiagnostic(results, true, resultLabel.c_str());
      setLcdRows(String("BUTTON ") + label + " OK", "INPUT DETECTED");
      delay(650);
      return;
    }

    Serial.printf("[test] Wrong input: expected %s GPIO %u, received %s GPIO %u.\n",
                  label, pin,
                  diagnosticKeyLabel(pressed),
                  diagnosticPin(pressed));
    setLcdRows("WRONG BUTTON", "TRY AGAIN");
    delay(500);
  }

  const String resultLabel = String("Button ") + label;
  recordDiagnostic(results, false, resultLabel.c_str());
  setLcdRows("TOUCH NOT SEEN", "CHECK MODULE/OUT");
  delay(900);
}

void recordManualDiagnostic(DiagnosticResults &results, const char *label) {
  waitForDiagnosticButtonsReleased();
  setLcdRows(label, "Y=PASS Z=FAIL");
  Serial.printf("[test] %s: touch Y=pass, Z=fail, Ctrl=skip (30 s).\n", label);

  const DiagnosticKey choice = waitForDiagnosticKey(30000);
  if (choice == DiagnosticKey::D) {
    recordDiagnostic(results, true, label);
  } else if (choice == DiagnosticKey::C) {
    recordDiagnostic(results, false, label);
  } else if (choice == DiagnosticKey::E) {
    recordSkippedDiagnostic(results, label);
  } else {
    recordDiagnostic(results, false, label);
    Serial.printf("[test] No confirmation received for %s.\n", label);
  }
}

void runStartupSystemTest() {
  const String messageBeforeTest = currentMessage;
  DiagnosticResults results;

  waitForDiagnosticButtonsReleased();
  setLcdRows("RUN SELF TEST?", "Y=RUN Z=SKIP");
  Serial.println("\n[test] Startup self-test is ready. Touch Y to run or Z to skip.");
  Serial.println("[test] This prompt appears before Wi-Fi/NTP setup.");

  DiagnosticKey choice = DiagnosticKey::NONE;
  while (choice != DiagnosticKey::D && choice != DiagnosticKey::C) {
    choice = waitForDiagnosticKey(10000);
    if (choice == DiagnosticKey::NONE) choice = DiagnosticKey::C; // Unattended boot: skip.
    if (choice == DiagnosticKey::E) {
      setLcdRows("USE Y OR Z", "Y=RUN Z=SKIP");
    }
  }

  if (choice == DiagnosticKey::C) {
    Serial.println("[test] Startup hardware diagnostic skipped.");
    showMessage(messageBeforeTest);
    return;
  }

  Serial.println("[test] Starting comprehensive hardware diagnostic.");

  // 1. Verify all three TTP223 touch inputs by their actual GPIO.
  runPhysicalButtonDiagnostic(results, DiagnosticKey::D, "Y", Config::BUTTON_Y);
  runPhysicalButtonDiagnostic(results, DiagnosticKey::C, "Z", Config::BUTTON_Z);
  runPhysicalButtonDiagnostic(results, DiagnosticKey::E, "Ctrl", Config::BUTTON_CTRL);

  // 2. LCD character and row-position test. Each row is exactly 16 characters.
  setLcdRows("0123456789ABCDEF", "abcdefghijklmnop");
  Serial.println("[test] LCD text page 1/3: digits and lowercase.");
  delay(1200);
  setLcdRows("ABCDEFGHIJKLMNOP", "QRSTUVWXYZabcdef");
  Serial.println("[test] LCD text page 2/3: uppercase and mixed-case.");
  delay(1200);
  setLcdRows("!#$%&'()*+,-./?@", "[]^_{}<>:;=+~`|:");
  Serial.println("[test] LCD text page 3/3: punctuation and final-column alignment.");
  delay(1200);
  recordManualDiagnostic(results, "LCD TEXT OK?");

  // Contrast is now set by the external resistor network.
  setLcdRows("CONTRAST TEST", "EXTERNAL RESISTOR");
  recordManualDiagnostic(results, "CONTRAST OK?");

  // 4. Verify the two supported direct GPIO backlight modes.
  setLcdBacklightMode(LcdBacklightMode::ON);
  setLcdRows("BACKLIGHT TEST", "DIRECT ON");
  delay(700);
  setLcdBacklightMode(LcdBacklightMode::OFF);
  setLcdRows("BACKLIGHT TEST", "DIRECT OFF");
  delay(700);
  setLcdBacklightMode(LcdBacklightMode::ON);
  lcdBacklightPercent = savedLcdPowerPercent;
  recordManualDiagnostic(results, "BACKLIGHT OK?");

  // 5. Play the configured DIDIDI pattern through the existing audio safeguard.
  setLcdRows("AUDIO TEST", "LISTEN FOR TONE");
  Serial.printf("[test] Audio: %u tones, %u Hz, %u ms, requested volume %u%%.\n",
                Config::DIDIDI_REPEAT_COUNT, Config::DIDIDI_FREQUENCY_HZ,
                Config::DIDIDI_TONE_MS, Config::DIDIDI_VOLUME_PERCENT);
  speakerVolumeOverridePercent = Config::DIDIDI_VOLUME_PERCENT;
  uint16_t shortPausesSinceLong = 0;
  for (uint16_t i = 0; i < Config::DIDIDI_REPEAT_COUNT; ++i) {
    speakerTone(Config::DIDIDI_FREQUENCY_HZ);
    delay(Config::DIDIDI_TONE_MS);
    speakerSilence();

    if (i + 1 < Config::DIDIDI_REPEAT_COUNT) {
      uint16_t pauseDuration = Config::DIDIDI_SHORT_PAUSE_MS;
      if (shortPausesSinceLong >= Config::DIDIDI_LONG_EVERY) {
        pauseDuration = Config::DIDIDI_LONG_PAUSE_MS;
        shortPausesSinceLong = 0;
      } else {
        ++shortPausesSinceLong;
      }
      delay(pauseDuration);
    }
  }
  speakerStop();
  recordManualDiagnostic(results, "AUDIO HEARD?");

  // 6. Relay test is separately confirmed because it energizes connected loads.
  waitForDiagnosticButtonsReleased();
  setLcdRows("RELAY TEST?", "Y=RUN CTRL=SKIP");
  Serial.println("[test] Relay test will energize the amplifier and light relays separately and together.");
  choice = DiagnosticKey::NONE;
  while (choice != DiagnosticKey::D &&
         choice != DiagnosticKey::C &&
         choice != DiagnosticKey::E) {
    choice = waitForDiagnosticKey(BOOT_PROMPT_TIMEOUT_MS);
    if (choice == DiagnosticKey::NONE) choice = DiagnosticKey::E;
  }

  if (choice == DiagnosticKey::D) {
    setWakeRelay(Config::RELAY_LEFT, false);
    setWakeRelay(Config::RELAY_RIGHT, false);

    setLcdRows("AMP RELAY", "3 FLASHES");
    for (uint8_t i = 0; i < 3; ++i) {
      setWakeRelay(Config::RELAY_LEFT, true);
      delay(250);
      setWakeRelay(Config::RELAY_LEFT, false);
      delay(250);
    }

    delay(500);

    setLcdRows("LIGHT RELAY", "3 FLASHES");
    for (uint8_t i = 0; i < 3; ++i) {
      setWakeRelay(Config::RELAY_RIGHT, true);
      delay(250);
      setWakeRelay(Config::RELAY_RIGHT, false);
      delay(250);
    }

    setLcdRows("BOTH RELAYS", "2 FLASHES");
    for (uint8_t i = 0; i < 2; ++i) {
      wakeLight(true);
      delay(250);
      wakeLight(false);
      delay(250);
    }
    wakeLight(false);
    recordManualDiagnostic(results, "RELAYS OK?");
  } else {
    wakeLight(false);
    recordSkippedDiagnostic(results, "Relay outputs");
  }

  // Restore normal output settings before returning to the daily application.
  speakerStop();
  wakeLight(false);
  lcdContrastEnabled = true;
  lcdContrastPercent = Config::LCD_CONTRAST_PERCENT;
  applyLcdContrast();
  lcdBacklightPercent = savedLcdPowerPercent;
  setLcdBacklightMode(LcdBacklightMode::ON);

  char summary[17];
  snprintf(summary, sizeof(summary), "P%u F%u S%u",
           results.passed, results.failed, results.skipped);
  setLcdRows("SYSTEM TEST DONE", summary);
  Serial.printf("[test] COMPLETE: %u passed, %u failed, %u skipped.\n",
                results.passed, results.failed, results.skipped);
  delay(1800);
  showMessage(messageBeforeTest);
}

// "Today / last on" for a moment, then record today.
void showBootDates() {
  tm local{};
  if (!getLocalTimeSafe(local)) return;
  const uint32_t today = static_cast<uint32_t>(makeDateKey(local));
  const uint32_t before = previousDay(today);
  recordToday();
  if (before == 0) return;
  setLcdRows("Today   " + dateLabel(today), "Last on " + dateLabel(before));
  delay(2500);
}

void loadNewSettings() {
  travelMode = preferencesReady && preferences.getBool("travel", false);
  if (!preferencesReady) return;
  dayEndMode = preferences.getUChar("day_end", DAY_END_ISLAMIC);
  if (dayEndMode >= DAY_END_COUNT) dayEndMode = DAY_END_ISLAMIC;
  clockScreenMode = preferences.getUChar("clk_screen", CLOCK_SCREEN_DIM);
  if (clockScreenMode > CLOCK_SCREEN_OFF) clockScreenMode = CLOCK_SCREEN_DIM;
  clockAutoEnd = preferences.getBool("clk_auto", false);
  softStartEnabled = preferences.getBool("soft_start", true);
  speakerAlarms = preferences.getBool("spk_alarms", true);
  riseEnabled = preferences.getBool("rise_on", true);
  riseMinPercent = constrain(preferences.getUChar("rise_min", 5), 1, 100);
  riseMaxPercent = constrain(preferences.getUChar("rise_max", 30), riseMinPercent, 100);
  riseSeconds = constrain(preferences.getUShort("rise_sec", 120), 10, 300);
  speakerVolumePercent = preferences.getUChar("volume", Config::SPEAKER_VOLUME_PERCENT);
  if (speakerVolumePercent > 100) speakerVolumePercent = Config::SPEAKER_VOLUME_PERCENT;
  uint8_t order[WAKE_STEPS];
  if (preferences.isKey("wake_order") && preferences.getBytes("wake_order", order, sizeof(order)) == sizeof(order) && validWakeOrder(order)) {
    memcpy(wakeOrder, order, sizeof(order));
  }
}

const char *resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_BROWNOUT: return "BROWNOUT (supply dipped)";
    case ESP_RST_PANIC: return "CRASH (software)";
    case ESP_RST_TASK_WDT: case ESP_RST_INT_WDT: case ESP_RST_WDT: return "watchdog";
    case ESP_RST_SW: return "software restart";
    default: return "other";
  }
}

#include "speaker.inc"

void setup() {
  readHandover(); // Before anything touches the USB port.
  setCpuFrequencyMhz(baseCpuMhz()); // 80 MHz; 160 MHz while it is a sound card.

  // Drive the amplifier AUX input LOW as early as firmware can take control.
  pinMode(Config::SPEAKER, OUTPUT);
  digitalWrite(Config::SPEAKER, LOW);

  if (!speakerMode) { // Never started in speaker mode, so printing does nothing.
    Serial.setRxBufferSize(8192); // Uploads arrive in 4 KB pieces.
    Serial.begin(115200);
    delay(150);
  }
  preferencesReady = preferences.begin("daily-plan", false);
  if (!preferencesReady) {
    Serial.println("[persist] ERROR: NVS unavailable; settings and progress are RAM-only.");
  }
  wifiAutoShutdown = preferencesReady ? preferences.getBool("wifi_auto_off", true) : true;
  lightSleepEnabled = preferencesReady
      ? preferences.getBool("light_sleep", Config::LIGHT_SLEEP_DEFAULT)
      : Config::LIGHT_SLEEP_DEFAULT;
  buttonFeedbackEnabled = preferencesReady
      ? preferences.getBool("button_rgb_v2", false) : false;
  buttonFeedbackComboEnabled = preferencesReady
      ? preferences.getBool("button_combo", false) : false;
  savedLcdPowerPercent = preferencesReady
      ? preferences.getUChar("lcd_power", Config::LCD_BACKLIGHT_DEFAULT_PERCENT)
      : Config::LCD_BACKLIGHT_DEFAULT_PERCENT;
  lcdBacklightPwmMode = preferencesReady
      ? preferences.getBool("lcd_pwm_mode", false) : false;
  if (savedLcdPowerPercent > 100) savedLcdPowerPercent = Config::LCD_BACKLIGHT_DEFAULT_PERCENT;
  lcdBacklightPercent = savedLcdPowerPercent;
  const uint16_t savedTimeout = preferencesReady ? preferences.getUShort("lcd_idle_s", 15) : 15;
  for (uint16_t option : LCD_TIMEOUT_OPTIONS_S) {
    if (option == savedTimeout) lcdIdleTimeoutMs = option * 1000UL;
  }
  setupHardware();
  if (lcdBacklightPwmMode) setLcdBacklightMode(LcdBacklightMode::PWM);
  audioSafeguardEnabled = preferencesReady
      ? preferences.getBool("audio_guard_v2", Config::AUDIO_SAFEGUARD_DEFAULT)
      : Config::AUDIO_SAFEGUARD_DEFAULT;
  Serial.printf("[audio] Startup night guard: %s (maximum %u%%).\n",
                audioSafeguardEnabled ? "ON" : "OFF",
                audioSafeguardEnabled ? Config::AUDIO_SAFEGUARD_MAX_PERCENT : 100);

  if (preferencesReady) prayerTimes.begin(preferences); // Place and time zone first.
  else prayerTimes.applyTimezone();
  loadDayLog();
  powerSave = preferencesReady ? preferences.getBool("powersave", true) : true;
  bigClockEnabled = preferencesReady ? preferences.getBool("bigclock", true) : true;
  loadDurations();
  loadNewSettings();
  Serial.printf("[boot] Last restart: %s\n", resetReasonName());

  const bool loaded = loadProgress();
  if (loaded) {
    restoreSavedClock();
    // Remember the interrupted step first; a second power cut must not replace it.
    if (!handoverValid) captureInterruptedStep(); // A mode switch interrupts nothing.
  }
  setupFilesystem();
  startWatchdog(); // After a possible long filesystem format.
  if (handoverValid) { // A mode switch: carry on, without network or questions.
    restoreHandover();
    if (!wifiAutoShutdown) wifiPowerOn();
  } else {
    initializeClockAndNetwork();
    showBootDates();
    chooseStartScreen();
  }
  if (speakerMode && !PcAudio::begin()) exitSpeakerMode();
  lastUserActivityMs = millis();

  Serial.println("\nDaily Plan Assistant V4 firmware initialized.");
  Serial.printf("Touch buttons: Y=GPIO %u, Z=GPIO %u, Ctrl=GPIO %u (Ctrl+Z undo, Ctrl+Y redo, 5s torch)\n",
                Config::BUTTON_Y, Config::BUTTON_Z, Config::BUTTON_CTRL);
  Serial.printf("Relays (active LOW): amplifier GPIO %u, light GPIO %u\n",
                Config::RELAY_AMP, Config::RELAY_LIGHT);
  Serial.printf("Audio tone output: GPIO %u\n", Config::SPEAKER);
  Serial.printf("Prayer times: %s for %s, %s\n", Config::USE_PREMADE_CSV ? "pre-made CSV" : "calculated",
                prayerTimes.place().city, prayerTimes.place().country);
  // Apply the saved Wi-Fi policy after clock/network initialization.
  if (!handoverValid) { // After a mode switch Wi-Fi was handled above.
    if (wifiAutoShutdown) wifiPowerOff();
    else Serial.println("[wifi] Kept enabled by saved startup policy.");
  }

  Serial.println("[uart] Debug console ready at 115200 baud. Type HELP.");
  printUartHelp();
  printFeatureHelp();
  printSettingHelp();
  Serial.print("> ");
}

void loop() {
  feedWatchdog();
  serviceUartConsole();
  serviceAmplifierShutdown();
  const InputAction inputAction = readInputAction();
  if (inputAction != InputAction::NONE) {
    if (uartScreenTrace) {
      const char *label = inputAction == InputAction::C ? "Z" :
                          inputAction == InputAction::D ? "Y" :
                          inputAction == InputAction::UNDO_REQUEST ? "Ctrl+Z/UNDO" :
                          inputAction == InputAction::REDO_REQUEST ? "Ctrl+Y/REDO" : "Ctrl/TORCH";
      Serial.printf("[BUTTON] Gesture %s.\n", label);
    }
    processInputAction(inputAction);
  }

  if (!travelMode && !clockOnlyMode && !routinePaused()) {
  if (state == State::WAKE_ALARM) updateWakeAlarm();
  else if (historyStateIsRoutineAlarm(state)) serviceRoutineAlarm();
  updateTimer();
  }
  serviceClockResync();
  if (!travelMode && !clockOnlyMode && !routinePaused()) updateTimerAndClock();
  servicePcAudio();
  serviceFeatures();
  updateFlashlight();
  serviceBacklightIdle();
  serviceMenuTimeout();
  serviceSettingsMenu();
  serviceDone();
  serviceLcdNotice();
  servicePanel();
  refreshDisplayIfNeeded();
  serviceSpeakerScreen();
  serviceLightSleep();

  // Work-over message: remain visible briefly before going to gym/library.
  if (!clockOnlyMode && !routinePaused() && state == State::WORK_PRECHECK && timerMode == TimerMode::CLOCK_WAIT &&
      scaledElapsedMs(timerStartMs) >= timerDurationMs) {
    timerMode = TimerMode::NONE;
    startGymLibrary();
  }

  // The relay outputs and amplifier tone output must never be left enabled while idle.
  if (travelMode || clockOnlyMode || routinePaused() || state == State::SLEEP_SCREEN || state == State::START_PROMPT || state == State::RESUME_PROMPT) {
    if (!wakeAlarmActive && !debugRelayPulseActive && !flashlightActive) {
      wakeLight(false);
      if (!debugToneActive && !debugDididiActive && !musicTestActive) speakerStop();
    }
  }

  delay(loopRestMs()); // Short scheduler yield; no routine timing is implemented with delay().
}
