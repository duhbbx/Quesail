#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"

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

} // namespace quesail::sql::optimizer
