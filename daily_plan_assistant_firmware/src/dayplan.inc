// -----------------------------------------------------------------------------
// The daily plan data (plan/README.md). /plan.json on the filesystem replaces
// the parts it names in the default that is built into the firmware.
// -----------------------------------------------------------------------------
extern const char DEFAULT_PLAN[] asm("_binary_plan_default_plan_json_start");
constexpr char PLAN_PATH[] = "/plan.json";

PlanData::Plan dayPlan;
bool planFromFile = false;
String planProblem;  // Why /plan.json is not in use.

// Default first, then the user's JSON. `out` is complete only on success.
bool buildPlan(const char *json, size_t length, PlanData::Plan &out, String &error) {
  PlanData::clear(out);
  if (!PlanData::parse(DEFAULT_PLAN, strlen(DEFAULT_PLAN), out, error)) return false;
  return json == nullptr || PlanData::parse(json, length, out, error);
}

// Reads and checks a plan file, and uses it only if all of it is valid.
bool usePlanFile(const char *path, String &error) {
  File file = LittleFS.open(path, "r");
  if (!file) { error = "cannot open the file"; return false; }
  const size_t length = file.size();
  if (length == 0 || length > PlanData::MAX_FILE_BYTES) { file.close(); error = "file is empty or over 24 KB"; return false; }
  char *json = static_cast<char *>(malloc(length + 1));
  PlanData::Plan *next = static_cast<PlanData::Plan *>(malloc(sizeof(PlanData::Plan)));
  bool ok = json && next && file.read(reinterpret_cast<uint8_t *>(json), length) == length;
  file.close();
  if (!ok) error = "cannot read the file";
  else {
    json[length] = 0;
    ok = buildPlan(json, length, *next, error);
    if (ok) memcpy(&dayPlan, next, sizeof(dayPlan));
  }
  free(json);
  free(next);
  return ok;
}

bool writeDefaultPlan() {
  File file = LittleFS.open(PLAN_PATH, "w");
  if (!file) return false;
  const size_t length = strlen(DEFAULT_PLAN);
  const bool ok = file.write(reinterpret_cast<const uint8_t *>(DEFAULT_PLAN), length) == length;
  file.close();
  return ok;
}

void loadDayPlan() {
  String error;
  planFromFile = false;
  planProblem = "";
  if (!buildPlan(nullptr, 0, dayPlan, error)) Serial.printf("[plan] Built-in plan is broken: %s\n", error.c_str());
  if (!LittleFS.exists(PLAN_PATH)) {
    planFromFile = writeDefaultPlan(); // Written once, so there is a file to edit.
    if (!planFromFile) planProblem = "could not write /plan.json";
  } else if (usePlanFile(PLAN_PATH, error)) {
    planFromFile = true;
  } else {
    planProblem = error; // The file is kept, so it can be read back and fixed.
    Serial.printf("[plan] /plan.json not used (%s); built-in plan is active.\n", error.c_str());
  }
}

// ---- Times ------------------------------------------------------------------
PrayerDay planPrayerDay(int32_t dateKey) {
  PrayerDay day{};
  if (!prayerFor(dateKey, day)) { day.fajrMinute = 300; day.dhuhrMinute = 720; day.maghribMinute = 1140; }
  return day;
}

int planMinute(PlanData::TimeId id, int32_t dateKey) {
  return PlanData::minuteOf(dayPlan, id, planPrayerDay(dateKey));
}

int planToday(PlanData::TimeId id) {
  tm local{};
  return planMinute(id, getLocalTimeSafe(local) ? workingDateKey(local) : saved.dateKey);
}

// The wake-up is always in the morning half of the day.
int wakeMinute(int32_t dateKey) { return std::min(planMinute(PlanData::T_WAKE, dateKey), 720); }

// How long before the wake-up "Y = Start day" appears.
int startLeadMinutes(int32_t dateKey) {
  return std::max(0, wakeMinute(dateKey) - planMinute(PlanData::T_START_FROM, dateKey));
}

int workCutoff() { return planToday(PlanData::T_WORK_END); }
int relaxationCutoff() { return planToday(PlanData::T_RELAX_END); }
int afternoonStart() { return planToday(PlanData::T_AFTERNOON); }
int eveningStart() { return planToday(PlanData::T_EVENING); }
int gymGate() { return planToday(PlanData::T_GATE); }
int planMinutes(PlanData::MinutesId id) { return dayPlan.minutes[id]; }
bool blockOn(PlanData::BlockId id) { return dayPlan.blocks[id]; }

// ---- Activities and step lists ----------------------------------------------
const PlanData::Activity &activityOn(int weekday) { return dayPlan.activities[dayPlan.week[weekday % 7]]; }

int routineWeekday() {
  tm local{};
  return getLocalTimeSafe(local) ? routineDate(local).tm_wday : 0;
}

const PlanData::Activity &todayActivity() { return activityOn(routineWeekday()); }

// First step of the list at or after `from` that applies today, or -1.
int listStepFrom(uint8_t list, int from) {
  if (list >= PlanData::L_COUNT) return -1;
  const uint8_t today = 1U << routineWeekday();
  for (int i = from; i < dayPlan.listCount[list]; ++i) if (dayPlan.lists[list][i].days & today) return i;
  return -1;
}

const PlanData::Screen *listStep() {
  if (listId >= PlanData::L_COUNT || listPos >= dayPlan.listCount[listId]) return nullptr;
  return &dayPlan.lists[listId][listPos].screen;
}

// ---- Screen text ------------------------------------------------------------
String fillPlanText(const char *text, const String &source) {
  String out = text;
  if (out.indexOf('{') < 0) return out;
  const int now = source.indexOf("NOW: ");
  const int colon = source.indexOf(':');
  String left = colon >= 0 ? source.substring(colon + 1) : String("");
  left.trim();
  out.replace("{min}", firstNumberIn(source));
  out.replace("{left}", left);
  out.replace("{now}", now >= 0 ? source.substring(now + 5) : String(""));
  if (out.indexOf("{progress}") >= 0) out.replace("{progress}", mealProgressLine(source));
  out.replace("{next}", todayActivity().name);
  out.replace("{gate}", formatClock(gymGate()));
  out.replace("{who}", dayPlan.who);
  out.replace("{wear}", todayActivity().screens[PlanData::A_WEAR].line1);
  return out;
}

const PlanData::Screen *planScreen(const char *key) { return PlanData::screen(dayPlan, key); }

String planTitle(const char *key, const char *fallback) {
  const PlanData::Screen *s = planScreen(key);
  return s ? fillPlanText(s->line1, "") : String(fallback);
}
