#include "plan.h"
#include <ArduinoJson.h>

namespace PlanData {
const char *const TIME_NAMES[T_COUNT] = {"wake", "start_from", "work_end", "relax_end", "afternoon", "gate", "evening"};
const char *const LIST_NAMES[L_COUNT] = {"morning", "before_work", "evening", "bedtime"};

namespace {
const char *const MINUTE_NAMES[M_COUNT] = {"relax", "work", "session", "short_break", "long_break",
                                           "long_break_every", "meal", "call", "call_break", "home_trip"};
const char *const BLOCK_NAMES[B_COUNT] = {"shower", "relax", "organize", "masterplan", "work", "lunch", "call", "dinner"};
const char *const ANCHORS[] = {"", "fajr", "sunrise", "dhuhr", "asr", "maghrib", "isha", "wake"};
constexpr uint8_t ANCHOR_WAKE = 7;
const char *const DAYS[7] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
const char *const ACTIVITY_KEYS[A_COUNT] = {"wear", "ask_clothes", "change", "go", "enter", "doing", "done"};

int indexOf(const char *name, const char *const *list, int count) {
  for (int i = 0; i < count; ++i) if (strcmp(name, list[i]) == 0) return i;
  return -1;
}

bool fail(String &error, const String &where, const char *problem) {
  error = where + ": " + problem;
  return false;
}

// The LCD has no other characters.
bool copyText(const char *text, char *out, size_t capacity, size_t limit) {
  const size_t length = strlen(text);
  if (length >= capacity || (!strchr(text, '{') && length > limit)) return false;
  for (size_t i = 0; i < length; ++i) if (text[i] < 32 || text[i] > 126) return false;
  strcpy(out, text);
  return true;
}

// ["row 1", "row 2", "short name"]; the name is optional.
bool readScreen(JsonVariantConst value, Screen &out, const String &where, String &error) {
  JsonArrayConst rows = value.as<JsonArrayConst>();
  if (rows.isNull() || rows.size() < 2 || rows.size() > 3 || !rows[0].is<const char *>() || !rows[1].is<const char *>())
    return fail(error, where, "needs [\"row 1\", \"row 2\"]");
  memset(&out, 0, sizeof(out));
  if (!copyText(rows[0], out.line1, sizeof(out.line1), 16) || !copyText(rows[1], out.line2, sizeof(out.line2), 16))
    return fail(error, where, "a row is over 16 characters or not plain ASCII");
  if (rows.size() == 3 && !copyText(rows[2] | "", out.name, sizeof(out.name), 16))
    return fail(error, where, "the short name is over 16 characters or not plain ASCII");
  return true;
}

// "16:05", "fajr", "maghrib+60", "wake-1h30m", "fajr-0:45".
bool readTime(const char *text, TimeExpr &out) {
  auto number = [](const char *&p, long &value) {
    if (!isdigit(static_cast<unsigned char>(*p))) return false;
    value = 0;
    while (isdigit(static_cast<unsigned char>(*p)) && value < 10000) value = value * 10 + (*p++ - '0');
    return true;
  };
  const char *p = text;
  long a = 0, b = 0;
  if (isdigit(static_cast<unsigned char>(*p))) {
    if (!number(p, a) || *p++ != ':' || !number(p, b) || *p || a > 23 || b > 59) return false;
    out = {0, static_cast<int16_t>(a * 60 + b)};
    return true;
  }
  uint8_t anchor = 0;
  for (uint8_t i = 1; i <= ANCHOR_WAKE; ++i) {
    const size_t n = strlen(ANCHORS[i]);
    if (strncmp(p, ANCHORS[i], n) == 0) { anchor = i; p += n; break; }
  }
  if (!anchor) return false;
  long minutes = 0;
  int sign = 1;
  if (*p) {
    if (*p != '+' && *p != '-') return false;
    sign = *p++ == '-' ? -1 : 1;
    if (!number(p, a)) return false;
    if (*p == ':') {
      ++p;
      if (!number(p, b) || b > 59) return false;
      minutes = a * 60 + b;
    } else if (*p == 'h') {
      ++p;
      minutes = a * 60;
      if (*p) { if (!number(p, b)) return false; minutes += b; if (*p == 'm') ++p; }
    } else {
      minutes = a;
      if (*p == 'm') ++p;
    }
    if (*p || minutes > 720) return false;
  }
  out = {anchor, static_cast<int16_t>(sign * minutes)};
  return true;
}

void defaultScreen(Screen &s, const char *row1, const char *name, const char *row2) {
  memset(&s, 0, sizeof(s));
  snprintf(s.line1, sizeof(s.line1), row1, name);
  s.line1[16] = 0;
  strlcpy(s.line2, row2, sizeof(s.line2));
}

// An activity needs only an id and a name; missing screens are made from the name.
bool readActivity(JsonObjectConst in, Activity &out, const String &where, String &error) {
  memset(&out, 0, sizeof(out));
  const char *id = in["id"] | "";
  const char *name = in["name"] | "";
  if (!*id || !copyText(id, out.id, sizeof(out.id), 11)) return fail(error, where, "needs an \"id\" of 1-11 characters");
  if (!*name || !copyText(name, out.name, sizeof(out.name), 10)) return fail(error, where, "needs a \"name\" of 1-10 characters");
  out.sport = in["sport"] | false;
  defaultScreen(out.screens[A_WEAR], out.sport ? "Dress for %s" : "Dress to go out", out.name, "Y when finished");
  defaultScreen(out.screens[A_ASK_CLOTHES], "%s clothes on?", out.name, "Y=Yes Z=Change");
  defaultScreen(out.screens[A_CHANGE], "Change: %s", out.name, "Y when finished");
  defaultScreen(out.screens[A_GO], "Go to %s", out.name, "Y on arrival");
  defaultScreen(out.screens[A_ENTER], "Start %s", out.name, "Y when you start");
  defaultScreen(out.screens[A_DOING], "%s", out.name, "");
  defaultScreen(out.screens[A_DONE], "%s done", out.name, "Y = Start break");
  for (JsonPairConst pair : in) {
    const char *key = pair.key().c_str();
    if (*key == '_' || !strcmp(key, "id") || !strcmp(key, "name") || !strcmp(key, "sport")) continue;
    const int which = indexOf(key, ACTIVITY_KEYS, A_COUNT);
    if (which < 0) return fail(error, where + "." + key, "unknown key");
    if (!readScreen(pair.value(), out.screens[which], where + "." + key, error)) return false;
  }
  return true;
}

bool readList(JsonArrayConst in, Plan &plan, int list, String &error) {
  const String where = String("lists.") + LIST_NAMES[list];
  if (in.isNull() || in.size() > MAX_LIST_STEPS) return fail(error, where, "needs a list of at most 16 steps");
  plan.listCount[list] = 0;
  for (JsonObjectConst item : in) {
    Step &step = plan.lists[list][plan.listCount[list]];
    const String at = where + "[" + String(plan.listCount[list]) + "]";
    if (item.isNull()) return fail(error, at, "needs {\"text\": [..]}");
    for (JsonPairConst pair : item) {
      const char *key = pair.key().c_str();
      if (*key != '_' && strcmp(key, "text") && strcmp(key, "name") && strcmp(key, "days"))
        return fail(error, at + "." + key, "unknown key");
    }
    if (!readScreen(item["text"], step.screen, at + ".text", error)) return false;
    if (!copyText(item["name"] | step.screen.line1, step.screen.name, sizeof(step.screen.name), 16))
      return fail(error, at + ".name", "over 16 characters");
    step.days = 0x7F;
    if (!item["days"].isNull()) {
      step.days = 0;
      for (JsonVariantConst day : item["days"].as<JsonArrayConst>()) {
        const int d = indexOf(day | "", DAYS, 7);
        if (d < 0) return fail(error, at + ".days", "use sun mon tue wed thu fri sat");
        step.days |= 1U << d;
      }
      if (!step.days) return fail(error, at + ".days", "needs a list of days");
    }
    ++plan.listCount[list];
  }
  return true;
}
}

void clear(Plan &plan) { memset(&plan, 0, sizeof(plan)); }

bool parse(const char *json, size_t length, Plan &plan, String &error) {
  if (length == 0 || length > MAX_FILE_BYTES) return fail(error, "file", "empty or over 24 KB");
  JsonDocument doc;
  const DeserializationError bad = deserializeJson(doc, json, length);
  if (bad) return fail(error, "JSON", bad.c_str());
  JsonObjectConst root = doc.as<JsonObjectConst>();
  if (root.isNull()) return fail(error, "JSON", "the top level must be an object");
  if ((root["version"] | 0) != 1) return fail(error, "version", "must be 1");

  const bool creating = plan.screenCount == 0;
  JsonVariantConst week;
  for (JsonPairConst section : root) {
    const char *name = section.key().c_str();
    JsonVariantConst value = section.value();
    if (*name == '_' || !strcmp(name, "version")) continue;
    if (!strcmp(name, "week")) { week = value; continue; }
    if (!strcmp(name, "activities")) {
      JsonArrayConst list = value.as<JsonArrayConst>();
      if (list.isNull() || list.size() < 1 || list.size() > MAX_ACTIVITIES) return fail(error, name, "needs 1-8 activities");
      plan.activityCount = 0;
      for (JsonObjectConst item : list) {
        const String at = String("activities[") + String(plan.activityCount) + "]";
        if (!readActivity(item, plan.activities[plan.activityCount++], at, error)) return false;
      }
      continue;
    }
    JsonObjectConst object = value.as<JsonObjectConst>();
    if (object.isNull()) return fail(error, name, "unknown key or not an object");
    for (JsonPairConst pair : object) {
      const char *key = pair.key().c_str();
      JsonVariantConst item = pair.value();
      if (*key == '_') continue;
      const String where = String(name) + "." + key;
      if (!strcmp(name, "times")) {
        const int id = indexOf(key, TIME_NAMES, T_COUNT);
        if (id < 0) return fail(error, where, "unknown key");
        if (!readTime(item | "", plan.times[id])) return fail(error, where, "use \"HH:MM\" or e.g. \"fajr-30\"");
        if (id == T_WAKE && plan.times[id].anchor == ANCHOR_WAKE) return fail(error, where, "cannot refer to itself");
      } else if (!strcmp(name, "minutes")) {
        const int id = indexOf(key, MINUTE_NAMES, M_COUNT);
        if (id < 0) return fail(error, where, "unknown key");
        const long n = item | 0L;
        if (!item.is<long>() || n < 1 || n > 600) return fail(error, where, "needs a number, 1-600");
        plan.minutes[id] = n;
      } else if (!strcmp(name, "blocks")) {
        const int id = indexOf(key, BLOCK_NAMES, B_COUNT);
        if (id < 0 || !item.is<bool>()) return fail(error, where, "unknown key or not true/false");
        plan.blocks[id] = item.as<bool>();
      } else if (!strcmp(name, "call")) {
        if (!strcmp(key, "who")) {
          if (!copyText(item | "", plan.who, sizeof(plan.who), 5)) return fail(error, where, "at most 5 characters");
        } else if (!strcmp(key, "limit") && item.is<int>() && item.as<int>() >= 1 && item.as<int>() <= 9) {
          plan.callLimit = item.as<int>();
        } else return fail(error, where, "unknown key, or limit is not 1-9");
      } else if (!strcmp(name, "lists")) {
        const int id = indexOf(key, LIST_NAMES, L_COUNT);
        if (id < 0) return fail(error, where, "unknown list");
        if (!readList(item.as<JsonArrayConst>(), plan, id, error)) return false;
      } else if (!strcmp(name, "screens")) {
        Screen *target = nullptr;
        for (uint8_t i = 0; i < plan.screenCount; ++i) if (!strcmp(plan.screens[i].key, key)) target = &plan.screens[i].screen;
        if (!target) {  // Only the built-in default, read first, may create keys.
          if (!creating) return fail(error, where, "unknown screen");
          if (plan.screenCount >= MAX_SCREENS) return fail(error, where, "too many screens");
          NamedScreen &added = plan.screens[plan.screenCount++];
          strlcpy(added.key, key, sizeof(added.key));
          target = &added.screen;
        }
        if (!readScreen(item, *target, where, error)) return false;
      } else return fail(error, name, "unknown section");
    }
  }
  if (!week.isNull()) {
    JsonObjectConst days = week.as<JsonObjectConst>();
    if (days.isNull()) return fail(error, "week", "needs {\"mon\": \"gym\", ...}");
    for (JsonPairConst pair : days) {
      if (pair.key().c_str()[0] != '_' && indexOf(pair.key().c_str(), DAYS, 7) < 0)
        return fail(error, String("week.") + pair.key().c_str(), "use sun mon tue wed thu fri sat");
    }
  }
  // Day names are kept as activity indexes, so both must be checked together.
  if (!root["activities"].isNull() && week.isNull()) return fail(error, "week", "required when \"activities\" is given");
  if (!week.isNull()) {
    for (uint8_t d = 0; d < 7; ++d) {
      const char *id = week[DAYS[d]] | "";
      int found = -1;
      for (uint8_t i = 0; i < plan.activityCount; ++i) if (!strcmp(plan.activities[i].id, id)) found = i;
      if (found < 0) return fail(error, String("week.") + DAYS[d], "missing, or not an activity id");
      plan.week[d] = found;
    }
  }
  const TimeExpr &evening = plan.times[T_EVENING];
  for (const TimeId id : {T_WORK_END, T_AFTERNOON}) {
    if (!evening.anchor && !plan.times[id].anchor && plan.times[id].offset > evening.offset)
      return fail(error, String("times.") + TIME_NAMES[id], "must not be after times.evening");
  }
  return true;
}

int minuteOf(const Plan &plan, TimeId id, const PrayerDay &p) {
  const TimeExpr &t = plan.times[id];
  int base = 0;
  switch (t.anchor) {
    case 1: base = p.fajrMinute; break;
    case 2: base = p.sunriseMinute ? p.sunriseMinute : p.fajrMinute + 90; break;
    case 3: base = p.dhuhrMinute; break;
    case 4: base = p.asrMinute ? p.asrMinute : (p.dhuhrMinute + p.maghribMinute) / 2; break;
    case 5: base = p.maghribMinute; break;
    case 6: base = p.ishaMinute ? p.ishaMinute : p.maghribMinute + 90; break;
    case ANCHOR_WAKE: base = minuteOf(plan, T_WAKE, p); break;
  }
  const int minute = base + t.offset;
  return minute < 0 ? 0 : minute > 1439 ? 1439 : minute;
}

const Screen *screen(const Plan &plan, const char *key) {
  for (uint8_t i = 0; i < plan.screenCount; ++i) if (!strcmp(plan.screens[i].key, key)) return &plan.screens[i].screen;
  return nullptr;
}
}
