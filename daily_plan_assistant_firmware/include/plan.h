#pragma once
#include <Arduino.h>
#include "prayer_times.h"

// The daily plan, read from JSON (see plan/README.md). Code decides how the
// routine works; this data decides what is in the day.
namespace PlanData {
constexpr size_t MAX_FILE_BYTES = 24 * 1024;
constexpr uint8_t MAX_ACTIVITIES = 8;
constexpr uint8_t MAX_LIST_STEPS = 16;
constexpr uint8_t MAX_SCREENS = 96;

enum TimeId : uint8_t { T_WAKE, T_START_FROM, T_WORK_END, T_RELAX_END, T_AFTERNOON, T_GATE, T_EVENING, T_COUNT };
enum MinutesId : uint8_t { M_RELAX, M_WORK, M_SESSION, M_SHORT_BREAK, M_LONG_BREAK, M_LONG_EVERY,
                           M_MEAL, M_CALL, M_CALL_BREAK, M_HOME_TRIP, M_COUNT };
enum BlockId : uint8_t { B_SHOWER, B_RELAX, B_ORGANIZE, B_MASTERPLAN, B_WORK, B_LUNCH, B_CALL, B_DINNER, B_COUNT };
enum ListId : uint8_t { L_MORNING, L_BEFORE_WORK, L_EVENING, L_BEDTIME, L_COUNT };
enum ActivityScreen : uint8_t { A_WEAR, A_ASK_CLOTHES, A_CHANGE, A_GO, A_ENTER, A_DOING, A_DONE, A_COUNT };

struct Screen { char line1[25]; char line2[25]; char name[17]; };
struct TimeExpr { uint8_t anchor; int16_t offset; };  // anchor 0: fixed minute of day.
struct Activity { char id[12]; char name[11]; bool sport; Screen screens[A_COUNT]; };
struct Step { Screen screen; uint8_t days; };         // days: bit 0 = Sunday.
struct NamedScreen { char key[18]; Screen screen; };

struct Plan {
  TimeExpr times[T_COUNT];
  uint16_t minutes[M_COUNT];
  bool blocks[B_COUNT];
  char who[8];
  uint8_t callLimit;
  Activity activities[MAX_ACTIVITIES];
  uint8_t activityCount;
  uint8_t week[7];  // Activity index, Sunday first.
  Step lists[L_COUNT][MAX_LIST_STEPS];
  uint8_t listCount[L_COUNT];
  NamedScreen screens[MAX_SCREENS];
  uint8_t screenCount;
};

extern const char *const TIME_NAMES[T_COUNT];
extern const char *const LIST_NAMES[L_COUNT];

// Reads `json` on top of what `plan` holds. A complete plan starts from
// clear() and the built-in default; a user file then replaces what it names.
void clear(Plan &plan);
bool parse(const char *json, size_t length, Plan &plan, String &error);
// Minute of the day (0..1439) for that day's prayer times.
int minuteOf(const Plan &plan, TimeId id, const PrayerDay &prayer);
const Screen *screen(const Plan &plan, const char *key);
}
