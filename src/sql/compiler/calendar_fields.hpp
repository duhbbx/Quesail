#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace quesail::sql::compiler {
// Gregorian calendar only. The frontend must prove a valid, session-independent
// date before asking for either an absolute field or a boundary counter.
inline int monthLength(int year, int month) {
  constexpr int days[] = {0,31,28,31,30,31,30,31,31,30,31,30,31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  return days[month] + (month == 2 && leap);
}

inline std::optional<std::array<int,7>> gregorianDateFields(std::string_view s) {
  if (s.size() != 10 || s[4] != '-' || s[7] != '-') return {};
  std::array<int,7> f{};
  for (int i = 0; i < 10; ++i) {
    if (i == 4 || i == 7) continue;
    if (s[i] < '0' || s[i] > '9') return {};
    auto &value = f[i < 4 ? 0 : i < 7 ? 1 : 2];
    value = value * 10 + (s[i] - '0');
  }
  if (f[0] < 1000 || f[1] < 1 || f[1] > 12 || f[2] < 1 || f[2] > monthLength(f[0], f[1])) return {};
  return f;
}

inline std::optional<std::int64_t> calendarField(const std::array<int, 7> &f, std::string_view unit,
                                                  bool difference) {
  const auto ordinal = [](const std::array<int, 7> &fields) {
    constexpr int before[] = {0,0,31,59,90,120,151,181,212,243,273,304,334};
    const int year = fields[0], month = fields[1], prior = year - 1;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return prior * 365 + prior / 4 - prior / 100 + prior / 400 +
           before[month] + fields[2] + (month > 2 && leap);
  };
  if (unit == "YEAR") return f[0];
  if (unit == "MONTH") return f[1] + (difference ? f[0] * 12 : 0);
  if (unit == "QUARTER") return (f[1] - 1) / 3 + 1 + (difference ? f[0] * 4 : 0);
  if (unit == "DAY") return difference ? ordinal(f) : f[2];
  if (!difference && unit == "DAYOFYEAR") return ordinal(f) - ordinal({f[0],1,1}) + 1;
  return {}; // Do not infer week settings, string coercions or clock precision.
}

// Add Gregorian days or calendar months without normalizing through a host
// time zone. The caller selects a unit and enforces its engine's date range.
// An offset can be a signed bigint. Bound it before multiplying or adding.
inline bool shiftGregorianDate(std::array<int,7> &f, std::string_view unit, std::int64_t amount) {
  constexpr int firstMonth = 12, limit = 10000 * 12;
  if (amount < -3652058 || amount > 3652058) return false;
  int month = f[0] * 12 + f[1] - 1;
  if (unit == "DAY" || unit == "WEEK") {
    const auto dest = *calendarField(f, "DAY", true) + amount * (unit == "WEEK" ? 7 : 1);
    const auto firstDay = [](int m) { return *calendarField({m / 12, m % 12 + 1, 1}, "DAY", true); };
    if (dest < firstDay(firstMonth) || dest >= firstDay(limit)) return false;
    // At most 17 steps even for a shift across the entire date domain.
    month = firstMonth;
    int high = limit;
    while (high - month > 1) {
      const int mid = (month + high) / 2;
      if (firstDay(mid) <= dest) month = mid;
      else high = mid;
    }
    f[2] = static_cast<int>(dest - firstDay(month) + 1);
  } else if (unit == "YEAR" || unit == "QUARTER" || unit == "MONTH") {
    const auto dest = month + amount * (unit == "YEAR" ? 12 : unit == "QUARTER" ? 3 : 1);
    if (dest < firstMonth || dest >= limit) return false;
    month = static_cast<int>(dest);
    const int last = monthLength(month / 12, month % 12 + 1);
    if (f[2] > last) f[2] = last;
  } else return false;
  f[0] = month / 12;
  f[1] = month % 12 + 1;
  return true;
}
} // namespace quesail::sql::compiler
