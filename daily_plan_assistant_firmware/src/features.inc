// -----------------------------------------------------------------------------
// Day log, travel mode, day view, place/method setup. Included by main.cpp (not
// compiled on its own) so it can use the planner's state directly.
// -----------------------------------------------------------------------------

// ---- Small helpers ----------------------------------------------------------
int weekdayOf(int32_t key) {
  tm t{};
  t.tm_year = key / 10000 - 1900; t.tm_mon = key / 100 % 100 - 1; t.tm_mday = key % 100;
  t.tm_hour = 12; t.tm_isdst = -1;
  mktime(&t);
  return t.tm_wday;
}

String dateLabel(int32_t key) {
  static const char *months[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
  const int month = key / 100 % 100;
  if (month < 1 || month > 12) return "?";
  return String(key % 100) + " " + months[month - 1];
}

String longDate(int32_t key) {
  static const char *days[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
  return String(days[weekdayOf(key)]) + " " + dateLabel(key) + " " + String(key / 10000);
}

bool parseDateArgument(const String &text, int32_t &key) {
  int y = 0, m = 0, d = 0;
  if (sscanf(text.c_str(), "%d-%d-%d", &y, &m, &d) != 3 || y < 2020 || y > 2099 ||
      m < 1 || m > 12 || d < 1 || d > 31) return false;
  tm t{};
  t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d; t.tm_hour = 12; t.tm_isdst = -1;
  mktime(&t);
  if (t.tm_mday != d) return false; // e.g. 31 April
  key = y * 10000 + m * 100 + d;
  return true;
}

// ---- Day log: the last dates on which the device was on ---------------------
uint32_t dayLog[Config::DAY_LOG_SIZE] = {0};

void loadDayLog() {
  if (!preferencesReady || !preferences.isKey("daylog") || preferences.getBytesLength("daylog") != sizeof(dayLog) ||
      preferences.getBytes("daylog", dayLog, sizeof(dayLog)) != sizeof(dayLog)) {
    memset(dayLog, 0, sizeof(dayLog));
  }
}

// Writes flash only when the date changes, and only for a confirmed clock.
void recordToday() {
  tm local{};
  if (!clockVerified || debugSessionActive || debugClockEnabled || !getLocalTimeSafe(local)) return;
  const uint32_t today = static_cast<uint32_t>(makeDateKey(local));
  if (dayLog[0] == today) return;
  uint32_t updated[Config::DAY_LOG_SIZE] = {today};
  size_t n = 1;
  for (size_t i = 0; i < Config::DAY_LOG_SIZE && n < Config::DAY_LOG_SIZE; ++i) {
    if (dayLog[i] != 0 && dayLog[i] != today) updated[n++] = dayLog[i];
  }
  memcpy(dayLog, updated, sizeof(dayLog));
  if (preferencesReady) preferences.putBytes("daylog", dayLog, sizeof(dayLog));
}

uint32_t previousDay(uint32_t today) {
  for (uint32_t day : dayLog) if (day != 0 && day != today) return day;
  return 0;
}

void printDayLog() {
  Serial.println("Days the device was used (newest first):");
  for (uint32_t day : dayLog) {
    if (day != 0) Serial.printf("  %s\n", longDate(day).c_str());
  }
  if (dayLog[0] == 0) Serial.println("  nothing recorded yet (needs a confirmed clock)");
}

// ---- Travel mode ------------------------------------------------------------
void captureInterruptedStep() {
  if (saved.state != static_cast<uint16_t>(State::RESUME_PROMPT) &&
      saved.state != static_cast<uint16_t>(State::RESUME_STEP) &&
      // "Start" with progress only happens after a boot without any clock.
      !(saved.state == static_cast<uint16_t>(State::START_PROMPT) && hasAnyProgress())) {
    saved.interruptedState = saved.state;
    saved.interruptedNextD = saved.nextD;
  }
}

// While travelling nothing rings, no step advances and nothing is overwritten.
void setTravelMode(bool enabled) {
  setClockOnly(false);
  const bool was = travelMode;
  travelMode = enabled;
  if (preferencesReady) preferences.putBool("travel", enabled);
  if (enabled) {
    timerMode = TimerMode::NONE;
    wakeAlarmActive = false;
    debugToneActive = debugDididiActive = false;
    stopAllAlarmOutputs();
    dismissOverlays();
    lastUserActivityMs = millis();
    Serial.println("[travel] ON: no alarms until you turn it off (Y on the device, or 'travel off').");
  } else if (was) {
    Serial.println("[travel] OFF.");
    captureInterruptedStep();
    chooseStartScreen();
    wakeScreen();
  }
}

void serviceTravelScreen() {
  if (!travelMode) return;
  tm local{};
  String first = "Travel mode";
  String second = "Y=exit";
  if (getLocalTimeSafe(local)) {
    first = "Travel    " + formatClock(currentMinuteOfDay(local));
    second = dateLabel(makeDateKey(local));
    while (second.length() < 10) second += " ";
    second += "Y=exit";
  }
  if (first != lcdLines[0] || second != lcdLines[1]) {
    currentMessage = first + " / " + second;
    setLcdRows(first, second);
  }
}

// ---- Expected durations (used only by the day view) -------------------------
struct Duration { uint8_t low; uint8_t high; };
enum DurationId : uint8_t { D_SHOWER, D_DRESS, D_PRAYER, D_WALK, D_HOME, D_TIDY, D_PLAN,
                            D_COOK, D_EAT, D_PREPARE, D_SLEEP, D_COUNT };
const char *const DURATION_NAMES[D_COUNT] = {"shower", "dress", "prayer", "walk", "home", "tidy",
                                             "plan", "cook", "eat", "prepare", "bedtime"};
Duration durations[D_COUNT] = {{10,20},{10,15},{5,10},{10,20},{20,30},{0,25},{10,20},
                               {20,30},{20,30},{10,20},{15,25}};

void loadDurations() {
  Duration stored[D_COUNT];
  if (preferencesReady && preferences.isKey("times") && preferences.getBytesLength("times") == sizeof(stored) &&
      preferences.getBytes("times", stored, sizeof(stored)) == sizeof(stored)) {
    memcpy(durations, stored, sizeof(durations));
  }
}

void printDurations() {
  Serial.println("Your expected times in minutes (only used by 'day'):");
  for (uint8_t i = 0; i < D_COUNT; ++i) {
    Serial.printf("  %-8s %u-%u\n", DURATION_NAMES[i], durations[i].low, durations[i].high);
  }
  Serial.println("Change with: times <name> <min> <max>   e.g. times shower 15 25");
}

bool setDuration(const String &text) {
  char name[12];
  int low = 0, high = 0;
  if (sscanf(text.c_str(), "%11s %d %d", name, &low, &high) != 3 || low < 0 || high < low || high > 240) return false;
  for (uint8_t i = 0; i < D_COUNT; ++i) {
    if (strcmp(name, DURATION_NAMES[i]) == 0) {
      durations[i] = {static_cast<uint8_t>(low), static_cast<uint8_t>(high)};
      if (preferencesReady) preferences.putBytes("times", durations, sizeof(durations));
      return true;
    }
  }
  return false;
}

// ---- Day view ---------------------------------------------------------------
// The clock is tracked as a range because most steps have no fixed length.
struct Span {
  int low;
  int high;
  void add(int a, int b) { low += a; high += b; }
  void add(DurationId id) { add(durations[id].low, durations[id].high); }
  void atLeast(int minute) { if (low < minute) low = minute; if (high < minute) high = minute; }
  int mid() const { return (low + high) / 2; }
};

String hm(int minute) { return formatClock(static_cast<uint16_t>(((minute % 1440) + 1440) % 1440)); }

void dayLine(const Span &at, const String &text, bool done = false) {
  String when = at.low == at.high ? hm(at.low) : hm(at.low) + "-" + hm(at.high);
  while (when.length() < 12) when += " ";
  Serial.printf("  %s %s%s\n", when.c_str(), text.c_str(), done ? "  [done]" : "");
}

void printDayPlan(int32_t dateKey) {
  PrayerDay prayer{};
  tm local{};
  const bool clockOk = getLocalTimeSafe(local);
  const bool today = clockOk && workingDateKey(local) == dateKey;
  const bool havePrayer = today ? prayerTimes.find(dateKey, prayer) : prayerTimes.compute(dateKey, prayer);
  const int wday = weekdayOf(dateKey);
  tm weekday{};
  weekday.tm_wday = wday;
  const bool gym = isGymDay(weekday);
  auto done = [&](uint32_t flag) { return today && flagSet(static_cast<ProgressFlag>(flag)); };
  auto prayed = [&](uint8_t i) { return today && (saved.prayerDone & (1U << i)); };

  Serial.printf("\n=== %s | %s | %s day ===\n", longDate(dateKey).c_str(), prayerTimes.place().city,
                activityOn(wday).name);
  if (!havePrayer) {
    Serial.println("No prayer times for this date.");
    return;
  }
  Serial.printf("Fajr %s  Sunrise %s  Dhuhr %s  Maghrib %s\n", hm(prayer.fajrMinute).c_str(),
                hm(prayer.sunriseMinute).c_str(), hm(prayer.dhuhrMinute).c_str(), hm(prayer.maghribMinute).c_str());
  if (today) {
    Serial.printf("Now %s, current step: %s%s\n", hm(currentMinuteOfDay(local)).c_str(),
                  stateName(state).c_str(), travelMode ? " (TRAVEL MODE: no alarms)" : "");
  }
  Serial.println("Ranges are estimates (see 'times'). RING = an alarm sounds.\n");

  const int wake = std::min(PlanData::minuteOf(dayPlan, PlanData::T_WAKE, prayer), 720);
  const int early = std::min(wake, PlanData::minuteOf(dayPlan, PlanData::T_START_FROM, prayer));
  const int cutoff = PlanData::minuteOf(dayPlan, PlanData::T_WORK_END, prayer);
  const int relaxCutoff = PlanData::minuteOf(dayPlan, PlanData::T_RELAX_END, prayer);
  const int gate = PlanData::minuteOf(dayPlan, PlanData::T_GATE, prayer);
  const int relax = planMinutes(PlanData::M_RELAX), work = planMinutes(PlanData::M_WORK);
  const int meal = planMinutes(PlanData::M_MEAL);
  const PlanData::Activity &activity = activityOn(wday);
  auto listLines = [&](uint8_t list) {
    for (uint8_t i = 0; i < dayPlan.listCount[list]; ++i) {
      if (dayPlan.lists[list][i].days & (1U << wday))
        Serial.printf("  then         %s\n", dayPlan.lists[list][i].screen.name);
    }
  };
  dayLine({early, early}, "Start window: press Y to begin your day");
  dayLine({wake, wake}, "Wake-up time. RING only if you have not started:");
  Serial.print("              ");
  for (uint8_t i = 0; i < 5; ++i) Serial.printf(" %s %s,", WAKE_NAMES[wakeOrder[i]], hm(wake + 5 * i).c_str());
  Serial.printf(" stops %s\n", hm(wake + 25).c_str());

  // Assume you start when the wake-up time arrives.
  Span t{wake, wake};
  Serial.println("\n MORNING");
  if (blockOn(PlanData::B_SHOWER)) { dayLine(t, "Shower (when done)", done(PF_WAKE_COMPLETE)); t.add(D_SHOWER); }
  dayLine(t, "Dress, bathroom, wudu (when done)", done(PF_WAKE_COMPLETE)); t.add(D_DRESS);
  t.atLeast(prayer.fajrMinute);
  dayLine(t, "Fajr prayer", prayed(0)); t.add(D_PRAYER);
  listLines(PlanData::L_MORNING);

  const int relaxEnd = std::min<int>(relaxCutoff, t.mid() + relax);
  const bool goHome = !blockOn(PlanData::B_RELAX) || relaxEnd <= cutoff - planMinutes(PlanData::M_HOME_TRIP);
  if (blockOn(PlanData::B_RELAX)) {
    if (gym && !goHome) dayLine(t, "Change into sport clothes (you will not come home first)");
    dayLine(t, "Shoes on, go to the grass (when you are there, press Y)", done(PF_RELAX_COMPLETE));
    t.add(D_WALK);
    if (t.low < relaxCutoff) {
      dayLine(t, "Relax outside, up to " + String(relax) + " min", done(PF_RELAX_COMPLETE));
      t = {std::min<int>(t.low + relax, relaxCutoff), std::min<int>(t.high + relax, relaxCutoff)};
      dayLine(t, "RING: relaxation finished", done(PF_RELAX_COMPLETE));
    }
  }

  bool dhuhrShown = false;
  auto dhuhrAndLunch = [&]() {
    if (dhuhrShown || t.mid() < prayer.dhuhrMinute) return;
    dhuhrShown = true;
    dayLine(t, "Dhuhr + Asr prayer", prayed(1)); t.add(D_PRAYER);
    if (blockOn(PlanData::B_LUNCH) && t.mid() + meal <= cutoff) {
      dayLine(t, "Lunch? cook if needed (timer counts up)"); t.add(D_COOK);
      dayLine(t, "Eat lunch (timer counts up)"); t.add(D_EAT);
    }
  };

  if (goHome) {
    Serial.println("\n HOME: PLAN AND WORK");
    if (blockOn(PlanData::B_RELAX)) {
      dayLine(t, "Go home, change clothes (when done)", done(PF_RETURNED_HOME_AM)); t.add(D_HOME);
    }
    dhuhrAndLunch();
    if (blockOn(PlanData::B_ORGANIZE)) {
      dayLine(t, "Room messy? Y = tidy in sessions", done(PF_ORGANIZE_COMPLETE)); t.add(D_TIDY);
    }
    if (blockOn(PlanData::B_MASTERPLAN)) {
      dayLine(t, "Plan on paper: goal, stages, tasks", done(PF_MASTER_COMPLETE)); t.add(D_PLAN);
    }
    listLines(PlanData::L_BEFORE_WORK);
    dhuhrAndLunch();

    int session = 0;
    while (blockOn(PlanData::B_WORK) && t.mid() + work <= cutoff && session < 30) {
      ++session;
      const int rest = session % planMinutes(PlanData::M_LONG_EVERY) == 0
                         ? planMinutes(PlanData::M_LONG_BREAK) : planMinutes(PlanData::M_SHORT_BREAK);
      Span end = t; end.add(work, work);
      dayLine(t, "Work session " + String(session) + ", RING at " + hm(end.mid()), done(PF_WORK_OVER));
      t = end;
      if (t.mid() + rest + work > cutoff) break;
      t.add(rest, rest); // The break also ends on its own.
      dhuhrAndLunch();
    }
    dayLine({cutoff, cutoff}, "Work cutoff: no session that would run past this");
  }

  Serial.println("\n AFTERNOON");
  if (goHome) {
    dhuhrAndLunch();
    dayLine(t, "Bathroom, get dressed for going out"); t.add(D_PREPARE);
  }
  dayLine(t, "Go to the park (press Y when there)");
  t.atLeast(gate);
  if (blockOn(PlanData::B_CALL)) {
    dayLine({gate, gate}, "Gate opens: call " + String(dayPlan.who) + "? (up to " + String(dayPlan.callLimit) + " calls)");
    dayLine(t, "  each call " + String(planMinutes(PlanData::M_CALL)) + " min, then a break; RING if you must end it");
  }
  dayLine(t, String(activity.name) + ": " + String(planMinutes(PlanData::M_SESSION)) + " min sessions, RING at each end",
          done(PF_GYMLIB_COMPLETE));
  dayLine(t, "  break, then 'continue?' Y repeats, Z finishes", done(PF_GYMLIB_COMPLETE));
  Serial.println("  then         Go home and change clothes (when done)");

  Serial.printf("\n EVENING (when you finish; a restart after %s jumps here)\n",
                hm(PlanData::minuteOf(dayPlan, PlanData::T_EVENING, prayer)).c_str());
  listLines(PlanData::L_EVENING);
  Serial.println("  then         Can you pray? (Y / Z)");
  Serial.printf("  after %s  Maghrib + Isha, shown at the next step%s\n", hm(prayer.maghribMinute).c_str(),
                prayed(2) ? "  [done]" : "");
  if (blockOn(PlanData::B_DINNER)) Serial.println("  then         Hungry? cook / eat dinner (timers count up)");
  listLines(PlanData::L_BEDTIME);
  t = {0, 0}; t.add(D_SLEEP);
  Serial.printf("  takes        about %d-%d min for the sleep routine%s\n", t.low, t.high,
                done(PF_SLEEP_COMPLETE) ? "  [done]" : "");
}

// ---- City search ------------------------------------------------------------
struct CityRow {
  char name[36];
  char country[3];
  char state[36];
  double latitude;
  double longitude;
  int zone;
};

// Reads one "name|cc|state|lat|lon|tz" line; returns the next line.
const char *readCity(const char *p, CityRow &row) {
  auto field = [&](char *out, size_t capacity) {
    size_t n = 0;
    while (*p && *p != '|' && *p != '\n') { if (n + 1 < capacity) out[n++] = *p; ++p; }
    out[n] = 0;
    if (*p == '|') ++p;
  };
  char number[16];
  field(row.name, sizeof(row.name));
  field(row.country, sizeof(row.country));
  field(row.state, sizeof(row.state));
  field(number, sizeof(number)); row.latitude = atof(number);
  field(number, sizeof(number)); row.longitude = atof(number);
  field(number, sizeof(number)); row.zone = atoi(number);
  if (*p == '\n') ++p;
  return p;
}

// Lower-case letters and digits only, so "Shahr-e Kord" matches "shahrekord".
void squeeze(const char *in, char *out, size_t capacity) {
  size_t n = 0;
  for (; *in && n + 1 < capacity; ++in) {
    if (isalnum(static_cast<unsigned char>(*in))) out[n++] = tolower(static_cast<unsigned char>(*in));
  }
  out[n] = 0;
}

constexpr uint8_t CITY_RESULTS = 15;
const char *cityResults[CITY_RESULTS];
uint8_t cityResultCount = 0;

void searchCities(const String &query) {
  String name = query, country = "";
  const int comma = query.lastIndexOf(',', query.length());
  if (comma >= 0) {
    name = query.substring(0, comma);
    country = query.substring(comma + 1);
    country.trim();
  }
  char wanted[36], candidate[36];
  squeeze(name.c_str(), wanted, sizeof(wanted));
  cityResultCount = 0;
  if (strlen(wanted) < 2) { Serial.println("Type at least 2 letters (English spelling)."); return; }

  const char *found[3][CITY_RESULTS]; // exact, starts with, contains
  uint8_t count[3] = {0, 0, 0};
  CityRow row{};
  for (const char *p = CITY_DATA; *p;) {
    const char *line = p;
    p = readCity(p, row);
    if (country.length() == 2 && (tolower(row.country[0]) != tolower(country[0]) ||
                                  tolower(row.country[1]) != tolower(country[1]))) continue;
    squeeze(row.name, candidate, sizeof(candidate));
    const char *hit = strstr(candidate, wanted);
    if (!hit) continue;
    const int rank = strcmp(candidate, wanted) == 0 ? 0 : (hit == candidate ? 1 : 2);
    if (count[rank] < CITY_RESULTS) found[rank][count[rank]++] = line;
  }
  for (uint8_t rank = 0; rank < 3; ++rank) {
    for (uint8_t i = 0; i < count[rank] && cityResultCount < CITY_RESULTS; ++i) {
      cityResults[cityResultCount++] = found[rank][i];
    }
  }
  for (uint8_t i = 0; i < cityResultCount; ++i) {
    readCity(cityResults[i], row);
    Serial.printf("  %2u) %s, %s  %s  (%.2f, %.2f)\n", i + 1, row.name, row.country, row.state,
                  row.latitude, row.longitude);
  }
  if (cityResultCount == 0) Serial.println("No match. Try another spelling, or add the country: name, DE");
  else if (cityResultCount == CITY_RESULTS) Serial.println("(first 15 shown; add ', CC' to narrow down)");
}

uint8_t suggestedMethod(const char *country) {
  const auto is = [&](const char *list) {
    for (const char *p = list; *p; p += 2) if (p[0] == country[0] && p[1] == country[1]) return true;
    return false;
  };
  if (is("IR")) return 0;          // tehran
  if (is("IQLBBH")) return 1;      // jafari
  if (is("USCA")) return 3;        // isna
  if (is("EGSDLY")) return 4;      // egypt
  if (is("PKINBDAF")) return 5;    // karachi
  if (is("SAYEAEQAKWOM")) return 6; // makkah
  return 2;                        // mwl
}

// ---- Applying a new place or method -----------------------------------------
void applyPlace(const Place &place) {
  prayerTimes.setPlace(place, preferences);
  clearDayEndCache();
  lastTimerDisplayMs = 0;
  tm local{};
  PrayerDay day{};
  const bool haveTime = getLocalTimeSafe(local);
  if (haveTime && prayerTimes.find(makeDateKey(local), day)) {
    bootedBeforeFajr = currentMinuteOfDay(local) < wakeMinute(makeDateKey(local));
    if (!travelMode && !hasAnyProgress() &&
        (state == State::SLEEP_SCREEN || state == State::START_PROMPT)) chooseStartScreen();
    else if (!travelMode && state == State::WAIT_GATE) startGateWait();
  }
  Serial.printf("\nSaved: %s, %s (%.4f, %.4f), method %s, time zone %s\n", place.city, place.country,
                place.latitude, place.longitude, PrayerCalc::METHODS[place.method].name, place.timezone);
  if (haveTime) {
    Serial.printf("Local time now: %s %s\n", longDate(makeDateKey(local)).c_str(),
                  hm(currentMinuteOfDay(local)).c_str());
    if (!clockVerified) Serial.println("The clock is not confirmed: check it, or wait for NTP.");
    if (prayerTimes.find(makeDateKey(local), day)) {
      Serial.printf("Today: Fajr %s  Dhuhr %s  Maghrib %s\n", hm(day.fajrMinute).c_str(),
                    hm(day.dhuhrMinute).c_str(), hm(day.maghribMinute).c_str());
    }
  }
  Serial.println("Yearly files are rebuilt automatically in the background.");
}

void printAllTimes(int32_t key) {
  PrayerDay day{};
  if (!prayerTimes.compute(key, day)) {
    Serial.println("No times: the sun does not rise or set there on that date.");
    return;
  }
  const Place &place = prayerTimes.place();
  Serial.printf("%s | %s, %s | method %s\n", longDate(key).c_str(), place.city, place.country,
                PrayerCalc::METHODS[place.method].title);
  Serial.printf("  Fajr     %s\n  Sunrise  %s\n  Dhuhr    %s\n  Asr      %s\n  Maghrib  %s\n  Isha     %s\n",
                hm(day.fajrMinute).c_str(), hm(day.sunriseMinute).c_str(), hm(day.dhuhrMinute).c_str(),
                hm(day.asrMinute).c_str(), hm(day.maghribMinute).c_str(), hm(day.ishaMinute).c_str());
}

// A whole year as plain CSV, with an empty line before and after, ready to copy.
void sendYearCsv(int year) {
  Serial.println();
  Serial.println("Date,Fajr,Sunrise,Dhuhr,Asr,Maghrib,Isha");
  for (int month = 1; month <= 12; ++month) {
    for (int date = 1; date <= 31; ++date) {
      char text[16];
      snprintf(text, sizeof(text), "%04d-%02d-%02d", year, month, date);
      int32_t key = 0;
      PrayerDay day{};
      if (!parseDateArgument(text, key)) continue; // e.g. 30 February
      feedWatchdog();
      if (!(Config::USE_PREMADE_CSV ? prayerTimes.find(key, day) : prayerTimes.compute(key, day))) continue;
      Serial.printf("%s,%s,%s,%s,%s,%s,%s\n", text, hm(day.fajrMinute).c_str(), hm(day.sunriseMinute).c_str(),
                    hm(day.dhuhrMinute).c_str(), hm(day.asrMinute).c_str(), hm(day.maghribMinute).c_str(),
                    hm(day.ishaMinute).c_str());
    }
    yield();
  }
  Serial.println();
}

// ---- Setup menu -------------------------------------------------------------
enum class Menu : uint8_t { MAIN = 1, CITY, PICK, LATLON, METHOD, ASR, ADJUST };
Place pendingPlace{};

void showMenu(Menu page) {
  menuPage = static_cast<uint8_t>(page);
  lastUartInputMs = millis();
  const Place &place = prayerTimes.place();
  Serial.print("\033[2J\033[H"); // Clear the terminal window.
  if (page == Menu::MAIN) {
    Serial.println("+---------------- DAILY PLAN SETUP ----------------+");
    Serial.printf("  Place : %s, %s (%.4f, %.4f)\n", place.city, place.country, place.latitude, place.longitude);
    Serial.printf("  Method: %s | Asr: %s | Travel: %s\n", PrayerCalc::METHODS[place.method].title,
                  place.hanafiAsr ? "Hanafi" : "standard", travelMode ? "ON" : "off");
    Serial.println("\n  1) Choose city            5) Fine-tune minutes");
    Serial.println("  2) Enter latitude/long.   6) Today's plan");
    Serial.println("  3) Calculation method     7) Travel mode on/off");
    Serial.println("  4) Asr school             8) My expected times");
    Serial.println("  q) Close");
    Serial.println("+--------------------------------------------------+");
    Serial.println("Type a number and press Enter:");
  } else if (page == Menu::CITY) {
    Serial.println("City name in English (optionally ', CC'), e.g. Berlin, DE   (q = back)");
  } else if (page == Menu::LATLON) {
    Serial.println("Latitude and longitude, e.g. 50.11 8.68   (q = back)");
  } else if (page == Menu::METHOD) {
    Serial.println("Calculation method:");
    for (uint8_t i = 0; i < PrayerCalc::METHOD_COUNT; ++i) {
      Serial.printf("  %u) %s\n", i + 1, PrayerCalc::METHODS[i].title);
    }
    Serial.printf("  0) Keep suggested: %s\n", PrayerCalc::METHODS[pendingPlace.method].title);
  } else if (page == Menu::ASR) {
    Serial.println("Asr school: 1) Standard (Shia, Shafi, Maliki, Hanbali)  2) Hanafi");
  } else if (page == Menu::ADJUST) {
    Serial.printf("Extra minutes for Fajr Dhuhr Maghrib (now %d %d %d), e.g. -2 0 1   (q = back)\n",
                  place.adjust[0], place.adjust[1], place.adjust[2]);
  }
}

void closeMenu() {
  menuPage = 0;
  Serial.println("Setup closed.");
}

// City or coordinates chosen: ask for the method next.
void choosePlace(const char *city, const char *country, double latitude, double longitude, int zone) {
  pendingPlace = prayerTimes.place();
  strncpy(pendingPlace.city, city, sizeof(pendingPlace.city) - 1);
  pendingPlace.city[sizeof(pendingPlace.city) - 1] = 0;
  strncpy(pendingPlace.country, country, 2);
  pendingPlace.country[2] = 0;
  strncpy(pendingPlace.timezone, CITY_TIMEZONES[zone], sizeof(pendingPlace.timezone) - 1);
  pendingPlace.timezone[sizeof(pendingPlace.timezone) - 1] = 0;
  pendingPlace.latitude = latitude;
  pendingPlace.longitude = longitude;
  pendingPlace.method = suggestedMethod(country);
  memset(pendingPlace.adjust, 0, sizeof(pendingPlace.adjust));
  showMenu(Menu::METHOD);
}

// Coordinates take the time zone of the nearest listed city.
bool chooseCoordinates(const String &text) {
  double latitude = 0, longitude = 0;
  String normal = text;
  normal.replace(",", " ");
  if (sscanf(normal.c_str(), "%lf %lf", &latitude, &longitude) != 2 ||
      latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180) return false;
  CityRow row{}, best{};
  double bestDistance = 1e18;
  const double squash = cos(latitude * 3.14159265358979 / 180.0);
  for (const char *p = CITY_DATA; *p;) {
    p = readCity(p, row);
    const double dy = row.latitude - latitude;
    double dx = fabs(row.longitude - longitude);
    if (dx > 180) dx = 360 - dx;
    dx *= squash;
    if (dx * dx + dy * dy < bestDistance) { bestDistance = dx * dx + dy * dy; best = row; }
  }
  const String name = String("Near ") + best.name;
  Serial.printf("Nearest listed city: %s, %s (its time zone is used).\n", best.name, best.country);
  choosePlace(name.c_str(), best.country, latitude, longitude, best.zone);
  return true;
}

void pickCity(long number) {
  if (number < 1 || number > cityResultCount) { Serial.println("Type a number from the list, or q."); return; }
  CityRow row{};
  readCity(cityResults[number - 1], row);
  choosePlace(row.name, row.country, row.latitude, row.longitude, row.zone);
}

void handleMenu(const String &command) {
  lastUartInputMs = millis();
  String lower = command;
  lower.toLowerCase();
  const Menu page = static_cast<Menu>(menuPage);
  if (lower == "q" || lower == "exit") {
    if (page == Menu::MAIN) closeMenu();
    else showMenu(Menu::MAIN);
    return;
  }
  const long number = lower.toInt();
  Place place = prayerTimes.place();
  switch (page) {
    case Menu::MAIN:
      if (number == 1) showMenu(Menu::CITY);
      else if (number == 2) showMenu(Menu::LATLON);
      else if (number == 3) { pendingPlace = place; showMenu(Menu::METHOD); }
      else if (number == 4) showMenu(Menu::ASR);
      else if (number == 5) showMenu(Menu::ADJUST);
      else if (number == 6) {
        closeMenu();
        tm local{};
        if (getLocalTimeSafe(local)) printDayPlan(makeDateKey(local));
        else Serial.println("The clock is not set.");
      } else if (number == 7) { setTravelMode(!travelMode); showMenu(Menu::MAIN); }
      else if (number == 8) { closeMenu(); printDurations(); }
      else showMenu(Menu::MAIN);
      break;
    case Menu::CITY:
      searchCities(command);
      if (cityResultCount > 0) {
        menuPage = static_cast<uint8_t>(Menu::PICK);
        Serial.println("Type the number (q = back):");
      }
      break;
    case Menu::PICK: pickCity(number); break;
    case Menu::LATLON:
      if (!chooseCoordinates(lower)) Serial.println("Format: latitude longitude, e.g. 50.11 8.68");
      break;
    case Menu::METHOD:
      if (lower != "0" && (number < 1 || number > PrayerCalc::METHOD_COUNT)) {
        Serial.println("Type 0-7, or q.");
        break;
      }
      if (number > 0) pendingPlace.method = static_cast<uint8_t>(number - 1);
      menuPage = 0;
      applyPlace(pendingPlace);
      break;
    case Menu::ASR:
      if (number != 1 && number != 2) { Serial.println("Type 1 or 2."); break; }
      place.hanafiAsr = number == 2;
      menuPage = 0;
      applyPlace(place);
      break;
    case Menu::ADJUST: {
      int f = 0, d = 0, m = 0;
      if (sscanf(lower.c_str(), "%d %d %d", &f, &d, &m) != 3 || abs(f) > 60 || abs(d) > 60 || abs(m) > 60) {
        Serial.println("Three numbers between -60 and 60.");
        break;
      }
      place.adjust[0] = f; place.adjust[1] = d; place.adjust[2] = m;
      menuPage = 0;
      applyPlace(place);
      break;
    }
  }
}

// ---- Direct UART commands; returns false if the command is not ours ---------
bool handleFeatureCommand(const String &command, const String &lower) {
  if (menuPage != 0) { handleMenu(command); return true; }
  int32_t key = 0;
  tm local{};
  const bool haveTime = getLocalTimeSafe(local);
  if (lower == "setup" || lower == "config") {
    showMenu(Menu::MAIN);
  } else if (lower.startsWith("city ")) {
    searchCities(command.substring(5));
    if (cityResultCount > 0) {
      menuPage = static_cast<uint8_t>(Menu::PICK);
      lastUartInputMs = millis();
      Serial.println("Type the number to use that city (q = cancel):");
    }
  } else if (lower.startsWith("location ")) {
    if (!chooseCoordinates(lower.substring(9))) Serial.println("Usage: location <lat> <lon>");
  } else if (lower == "place") {
    const Place &p = prayerTimes.place();
    Serial.printf("%s, %s (%.4f, %.4f) | %s | time zone %s\n", p.city, p.country, p.latitude, p.longitude,
                  PrayerCalc::METHODS[p.method].title, p.timezone);
  } else if (lower == "day") {
    if (haveTime) printDayPlan(makeDateKey(local));
    else Serial.println("Set the clock first, or use: day YYYY-MM-DD");
  } else if (lower.startsWith("day ")) {
    if (parseDateArgument(lower.substring(4), key)) printDayPlan(key);
    else Serial.println("Usage: day YYYY-MM-DD");
  } else if (lower == "days") {
    printDayLog();
  } else if (lower == "times") {
    printDurations();
  } else if (lower.startsWith("times ")) {
    if (setDuration(lower.substring(6))) printDurations();
    else Serial.println("Usage: times <name> <min> <max> (0-240)");
  } else if (lower == "travel") {
    Serial.printf("Travel mode is %s. Use: travel on | travel off\n", travelMode ? "ON" : "off");
  } else if (lower == "travel on") {
    setTravelMode(true);
  } else if (lower == "travel off") {
    setTravelMode(false);
  } else if (lower == "clock big on" || lower == "clock big off") {
    bigClockEnabled = lower == "clock big on";
    if (preferencesReady) preferences.putBool("bigclock", bigClockEnabled);
    Serial.printf("Big clock %s.\n", bigClockEnabled ? "ON" : "OFF (plain clock is used)");
  } else if (lower == "powersave") {
    printSleepStats();
  } else if (lower == "powersave on" || lower == "powersave off") {
    powerSave = lower == "powersave on";
    if (preferencesReady) preferences.putBool("powersave", powerSave);
    Serial.printf("Experimental power saving %s.\n", powerSave ? "ON" : "OFF");
  } else if (lower == "sleep debug on" || lower == "sleep debug off") {
    setSleepDebug(lower == "sleep debug on");
  } else if (lower == "sleep log") {
    printSleepLog();
  } else if (lower == "prayer files") {
    prayerTimes.listFiles();
  } else if (lower == "prayer generate") {
    prayerTimes.regenerate();
    Serial.println("Rebuilding all yearly files (one at a time).");
  } else if (lower == "prayer delete generated") {
    prayerTimes.deleteGenerated();
    Serial.println("Deleted. They are rebuilt automatically when needed.");
  } else if (lower == "prayer delete old") {
    Serial.printf("Removed %u old pre-made CSV file(s).\n", prayerTimes.deleteOldCsv());
    if (Config::USE_PREMADE_CSV) prayerTimes.load();
  } else if (lower == "prayer send" || lower.startsWith("prayer send ")) {
    const long year = lower.length() > 12 ? lower.substring(12).toInt()
                                          : (haveTime ? local.tm_year + 1900 : 0);
    if (year >= 2020 && year <= 2099) sendYearCsv(static_cast<int>(year));
    else Serial.println("Usage: prayer send <year 2020-2099>");
  } else if (lower.startsWith("prayer ")) {
    String argument = lower.substring(7);
    if (argument == "today" && haveTime) printAllTimes(makeDateKey(local));
    else if (parseDateArgument(argument, key)) printAllTimes(key);
    else Serial.println("Usage: prayer YYYY-MM-DD | today | send <year> | files | generate | delete old | delete generated");
  } else {
    return false;
  }
  return true;
}

void printFeatureHelp() {
  Serial.println("\n--- Your day and place ---");
  Serial.println("setup                        Menu: city, method, travel and more");
  Serial.println("day [YYYY-MM-DD]             What happens through the day, with alarms");
  Serial.println("days                         Last 10 dates the device was used");
  Serial.println("times [name min max]         Your expected step lengths (for 'day')");
  Serial.println("city <name>[, CC]            Search and choose your city");
  Serial.println("location <lat> <lon>         Use exact coordinates");
  Serial.println("place                        Show the saved place");
  Serial.println("prayer YYYY-MM-DD | today    All times for a date");
  Serial.println("prayer send <year>           Print the whole year as CSV");
  Serial.println("prayer files | generate      Yearly files: list / rebuild");
  Serial.println("prayer delete old|generated  Remove CSV files");
  Serial.println("clock big on|off             Big digits (experimental) or plain clock");
  Serial.println("powersave [on|off]           Experimental power saving (default ON) and sleep totals");
  Serial.println("sleep debug on|off           Report going to sleep and waking");
  Serial.println("sleep log                    Recent sleeps and totals");
  Serial.println("travel on|off                No alarms while travelling");
}

// ---- Background work, called from loop() ------------------------------------
void serviceFeatures() {
  static uint32_t lastMs = 0;
  if (menuPage != 0 && millis() - lastUartInputMs > 5UL * 60UL * 1000UL) closeMenu();
  serviceTravelScreen();
  // Clock-only mode may end by itself 30 minutes before Fajr.
  static bool nearFajr = true;
  tm clock{};
  int32_t toFajr = 0;
  if (getLocalTimeSafe(clock) && secondsToNextWake(clock, toFajr)) {
    const bool near = toFajr <= startLeadMinutes(makeDateKey(clock)) * 60L || wakeElapsedSeconds(clock) >= 0;
    if (near && !nearFajr && clockOnlyMode && clockAutoEnd) {
      setClockOnly(false);
      wakeScreen();
    }
    nearFajr = near;
  }
  if (millis() - lastMs < 2000) return;
  lastMs = millis();
  recordToday();
  // Writing a year takes a moment, so only do it while nothing needs attention.
  tm local{};
  // Not while playing PC audio: a long write would be heard.
  if (getLocalTimeSafe(local) && !speakerMode && !debugClockEnabled && !debugSessionActive && !isAlarmState() &&
      timerMode == TimerMode::NONE && !buttonC.lastRawPressed && !buttonD.lastRawPressed &&
      !buttonE.lastRawPressed) {
    prayerTimes.maintain(local.tm_year + 1900);
  }
}
