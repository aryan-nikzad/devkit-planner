#include "prayer_calc.h"
#include <math.h>

namespace PrayerCalc {
const Method METHODS[METHOD_COUNT] = {
  {"tehran",  "Tehran, Institute of Geophysics", 17.7, 14.0, 4.5, 0},
  {"jafari",  "Jafari (Shia Ithna-Ashari)",      16.0, 14.0, 4.0, 0},
  {"mwl",     "Muslim World League",             18.0, 17.0, 0.0, 0},
  {"isna",    "ISNA (North America)",            15.0, 15.0, 0.0, 0},
  {"egypt",   "Egyptian General Authority",      19.5, 17.5, 0.0, 0},
  {"karachi", "University of Karachi",           18.0, 18.0, 0.0, 0},
  {"makkah",  "Umm al-Qura, Makkah",             18.5, 0.0,  0.0, 90},
};

namespace {
constexpr double DEG = 3.14159265358979323846 / 180.0;

double fixRange(double value, double range) {
  value = fmod(value, range);
  return value < 0 ? value + range : value;
}

double julianDay(int y, int m, int d) {
  if (m <= 2) { y -= 1; m += 12; }
  const double a = floor(y / 100.0);
  return floor(365.25 * (y + 4716)) + floor(30.6001 * (m + 1)) + d + 2 - a + floor(a / 4) - 1524.5;
}

void sunPosition(double jd, double &declination, double &equationOfTime) {
  const double d = jd - 2451545.0;
  const double g = fixRange(357.529 + 0.98560028 * d, 360);
  const double q = fixRange(280.459 + 0.98564736 * d, 360);
  const double l = fixRange(q + 1.915 * sin(g * DEG) + 0.020 * sin(2 * g * DEG), 360);
  const double e = 23.439 - 0.00000036 * d;
  const double ra = atan2(cos(e * DEG) * sin(l * DEG), cos(l * DEG)) / DEG / 15.0;
  equationOfTime = q / 15.0 - fixRange(ra, 24);
  declination = asin(sin(e * DEG) * sin(l * DEG)) / DEG;
}

double solarNoon(double jd, double portion) {
  double dec, eqt;
  sunPosition(jd + portion, dec, eqt);
  return fixRange(12.0 - eqt, 24);
}

// Solar hours when the sun is `angle` degrees below the horizon.
bool angleTime(double angle, double portion, bool morning, double jd, double lat, double &out) {
  double dec, eqt;
  sunPosition(jd + portion, dec, eqt);
  const double denominator = cos(dec * DEG) * cos(lat * DEG);
  if (fabs(denominator) < 1e-12) return false;
  const double c = (-sin(angle * DEG) - sin(dec * DEG) * sin(lat * DEG)) / denominator;
  if (c < -1.0 || c > 1.0) return false;
  const double hours = acos(c) / DEG / 15.0;
  out = solarNoon(jd, portion) + (morning ? -hours : hours);
  return true;
}

int toMinutes(bool valid, double hours) {
  return valid ? static_cast<int>(floor(hours * 60.0 + 0.5)) : -1;
}
}

Times calculate(int year, int month, int day, const Params &p) {
  const Method &m = METHODS[p.method < METHOD_COUNT ? p.method : 0];
  const double jd = julianDay(year, month, day) - p.longitude / 360.0;
  const double toCivil = p.utcOffsetHours - p.longitude / 15.0;
  const double lat = p.latitude;

  double fajr = 0, sunrise = 0, asr = 0, sunset = 0, maghrib = 0, isha = 0;
  bool hasFajr = false, hasSunrise = false, hasAsr = false, hasSunset = false,
       hasMaghrib = false, hasIsha = false;
  const double dhuhr = solarNoon(jd, 0.5);

  hasSunrise = angleTime(0.833, 6.0 / 24, true, jd, lat, sunrise);
  hasSunset = angleTime(0.833, 18.0 / 24, false, jd, lat, sunset);
  hasFajr = angleTime(m.fajrAngle, 5.0 / 24, true, jd, lat, fajr);
  {
    double dec, eqt;
    sunPosition(jd + 13.0 / 24, dec, eqt);
    const double altitude = -atan(1.0 / ((p.hanafiAsr ? 2.0 : 1.0) + tan(fabs(lat - dec) * DEG))) / DEG;
    hasAsr = angleTime(altitude, 13.0 / 24, false, jd, lat, asr);
  }
  if (m.maghribAngle > 0) hasMaghrib = angleTime(m.maghribAngle, 18.0 / 24, false, jd, lat, maghrib);
  else { hasMaghrib = hasSunset; maghrib = sunset; }
  if (m.ishaDelayMin <= 0) hasIsha = angleTime(m.ishaAngle, 18.0 / 24, false, jd, lat, isha);

  // High latitudes ("angle based"): twilight may be missing or unreasonably
  // long, so limit it to angle/60 of the night.
  if (hasSunrise && hasSunset) {
    const double night = fixRange(sunrise - sunset, 24);
    const double fajrMax = night * m.fajrAngle / 60.0;
    if (!hasFajr || sunrise - fajr > fajrMax) { fajr = sunrise - fajrMax; hasFajr = true; }
    if (m.ishaDelayMin <= 0) {
      const double ishaMax = night * m.ishaAngle / 60.0;
      if (!hasIsha || isha - sunset > ishaMax) { isha = sunset + ishaMax; hasIsha = true; }
    }
    if (m.maghribAngle > 0) {
      const double maghribMax = night * m.maghribAngle / 60.0;
      if (!hasMaghrib || maghrib - sunset > maghribMax) { maghrib = sunset + maghribMax; hasMaghrib = true; }
    }
  }
  if (m.ishaDelayMin > 0 && hasMaghrib) { isha = maghrib + m.ishaDelayMin / 60.0; hasIsha = true; }

  return Times{toMinutes(hasFajr, fajr + toCivil), toMinutes(hasSunrise, sunrise + toCivil),
               toMinutes(true, dhuhr + toCivil), toMinutes(hasAsr, asr + toCivil),
               toMinutes(hasSunset, sunset + toCivil), toMinutes(hasMaghrib, maghrib + toCivil),
               toMinutes(hasIsha, isha + toCivil)};
}
}
