// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/sql_generator.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"

namespace quesail::sql::optimizer {

// Renders a single-query-block Rel/Rex DAG as clean, flat SQL without nested
// derived-table wrappers (r1/r2/r3), supporting both catalog-bound and unbound scans.
// Returns diagnostics with empty sql when the plan shape requires full PlanRenderer.
compiler::GeneratedSql renderFlatSingleBlockSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options = {});

} // namespace quesail::sql::optimizer
