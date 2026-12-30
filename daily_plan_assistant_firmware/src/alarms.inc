// -----------------------------------------------------------------------------
// Fajr wake alarm (five orderable steps) and the 5-minute routine alarms.
// -----------------------------------------------------------------------------
enum WakeStep : uint8_t { WAKE_SILENT = 0, WAKE_LIGHT, WAKE_FLASH, WAKE_DIDIDI, WAKE_MUSIC, WAKE_STEPS };
const char *const WAKE_NAMES[WAKE_STEPS] = {"silent", "light", "flash", "dididi", "music"};
const char *const WAKE_LABELS[WAKE_STEPS] = {"Silent", "Light", "Flash", "Dididi", "Music"};

bool validWakeOrder(const uint8_t *order) {
  uint8_t seen = 0;
  for (uint8_t i = 0; i < WAKE_STEPS; ++i) if (order[i] < WAKE_STEPS) seen |= 1U << order[i];
  return seen == 0x1F;
}

void saveWakeOrder(const uint8_t *order) {
  if (!validWakeOrder(order) || memcmp(order, wakeOrder, WAKE_STEPS) == 0) return;
  memcpy(wakeOrder, order, WAKE_STEPS);
  if (preferencesReady) preferences.putBytes("wake_order", wakeOrder, WAKE_STEPS);
}

void resetWakeOrder() {
  const uint8_t order[WAKE_STEPS] = {0, 1, 2, 3, 4};
  saveWakeOrder(order);
}

// The configured "dididi" pattern, without blocking.
struct { bool on; uint32_t nextMs; uint16_t shortPauses; bool rising; uint32_t riseStartMs; } dididi = {};

void dididiReset() {
  dididi.on = false;
  dididi.nextMs = millis();
  dididi.shortPauses = 0;
  dididi.rising = false;
}

// Volume for this tone: climbs from min to max, then stays.
uint8_t risingVolume() {
  if (!dididi.rising) { dididi.rising = true; dididi.riseStartMs = millis(); }
  const uint64_t total = riseSeconds * 1000ULL;
  const uint64_t elapsed = std::min<uint64_t>(scaledElapsedMs(dididi.riseStartMs), total);
  return riseMinPercent + static_cast<uint8_t>((riseMaxPercent - riseMinPercent) * elapsed / total);
}

void dididiTick() {
  const uint32_t now = millis();
  if (static_cast<int32_t>(now - dididi.nextMs) < 0) return;
  if (!dididi.on) {
    speakerVolumeOverridePercent = riseEnabled ? risingVolume() : NO_AUDIO_VOLUME_OVERRIDE;
    speakerTone(Config::DIDIDI_FREQUENCY_HZ);
    dididi.on = true;
    dididi.nextMs = now + Config::DIDIDI_TONE_MS;
    return;
  }
  speakerSilence();
  dididi.on = false;
  uint16_t pause = Config::DIDIDI_SHORT_PAUSE_MS;
  if (dididi.shortPauses >= Config::DIDIDI_LONG_EVERY) {
    pause = Config::DIDIDI_LONG_PAUSE_MS;
    dididi.shortPauses = 0;
  } else ++dididi.shortPauses;
  dididi.nextMs = now + pause;
}

void runAlarmPattern() {
  const uint32_t now = millis();
  if (now - alarmPatternMs < 170) return;
  alarmPatternMs = now;
  // Four short tones, then a short pause.
  static const uint16_t pattern[] = {1050, 0, 1050, 0, 1050, 0, 1050, 0, 0, 0};
  const uint16_t hz = pattern[alarmBeepIndex];
  if (hz) speakerTone(hz); else speakerSilence();
  alarmBeepIndex = (alarmBeepIndex + 1) % (sizeof(pattern) / sizeof(pattern[0]));
}

void startRepeatingAlarm() {
  dismissOverlays();
  flashlightActive = false;
  flashlightStartedMs = 0;
  wakeLight(false);
  alarmBeepIndex = 0;
  alarmPatternMs = millis() - 170;
  routineAlarmSilenced = false;
  routineAlarmStartMs = millis();
  speakerStop();
}

// Rings for 5 minutes, then stays quietly on the same question.
void serviceRoutineAlarm() {
  if (routineAlarmSilenced) return;
  if (scaledElapsedMs(routineAlarmStartMs) < ROUTINE_ALARM_MS) { runAlarmPattern(); return; }
  routineAlarmSilenced = true;
  speakerStop();
  wakeLight(false);
  lastUserActivityMs = millis();
  Serial.println("[alarm] 5 minutes without an answer: stopped.");
}

void stopAllAlarmOutputs() {
  speakerStop();
  wakeLight(false);
  wakeAlarmActive = false;
}

// elapsedSeconds: time already passed since Fajr (restart inside the window).
void wakeAlarmStart(uint32_t elapsedSeconds) {
  dismissOverlays();
  flashlightActive = false;
  flashlightStartedMs = 0;
  wakeAlarmActive = true;
  const uint32_t stageSeconds = Config::WAKE_STAGE_MINUTES * 60UL;
  wakeAlarmStage = static_cast<uint8_t>(std::min<uint32_t>(elapsedSeconds / stageSeconds + 1, WAKE_STEPS));
  wakeStageStartMs = millis() - (elapsedSeconds % stageSeconds) * 1000UL / debugSpeedFactor;
  lastWakeBlinkMs = millis();
  wakeBlinkOn = true;
  wakeMusicFailed = false;
  wakeLight(false);
  speakerStop();
  dididiReset();
  showMessage("WAKEUP!!! / PRESS Y WHEN DONE");
  state = State::WAKE_ALARM;
  saved.state = static_cast<uint16_t>(state);
  saveProgress();
}

void updateWakeAlarm() {
  if (!wakeAlarmActive) return;
  const uint32_t now = millis();
  if (scaledElapsedMs(wakeStageStartMs) >= Config::WAKE_STAGE_MINUTES * 60UL * 1000UL) {
    ++wakeAlarmStage;
    wakeStageStartMs = now;
    if (wakeAlarmStage > WAKE_STEPS) {
      stopAllAlarmOutputs();
      bootedBeforeFajr = false; // Failed wake-up: no immediate retrigger.
      startWindowCountdown = false;
      transition(State::START_PROMPT);
      return;
    }
  }

  // Escalation only adds. Flashing stays; a sound stays until another replaces it.
  uint8_t light = 0, sound = WAKE_SILENT;
  for (uint8_t i = 0; i < wakeAlarmStage && i < WAKE_STEPS; ++i) {
    const uint8_t step = wakeOrder[i];
    if (step == WAKE_LIGHT && light < 1) light = 1;
    if (step == WAKE_FLASH) light = 2;
    if (step == WAKE_DIDIDI || step == WAKE_MUSIC) sound = step;
  }

  if (light < 2) {
    wakeLight(light == 1);
  } else if (now - lastWakeBlinkMs >= 1000) { // 1 s on, 1 s off.
    lastWakeBlinkMs = now;
    wakeBlinkOn = !wakeBlinkOn;
    wakeLight(wakeBlinkOn);
  }

  if (sound == WAKE_MUSIC && !wakeMusicFailed) {
    speakerVolumeOverridePercent = NO_AUDIO_VOLUME_OVERRIDE; // Music uses the set volume.
    if (Music::failed() || (!Music::active() && !startMusic())) {
      wakeMusicFailed = true;
      stopMusic();
      dididiReset();
      Serial.println("[alarm] music.mp3 cannot be played; using dididi.");
    }
  } else if (sound != WAKE_SILENT) {
    dididiTick();
  } else {
    speakerStop();
  }
}
