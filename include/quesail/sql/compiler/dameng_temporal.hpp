// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/types.hpp"
#include <array>
#include <string_view>

namespace quesail::sql::compiler {
inline constexpr std::array<std::string_view, 8> damengExtractFields{
    "YEAR", "MONTH", "DAY", "HOUR", "MINUTE", "SECOND", "TIMEZONE_HOUR", "TIMEZONE_MINUTE"};
inline bool damengExtractField(std::string_view name) {
  // WEEK belongs to compatibility mode 4. Accept its grammar, but keep
  // the session requirement visible in completion and avoid folding it.
  if (name == "WEEK") return true;
  for (auto field : damengExtractFields) if (field == name) return true;
  return false;
}

// DM8 date functions use a different vocabulary from EXTRACT. Keep the
// source spelling in the AST and IR for diagnostics and native printing.
struct DamengDatePart {
  std::string_view spelling, unit;
};
inline constexpr DamengDatePart damengDateParts[]{
    {"YEAR","YEAR"}, {"YYYY","YEAR"}, {"YY","YEAR"}, {"SQL_TSI_YEAR","YEAR"},
    {"MONTH","MONTH"}, {"MM","MONTH"}, {"M","MONTH"}, {"SQL_TSI_MONTH","MONTH"},
    {"DAY","DAY"}, {"DD","DAY"}, {"D","DAY"}, {"SQL_TSI_DAY","DAY"},
    {"HOUR","HOUR"}, {"HH","HOUR"}, {"SQL_TSI_HOUR","HOUR"},
    {"MINUTE","MINUTE"}, {"MI","MINUTE"}, {"N","MINUTE"}, {"SQL_TSI_MINUTE","MINUTE"},
    {"SECOND","SECOND"}, {"S","SECOND"}, {"SS","SECOND"}, {"SQL_TSI_SECOND","SECOND"},
    {"MILLISECOND","MILLISECOND"}, {"MS","MILLISECOND"}, {"SQL_TSI_FRAC_SECOND","MILLISECOND"},
    {"MICROSECOND","MICROSECOND"}, {"US","MICROSECOND"},
    {"QUARTER","QUARTER"}, {"QQ","QUARTER"}, {"Q","QUARTER"}, {"SQL_TSI_QUARTER","QUARTER"},
    {"DAYOFYEAR","DAYOFYEAR"}, {"DY","DAYOFYEAR"}, {"Y","DAYOFYEAR"},
    {"WEEK","WEEK"}, {"WK","WEEK"}, {"WW","WEEK"}, {"SQL_TSI_WEEK","WEEK"},
    {"WEEKDAY","WEEKDAY"}, {"DW","WEEKDAY"}};
inline std::string_view damengDatePart(std::string_view name) {
  for (const auto &part : damengDateParts)
    if (part.spelling == name) return part.unit;
  return {};
}
inline bool damengDateShift(std::string_view name) {
  return name == "ADD_DAYS" || name == "ADD_WEEKS" || name == "ADD_MONTHS";
}
inline bool damengDateFunction(std::string_view name) {
  return name == "DATEADD" || name == "DATEDIFF" || name == "BIGDATEDIFF" ||
         name == "TIMESTAMPADD" || name == "TIMESTAMPDIFF" || damengDateShift(name) ||
         name == "DATEPART" || name == "DATE_PART";
}

// Keep calendar fields separate. No host clock, timezone, or epoch conversion
// should be involved when checking a civil timestamp.
struct DamengTemporalLiteral {
  std::array<int, 7> fields{}; // year through second, then nanoseconds
  int precision = 0;
  bool zoned = false;
  bool portable = false;
  std::string_view error;
};

DamengTemporalLiteral inspectDamengTemporalLiteral(TypeFamily, std::string_view);

struct ModelProgram;
struct ModelExpression;
// A missing result means the literal needs calendar, rounding or zone
// semantics outside the common exact subset.
std::optional<DamengTemporalLiteral> portableDamengTemporalLiteral(const ModelProgram &, const ModelExpression &);
struct ModelStatement;
std::optional<DamengTemporalLiteral> damengTemporalValue(const ModelProgram &, const ModelStatement &,
                                                        const ModelExpression &);
// Order of operands for (later date - earlier date), not chronological
// order. The native two-argument spelling reverses the three-argument one.
struct DamengDayDifference {
  std::uint32_t minuend, subtrahend;
};
std::optional<DamengDayDifference> damengDayDifference(const ModelProgram &, const ModelStatement &,
                                                       const ModelExpression &);
// Signed distance before narrowing to the function's declared result.
std::optional<std::int64_t> damengDistance(const ModelProgram &, const ModelStatement &,
                                          const ModelExpression &);
std::optional<std::int64_t> damengCalendarInteger(const ModelProgram &, const ModelStatement &,
                                                 const ModelExpression &);
} // namespace quesail::sql::compiler
