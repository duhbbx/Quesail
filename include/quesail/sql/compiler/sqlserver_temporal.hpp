// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

namespace quesail::sql::compiler {
struct SqlServerDateFunction {
  std::string_view name;
  unsigned arguments;
  int since;
};
inline constexpr SqlServerDateFunction sqlServerDateFunctions[]{
    {"DATEADD", 3, 0}, {"DATEDIFF", 3, 0}, {"DATEDIFF_BIG", 3, 13},
    {"DATEPART", 2, 0}, {"DATENAME", 2, 0}, {"DATETRUNC", 2, 16}};

inline const SqlServerDateFunction *sqlServerDateFunction(std::string_view name) {
  for (const auto &fn : sqlServerDateFunctions)
    if (fn.name == name) return &fn;
  return nullptr;
}

// Date parts are grammar tokens, not identifiers. Keep the original
// abbreviation in IR and only canonicalize for type checks and evaluation.
struct SqlServerDatePart {
  std::string_view spelling, unit;
  bool accepts(std::string_view function) const {
    if (unit == "TZOFFSET") return function == "DATEPART" || function == "DATENAME";
    if (unit == "ISO_WEEK") return function == "DATEPART" || function == "DATENAME" || function == "DATETRUNC";
    if (function == "DATETRUNC") return unit != "WEEKDAY" && unit != "NANOSECOND";
    return true;
  }
};
inline constexpr SqlServerDatePart sqlServerDateParts[]{
    {"YEAR","YEAR"}, {"YY","YEAR"}, {"YYYY","YEAR"},
    {"QUARTER","QUARTER"}, {"QQ","QUARTER"}, {"Q","QUARTER"},
    {"MONTH","MONTH"}, {"MM","MONTH"}, {"M","MONTH"},
    {"DAYOFYEAR","DAYOFYEAR"}, {"DY","DAYOFYEAR"}, {"Y","DAYOFYEAR"},
    {"DAY","DAY"}, {"DD","DAY"}, {"D","DAY"},
    {"WEEK","WEEK"}, {"WK","WEEK"}, {"WW","WEEK"},
    {"WEEKDAY","WEEKDAY"}, {"DW","WEEKDAY"}, {"W","WEEKDAY"},
    {"HOUR","HOUR"}, {"HH","HOUR"},
    {"MINUTE","MINUTE"}, {"MI","MINUTE"}, {"N","MINUTE"},
    {"SECOND","SECOND"}, {"SS","SECOND"}, {"S","SECOND"},
    {"MILLISECOND","MILLISECOND"}, {"MS","MILLISECOND"},
    {"MICROSECOND","MICROSECOND"}, {"MCS","MICROSECOND"},
    {"NANOSECOND","NANOSECOND"}, {"NS","NANOSECOND"},
    {"TZOFFSET","TZOFFSET"}, {"TZ","TZOFFSET"},
    {"ISO_WEEK","ISO_WEEK"}, {"ISOWK","ISO_WEEK"}, {"ISOWW","ISO_WEEK"}};
inline std::string_view sqlServerDatePart(std::string_view spelling, std::string_view function = {}) {
  for (const auto &part : sqlServerDateParts)
    if (part.spelling == spelling && (function.empty() || part.accepts(function))) return part.unit;
  return {};
}
struct ModelProgram;
struct ModelStatement;
struct ModelExpression;
// Only exact, session-independent integer results. Calendar dates are
// evaluated at midnight. No conversion through time_t or floating point.
std::optional<std::int64_t> sqlServerCalendarInteger(const ModelProgram &, const ModelStatement &,
                                                    const ModelExpression &);
std::optional<bool> sqlServerOffsetFits(const ModelStatement &, const ModelExpression &, bool bigint);
} // namespace quesail::sql::compiler
