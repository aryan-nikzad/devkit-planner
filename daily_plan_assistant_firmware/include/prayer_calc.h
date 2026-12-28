#pragma once
#include <stdint.h>

// Offline astronomical prayer times (PrayTimes method, praytimes.org).
namespace PrayerCalc {
struct Method {
  const char *name;
  const char *title;
  double fajrAngle;
  double ishaAngle;     // Ignored when ishaDelayMin > 0.
  double maghribAngle;  // 0 = Maghrib is at sunset.
  double ishaDelayMin;  // Fixed Isha interval after Maghrib.
};
constexpr uint8_t METHOD_COUNT = 7;
extern const Method METHODS[METHOD_COUNT];

struct Params {
  double latitude;
  double longitude;
  double utcOffsetHours; // Including daylight saving for that date.
  uint8_t method;
  bool hanafiAsr;
};

// Minutes after local midnight; -1 means the sun never reaches that angle.
struct Times {
  int fajr, sunrise, dhuhr, asr, sunset, maghrib, isha;
};

Times calculate(int year, int month, int day, const Params &p);
}
