// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/model_ir.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

/**
 * Lightweight value-domain refinement inferred from conjunctive WHERE,
 * INNER JOIN ON, and enclosing CASE WHEN guards.
 */
struct ValueDomain {
  bool nonNull = false;
  std::optional<std::int64_t> minInt;
  std::optional<std::int64_t> maxInt;
  bool minInclusive = true;
  bool maxInclusive = true;
  bool excludesZero = false;
  std::optional<std::size_t> maxStringLen;
  std::vector<std::string> allowedEnumValues;
  bool contradiction = false;

  void intersectWith(const ValueDomain &other);
  bool excludesInt(std::int64_t value) const noexcept;
  bool excludesString(std::string_view value) const noexcept;
  bool provesIntEqual(std::int64_t value) const noexcept;
  bool isZeroPossible() const noexcept;
};

enum class RefinementIssueKind {
  ImplicitCastIndexKill,
  DivisionByZeroRisk,
  StringTruncationRisk,
  DecimalPrecisionOverflow,
  NotNullViolation,
  DeadBranchOrTautology,
  UnionBranchTypeMismatch
};

struct RefinementIssue {
  RefinementIssueKind kind = RefinementIssueKind::ImplicitCastIndexKill;
  DiagnosticSeverity severity = DiagnosticSeverity::Warning;
  std::string ruleId;
  SourceRange range;
  std::string message;
  std::optional<TextEdit> suggestedFix;
  std::string fixTitle;
};

struct RefinementAnalysisResult {
  std::vector<RefinementIssue> issues;
  std::size_t analyzedQueries = 0;
  std::size_t refinedColumns = 0;
};

/**
 * Runs lightweight refinement-type and value-domain checks over a compiled
 * ModelProgram without requiring legacy AST nodes or external dependencies.
 */
RefinementAnalysisResult analyzeRefinementTypes(
    const ModelProgram &program,
    const CatalogSnapshot *catalog = nullptr,
    std::string_view sourceSql = {});

} // namespace quesail::sql::compiler
