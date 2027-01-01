// -----------------------------------------------------------------------------
// Settings menu (Ctrl+Z held 5 s) and the matching UART commands.
// Keys: Ctrl = next, Y = select, Z = back.
// -----------------------------------------------------------------------------
enum Item : uint8_t {
  IT_TIMEOUT, IT_BRIGHT, IT_BIG, IT_DIM, IT_LED,
  IT_TIME, IT_SYNC, IT_CITY,
  IT_CO_START, IT_CO_SCREEN, IT_CO_AUTO,
  IT_VOLUME, IT_ORDER, IT_ORDER_RESET, IT_MUSIC, IT_GUARD,
  IT_RISE, IT_RISE_MIN, IT_RISE_MAX, IT_RISE_TIME, IT_SOFT,
  IT_DAYEND, IT_TRAVEL,
  IT_SPEAKER, IT_SPK_ALARMS, IT_PLAN_RESET, IT_SELFTEST, IT_LSLEEP, IT_PSAVE, IT_WIFI
};
struct Group { const char *name; uint8_t first; uint8_t count; };
const Group GROUPS[] = {{"Screen", IT_TIMEOUT, 5}, {"Clock", IT_TIME, 3}, {"Clock only", IT_CO_START, 3},
                        {"Alarms", IT_VOLUME, 5},
                        {"Soft audio", IT_RISE, 5}, {"Day", IT_DAYEND, 2}, {"System", IT_SPEAKER, 7}};
constexpr uint8_t GROUP_COUNT = sizeof(GROUPS) / sizeof(GROUPS[0]);
// At most 11 characters, so "name 3/5" and "name EDIT" always fit.
const char *const ITEM_NAMES[] = {
  "Timeout", "Brightness", "Big clock", "Always dim", "Button LED",
  "Date & time", "Sync now", "City",
  "Start", "Screen mode", "Auto end",
  "Volume", "Wake order", "Reset order", "Music test", "Night guard",
  "Alarm rise", "Rise from", "Rise to", "Rise time", "Soft start",
  "Day ends", "Travel mode",
  "PC speaker", "Spk alarms", "Reset plan", "Self test", "Light sleep", "Power save", "WiFi"};

const uint8_t BRIGHT_OPTIONS[] = {10, 20, 40, 60, 80, 100};
const uint8_t VOLUME_OPTIONS[] = {0, 5, 10, 20, 25, 30, 40, 50, 60, 80, 100};
const uint8_t RISE_PERCENTS[] = {1, 2, 5, 10, 15, 20, 25, 30, 40, 50, 60, 80, 100};
const uint16_t RISE_TIMES[] = {15, 30, 60, 90, 120, 180, 240, 300};
const char *const DAYEND_LABELS[] = {"Islamic mid.", "00:00", "Fajr -2h", "2/3 night"};
const char *const DAYEND_NAMES[] = {"islamic", "00:00", "fajr-2h", "two-thirds"};
const char *const CLOCKSCREEN_LABELS[] = {"Dim", "Full on", "Off"};
const char *const CLOCKSCREEN_NAMES[] = {"dim", "on", "off"};
struct CityChoice { const char *label; const char *name; const char *country; };
const CityChoice CITY_CHOICES[] = {
  {"Keep current", "", ""},
  {"Shahr-e Kord", "Shahr-e Kord", "IR"}, {"Tehran", "Tehran", "IR"}, {"Isfahan", "Isfahan", "IR"},
  {"Shiraz", "Shiraz", "IR"}, {"Mashhad", "Mashhad", "IR"}, {"Tabriz", "Tabriz", "IR"},
  {"Ahvaz", "Ahvaz", "IR"}, {"Qom", "Qom", "IR"}, {"Karaj", "Karaj", "IR"}, {"Yazd", "Yazd", "IR"},
  {"Kerman", "Kerman", "IR"}, {"Rasht", "Rasht", "IR"}, {"Karbala", "Karbala", "IQ"},
  {"Najaf", "Najaf", "IQ"}, {"Istanbul", "Istanbul", "TR"}, {"Dubai", "Dubai", "AE"},
  {"Berlin", "Berlin", "DE"}, {"Frankfurt", "Frankfurt am Main", "DE"}, {"London", "London", "GB"}};

enum MenuLevel : uint8_t { AT_GROUPS, AT_ITEMS, EDIT_VALUE, EDIT_TIME, EDIT_ORDER };
struct {
  MenuLevel level = AT_GROUPS;
  uint8_t group = 0, item = 0, position = 0;
  int choice = 0;
  tm time{};
  uint8_t order[WAKE_STEPS] = {0};
  uint32_t inputMs = 0, flashUntilMs = 0, repeatMs = 0;
} menu;

// ---- Setting setters: each writes flash only when the value changes ---------
void setScreenTimeout(uint16_t seconds) {
  if (seconds * 1000UL == lcdIdleTimeoutMs) return;
  lcdIdleTimeoutMs = seconds * 1000UL;
  if (preferencesReady) preferences.putUShort("lcd_idle_s", seconds);
}

void setBrightness(uint8_t percent) {
  const bool pwm = percent < 100;
  if (percent == savedLcdPowerPercent && pwm == lcdBacklightPwmMode) return;
  savedLcdPowerPercent = lcdBacklightPercent = percent;
  lcdBacklightPwmMode = pwm;
  if (preferencesReady) {
    preferences.putUChar("lcd_power", percent);
    preferences.putBool("lcd_pwm_mode", pwm);
  }
  if (!lcdIdleOff) { setLcdBacklightMode(LcdBacklightMode::ON); dimApplied = false; }
}

void setVolume(uint8_t percent) {
  if (percent == speakerVolumePercent) return;
  speakerVolumePercent = percent;
  speakerApplyVolume();
  Music::setVolume(effectiveAudioVolumePercent());
  if (preferencesReady) preferences.putUChar("volume", percent);
}

void setDayEnd(uint8_t mode) {
  if (mode >= DAY_END_COUNT || mode == dayEndMode) return;
  dayEndMode = mode;
  clearDayEndCache();
  if (preferencesReady) preferences.putUChar("day_end", mode);
}

void setClockScreen(uint8_t mode) {
  if (mode > CLOCK_SCREEN_OFF || mode == clockScreenMode) return;
  clockScreenMode = mode;
  if (preferencesReady) preferences.putUChar("clk_screen", mode);
}

void setClockAutoEnd(bool enabled) {
  if (enabled == clockAutoEnd) return;
  clockAutoEnd = enabled;
  if (preferencesReady) preferences.putBool("clk_auto", enabled);
}

void setAlwaysDim(bool enabled) {
  dimAlways = enabled;
  if (enabled) noSleepMode = false;
  dimApplied = false;
  lcdIdleOff = false;
  lastUserActivityMs = millis();
  if (!enabled) setLcdBacklightMode(LcdBacklightMode::ON);
}

bool setRealClock(tm value) {
  value.tm_sec = 0;
  value.tm_isdst = -1;
  const time_t epoch = mktime(&value);
  if (epoch <= 0) return false;
  tm before{};
  const bool hadClock = getLocalTimeSafe(before);
  const time_t previous = time(nullptr);
  timeval tv{};
  tv.tv_sec = epoch;
  settimeofday(&tv, nullptr);
  debugClockEnabled = false;
  clockReady = clockVerified = true;
  onClockCorrected(previous);
  lastTimerDisplayMs = 0;
  if (!hadClock && !travelMode && !clockOnlyMode) chooseStartScreen();
  else saveProgress();
  Serial.println("[clock] Time set.");
  return true;
}

bool chooseListedCity(const char *name, const char *country) {
  CityRow row{};
  for (const char *p = CITY_DATA; *p;) {
    p = readCity(p, row);
    if (strcmp(row.name, name) != 0 || strcmp(row.country, country) != 0) continue;
    choosePlace(row.name, row.country, row.latitude, row.longitude, row.zone);
    menuPage = 0; // No UART method question: the suggested method is used.
    pendingPlace.hanafiAsr = prayerTimes.place().hanafiAsr;
    applyPlace(pendingPlace);
    return true;
  }
  return false;
}

// Minimum and maximum never cross: the other one follows.
void setRise(bool enabled, int from, int to, int seconds) {
  from = constrain(from, 1, 100);
  to = constrain(to, from, 100);
  seconds = constrain(seconds, 10, 300);
  if (enabled == riseEnabled && from == riseMinPercent && to == riseMaxPercent && seconds == riseSeconds) return;
  riseEnabled = enabled; riseMinPercent = from; riseMaxPercent = to; riseSeconds = seconds;
  if (!preferencesReady) return;
  preferences.putBool("rise_on", enabled);
  preferences.putUChar("rise_min", from);
  preferences.putUChar("rise_max", to);
  preferences.putUShort("rise_sec", seconds);
}

void setSoftStart(bool enabled) {
  if (enabled == softStartEnabled) return;
  softStartEnabled = enabled;
  if (preferencesReady) preferences.putBool("soft_start", enabled);
}

// ---- Values -----------------------------------------------------------------
int optionCount(uint8_t item) {
  switch (item) {
    case IT_TIMEOUT: return LCD_TIMEOUT_OPTION_COUNT;
    case IT_BRIGHT: return sizeof(BRIGHT_OPTIONS);
    case IT_VOLUME: return sizeof(VOLUME_OPTIONS);
    case IT_DAYEND: return DAY_END_COUNT;
    case IT_CO_SCREEN: return 3;
    case IT_CITY: return sizeof(CITY_CHOICES) / sizeof(CITY_CHOICES[0]);
    case IT_RISE_MIN: case IT_RISE_MAX: return sizeof(RISE_PERCENTS);
    case IT_RISE_TIME: return sizeof(RISE_TIMES) / sizeof(RISE_TIMES[0]);
    case IT_RISE: case IT_SOFT:
    case IT_BIG: case IT_DIM: case IT_LED: case IT_CO_AUTO: case IT_GUARD:
    case IT_TRAVEL: case IT_LSLEEP: case IT_PSAVE: case IT_WIFI: case IT_SPK_ALARMS: return 2;
    default: return 0; // An action.
  }
}

template <typename T>
int nearestIndex(const T *list, int count, long value) {
  int best = 0;
  for (int i = 1; i < count; ++i) if (labs(list[i] - value) < labs(list[best] - value)) best = i;
  return best;
}

int currentOption(uint8_t item) {
  switch (item) {
    case IT_TIMEOUT: return nearestIndex(LCD_TIMEOUT_OPTIONS_S, LCD_TIMEOUT_OPTION_COUNT, lcdIdleTimeoutMs / 1000);
    case IT_BRIGHT: return nearestIndex(BRIGHT_OPTIONS, sizeof(BRIGHT_OPTIONS),
                                        lcdBacklightPwmMode ? savedLcdPowerPercent : 100);
    case IT_VOLUME: return nearestIndex(VOLUME_OPTIONS, sizeof(VOLUME_OPTIONS), speakerVolumePercent);
    case IT_DAYEND: return dayEndMode;
    case IT_RISE: return riseEnabled;
    case IT_RISE_MIN: return nearestIndex(RISE_PERCENTS, sizeof(RISE_PERCENTS), riseMinPercent);
    case IT_RISE_MAX: return nearestIndex(RISE_PERCENTS, sizeof(RISE_PERCENTS), riseMaxPercent);
    case IT_RISE_TIME: return nearestIndex(RISE_TIMES, sizeof(RISE_TIMES) / sizeof(RISE_TIMES[0]), riseSeconds);
    case IT_SOFT: return softStartEnabled;
    case IT_CO_SCREEN: return clockScreenMode;
    case IT_BIG: return bigClockEnabled;
    case IT_DIM: return dimAlways;
    case IT_LED: return buttonFeedbackEnabled;
    case IT_CO_AUTO: return clockAutoEnd;
    case IT_GUARD: return audioSafeguardEnabled;
    case IT_TRAVEL: return travelMode;
    case IT_LSLEEP: return lightSleepEnabled;
    case IT_PSAVE: return powerSave;
    case IT_WIFI: return !wifiAutoShutdown;
    case IT_SPK_ALARMS: return speakerAlarms;
    case IT_CITY:
      for (int i = 0; i < optionCount(IT_CITY); ++i) {
        if (strcmp(CITY_CHOICES[i].name, prayerTimes.place().city) == 0) return i;
      }
      return 0;
    default: return 0;
  }
}

String optionLabel(uint8_t item, int i) {
  switch (item) {
    case IT_TIMEOUT: return String(LCD_TIMEOUT_OPTIONS_S[i]) + " sec";
    case IT_BRIGHT: return String(BRIGHT_OPTIONS[i]) + " %";
    case IT_VOLUME: return String(VOLUME_OPTIONS[i]) + " %";
    case IT_DAYEND: return DAYEND_LABELS[i];
    case IT_RISE_MIN: case IT_RISE_MAX: return String(RISE_PERCENTS[i]) + " %";
    case IT_RISE_TIME: return String(RISE_TIMES[i]) + " sec";
    case IT_CO_SCREEN: return CLOCKSCREEN_LABELS[i];
    case IT_CITY: return CITY_CHOICES[i].label;
    case IT_WIFI: return i ? "Stays on" : "Auto off";
    default: return i ? "On" : "Off";
  }
}

void applyOption(uint8_t item, int i) {
  switch (item) {
    case IT_TIMEOUT: setScreenTimeout(LCD_TIMEOUT_OPTIONS_S[i]); break;
    case IT_BRIGHT: setBrightness(BRIGHT_OPTIONS[i]); break;
    case IT_VOLUME: setVolume(VOLUME_OPTIONS[i]); break;
    case IT_DAYEND: setDayEnd(i); break;
    case IT_RISE: setRise(i, riseMinPercent, riseMaxPercent, riseSeconds); break;
    case IT_RISE_MIN:
      setRise(riseEnabled, RISE_PERCENTS[i], std::max<int>(riseMaxPercent, RISE_PERCENTS[i]), riseSeconds);
      break;
    case IT_RISE_MAX:
      setRise(riseEnabled, std::min<int>(riseMinPercent, RISE_PERCENTS[i]), RISE_PERCENTS[i], riseSeconds);
      break;
    case IT_RISE_TIME: setRise(riseEnabled, riseMinPercent, riseMaxPercent, RISE_TIMES[i]); break;
    case IT_SOFT: setSoftStart(i); break;
    case IT_CO_SCREEN: setClockScreen(i); break;
    case IT_CITY:
      if (i > 0 && strcmp(CITY_CHOICES[i].name, prayerTimes.place().city) != 0) {
        chooseListedCity(CITY_CHOICES[i].name, CITY_CHOICES[i].country);
      }
      break;
    case IT_BIG:
      if (bigClockEnabled != (i == 1)) { bigClockEnabled = i; if (preferencesReady) preferences.putBool("bigclock", i); }
      break;
    case IT_DIM: setAlwaysDim(i); break;
    case IT_LED:
      if (buttonFeedbackEnabled != (i == 1)) {
        buttonFeedbackEnabled = i;
        if (preferencesReady) preferences.putBool("button_rgb_v2", i);
      }
      break;
    case IT_CO_AUTO: setClockAutoEnd(i); break;
    case IT_GUARD: if (audioSafeguardEnabled != (i == 1)) setAudioSafeguard(i); break;
    case IT_TRAVEL: if (travelMode != (i == 1)) setTravelMode(i); break;
    case IT_LSLEEP: if (lightSleepEnabled != (i == 1)) setLightSleepEnabled(i); break;
    case IT_PSAVE:
      if (powerSave != (i == 1)) { powerSave = i; if (preferencesReady) preferences.putBool("powersave", i); }
      break;
    case IT_WIFI: if (wifiAutoShutdown != (i == 0)) setWifiAutoShutdown(i == 0); break;
    case IT_SPK_ALARMS: setSpeakerAlarms(i == 1); break;
  }
}

// ---- Drawing ----------------------------------------------------------------
String withPosition(const String &name, int number, int total) {
  const String position = String(number) + "/" + String(total);
  String row = name;
  while (row.length() + position.length() < 16) row += ' ';
  return row + position;
}

String scrolled(const String &text) {
  if (text.length() <= 16) return text;
  const String loop = text + "   ";
  const size_t at = (millis() / 400) % loop.length();
  return (loop + text).substring(at, at + 16);
}

void drawMenu() {
  if (menu.flashUntilMs != 0) return;
  const Group &group = GROUPS[menu.group];
  const uint8_t item = group.first + menu.item;
  String first, second;
  if (menu.level == AT_GROUPS) {
    first = withPosition("Settings", menu.group + 1, GROUP_COUNT);
    second = String("> ") + group.name;
  } else if (menu.level == AT_ITEMS) {
    first = withPosition(ITEM_NAMES[item], menu.item + 1, group.count);
    if (item == IT_CITY) second = scrolled(prayerTimes.place().city);
    else if (item == IT_TIME) {
      tm local{};
      second = "Not set";
      if (getLocalTimeSafe(local)) {
        char text[17];
        snprintf(text, sizeof(text), "%02d-%02d %02d:%02d", local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min);
        second = text;
      }
    } else if (item == IT_ORDER) second = "Y = change";
    else if (item == IT_MUSIC) second = musicTestActive ? "Y = stop" : "Y = play";
    else if (item == IT_SPEAKER) second = speakerMode ? "Y = exit" : "Y = start";
    else if (optionCount(item) == 0) second = "Y = run";
    else second = optionLabel(item, currentOption(item));
  } else if (menu.level == EDIT_VALUE) {
    first = String(ITEM_NAMES[item]) + " EDIT";
    second = "> " + optionLabel(item, menu.choice) + " <";
  } else if (menu.level == EDIT_TIME) {
    static const char *const fields[] = {"year", "month", "day", "hour", "minute"};
    first = withPosition(String("Set ") + fields[menu.position], menu.position + 1, 5);
    const int values[] = {menu.time.tm_year + 1900, menu.time.tm_mon + 1, menu.time.tm_mday,
                          menu.time.tm_hour, menu.time.tm_min};
    second = "> " + String(values[menu.position]) + " <";
  } else {
    first = String("Wake step ") + String(menu.position + 1) + " of 5";
    second = String("> ") + WAKE_LABELS[menu.order[menu.position]] + " <";
  }
  writeLcd(first, second);
}

void flashSaved(const String &value) {
  writeLcd("Saved", value);
  menu.flashUntilMs = millis() + 1000;
  if (menu.flashUntilMs == 0) menu.flashUntilMs = 1;
}

void openSettingsMenu() {
  dismissOverlays();
  clearPanelViews();
  persistentClock = false;
  pads.active = false;
  settingsOpen = true;
  menu.level = AT_GROUPS;
  menu.group = menu.item = 0;
  menu.flashUntilMs = 0;
  menu.inputMs = millis();
  drawnValid = false;
  drawMenu();
  Serial.println("[menu] Settings opened.");
}

void closeSettingsMenu() {
  if (!settingsOpen) return;
  settingsOpen = false;
  if (musicTestActive) speakerStop();
  drawnValid = false;
  lastUserActivityMs = millis();
  renderLcd();
}

void runSelfTest() {
  closeSettingsMenu();
  releasePcAudio(); // The test drives the pin and the relay itself.
  const String first = lcdLines[0], second = lcdLines[1], message = currentMessage;
  runStartupSystemTest();
  currentMessage = message;
  setLcdRows(first, second);
  lockInput();
}

uint32_t planResetArmedMs = 0;
bool resetDayPlan();

void menuSelect() {
  const Group &group = GROUPS[menu.group];
  const uint8_t item = group.first + menu.item;
  if (menu.level == AT_GROUPS) { menu.level = AT_ITEMS; menu.item = 0; return; }
  if (menu.level == EDIT_VALUE) {
    menu.level = AT_ITEMS;
    const String label = optionLabel(item, menu.choice);
    applyOption(item, menu.choice);
    if (settingsOpen) flashSaved(label);
    else showLcdNotice("Saved", label);
    return;
  }
  if (menu.level == EDIT_TIME) {
    if (++menu.position < 5) return;
    menu.level = AT_ITEMS;
    const int last = noonOf((menu.time.tm_year + 1900) * 10000 + (menu.time.tm_mon + 2) * 100).tm_mday;
    if (menu.time.tm_mon < 11 && menu.time.tm_mday > last) menu.time.tm_mday = last;
    if (setRealClock(menu.time)) flashSaved("Date & time");
    return;
  }
  if (menu.level == EDIT_ORDER) {
    if (++menu.position < WAKE_STEPS) return;
    menu.level = AT_ITEMS;
    saveWakeOrder(menu.order);
    flashSaved("Wake order");
    return;
  }
  if (optionCount(item) > 0) {
    menu.choice = currentOption(item);
    menu.level = EDIT_VALUE;
    return;
  }
  switch (item) {
    case IT_TIME:
      if (!getLocalTimeSafe(menu.time)) {
        menu.time = tm{};
        menu.time.tm_year = 127; menu.time.tm_mday = 1; menu.time.tm_hour = 12;
      }
      menu.position = 0;
      menu.level = EDIT_TIME;
      break;
    case IT_SYNC: {
      const bool started = requestClockSync();
      writeLcd(started ? "Syncing clock" : "Cannot sync", started ? "in background" : "No WiFi setup");
      menu.flashUntilMs = millis() + 1500;
      break;
    }
    case IT_CO_START: closeSettingsMenu(); setClockOnly(true); break;
    case IT_ORDER:
      memcpy(menu.order, wakeOrder, WAKE_STEPS);
      menu.position = 0;
      menu.level = EDIT_ORDER;
      break;
    case IT_ORDER_RESET: resetWakeOrder(); flashSaved("Default order"); break;
    case IT_MUSIC:
      if (musicTestActive) speakerStop();
      else if (!startMusicTest()) { writeLcd("Cannot play", "music.mp3"); menu.flashUntilMs = millis() + 1500; }
      break;
    case IT_SPEAKER:
      closeSettingsMenu();
      if (speakerMode) exitSpeakerMode();
      else enterSpeakerMode();
      break;
    case IT_PLAN_RESET: // Two presses of Y, so it cannot happen by accident.
      if (planResetArmedMs != 0 && millis() - planResetArmedMs < 6000) {
        planResetArmedMs = 0;
        if (resetDayPlan()) flashSaved("Default plan");
        else { writeLcd("Cannot write", "the plan file"); menu.flashUntilMs = millis() + 1500; }
      } else {
        planResetArmedMs = millis() | 1;
        writeLcd("Reset the plan?", "Y again = yes");
        menu.flashUntilMs = millis() + 5000;
      }
      break;
    case IT_SELFTEST: runSelfTest(); break;
  }
}

// Swaps, so the order always contains every step exactly once.
void stepOrderChoice() {
  const uint8_t wanted = (menu.order[menu.position] + 1) % WAKE_STEPS;
  for (uint8_t i = 0; i < WAKE_STEPS; ++i) {
    if (menu.order[i] != wanted) continue;
    menu.order[i] = menu.order[menu.position];
    menu.order[menu.position] = wanted;
    return;
  }
}

void menuNext() {
  planResetArmedMs = 0;
  const Group &group = GROUPS[menu.group];
  if (menu.level == AT_GROUPS) menu.group = (menu.group + 1) % GROUP_COUNT;
  else if (menu.level == AT_ITEMS) {
    if (musicTestActive) speakerStop();
    menu.item = (menu.item + 1) % group.count;
  } else if (menu.level == EDIT_VALUE) menu.choice = (menu.choice + 1) % optionCount(group.first + menu.item);
  else if (menu.level == EDIT_ORDER) stepOrderChoice();
  else {
    tm &t = menu.time;
    if (menu.position == 0) t.tm_year = 126 + (t.tm_year - 126 + 1) % 25;
    else if (menu.position == 1) t.tm_mon = (t.tm_mon + 1) % 12;
    else if (menu.position == 2) t.tm_mday = t.tm_mday % 31 + 1;
    else if (menu.position == 3) t.tm_hour = (t.tm_hour + 1) % 24;
    else t.tm_min = (t.tm_min + 1) % 60;
  }
}

void menuBack() {
  planResetArmedMs = 0;
  if (menu.level == AT_GROUPS) { closeSettingsMenu(); return; }
  if (menu.level == AT_ITEMS) { if (musicTestActive) speakerStop(); menu.level = AT_GROUPS; }
  else if (menu.level == EDIT_VALUE) menu.level = AT_ITEMS;
  else if (menu.position > 0) --menu.position;
  else menu.level = AT_ITEMS;
}

void menuInput(ButtonEdge zEdge, ButtonEdge yEdge, ButtonEdge ctrlEdge, uint32_t now) {
  if (buttonC.stablePressed || buttonD.stablePressed || buttonE.stablePressed) menu.inputMs = now;
  // Holding Ctrl repeats in the date and time editor.
  if (menu.level == EDIT_TIME && buttonE.stablePressed && now - buttonE.pressedSinceMs > 700 &&
      now - menu.repeatMs > 150) {
    menu.repeatMs = now;
    menuNext();
    drawMenu();
  }
  const bool next = ctrlEdge == ButtonEdge::RELEASED &&
                    !(menu.level == EDIT_TIME && now - buttonE.pressedSinceMs > 700);
  const bool select = yEdge == ButtonEdge::RELEASED;
  const bool back = zEdge == ButtonEdge::RELEASED;
  if (!next && !select && !back) return;
  menu.inputMs = now;
  menu.flashUntilMs = 0;
  if (next) menuNext();
  else if (select) menuSelect();
  else menuBack();
  if (settingsOpen) drawMenu();
}

void serviceSettingsMenu() {
  if (!settingsOpen) return;
  if (isAlarmState() || millis() - menu.inputMs >= SETTINGS_TIMEOUT_MS) { closeSettingsMenu(); return; }
  if (menu.flashUntilMs != 0) {
    if (static_cast<int32_t>(millis() - menu.flashUntilMs) < 0) return;
    menu.flashUntilMs = 0;
    drawMenu();
  }
  static uint32_t lastScroll = 0;
  if (millis() - lastScroll >= 400) { lastScroll = millis(); drawMenu(); }
}

// ---- UART -------------------------------------------------------------------
int nameIndex(const String &value, const char *const *names, int count) {
  for (int i = 0; i < count; ++i) if (value == names[i]) return i;
  return -1;
}

const char *resetReasonName();

bool handleSettingCommand(const String &lower) {
  if (lower == "music play") {
    if (isAlarmState() || !startMusicTest()) Serial.println("[music] Cannot play (alarm active, or /music.mp3 missing).");
    else Serial.println("[music] Playing. 'music stop' ends it.");
  } else if (lower == "music stop") {
    if (!isAlarmState()) speakerStop();
    Serial.println("[music] Stopped.");
  } else if (lower == "music") {
    File f = LittleFS.open(MUSIC_PATH, "r");
    Serial.printf("[music] %s: %u bytes | %s | filesystem %u of %u bytes used\n", MUSIC_PATH,
                  f ? static_cast<unsigned>(f.size()) : 0U, Music::active() ? "playing" : "idle",
                  static_cast<unsigned>(LittleFS.usedBytes()), static_cast<unsigned>(LittleFS.totalBytes()));
    Serial.printf("[boot] Last restart: %s\n", resetReasonName());
  } else if (lower == "wake order" || lower.startsWith("wake order ")) {
    if (lower == "wake order reset") resetWakeOrder();
    else if (lower.length() > 11) {
      char a[8], b[8], c[8], d[8], e[8];
      uint8_t order[WAKE_STEPS] = {255, 255, 255, 255, 255};
      if (sscanf(lower.c_str() + 11, "%7s %7s %7s %7s %7s", a, b, c, d, e) == 5) {
        const char *words[] = {a, b, c, d, e};
        for (uint8_t i = 0; i < WAKE_STEPS; ++i) order[i] = nameIndex(words[i], WAKE_NAMES, WAKE_STEPS);
      }
      if (validWakeOrder(order)) saveWakeOrder(order);
      else Serial.println("Usage: wake order silent light flash dididi music (each once) | wake order reset");
    }
    Serial.print("Wake order:");
    for (uint8_t i = 0; i < WAKE_STEPS; ++i) Serial.printf(" %s", WAKE_NAMES[wakeOrder[i]]);
    Serial.println();
  } else if (lower == "rise" || lower.startsWith("rise ")) {
    int from = 0, to = 0, seconds = 0;
    if (lower == "rise on" || lower == "rise off") {
      setRise(lower.endsWith("on"), riseMinPercent, riseMaxPercent, riseSeconds);
    } else if (lower.length() > 5) {
      if (sscanf(lower.c_str() + 5, "%d %d %d", &from, &to, &seconds) == 3 && from >= 1 && to >= from &&
          to <= 100 && seconds >= 10 && seconds <= 300) setRise(riseEnabled, from, to, seconds);
      else Serial.println("Usage: rise on|off | rise <min%> <max%> <seconds 10..300>");
    }
    Serial.printf("Alarm rise: %s, %u%% to %u%% over %u s\n", riseEnabled ? "ON" : "off",
                  riseMinPercent, riseMaxPercent, riseSeconds);
  } else if (lower == "softstart" || lower == "softstart on" || lower == "softstart off") {
    if (lower != "softstart") setSoftStart(lower.endsWith("on"));
    Serial.printf("Soft start/stop: %s\n", softStartEnabled ? "ON" : "off");
  } else if (lower == "speaker alarms" || lower == "speaker alarms on" || lower == "speaker alarms off") {
    if (lower != "speaker alarms") setSpeakerAlarms(lower.endsWith("on"));
    Serial.printf("Speaker alarms: %s  (PC speaker mode: Settings > System)\n", speakerAlarms ? "ON" : "off");
  } else if (lower == "dayend" || lower.startsWith("dayend ")) {
    const int mode = nameIndex(lower.substring(7), DAYEND_NAMES, DAY_END_COUNT);
    if (lower.length() > 7 && mode >= 0) setDayEnd(mode);
    Serial.printf("Day ends: %s  (dayend islamic | 00:00 | fajr-2h | two-thirds)\n", DAYEND_NAMES[dayEndMode]);
  } else if (lower == "clockmode" || lower.startsWith("clockmode ")) {
    const int mode = nameIndex(lower.substring(10), CLOCKSCREEN_NAMES, 3);
    if (lower.length() > 10 && mode >= 0) setClockScreen(mode);
    Serial.printf("Clock-only screen: %s  (clockmode dim | on | off)\n", CLOCKSCREEN_NAMES[clockScreenMode]);
  } else if (lower == "clockauto" || lower == "clockauto on" || lower == "clockauto off") {
    if (lower != "clockauto") setClockAutoEnd(lower.endsWith("on"));
    Serial.printf("Clock-only auto end (30 min before Fajr): %s\n", clockAutoEnd ? "ON" : "off");
  } else if (lower == "clockonly on" || lower == "clockonly off") {
    setClockOnly(lower.endsWith("on"));
  } else if (lower == "dim on" || lower == "dim off") {
    setAlwaysDim(lower.endsWith("on"));
    Serial.printf("Always dim: %s\n", dimAlways ? "ON" : "off");
  } else if (lower == "timeout" || lower.startsWith("timeout ")) {
    const long value = lower.substring(8).toInt();
    for (uint16_t option : LCD_TIMEOUT_OPTIONS_S) if (lower.length() > 8 && value == option) setScreenTimeout(option);
    Serial.printf("Screen timeout: %lu s  (timeout 5|15|30|45|60|120)\n", static_cast<unsigned long>(lcdIdleTimeoutMs / 1000));
  } else if (lower == "brightness" || lower.startsWith("brightness ")) {
    const long value = lower.substring(11).toInt();
    if (lower.length() > 11 && value >= 5 && value <= 100) setBrightness(value);
    Serial.printf("Brightness: %u%%  (brightness 5..100)\n", lcdBacklightPwmMode ? savedLcdPowerPercent : 100);
  } else if (lower.startsWith("time set ")) {
    tm t{};
    int y, mo, d, h, mi;
    if (sscanf(lower.c_str() + 9, "%d-%d-%d %d:%d", &y, &mo, &d, &h, &mi) != 5 || y < 2026 || y > 2050 ||
        mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59) {
      Serial.println("Usage: time set YYYY-MM-DD HH:MM");
    } else {
      t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi;
      setRealClock(t);
    }
  } else if (lower == "sync now") {
    Serial.println(requestClockSync() ? "[clock] Sync started." : "[clock] No Wi-Fi credentials.");
  } else if (lower == "selftest") {
    if (isAlarmState()) Serial.println("Not during an alarm.");
    else runSelfTest();
  } else {
    return false;
  }
  return true;
}

void printSettingHelp() {
  Serial.println("\n--- Settings (also: hold Ctrl+Z 5 s) ---");
  Serial.println("timeout [s] | brightness [5..100] | dim on|off");
  Serial.println("time set YYYY-MM-DD HH:MM    Set the real clock");
  Serial.println("sync now | selftest");
  Serial.println("dayend [islamic|00:00|fajr-2h|two-thirds]");
  Serial.println("clockonly on|off | clockmode [dim|on|off] | clockauto [on|off]");
  Serial.println("wake order [5 steps | reset]");
  Serial.println("music | music play | music stop | music info");
  Serial.println("plan | plan get | plan reset    Daily plan; send files with tools/device.py");
  Serial.println("speaker alarms [on|off]      Alarms and routine in PC speaker mode");
  Serial.println("rise [on|off] | rise <min%> <max%> <seconds> | softstart [on|off]");
}
