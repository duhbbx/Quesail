// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/compilation.hpp"

namespace quesail::sql::compiler {
inline bool postgresCalendarFunction(std::string_view name) {
  return name == "DATE_BIN" || name == "DATE_PART" || name == "DATE_TRUNC";
}
inline int postgresCalendarVersion(std::string_view name, std::size_t count) {
  if (name == "DATE_BIN") return 14;
  if (name == "DATE_TRUNC" && count == 3) return 12;
  return 0;
}
inline constexpr std::string_view postgresTruncationFields[]{
    "microseconds", "milliseconds", "second", "minute", "hour", "day", "week", "month",
    "quarter", "year", "decade", "century", "millennium"};
inline constexpr std::string_view postgresPartExtraFields[]{
    "dow", "isodow", "doy", "isoyear", "epoch", "julian", "timezone", "timezone_hour", "timezone_minute"};

bool postgresCalendarCall(const ModelStatement &, const ModelExpression &);
SqlType postgresCalendarType(Compilation &, const ModelStatement &, const ModelExpression &,
                             const std::vector<SqlType> &);
std::optional<std::int64_t> postgresCalendarInteger(const ModelProgram &, const ModelStatement &,
                                                    const ModelExpression &);
} // namespace quesail::sql::compiler
