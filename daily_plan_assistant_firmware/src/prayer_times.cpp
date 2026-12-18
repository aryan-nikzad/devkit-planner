#include "prayer_times.h"
#include "config.h"
#include <LittleFS.h>
#include <algorithm>

namespace {
String lowerTrim(String value) {
  value.trim();
  value.toLowerCase();
  return value;
}

bool parseDateValue(String value, int32_t &key) {
  value.trim();
  value.replace("\r", "");
  if (value.startsWith("\xEF\xBB\xBF")) value.remove(0, 3);

  char separator = value.indexOf('-') >= 0 ? '-' : '/';
  int first = value.indexOf(separator);
  int second = first >= 0 ? value.indexOf(separator, first + 1) : -1;
  if (first < 1 || second < 0) return false;

  int a = value.substring(0, first).toInt();
  int b = value.substring(first + 1, second).toInt();
  int c = value.substring(second + 1).toInt();

  int year = 0, month = 0, day = 0;
  if (a >= 1900) {              // YYYY-MM-DD
    year = a; month = b; day = c;
  } else if (separator == '-') { // uploaded raw file: DD-MM-YYYY
    day = a; month = b; year = c;
  } else {                      // example table: M/D/YYYY
    month = a; day = b; year = c;
  }

  if (year < 2020 || year > 2050 || month < 1 || month > 12 || day < 1 || day > 31) return false;
  static const uint8_t monthDays[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  uint8_t maxDay = monthDays[month - 1];
  bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
  if (month == 2 && leap) maxDay = 29;
  if (day > maxDay) return false;

  key = year * 10000 + month * 100 + day;
  return true;
}

bool parseTimeValue(String value, uint16_t &minuteOfDay) {
  value.trim();
  int colon = value.indexOf(':');
  if (colon < 1) return false;
  int hour = value.substring(0, colon).toInt();
  int minute = value.substring(colon + 1).toInt();
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
  minuteOfDay = static_cast<uint16_t>(hour * 60 + minute);
  return true;
}

void splitCsvLine(const String &line, std::vector<String> &fields) {
  fields.clear();
  String item;
  bool quoted = false;
  for (size_t i = 0; i < line.length(); ++i) {
    char ch = line[i];
    if (ch == '"') {
      if (quoted && i + 1 < line.length() && line[i + 1] == '"') {
        item += '"';
        ++i;
      } else {
        quoted = !quoted;
      }
    } else if (ch == ',' && !quoted) {
      fields.push_back(item);
      item = "";
    } else {
      item += ch;
    }
  }
  fields.push_back(item);
}
}

bool PrayerTimesStore::parseFile(const String &path) {
  File file = LittleFS.open(path, "r");
  if (!file) {
    Serial.printf("[prayer] Cannot open %s\n", path.c_str());
    return false;
  }

  String headerLine = file.readStringUntil('\n');
  headerLine.replace("\r", "");
  if (headerLine.startsWith("\xEF\xBB\xBF")) headerLine.remove(0, 3);

  std::vector<String> headers;
  splitCsvLine(headerLine, headers);
  int dateCol = -1, fajrCol = -1, dhuhrCol = -1, maghribCol = -1;
  for (size_t i = 0; i < headers.size(); ++i) {
    String h = lowerTrim(headers[i]);
    if (h == "date") dateCol = i;
    else if (h == "fajr") fajrCol = i;
    else if (h == "dhuhr") dhuhrCol = i;
    else if (h == "maghrib") maghribCol = i;
  }

  if (dateCol < 0 || fajrCol < 0 || dhuhrCol < 0 || maghribCol < 0) {
    Serial.printf("[prayer] Required columns missing in %s\n", path.c_str());
    file.close();
    return false;
  }

  size_t accepted = 0;
  size_t rejected = 0;
  std::vector<String> fields;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;
    splitCsvLine(line, fields);
    int highest = std::max(std::max(dateCol, fajrCol), std::max(dhuhrCol, maghribCol));
    if (static_cast<int>(fields.size()) <= highest) { ++rejected; continue; }

    PrayerDay day{};
    if (!parseDateValue(fields[dateCol], day.dateKey) ||
        !parseTimeValue(fields[fajrCol], day.fajrMinute) ||
        !parseTimeValue(fields[dhuhrCol], day.dhuhrMinute) ||
        !parseTimeValue(fields[maghribCol], day.maghribMinute)) {
      ++rejected;
      continue;
    }
    days_.push_back(day);
    ++accepted;
  }
  file.close();
  Serial.printf("[prayer] %s: %u records accepted, %u rejected\n",
                path.c_str(), static_cast<unsigned>(accepted), static_cast<unsigned>(rejected));
  return accepted > 0;
}

bool PrayerTimesStore::load() {
  days_.clear();
  loaded_ = false;

  // PlatformIO packages the prayer database as flat files in LittleFS root.
  // Scan all CSV files so additional years can be added without code changes.
  File dir = LittleFS.open("/");
  if (!dir || !dir.isDirectory()) {
    Serial.println("[prayer] Cannot open LittleFS root directory.");
    return false;
  }

  size_t files = 0;
  File entry = dir.openNextFile();
  while (entry) {
    String name = String(entry.name());
    bool isDir = entry.isDirectory();
    entry.close();

    if (!isDir && name.endsWith(".csv")) {
      if (!name.startsWith("/")) name = "/" + name;
      if (parseFile(name)) ++files;
    }
    entry = dir.openNextFile();
  }
  dir.close();

  std::stable_sort(days_.begin(), days_.end(), [](const PrayerDay &a, const PrayerDay &b) {
    return a.dateKey < b.dateKey;
  });

  auto newEnd = std::unique(days_.begin(), days_.end(), [](const PrayerDay &a, const PrayerDay &b) {
    if (a.dateKey == b.dateKey) {
      Serial.printf("[prayer] Duplicate date %ld; keeping first record\n", static_cast<long>(a.dateKey));
      return true;
    }
    return false;
  });
  days_.erase(newEnd, days_.end());
  loaded_ = !days_.empty();
  Serial.printf("[prayer] Loaded %u yearly CSV file(s), %u unique date(s)\n",
                static_cast<unsigned>(files), static_cast<unsigned>(days_.size()));
  return loaded_;
}

bool PrayerTimesStore::find(int32_t dateKey, PrayerDay &out) const {
  if (!loaded_) return false;
  auto it = std::lower_bound(days_.begin(), days_.end(), dateKey,
    [](const PrayerDay &day, int32_t key) { return day.dateKey < key; });
  if (it == days_.end() || it->dateKey != dateKey) return false;
  out = *it;
  return true;
}
