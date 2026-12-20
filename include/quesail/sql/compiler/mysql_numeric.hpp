// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <string_view>

namespace quesail::sql::compiler {
// Input is a single unquoted, upper-case type token. Keep the spelling in the
// syntax tree, and use the canonical name only when interpreting its domain.
constexpr std::string_view mysqlNumericBase(std::string_view name) {
  if (name == "INT1") return "TINYINT";
  if (name == "INT2") return "SMALLINT";
  if (name == "INT3" || name == "MIDDLEINT") return "MEDIUMINT";
  if (name == "INT4") return "INT";
  if (name == "INT8") return "BIGINT";
  if (name == "FIXED") return "DECIMAL";
  if (name == "FLOAT4") return "FLOAT";
  if (name == "FLOAT8") return "DOUBLE";
  return name;
}

constexpr int mysqlIntegerBits(std::string_view name) {
  const auto base = mysqlNumericBase(name);
  if (base == "TINYINT") return 8;
  if (base == "SMALLINT") return 16;
  if (base == "MEDIUMINT") return 24;
  if (base == "INT" || base == "INTEGER") return 32;
  if (base == "BIGINT") return 64;
  return 0;
}

constexpr bool mysqlNumericColumn(std::string_view name) {
  const auto base = mysqlNumericBase(name);
  return mysqlIntegerBits(base) || base == "DECIMAL" || base == "DEC" || base == "NUMERIC" ||
         base == "DOUBLE" || base == "DOUBLE PRECISION" || base == "REAL" || base == "FLOAT";
}
} // namespace quesail::sql::compiler
