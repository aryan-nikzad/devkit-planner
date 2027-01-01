// -----------------------------------------------------------------------------
// The planner day. It may end before or after 00:00, so routine logic counts
// time from 00:00 of the working day (saved.dateKey), not of the calendar date.
// -----------------------------------------------------------------------------
enum DayEnd : uint8_t { DAY_END_ISLAMIC = 0, DAY_END_MIDNIGHT, DAY_END_FAJR_2H, DAY_END_TWO_THIRDS, DAY_END_COUNT };
uint8_t dayEndMode = DAY_END_ISLAMIC;
constexpr int32_t WAKE_WINDOW_S = 5L * Config::WAKE_STAGE_MINUTES * 60L;

tm noonOf(int32_t key) {
  tm t{};
  t.tm_year = key / 10000 - 1900; t.tm_mon = key / 100 % 100 - 1; t.tm_mday = key % 100;
  t.tm_hour = 12; t.tm_isdst = -1;
  mktime(&t);
  return t;
}

int32_t addDays(int32_t key, int days) {
  tm t = noonOf(key);
  t.tm_mday += days; t.tm_isdst = -1;
  mktime(&t);
  return makeDateKey(t);
}

int32_t daysBetween(int32_t from, int32_t to) {
  tm a = noonOf(from), b = noonOf(to);
  return static_cast<int32_t>(lround(difftime(mktime(&b), mktime(&a)) / 86400.0));
}

// Other years are calculated, so the one-year cache is not swapped back and forth.
bool prayerFor(int32_t key, PrayerDay &out) {
  tm local{};
  if (Config::USE_PREMADE_CSV || (getLocalTimeSafe(local) && key / 10000 == local.tm_year + 1900)) {
    return prayerTimes.find(key, out);
  }
  return prayerTimes.compute(key, out);
}

struct { int32_t key; int32_t offset; } dayEndCache[3] = {};
uint8_t dayEndCacheNext = 0;
void clearDayEndCache() { memset(dayEndCache, 0, sizeof(dayEndCache)); }

// Minutes from 00:00 of `key` until that planner day ends.
int32_t dayEndOffset(int32_t key) {
  if (dayEndMode == DAY_END_MIDNIGHT) return 1440;
  for (const auto &c : dayEndCache) if (c.key == key) return c.offset;
  int32_t offset = 1440;
  const int sunset = prayerTimes.sunsetMinute(key);
  PrayerDay next{};
  if (sunset >= 0 && prayerTimes.compute(addDays(key, 1), next)) {
    const int32_t fajr = 1440 + next.fajrMinute;
    if (dayEndMode == DAY_END_ISLAMIC) offset = sunset + (fajr - sunset) / 2;
    else if (dayEndMode == DAY_END_FAJR_2H) offset = fajr - 120;
    else offset = sunset + (fajr - sunset) * 2 / 3;
  }
  // The day must be over before the next morning can begin.
  const int32_t next_ = addDays(key, 1);
  offset = std::min<int32_t>(offset, 1440 + wakeMinute(next_) - startLeadMinutes(next_));
  dayEndCache[dayEndCacheNext] = {key, offset};
  dayEndCacheNext = (dayEndCacheNext + 1) % 3;
  return offset;
}

// The planner day that should be running at this moment.
int32_t planDateKey(const tm &local) {
  const int32_t today = makeDateKey(local);
  const int32_t minute = currentMinuteOfDay(local);
  if (dayEndMode == DAY_END_MIDNIGHT) return today;
  if (minute >= dayEndOffset(today)) return addDays(today, 1);
  if (minute + 1440 >= dayEndOffset(addDays(today, -1))) return today;
  return addDays(today, -1);
}

// The day whose progress is loaded (normally saved.dateKey).
int32_t workingDateKey(const tm &local) {
  const int32_t today = makeDateKey(local);
  if (saved.dateKey != 0 && abs(daysBetween(saved.dateKey, today)) <= 1) return saved.dateKey;
  return today;
}

// Seconds since 00:00 of the working day: below 0 or above 86400 near midnight.
int32_t routineSeconds(const tm &local) {
  return daysBetween(workingDateKey(local), makeDateKey(local)) * 86400L +
         local.tm_hour * 3600L + local.tm_min * 60L + local.tm_sec;
}

int32_t routineMinute(const tm &local) {
  const int32_t s = routineSeconds(local);
  return s >= 0 ? s / 60 : -((-s + 59) / 60);
}

tm routineDate(const tm &local) { return noonOf(workingDateKey(local)); }

// Until the plan's wake-up time (Fajr unless the plan says otherwise).
bool secondsToNextWake(const tm &local, int32_t &seconds) {
  const int32_t today = makeDateKey(local);
  const int32_t now = local.tm_hour * 3600L + local.tm_min * 60L + local.tm_sec;
  PrayerDay day{};
  if (!prayerFor(today, day)) return false;
  seconds = wakeMinute(today) * 60L - now;
  if (seconds <= 0) seconds = wakeMinute(addDays(today, 1)) * 60L - now + 86400L;
  return true;
}

// Seconds since the wake-up time while the wake alarm window is open, otherwise -1.
int32_t wakeElapsedSeconds(const tm &local) {
  PrayerDay day{};
  if (!prayerFor(makeDateKey(local), day)) return -1;
  const int32_t elapsed = local.tm_hour * 3600L + local.tm_min * 60L + local.tm_sec - wakeMinute(makeDateKey(local)) * 60L;
  return elapsed >= 0 && elapsed < WAKE_WINDOW_S ? elapsed : -1;
}

bool isSleepRoutineState(State s) {
  if (s == State::PRAYER_PROMPT) s = prayerReturnState;
  return (s >= State::SLEEP_STEP_1 && s <= State::FINAL_PRAYER_WAIT) ||
         (s == State::CHECKLIST && listId == PlanData::L_BEDTIME);
}

// True when the loaded day is over. Only moves forward: one reset per night.
bool dayShouldReset(const tm &local, State current, uint32_t routineSinceEpoch) {
  if (saved.dateKey == 0) return true;
  const int32_t ahead = daysBetween(saved.dateKey, planDateKey(local));
  if (ahead == 0 || ahead == -1) return false;
  if (ahead == 1 && isSleepRoutineState(current)) {
    int32_t toFajr = 0;
    const int32_t inRoutine = static_cast<int32_t>(nowEpoch() - static_cast<time_t>(routineSinceEpoch));
    if (secondsToNextWake(local, toFajr) && toFajr >= 3600 && inRoutine <= 3600) return false;
  }
  return true;
}
