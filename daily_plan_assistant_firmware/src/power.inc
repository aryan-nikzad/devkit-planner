// -----------------------------------------------------------------------------
// Power saving and sleep diagnostics. Included by main.cpp.
// -----------------------------------------------------------------------------
struct SleepRecord {
  time_t wokeAt;
  uint32_t sleptMs;
  bool byTouch;
};
constexpr uint8_t SLEEP_LOG_SIZE = 40;
constexpr uint32_t SLEEP_DEBUG_AUTO_OFF_MS = 30UL * 60UL * 1000UL;
SleepRecord sleepLog[SLEEP_LOG_SIZE]; // RAM only: no flash wear.
uint8_t sleepLogNext = 0;
uint32_t sleepCount = 0;
uint64_t sleptTotalMs = 0;
bool sleepDebug = false; // RAM only; a restart turns it off.
uint32_t sleepDebugSinceMs = 0;

// Live notes go to the USB console and to UART0 (the board's "UART" port),
// because the USB link drops while the chip sleeps and UART0 does not.
void sleepNote(const char *text) {
  Serial.println(text);
  Serial.flush();
#if ARDUINO_USB_CDC_ON_BOOT
  Serial0.println(text);
  Serial0.flush();
#endif
}

void setSleepDebug(bool enabled) {
  sleepDebug = enabled;
  sleepDebugSinceMs = millis();
#if ARDUINO_USB_CDC_ON_BOOT
  if (enabled) Serial0.begin(115200);
#endif
  Serial.println(enabled
      ? "[sleep] Debug ON for 30 min: the chip now sleeps even with USB connected.\n"
        "        Let the screen lock. Notes also go to the UART port; 'sleep log' shows them later.\n"
        "        If USB drops, reopen the monitor and touch a pad."
      : "[sleep] Debug OFF.");
}

bool sleepDebugActive() {
  if (sleepDebug && millis() - sleepDebugSinceMs >= SLEEP_DEBUG_AUTO_OFF_MS) setSleepDebug(false);
  return sleepDebug;
}

// Without power saving the chip stays awake for the whole of every timer. With
// it, the chip sleeps through timers too and wakes exactly when they end.
bool timerBlocksSleep() {
  if (timerMode == TimerMode::NONE || clockOnlyMode) return false;
  if (!powerSave || debugClockEnabled || debugSessionActive) return true;
  if (timerMode == TimerMode::CLOCK_WAIT) return true;
  if (timerMode == TimerMode::COUNTDOWN) {
    const uint64_t elapsed = scaledElapsedMs(timerStartMs);
    return elapsed + 500 >= timerDurationMs; // About to ring: stay awake.
  }
  return false; // Meal stopwatch.
}

// Shortens a planned sleep so a running countdown is never late.
uint64_t limitSleepToTimer(uint64_t microseconds) {
  if (clockOnlyMode || timerMode != TimerMode::COUNTDOWN) return microseconds;
  const uint64_t elapsed = scaledElapsedMs(timerStartMs);
  const uint64_t left = elapsed < timerDurationMs ? (timerDurationMs - elapsed) * 1000ULL : 1000ULL;
  return left < microseconds ? left : microseconds;
}

void recordSleep(uint32_t sleptMs, bool byTouch) {
  ++sleepCount;
  sleptTotalMs += sleptMs;
  sleepLog[sleepLogNext] = {time(nullptr), sleptMs, byTouch};
  sleepLogNext = (sleepLogNext + 1) % SLEEP_LOG_SIZE;
  if (!sleepDebug) return;
  char note[80];
  snprintf(note, sizeof(note), "[sleep] woke after %lu.%lu s (%s)",
           static_cast<unsigned long>(sleptMs / 1000), static_cast<unsigned long>(sleptMs % 1000 / 100),
           byTouch ? "touch" : "timer");
  sleepNote(note);
}

void printSleepStats() {
  const uint64_t up = millis();
  Serial.printf("Power saving: %s | light sleep: %s\n", powerSave ? "ON" : "off", lightSleepEnabled ? "ON" : "off");
  Serial.printf("Slept %lu times, %lu s of %lu s since start (%u%%).\n",
                static_cast<unsigned long>(sleepCount), static_cast<unsigned long>(sleptTotalMs / 1000),
                static_cast<unsigned long>(up / 1000),
                static_cast<unsigned>(up ? sleptTotalMs * 100 / up : 0));
}

void printSleepLog() {
  printSleepStats();
  for (uint8_t i = 0; i < SLEEP_LOG_SIZE; ++i) {
    const SleepRecord &record = sleepLog[(sleepLogNext + i) % SLEEP_LOG_SIZE];
    if (record.wokeAt == 0) continue;
    tm local{};
    localtime_r(&record.wokeAt, &local);
    Serial.printf("  woke %02d:%02d:%02d after %lu s (%s)\n", local.tm_hour, local.tm_min, local.tm_sec,
                  static_cast<unsigned long>(record.sleptMs / 1000), record.byTouch ? "touch" : "timer");
  }
}

// How long loop() yields. While the screen is dark and nothing is happening,
// a slower loop lets the CPU idle more; touches are still caught.
uint32_t loopRestMs() {
  const bool quiet = powerSave && lcdIdleOff && !lcdPeekActive && !isAlarmState() && !wakeAlarmActive &&
                     !debugToneActive && !debugDididiActive && !buttonC.lastRawPressed &&
                     !buttonD.lastRawPressed && !buttonE.lastRawPressed && Serial.available() == 0;
  return quiet ? 10 : 2;
}
