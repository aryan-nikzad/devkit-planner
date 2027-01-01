// -----------------------------------------------------------------------------
// Lock screen, big clock, finger animation and clock-only mode.
// Included by main.cpp. Pads under the LCD, left to right: Ctrl, Z, Y.
// -----------------------------------------------------------------------------
constexpr uint8_t PAD_CTRL = 1, PAD_Z = 2, PAD_Y = 4;
constexpr uint8_t PAD_COLUMNS[3] = {2, 7, 13}; // Circle position above each pad.
enum Panel : uint8_t { PANEL_NONE, PANEL_CLOCK, PANEL_TEXT, PANEL_KEYS };

// Custom LCD characters (slot 0 is unused); 0xFF is the built-in full block.
constexpr uint8_t G_TOP = 1, G_BOTTOM = 2, G_BARS = 3, G_DOT = 4, G_ON = 5, G_OFF = 6, G_FULL = 0xFF;

void loadCustomCharacters() {
  uint8_t top[8]    = {31,31,31, 0, 0, 0, 0, 0};
  uint8_t bottom[8] = { 0, 0, 0, 0, 0,31,31,31};
  uint8_t bars[8]   = {31,31, 0, 0, 0, 0,31,31};
  uint8_t dot[8]    = { 0, 0,14,14,14, 0, 0, 0};
  uint8_t on[8]     = { 0,14,31,31,31,14, 0, 0};
  uint8_t off[8]    = { 0,14,17,17,17,14, 0, 0};
  lcd.createChar(G_TOP, top);     lcd.createChar(G_BOTTOM, bottom);
  lcd.createChar(G_BARS, bars);   lcd.createChar(G_DOT, dot);
  lcd.createChar(G_ON, on);       lcd.createChar(G_OFF, off);
}

struct PadSession {
  bool active = false;
  bool done = false;       // Gesture already handled; releases do nothing.
  bool together = false;   // Two pads landed at once: not a finger sequence.
  bool wasVisible = false; // Screen was already showing when it began.
  uint8_t used = 0;        // Every pad touched in this gesture.
  uint8_t order[3] = {0};  // Pads held now, oldest first.
  uint8_t count = 0;
  uint8_t yTaps = 0;       // Y taps made while Ctrl stayed down.
} pads;

bool bigClockEnabled = true;
char panelText[2][17] = {"", ""};
uint32_t panelTextUntilMs = 0; // Help or hint message.
uint32_t taskUntilMs = 0;      // Ctrl tap: show the task over a persistent clock.
bool glanceClock = false;      // Y during a glance.
State persistentState = State::SLEEP_SCREEN;
uint32_t clockOnlySinceMs = 0;
uint8_t drawnRows[2][16];
bool drawnValid = false;

bool timeIsAhead(uint32_t until) { return until != 0 && static_cast<int32_t>(until - millis()) > 0; }

bool screenVisible() { return !lcdIdleOff || lcdPeekActive; }

// Show the dim glance (if dark) and give it five fresh seconds.
void keepGlance() {
  if (!lcdIdleOff) { lastUserActivityMs = millis(); return; }
  if (!lcdPeekActive) beginLcdPeek();
  lcdPeekStartMs = millis();
}

void panelMessage(const char *first, const char *second) {
  snprintf(panelText[0], sizeof(panelText[0]), "%-16s", first);
  snprintf(panelText[1], sizeof(panelText[1]), "%-16s", second);
  keepGlance();
  panelTextUntilMs = millis() + Config::LCD_PEEK_MS;
}

void clearPanelViews() {
  panelTextUntilMs = taskUntilMs = 0;
  glanceClock = false;
}

// A persistent clock is only allowed while nothing is being asked.
bool clockMayStay() {
  if (travelMode) return true;
  if (timerMode == TimerMode::COUNTDOWN || timerMode == TimerMode::CLOCK_WAIT) return true;
  if (timerMode == TimerMode::COUNT_UP) return false; // Meals wait for Y.
  if (state == State::SLEEP_SCREEN || state == State::WAIT_GATE || state == State::FINAL_PRAYER_WAIT) return true;
  PrayerDay day{};
  return state == State::WAIT_FAJR && getTodayPrayerDay(day);
}

void endPersistentClock() {
  if (!persistentClock) return;
  persistentClock = false;
  lcdPeekStartMs = millis(); // Show the new screen for a normal glance.
}

// Timers continue where they stopped (clock-only, or speaker mode without alarms).
void resumePausedRoutine(uint32_t pausedSinceMs) {
  if (timerMode != TimerMode::NONE) timerStartMs += millis() - pausedSinceMs;
  routineAlarmStartMs += millis() - pausedSinceMs;
  // Relaxation still may not run past its daily end time (16:20).
  tm local{};
  if (state == State::RELAX_TIMER && getLocalTimeSafe(local)) {
    const int32_t now = routineSeconds(local);
    const int32_t end = relaxationCutoff() * 60L;
    const uint64_t latest = scaledElapsedMs(timerStartMs) + (now < end ? (end - now) * 1000ULL : 0);
    if (timerDurationMs > latest) timerDurationMs = static_cast<decltype(timerDurationMs)>(latest);
  }
  timerLastRenderedMinute = UINT32_MAX;
  lastTimerDisplayMs = 0;
}

void setClockOnly(bool enabled) {
  if (enabled == clockOnlyMode) return;
  if (enabled && speakerMode) {
    showLcdNotice("Exit speaker", "mode first");
    return;
  }
  persistentClock = false;
  clearPanelViews();
  dismissOverlays();
  clockOnlyMode = enabled;
  if (lcdIdleOff) {
    endLcdPeek();
    setLcdBacklightMode(LcdBacklightMode::ON);
    lcdIdleOff = false;
  }
  lastUserActivityMs = millis();
  if (enabled) {
    clockOnlySinceMs = millis();
    panelMessage("Clock only mode", "No alarms now!");
    Serial.println("[clock-only] ON: the routine is paused and nothing rings. Ctrl+Y+Y+Y exits.");
  } else {
    resumePausedRoutine(clockOnlySinceMs);
    Serial.println("[clock-only] OFF: routine continues.");
    showLcdNotice("Clock mode off", "Routine is on");
  }
}

void togglePersistentClock() {
  if (persistentClock) {
    endPersistentClock();
    panelMessage("Clock released", "");
  } else if (clockMayStay()) {
    persistentClock = true;
    persistentState = state;
    clearPanelViews();
    keepGlance();
  } else {
    panelMessage("Needs answer", "Ctrl+YYY: clock");
  }
}

void unlockScreen() {
  persistentClock = false;
  clearPanelViews();
  endLcdPeek();
  setLcdBacklightMode(LcdBacklightMode::ON);
  lcdIdleOff = false;
  lcdPeekActive = false;
  lastUserActivityMs = millis();
  // The fingers are still down: their releases must not answer anything.
  suppressZRelease = suppressYRelease = suppressCtrlRelease = true;
  noSleepChordFired = true;
}

// A finished touch that was not a longer gesture.
void resolveTap() {
  if (clockOnlyMode) {
    if (pads.wasVisible) panelMessage("Clock only mode", "Exit: Ctrl+YYY");
    else keepGlance();
    return;
  }
  if (pads.used == (PAD_CTRL | PAD_Y)) {
    if (pads.yTaps == 1) togglePersistentClock();
    else if (pads.yTaps == 2) panelMessage("One more Y for", "clock only mode");
    else keepGlance();
    return;
  }
  keepGlance();
  if (pads.used == PAD_Y && pads.wasVisible) {
    clearPanelViews();
    glanceClock = true;
  } else if (pads.used == PAD_Z && pads.wasVisible) {
    panelMessage("Unlock: hold in", "Ctrl, +Z, +Y");
  } else {
    // Ctrl (or the first touch on a dark screen) shows the current task.
    clearPanelViews();
    if (persistentClock) taskUntilMs = millis() + Config::LCD_PEEK_MS;
  }
}

// Handles the pads while locked, or in clock-only mode.
InputAction panelInput(ButtonEdge zEdge, ButtonEdge yEdge, ButtonEdge ctrlEdge, uint32_t now) {
  const ButtonEdge edges[3] = {ctrlEdge, zEdge, yEdge};
  uint8_t landed = 0;
  for (uint8_t i = 0; i < 3; ++i) {
    if (edges[i] != ButtonEdge::PRESSED) continue;
    if (!pads.active) {
      pads = PadSession{};
      pads.active = true;
      pads.wasVisible = screenVisible();
    }
    ++landed;
    pads.used |= 1U << i;
    if (pads.count < 3) pads.order[pads.count++] = 1U << i;
  }
  if (!pads.active) return InputAction::NONE;
  if (landed > 1) pads.together = true;
  if (noSleepChordFired || dimChordFired) pads.done = true;

  auto held = [](uint8_t pad) {
    for (uint8_t i = 0; i < pads.count; ++i) if (pads.order[i] == pad) return true;
    return false;
  };

  // Unlock: Ctrl, then add Z, then add Y, all kept down.
  if (!clockOnlyMode && !pads.done && !pads.together && pads.count == 3 &&
      pads.order[0] == PAD_CTRL && pads.order[1] == PAD_Z && pads.order[2] == PAD_Y) {
    pads.done = true;
    pads.active = false;
    unlockScreen();
    return InputAction::NONE;
  }

  for (uint8_t i = 0; i < 3; ++i) {
    if (edges[i] != ButtonEdge::RELEASED) continue;
    uint8_t kept = 0;
    for (uint8_t n = 0; n < pads.count; ++n) if (pads.order[n] != (1U << i)) pads.order[kept++] = pads.order[n];
    pads.count = kept;
    // Ctrl held + Y tapped three times: clock-only mode on or off.
    if (i == 2 && !pads.done && held(PAD_CTRL) && !(pads.used & PAD_Z) && ++pads.yTaps == 3) {
      pads.done = true;
      setClockOnly(!clockOnlyMode);
    }
  }

  if (pads.count == 0) {
    pads.active = false;
    if (!pads.done) resolveTap();
    return InputAction::NONE;
  }

  keepGlance();
  // Ctrl alone for five seconds is still the torch.
  if (!pads.done && pads.used == PAD_CTRL &&
      static_cast<uint32_t>(now - buttonE.pressedSinceMs) >= Config::FLASHLIGHT_HOLD_MS) {
    pads.done = true;
    return InputAction::FLASHLIGHT_TOGGLE;
  }
  return InputAction::NONE;
}

// Z + Y held (without Ctrl) keeps the screen dim all the time.
void serviceDimChord(uint32_t now) {
  const bool both = buttonC.stablePressed && buttonD.stablePressed && !buttonE.stablePressed;
  if (!both) {
    dimHoldSinceMs = 0;
    if (!buttonC.stablePressed && !buttonD.stablePressed && !buttonE.stablePressed) dimChordFired = false;
    return;
  }
  suppressZRelease = suppressYRelease = true;
  if (noSleepChordFired) dimChordFired = true; // Left over from a three-pad hold.
  if (dimHoldSinceMs == 0) dimHoldSinceMs = now == 0 ? 1 : now;
  if (dimChordFired || now - dimHoldSinceMs < Config::NO_SLEEP_CHORD_HOLD_MS) return;
  dimChordFired = true;
  dimAlways = !dimAlways;
  lastUserActivityMs = now;
  if (dimAlways) noSleepMode = false;
  if (lcdIdleOff) { endLcdPeek(); lcdIdleOff = false; }
  lcdPeekActive = false;
  dimApplied = false;
  if (!dimAlways) setLcdBacklightMode(LcdBacklightMode::ON);
  showLcdNotice(dimAlways ? "ALWAYS DIM ON" : "ALWAYS DIM OFF", dimAlways ? "Hold Z+Y: off" : "Timeout is back");
  Serial.printf("[lcd] Always-dim %s.\n", dimAlways ? "ON" : "OFF");
}

// ---- Drawing ----------------------------------------------------------------
void drawRows(const uint8_t rows[2][16]) {
  if (drawnValid && memcmp(rows, drawnRows, sizeof(drawnRows)) == 0) return;
  for (uint8_t r = 0; r < 2; ++r) {
    lcd.setCursor(0, r);
    for (uint8_t c = 0; c < 16; ++c) lcd.write(rows[r][c]);
  }
  memcpy(drawnRows, rows, sizeof(drawnRows));
  memcpy(screenRows, rows, sizeof(screenRows));
  screenRowsValid = true;
  drawnValid = true;
}

void putText(uint8_t *row, const String &text) {
  const String line = fitLcdLine(text);
  for (uint8_t i = 0; i < 16; ++i) row[i] = static_cast<uint8_t>(line[i]);
}

void drawClock() {
  uint8_t rows[2][16];
  memset(rows, ' ', sizeof(rows));
  tm local{};
  if (!getLocalTimeSafe(local)) {
    putText(rows[0], "   Clock not");
    putText(rows[1], "   set yet");
  } else if (!bigClockEnabled) {
    auto centre = [&](uint8_t *row, const String &text) {
      const uint8_t start = text.length() < 16 ? (16 - text.length()) / 2 : 0;
      for (uint8_t i = 0; i < text.length() && start + i < 16; ++i) row[start + i] = text[i];
    };
    centre(rows[0], formatClock(currentMinuteOfDay(local)));
    centre(rows[1], longDate(makeDateKey(local)));
  } else {
    // Each digit is 3 x 2 characters built from full, top, bottom and bars.
    constexpr uint8_t F = G_FULL, T = G_TOP, B = G_BOTTOM, H = G_BARS, S = ' ';
    static const uint8_t digits[10][2][3] = {
      {{F,T,F},{F,B,F}}, {{T,F,S},{B,F,B}}, {{H,H,F},{F,B,B}}, {{H,H,F},{B,B,F}}, {{F,B,F},{S,S,F}},
      {{F,H,H},{B,B,F}}, {{F,H,H},{F,B,F}}, {{T,T,F},{S,S,F}}, {{F,H,F},{F,B,F}}, {{F,H,F},{B,B,F}}};
    static const uint8_t columns[4] = {0, 4, 8, 12};
    const uint8_t value[4] = {static_cast<uint8_t>(local.tm_hour / 10), static_cast<uint8_t>(local.tm_hour % 10),
                              static_cast<uint8_t>(local.tm_min / 10), static_cast<uint8_t>(local.tm_min % 10)};
    for (uint8_t d = 0; d < 4; ++d) {
      for (uint8_t r = 0; r < 2; ++r) memcpy(&rows[r][columns[d]], digits[value[d]][r], 3);
    }
    rows[0][7] = rows[1][7] = G_DOT;
  }
  drawRows(rows);
}

void drawKeys() {
  uint8_t rows[2][16];
  memset(rows, ' ', sizeof(rows));
  putText(rows[0], clockOnlyMode ? String("Clock only mode") : lcdLines[0]);
  for (uint8_t i = 0; i < 3; ++i) {
    bool down = false;
    for (uint8_t n = 0; n < pads.count; ++n) down = down || pads.order[n] == (1U << i);
    rows[1][PAD_COLUMNS[i]] = down ? G_ON : G_OFF;
  }
  drawRows(rows);
}

// Decides what owns the screen right now. Called every loop.
void servicePanel() {
  if (persistentClock && (state != persistentState || isAlarmState())) endPersistentClock();
  if (persistentClock) keepGlance();
  if (!screenVisible()) clearPanelViews();

  Panel wanted = PANEL_NONE;
  if (!isAlarmState() && !settingsOpen && doneUntilMs == 0 && !historyPromptActive && screenVisible()) {
    if (pads.active && pads.count > 0 && !pads.done) wanted = PANEL_KEYS;
    else if (timeIsAhead(panelTextUntilMs)) wanted = PANEL_TEXT;
    else if (clockOnlyMode) wanted = PANEL_CLOCK;
    else if (persistentClock) wanted = timeIsAhead(taskUntilMs) ? PANEL_NONE : PANEL_CLOCK;
    else if (glanceClock && lcdPeekActive) wanted = PANEL_CLOCK;
  }

  if (wanted == PANEL_NONE) {
    if (panelShown != PANEL_NONE) {
      panelShown = PANEL_NONE;
      drawnValid = false;
      renderLcd();
    }
    return;
  }
  panelShown = wanted;
  if (lcdNoticeUntilMs != 0) { drawnValid = false; return; } // Let a notice be read.
  if (wanted == PANEL_CLOCK) drawClock();
  else if (wanted == PANEL_KEYS) drawKeys();
  else {
    uint8_t rows[2][16];
    for (uint8_t r = 0; r < 2; ++r) memcpy(rows[r], panelText[r], 16);
    drawRows(rows);
  }
}
