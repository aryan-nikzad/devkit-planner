#pragma once

#include <Arduino.h>
#include <vector>

struct PrayerDay {
  int32_t dateKey;       // YYYYMMDD
  uint16_t fajrMinute;   // minutes after midnight
  uint16_t dhuhrMinute;
  uint16_t maghribMinute;
  uint16_t sunriseMinute; // The last three are for display; 0 = unknown.
  uint16_t asrMinute;
  uint16_t ishaMinute;
};

class PrayerTimesStore {
public:
  bool load();
  bool find(int32_t dateKey, PrayerDay &out) const;
  size_t size() const { return days_.size(); }
  bool isLoaded() const { return loaded_; }

private:
  std::vector<PrayerDay> days_;
  bool loaded_ = false;
  bool parseFile(const String &path);
};
