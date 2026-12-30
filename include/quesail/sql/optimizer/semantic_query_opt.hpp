// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct TableCheckConstraint {
  std::string tableName;
  std::string columnName;
  std::optional<std::int64_t> minInclusive;
  std::optional<std::int64_t> maxInclusive;
  std::vector<std::string> allowedStrings;
};

struct SemanticOptConfig {
  std::vector<TableCheckConstraint> checkConstraints;
  bool eliminateRedundantFkJoins = true;
  bool pruneContradictions = true;
  bool eliminateRedundantDistinct = true;
  bool suggestSubqueryUnnesting = true;
};

enum class SemanticOptRuleKind {
  RedundantFkJoinEliminated,
  CheckContradictionPruned,
  RedundantDistinctEliminated,
  RedundantGroupByEliminated,
  CorrelatedSubqueryUnnestable
};

struct SemanticOptTransformation {
  SemanticOptRuleKind kind = SemanticOptRuleKind::RedundantFkJoinEliminated;
  std::string ruleName;
  std::string explanation;
  std::string rewrittenSqlHint;
};

struct SemanticOptReport {
  std::vector<SemanticOptTransformation> transformations;
  LogicalPlan optimizedPlan;
  std::string optimizedSql;
  bool planChanged = false;
};

/**
 * Constraint-driven Semantic Query Optimization (SQO).
 * Uses catalog PK/FK/NOT NULL/UNIQUE guarantees and optional CHECK constraints
 * to eliminate redundant FK joins, prune provably empty branches, drop
 * redundant DISTINCT/GROUP BY, and suggest correlated subquery unnesting.
 */
SemanticOptReport runSemanticQueryOptimization(
    compiler::DialectProfile profile,
    std::string_view sql,
    const compiler::CatalogSnapshot &catalog,
    const compiler::NameResolutionContext &ctx,
    const SemanticOptConfig &config = {});

const char *semanticOptRuleKindName(SemanticOptRuleKind kind) noexcept;

} // namespace quesail::sql::optimizer
