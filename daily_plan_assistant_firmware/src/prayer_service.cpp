#include "prayer_service.h"
#include "config.h"
#include "prayer_calc.h"
#include <LittleFS.h>
#include <time.h>

namespace {
int daysInYear(int y) { return (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365; }

int monthLength(int y, int m) {
  static const uint8_t lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  return m == 2 && daysInYear(y) == 366 ? 29 : lengths[m - 1];
}

// Days since 1970-01-01.
long civilDays(int y, int m, int d) {
  y -= m <= 2;
  const long era = y / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097L + static_cast<long>(doe) - 719468L;
}

double utcOffsetHours(int y, int m, int d) {
  tm noon{};
  noon.tm_year = y - 1900; noon.tm_mon = m - 1; noon.tm_mday = d;
  noon.tm_hour = 12; noon.tm_isdst = -1;
  const time_t epoch = mktime(&noon);
  return static_cast<double>(civilDays(y, m, d) * 86400LL + 43200 - static_cast<long long>(epoch)) / 3600.0;
}

uint16_t clampMinute(int value) {
  return static_cast<uint16_t>(value < 0 ? 0 : (value > 1439 ? 1439 : value));
}
}

void PrayerService::applyTimezone() const {
  setenv("TZ", place_.timezone, 1);
  tzset();
}

void PrayerService::begin(Preferences &preferences) {
  Place stored{};
  const bool ok = preferences.isKey("place") && preferences.getBytesLength("place") == sizeof(stored) &&
                  preferences.getBytes("place", &stored, sizeof(stored)) == sizeof(stored) &&
                  stored.method < PrayerCalc::METHOD_COUNT && stored.timezone[0] != 0;
  if (ok) {
    place_ = stored;
    place_.city[sizeof(place_.city) - 1] = 0;
    place_.country[2] = 0;
    place_.timezone[sizeof(place_.timezone) - 1] = 0;
  } else {
    place_ = Place{};
    strncpy(place_.city, Config::DEFAULT_CITY, sizeof(place_.city) - 1);
    strncpy(place_.country, Config::DEFAULT_COUNTRY, 2);
    strncpy(place_.timezone, Config::DEFAULT_TIMEZONE, sizeof(place_.timezone) - 1);
    place_.latitude = Config::DEFAULT_LATITUDE;
    place_.longitude = Config::DEFAULT_LONGITUDE;
  }
  applyTimezone();
}

void PrayerService::setPlace(const Place &place, Preferences &preferences) {
  place_ = place;
  if (preferences.putBytes("place", &place_, sizeof(place_)) != sizeof(place_)) {
    Serial.println("[prayer] WARNING: the place could not be saved.");
  }
  applyTimezone();
  cachedYear_ = failedYear_ = 0;
  year_.clear();
  checkedYears_ = 0;
}

bool PrayerService::load() {
  cachedYear_ = failedYear_ = 0;
  year_.clear();
  checkedYears_ = 0;
  if (Config::USE_PREMADE_CSV) return csv_.load();
  LittleFS.mkdir("/gen");
  return true;
}

size_t PrayerService::size() const { return Config::USE_PREMADE_CSV ? csv_.size() : year_.size(); }

bool PrayerService::compute(int32_t dateKey, PrayerDay &out) const {
  const int y = dateKey / 10000, m = dateKey / 100 % 100, d = dateKey % 100;
  if (y < 2020 || y > 2099 || m < 1 || m > 12 || d < 1 || d > monthLength(y, m)) return false;
  PrayerCalc::Params p{place_.latitude, place_.longitude, utcOffsetHours(y, m, d),
                       place_.method, place_.hanafiAsr != 0};
  const PrayerCalc::Times t = PrayerCalc::calculate(y, m, d, p);
  if (t.fajr == -1 || t.dhuhr == -1 || t.maghrib == -1) return false; // Polar day or night.
  out = PrayerDay{};
  out.dateKey = dateKey;
  out.fajrMinute = clampMinute(t.fajr + place_.adjust[0]);
  out.dhuhrMinute = clampMinute(t.dhuhr + place_.adjust[1]);
  out.maghribMinute = clampMinute(t.maghrib + place_.adjust[2]);
  out.sunriseMinute = t.sunrise < 0 ? 0 : clampMinute(t.sunrise);
  out.asrMinute = t.asr < 0 ? 0 : clampMinute(t.asr);
  out.ishaMinute = t.isha < 0 ? 0 : static_cast<uint16_t>(t.isha % 1440);
  return true;
}

int PrayerService::sunsetMinute(int32_t dateKey) const {
  const int y = dateKey / 10000, m = dateKey / 100 % 100, d = dateKey % 100;
  if (y < 2020 || y > 2099 || m < 1 || m > 12 || d < 1 || d > monthLength(y, m)) return -1;
  PrayerCalc::Params p{place_.latitude, place_.longitude, utcOffsetHours(y, m, d),
                       place_.method, place_.hanafiAsr != 0};
  return PrayerCalc::calculate(y, m, d, p).sunset;
}

uint32_t PrayerService::signature() const {
  uint32_t hash = 2166136261UL; // FNV-1a over everything that changes the times.
  auto add = [&](const void *data, size_t n) {
    const uint8_t *bytes = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < n; ++i) hash = (hash ^ bytes[i]) * 16777619UL;
  };
  add(&place_.latitude, sizeof(place_.latitude));
  add(&place_.longitude, sizeof(place_.longitude));
  add(place_.timezone, strlen(place_.timezone));
  add(&place_.method, 1);
  add(&place_.hanafiAsr, 1);
  add(place_.adjust, sizeof(place_.adjust));
  return hash;
}

String PrayerService::path(int year) const { return "/gen/" + String(year) + ".csv"; }

bool PrayerService::fileIsCurrent(int year) const {
  File file = LittleFS.open(path(year), "r");
  if (!file) return false;
  String header = file.readStringUntil('\n');
  file.close();
  header.trim();
  return header == "#sig=" + String(signature()) + " complete=" + String(daysInYear(year));
}

bool PrayerService::generate(int year) {
  if (year < 2020 || year > 2099) return false;
  const String temporary = "/gen/new.tmp";
  File file = LittleFS.open(temporary, "w");
  if (!file) return false;
  bool ok = true;
  char line[96];
  snprintf(line, sizeof(line), "#sig=%lu complete=%d\n",
           static_cast<unsigned long>(signature()), daysInYear(year));
  ok = file.print(line) > 0;
  ok = ok && file.print("Date,Fajr,Sunrise,Dhuhr,Asr,Maghrib,Isha\n") > 0;
  for (int m = 1; ok && m <= 12; ++m) {
    for (int d = 1; ok && d <= monthLength(year, m); ++d) {
      PrayerDay day{};
      if (!compute(year * 10000 + m * 100 + d, day)) continue;
      snprintf(line, sizeof(line), "%04d-%02d-%02d,%02d:%02d,%02d:%02d,%02d:%02d,%02d:%02d,%02d:%02d,%02d:%02d\n",
               year, m, d, day.fajrMinute / 60, day.fajrMinute % 60,
               day.sunriseMinute / 60, day.sunriseMinute % 60,
               day.dhuhrMinute / 60, day.dhuhrMinute % 60, day.asrMinute / 60, day.asrMinute % 60,
               day.maghribMinute / 60, day.maghribMinute % 60, day.ishaMinute / 60, day.ishaMinute % 60);
      ok = file.print(line) > 0;
    }
    yield();
  }
  file.close();
  // Rename only a complete file, so a power cut cannot leave half a year.
  if (ok) {
    LittleFS.remove(path(year));
    ok = LittleFS.rename(temporary, path(year));
  }
  if (!ok) LittleFS.remove(temporary);
  if (year == cachedYear_) { cachedYear_ = 0; year_.clear(); }
  Serial.printf("[prayer] %d: %s\n", year, ok ? "file created" : "could not write file (times are still calculated)");
  return ok;
}

bool PrayerService::readYear(int year) {
  if (!fileIsCurrent(year)) return false;
  File file = LittleFS.open(path(year), "r");
  if (!file) return false;
  year_.clear();
  year_.reserve(366);
  while (file.available()) {
    String line = file.readStringUntil('\n');
    int y, m, d, v[12];
    if (sscanf(line.c_str(), "%d-%d-%d,%d:%d,%d:%d,%d:%d,%d:%d,%d:%d,%d:%d", &y, &m, &d,
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11]) != 15) continue;
    auto at = [&](int i) { return clampMinute(v[2 * i] * 60 + v[2 * i + 1]); };
    PrayerDay day{};
    day.dateKey = y * 10000 + m * 100 + d;
    day.fajrMinute = at(0); day.sunriseMinute = at(1); day.dhuhrMinute = at(2);
    day.asrMinute = at(3); day.maghribMinute = at(4); day.ishaMinute = at(5);
    year_.push_back(day);
  }
  file.close();
  cachedYear_ = year;
  return !year_.empty();
}

bool PrayerService::find(int32_t dateKey, PrayerDay &out) {
  if (Config::USE_PREMADE_CSV) return csv_.find(dateKey, out);
  const int year = dateKey / 10000;
  if (year != cachedYear_ && year != failedYear_ && year >= 2020 && year <= 2099) {
    if (!readYear(year) && !(generate(year) && readYear(year))) failedYear_ = year;
  }
  if (year == cachedYear_) {
    for (const PrayerDay &day : year_) {
      if (day.dateKey == dateKey) { out = day; return true; }
    }
  }
  return compute(dateKey, out); // Works even if the file system is broken.
}

bool PrayerService::maintain(int currentYear) {
  if (Config::USE_PREMADE_CSV) return false;
  if (currentYear != checkedBase_) {
    checkedBase_ = currentYear;
    checkedYears_ = 0;
    // A new year: remove files that are in the past.
    for (int y = currentYear - 8; y < currentYear; ++y) {
      if (LittleFS.exists(path(y))) LittleFS.remove(path(y));
    }
  }
  for (uint8_t n = 0; n < Config::PRAYER_YEARS_KEPT; ++n) {
    if (checkedYears_ & (1UL << n)) continue;
    checkedYears_ |= 1UL << n;
    if (!fileIsCurrent(currentYear + n)) {
      generate(currentYear + n);
      return true;
    }
  }
  return false;
}

void PrayerService::regenerate() {
  deleteGenerated();
  checkedYears_ = 0;
}

void PrayerService::deleteGenerated() {
  for (int y = 2020; y <= 2099; ++y) {
    if (LittleFS.exists(path(y))) LittleFS.remove(path(y));
  }
  cachedYear_ = failedYear_ = 0;
  year_.clear();
}

uint8_t PrayerService::deleteOldCsv() {
  std::vector<String> names;
  File dir = LittleFS.open("/");
  if (!dir || !dir.isDirectory()) return 0;
  for (File entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    String name = entry.name();
    if (!entry.isDirectory() && name.endsWith(".csv")) names.push_back(name.startsWith("/") ? name : "/" + name);
    entry.close();
  }
  dir.close();
  uint8_t removed = 0;
  for (const String &name : names) removed += LittleFS.remove(name) ? 1 : 0;
  return removed;
}

void PrayerService::listFiles() const {
  if (Config::USE_PREMADE_CSV) Serial.printf("Source: pre-made CSV, %u dates.\n", static_cast<unsigned>(csv_.size()));
  for (int y = 2020; y <= 2099; ++y) {
    if (!LittleFS.exists(path(y))) continue;
    Serial.printf("  %s  %s\n", path(y).c_str(), fileIsCurrent(y) ? "up to date" : "old settings (will be rebuilt)");
  }
}
