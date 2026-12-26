// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct DialectCapabilityKeyword {
  std::string_view keyword;
  const char *detail;
  int priority;
};

/**
 * Returns declarative SQL clause/operator keywords enabled by DialectSpec
 * for the given dialect profile (single source of truth shared with IR).
 */
std::vector<DialectCapabilityKeyword> dialectCapabilityKeywords(DialectProfile profile);

/**
 * Unified TypeFamily-aware priority boost for expected-type completion ranking.
 */
int scoreExpectedTypeCompatibility(ValueType expectedCat,
                                   TypeFamily expectedFam,
                                   ValueType candCat,
                                   TypeFamily candFam,
                                   bool emptyPrefix);

/**
 * Quotes an identifier using the shared DialectSpec quoting rules.
 */
std::string quoteWithDialectSpec(DialectProfile profile, std::string_view ident);

} // namespace quesail::sql::compiler
