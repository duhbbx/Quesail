// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/sql_generator.hpp"
#include "optimizer.hpp"
#include "dialect_policy.hpp"

namespace quesail::sql::optimizer {

enum class PlanSqlStyle {
  Auto,              // Prefer flat multi-block RelToSql; fall back to canonical PlanRenderer
  MultiBlockOnly,    // Flat multi-block RelToSql only
  CanonicalSubquery  // Legacy canonical nested-subquery PlanRenderer
};

// Serialize a selected logical root to target dialect SQL (PostgreSQL, MySQL,
// SQLite, Oracle, SQL Server). Scan bindings must come from the destination
// database's current schema, and the SQL must run in the same name-resolution
// context. Unsupported plans return diagnostics with an empty SQL string.
compiler::GeneratedSql generatePlanSql(const LogicalPlan &, RelId root,
                                       compiler::DialectProfile target,
                                       compiler::GenerationOptions options,
                                       PlanSqlStyle style);
compiler::GeneratedSql generatePlanSql(const LogicalPlan &, RelId root,
                                       compiler::GenerationOptions = {});
compiler::GeneratedSql generatePlanSql(const LogicalPlan &, RelId root,
                                       compiler::DialectProfile target,
                                       compiler::GenerationOptions = {});
// Prefer a distinct, serializable logical root chosen by the cost planner.
// Otherwise render the heuristic root. Physical choices inside that root
// (such as an index scan) still belong to the native database planner.
compiler::GeneratedSql generatePlanSql(const OptimizationResult &,
                                       compiler::DialectProfile target,
                                       compiler::GenerationOptions options,
                                       PlanSqlStyle style);
compiler::GeneratedSql generatePlanSql(const OptimizationResult &,
                                       compiler::GenerationOptions = {});
compiler::GeneratedSql generatePlanSql(const OptimizationResult &,
                                       compiler::DialectProfile target,
                                       compiler::GenerationOptions = {});
}
