// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace quesail::sql::compiler {
// The single-interval grammar is narrower than INTERVAL or EXTRACT.
// MySQL 8.4 lex.h registers eight SQL_TSI aliases, none for MICROSECOND.
struct MySqlDatePart {
  std::string_view spelling, unit;
};
inline constexpr MySqlDatePart mySqlDateParts[]{
    {"YEAR","YEAR"}, {"QUARTER","QUARTER"}, {"MONTH","MONTH"}, {"WEEK","WEEK"},
    {"DAY","DAY"}, {"HOUR","HOUR"}, {"MINUTE","MINUTE"}, {"SECOND","SECOND"},
    {"MICROSECOND","MICROSECOND"}, {"SQL_TSI_YEAR","YEAR"}, {"SQL_TSI_QUARTER","QUARTER"},
    {"SQL_TSI_MONTH","MONTH"}, {"SQL_TSI_WEEK","WEEK"}, {"SQL_TSI_DAY","DAY"},
    {"SQL_TSI_HOUR","HOUR"}, {"SQL_TSI_MINUTE","MINUTE"}, {"SQL_TSI_SECOND","SECOND"}};
inline std::string_view mySqlDatePart(std::string_view spelling) {
  for (const auto &part : mySqlDateParts)
    if (part.spelling == spelling) return part.unit;
  return {};
}
inline bool mySqlDateFunction(std::string_view name) {
  return name == "TIMESTAMPADD" || name == "TIMESTAMPDIFF" || name == "DATEDIFF";
}

struct ModelProgram;
struct ModelStatement;
struct ModelExpression;
struct SqlType;
std::string_view mySqlCalendarLiteralIssue(const ModelExpression &);
std::optional<std::int64_t> mySqlCalendarInteger(const ModelProgram &, const ModelStatement &,
                                                 const ModelExpression &);
std::optional<std::string> mySqlCalendarDate(const ModelProgram &, const ModelStatement &,
                                             const ModelExpression &);
SqlType mySqlTimestampAddType(std::string_view unit, const SqlType &offset, const SqlType &source);
} // namespace quesail::sql::compiler
