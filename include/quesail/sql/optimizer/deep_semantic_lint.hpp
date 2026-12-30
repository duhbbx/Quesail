// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct TargetEngineVersion {
  int major = 8;
  int minor = 0;
  int patch = 36;
};

struct DeepLintOptions {
  TargetEngineVersion engineVersion;
  bool checkImplicitCastIndexKill = true;
  bool checkNonSargableRange = true;
  bool checkJoinFanout = true;
  bool checkDdlTableLock = true;
};

/**
 * Deep semantic SQL linter with concrete one-click Quick Fixes:
 *   - V16_LINT_IMPLICIT_CAST_INDEX_KILL (type mismatch defeating indexes)
 *   - V16_LINT_NONSARGABLE_RANGE (YEAR/DATE/arithmetic wrapping indexed column)
 *   - V16_LINT_JOIN_FANOUT (1:N / N:M join combined with aggregates)
 *   - V16_LINT_DDL_TABLE_LOCK (version-sensitive locking DDL hazards)
 */
std::vector<compiler::Diagnostic> runDeepSemanticLint(
    compiler::DialectProfile profile,
    std::string_view sql,
    const compiler::CatalogSnapshot *catalog = nullptr,
    const compiler::NameResolutionContext &ctx = {},
    const DeepLintOptions &options = {});

} // namespace quesail::sql::optimizer
