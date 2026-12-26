// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"

namespace quesail::sql::optimizer {

/**
 * Calcite-inspired multi-block RelToSql folder.
 * Flattens multi-table JOIN chains into clean single-level FROM lists while
 * inserting minimal subquery/CTE boundaries only when SQL semantics require them
 * (set operations, CTEs, window functions, Filter over Limit/Aggregate).
 */
compiler::GeneratedSql renderMultiBlockRelSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options = {});

/**
 * Unified RelToSql entry point combining the readable multi-block renderer with
 * the canonical nested-subquery fallback for exact PostgreSQL and complex plans.
 */
compiler::GeneratedSql renderUnifiedRelSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options = {},
    PlanSqlStyle style = PlanSqlStyle::Auto);

} // namespace quesail::sql::optimizer
