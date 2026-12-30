#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <vector>
#include "prayer_times.h"

struct Place {
  char city[40];
  char country[3];
  char timezone[48]; // POSIX TZ string, includes daylight-saving rules.
  double latitude;
  double longitude;
  uint8_t method;    // Index into PrayerCalc::METHODS.
  uint8_t hanafiAsr;
  int8_t adjust[3];  // Extra minutes for Fajr, Dhuhr, Maghrib.
};

// Same find()/load()/size() interface as the old CSV store. The calculator is
// the source of truth; yearly files in /gen are a cache that rebuilds itself.
class PrayerService {
public:
  void begin(Preferences &preferences); // Loads the place and applies its time zone.
  bool load();
  bool find(int32_t dateKey, PrayerDay &out);
  bool compute(int32_t dateKey, PrayerDay &out) const;
  int sunsetMinute(int32_t dateKey) const; // -1 if unknown.
  size_t size() const;
  const Place &place() const { return place_; }
  void setPlace(const Place &place, Preferences &preferences);
  void applyTimezone() const;

  // Creates at most one missing or outdated yearly file per call.
  bool maintain(int currentYear);
  bool generate(int year);
  void regenerate();
  void deleteGenerated();
  uint8_t deleteOldCsv();
  void listFiles() const;

private:
  Place place_{};
  PrayerTimesStore csv_;
  std::vector<PrayerDay> year_;
  int cachedYear_ = 0;
  int failedYear_ = 0;
  uint32_t checkedYears_ = 0; // Bit n: current year + n verified.
  int checkedBase_ = 0;

  uint32_t signature() const;
  String path(int year) const;
  bool fileIsCurrent(int year) const;
  bool readYear(int year);
};
