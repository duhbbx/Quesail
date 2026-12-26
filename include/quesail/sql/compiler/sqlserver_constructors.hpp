// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/compilation.hpp"
#include <array>

namespace quesail::sql::compiler {
// These take ordinary scalar expressions, including the first argument.
// They deliberately do not use the DATEPART keyword grammar.
struct SqlServerConstructor {
  std::string_view name;
  unsigned minArgs, maxArgs;
  std::string_view result;
  bool precisionArgument;
};
inline constexpr SqlServerConstructor sqlServerConstructors[]{
    {"DATEFROMPARTS", 3, 3, "DATE", false},
    {"EOMONTH", 1, 2, "DATE", false},
    {"TIMEFROMPARTS", 5, 5, "TIME", true},
    {"DATETIMEFROMPARTS", 7, 7, "DATETIME", false},
    {"SMALLDATETIMEFROMPARTS", 5, 5, "SMALLDATETIME", false},
    {"DATETIME2FROMPARTS", 8, 8, "DATETIME2", true},
    {"DATETIMEOFFSETFROMPARTS", 10, 10, "DATETIMEOFFSET", true}};
inline const SqlServerConstructor *sqlServerConstructor(std::string_view name) {
  for (const auto &fn : sqlServerConstructors)
    if (fn.name == name) return &fn;
  return nullptr;
}

struct SqlServerCalendarValue {
  // The fraction is normalized to 100 ns ticks. Never round through
  // binary floating point or the local wall-clock time zone.
  std::array<int,7> fields{};
  std::string_view result;
  int precision = 0;
  bool isNull = false;
  bool mapsToPostgres() const;
  std::string isoText() const;
};
SqlType sqlServerConstructorType(Compilation &, const ModelStatement &, const ModelExpression &,
                                 const SqlServerConstructor &, const std::vector<SqlType> &);
struct SqlServerDateAddition {
  std::optional<SqlServerCalendarValue> exact;
  const char *error = nullptr;
  unsigned argument = 1;
};
SqlServerDateAddition sqlServerDateAdd(const ModelProgram &, const ModelStatement &, const ModelExpression &,
                                      bool bigint);
std::optional<SqlServerCalendarValue> sqlServerConstructedValue(const ModelProgram &, const ModelStatement &,
                                                               const ModelExpression &, bool bigint = false);
} // namespace quesail::sql::compiler
