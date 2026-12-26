// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/compilation.hpp"

namespace quesail::sql::compiler {
inline bool oracleDirectedRounding(std::string_view name) {
  return name == "CEIL" || name == "FLOOR";
}
inline bool oracleRounding(std::string_view name) {
  return name == "TRUNC" || name == "ROUND" || oracleDirectedRounding(name);
}
inline bool oracleMonthFunction(std::string_view name) {
  return name == "ADD_MONTHS" || name == "LAST_DAY" || name == "MONTHS_BETWEEN";
}

// These are date format strings, not keywords. In particular DAY is a
// territory-dependent start of week, whereas DD denotes a calendar day.
enum class OracleDateUnit {
  Century, Year, IsoYear, Quarter, Month, YearWeek, IsoWeek, MonthWeek,
  Day, TerritoryWeek, Hour, Minute
};
struct OracleDateModel {
  std::string_view text;
  OracleDateUnit unit;
};
inline constexpr OracleDateModel oracleDateModels[] = {
    {"CC", OracleDateUnit::Century}, {"SCC", OracleDateUnit::Century},
    {"YYYY", OracleDateUnit::Year}, {"SYYYY", OracleDateUnit::Year}, {"YEAR", OracleDateUnit::Year},
    {"SYEAR", OracleDateUnit::Year}, {"YYY", OracleDateUnit::Year}, {"YY", OracleDateUnit::Year},
    {"Y", OracleDateUnit::Year}, {"IYYY", OracleDateUnit::IsoYear}, {"IYY", OracleDateUnit::IsoYear},
    {"IY", OracleDateUnit::IsoYear}, {"I", OracleDateUnit::IsoYear}, {"Q", OracleDateUnit::Quarter},
    {"MONTH", OracleDateUnit::Month}, {"MON", OracleDateUnit::Month}, {"MM", OracleDateUnit::Month},
    {"RM", OracleDateUnit::Month}, {"WW", OracleDateUnit::YearWeek}, {"IW", OracleDateUnit::IsoWeek},
    {"W", OracleDateUnit::MonthWeek}, {"DDD", OracleDateUnit::Day}, {"DD", OracleDateUnit::Day},
    {"J", OracleDateUnit::Day}, {"DAY", OracleDateUnit::TerritoryWeek}, {"DY", OracleDateUnit::TerritoryWeek},
    {"D", OracleDateUnit::TerritoryWeek}, {"HH", OracleDateUnit::Hour}, {"HH12", OracleDateUnit::Hour},
    {"HH24", OracleDateUnit::Hour}, {"MI", OracleDateUnit::Minute}};

SqlType oracleCalendarType(Compilation &, const ModelStatement &, const ModelExpression &,
                           const std::vector<SqlType> &, std::string_view);
std::optional<int> compareOracleRounding(const ModelProgram &, const ModelStatement &,
                                          const ModelExpression &, const ModelExpression &);
std::optional<std::string> oracleRoundedNumber(const ModelProgram &, const ModelStatement &, const ModelExpression &);
std::optional<std::string> oracleCalendarDate(const ModelProgram &, const ModelStatement &, const ModelExpression &);
} // namespace quesail::sql::compiler
