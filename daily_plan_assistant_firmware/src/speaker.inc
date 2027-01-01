// -----------------------------------------------------------------------------
// PC speaker mode. The device restarts to change mode; the running routine is
// handed over in RTC memory, so nothing extra is written to flash.
// Only a software restart that asked for it enters speaker mode: a power cycle,
// crash, watchdog or reset button always starts normally, with the serial port.
// -----------------------------------------------------------------------------
constexpr uint32_t HANDOVER_MAGIC = 0x53504B31;  // "SPK1"

struct Handover {
  uint32_t magic;
  uint32_t size;
  int64_t savedUs;  // The system clock keeps running through the restart.
  uint32_t timerElapsedMs;
  uint32_t alarmElapsedMs;
  uint32_t sleepRoutineSinceEpoch;
  uint8_t toSpeaker;
  uint8_t routinePaused;  // Speaker alarms off: no time passes for the routine.
  uint8_t clockVerified;
  uint8_t routineAlarmSilenced;
  uint8_t wakeMusicFailed;
  uint8_t noSleepMode;
  uint8_t dimAlways;
  AppSnapshot snapshot;
  uint32_t checksum;
};
RTC_NOINIT_ATTR Handover handover;
bool handoverValid = false;
uint32_t routinePauseSinceMs = 0;

uint32_t handoverChecksum() {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&handover);
  uint32_t sum = 2166136261UL;
  for (size_t i = 0; i < offsetof(Handover, checksum); ++i) sum = (sum ^ bytes[i]) * 16777619UL;
  return sum;
}

int64_t systemMicros() {
  timeval now{};
  gettimeofday(&now, nullptr);
  return static_cast<int64_t>(now.tv_sec) * 1000000LL + now.tv_usec;
}

// Holds D+ and D- low, so the computer notices that the USB device changed.
void pulseUsbDisconnect() {
  pinMode(19, OUTPUT_OPEN_DRAIN);
  pinMode(20, OUTPUT_OPEN_DRAIN);
  digitalWrite(19, LOW);
  digitalWrite(20, LOW);
  delay(100);
  pinMode(19, INPUT);
  pinMode(20, INPUT);
}

// The S3 has one USB PHY for the serial port and for USB-OTG. The choice is kept
// in the RTC domain and survives a software restart or a crash, so it is put
// back here. Without this the serial port would stay gone after speaker mode.
void routeUsbToSerialPort() {
  const uint32_t otgBits = RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL;
  if ((REG_READ(RTC_CNTL_USB_CONF_REG) & otgBits) == 0) return;  // Never left it.
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, otgBits | RTC_CNTL_USB_PAD_ENABLE);
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
  pulseUsbDisconnect();
  SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
}

// First thing in setup(): which mode is this start? A request is used once.
void readHandover() {
  handoverValid = esp_reset_reason() == ESP_RST_SW && handover.magic == HANDOVER_MAGIC &&
                  handover.size == sizeof(Handover) && handover.checksum == handoverChecksum();
  speakerMode = handoverValid && handover.toSpeaker != 0;
  handover.magic = 0;
  if (speakerMode) pulseUsbDisconnect();  // So the computer sees the serial port leave.
  else routeUsbToSerialPort();
}

// A Pomodoro that was paused is never continued: it starts again in full, or the
// day moves on if it no longer fits before the work cutoff.
void restartPausedPomodoro() {
  if (state == State::POMO_TIMER && timerMode == TimerMode::COUNTDOWN) startWorkPomodoro();
}

void endRoutinePause() {
  resumePausedRoutine(routinePauseSinceMs);
  restartPausedPomodoro();
}

void restoreHandover() {
  applySnapshotFields(handover.snapshot);
  const bool paused = handover.routinePaused != 0;
  int64_t gapUs = paused ? 0 : systemMicros() - handover.savedUs;
  if (gapUs < 0 || gapUs > 60000000LL) gapUs = 0;
  const uint32_t gapMs = static_cast<uint32_t>(gapUs / 1000);
  // millis() started again at zero.
  timerStartMs = millis() - (handover.timerElapsedMs + gapMs);
  routineAlarmStartMs = millis() - (handover.alarmElapsedMs + gapMs);
  wakeStageStartMs = millis();
  sleepRoutineSinceEpoch = handover.sleepRoutineSinceEpoch;
  clockVerified = handover.clockVerified != 0;
  routineAlarmSilenced = handover.routineAlarmSilenced != 0;
  wakeMusicFailed = handover.wakeMusicFailed != 0;
  noSleepMode = handover.noSleepMode != 0;
  dimAlways = handover.dimAlways != 0;
  tm local{};
  clockReady = getLocalTimeSafe(local);
  timerLastRenderedMinute = UINT32_MAX;
  lastTimerDisplayMs = 0;
  lastUserActivityMs = millis();
  if (paused) {
    routinePauseSinceMs = millis();
    if (!speakerMode) endRoutinePause();
  }
  renderLcd();
}

void restartIntoMode(bool toSpeaker) {
  // Time spent paused does not count.
  if (routinePaused()) {
    timerStartMs += millis() - routinePauseSinceMs;
    routineAlarmStartMs += millis() - routinePauseSinceMs;
  }
  memset(&handover, 0, sizeof(handover));
  captureAppSnapshot(handover.snapshot);
  handover.magic = HANDOVER_MAGIC;
  handover.size = sizeof(Handover);
  handover.savedUs = systemMicros();
  handover.timerElapsedMs = timerMode == TimerMode::NONE ? 0 : static_cast<uint32_t>(scaledElapsedMs(timerStartMs));
  handover.alarmElapsedMs = static_cast<uint32_t>(millis() - routineAlarmStartMs);
  handover.sleepRoutineSinceEpoch = sleepRoutineSinceEpoch;
  handover.toSpeaker = toSpeaker;
  handover.routinePaused = !speakerAlarms;
  handover.clockVerified = clockVerified;
  handover.routineAlarmSilenced = routineAlarmSilenced;
  handover.wakeMusicFailed = wakeMusicFailed;
  handover.noSleepMode = noSleepMode;
  handover.dimAlways = dimAlways;
  handover.checksum = handoverChecksum();

  writeLcd("Restarting into", toSpeaker ? "PC speaker mode" : "normal mode");
  releasePcAudio();  // Amplifier first, then the pin.
  speakerStop();
  wakeLight(false);
  if (speakerMode) PcAudio::disconnect();
  else {
    Serial.println(toSpeaker ? "[speaker] Restarting; the serial port goes away until you leave speaker mode."
                             : "[speaker] Restarting.");
    Serial.flush();
  }
  delay(300);
  ESP.restart();
}

void enterSpeakerMode() {
  if (speakerMode) return;
  if (debugSessionActive) {
    showLcdNotice("Test mode is on", "debug reboot 1st");
    return;
  }
  setClockOnly(false);  // One mode at a time; its timers continue.
  restartIntoMode(true);
}

void exitSpeakerMode() {
  if (speakerMode) restartIntoMode(false);
}

void setSpeakerAlarms(bool enabled) {
  if (enabled == speakerAlarms) return;
  speakerAlarms = enabled;
  if (preferencesReady) preferences.putBool("spk_alarms", enabled);
  if (!speakerMode) return;
  if (!enabled) {
    routinePauseSinceMs = millis(); // Nothing is ringing: the menu closes for alarms.
  } else {
    endRoutinePause();
  }
  renderLcd();
}

// ---- Audio ------------------------------------------------------------------
// Device sounds come first: any of them takes GPIO 1, and the PC comes back.
void servicePcAudio() {
  if (!speakerMode) return;
  if (isAlarmState() || musicTestActive || Music::active() || speakerCurrentFrequency != 0) {
    releasePcAudio();
    return;
  }
  // Do not switch back and forth in the pauses of a beeping pattern.
  if (deviceSoundMs != 0 && millis() - deviceSoundMs < 1500) return;
  uint8_t level = speakerVolumePercent;
  if (audioSafeguardEnabled && level > Config::AUDIO_SAFEGUARD_MAX_PERCENT) level = Config::AUDIO_SAFEGUARD_MAX_PERCENT;
  PcAudio::setGain(level);
  if (!pcOwnsPin) acquirePcAudio();
  if (!pcOwnsPin) return;
  // The hold keeps the relay from clicking in every short pause.
  const bool wanted = level > 0 && PcAudio::playing(5000);
  amplifierShutdownAtMs = 0;
  if (wanted && !amplifierOn) setWakeRelay(Config::RELAY_AMP, true);
  else if (!wanted && amplifierOn) {
    setWakeRelay(Config::RELAY_AMP, false);
    pcAmpOffMs = millis();
  }
}

// ---- Screen -----------------------------------------------------------------
String speakerShown[2];

void speakerRows(String &first, String &second) {
  const bool sound = PcAudio::playing(1500);
  if (routinePaused()) {
    first = "PC speaker mode";
    second = !PcAudio::connected() ? "No computer" : PcAudio::muted() ? "Audio muted"
             : sound ? "Audio playing" : "No audio playing";
    return;
  }
  // The routine keeps the screen; its title takes turns with the speaker state.
  first = lcdLines[0];
  second = lcdLines[1];
  if (!isAlarmState() && millis() % 6000 >= 4000) {
    first = !PcAudio::connected() ? "PC spk: no PC" : PcAudio::muted() ? "PC spk: muted"
            : sound ? "PC spk: playing" : "PC spk: quiet";
  }
}

void writeSpeakerScreen() {
  speakerRows(speakerShown[0], speakerShown[1]);
  writeLcd(speakerShown[0], speakerShown[1]);
}

void serviceSpeakerScreen() {
  static uint32_t lastMs = 0;
  if (!speakerMode || overlayActive() || millis() - lastMs < 250) return;
  lastMs = millis();
  String first, second;
  speakerRows(first, second);
  if (first != speakerShown[0] || second != speakerShown[1]) writeSpeakerScreen();
}
