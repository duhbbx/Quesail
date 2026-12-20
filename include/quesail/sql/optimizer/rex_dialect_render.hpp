// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/rex.hpp"
#include <functional>
#include <string>

namespace quesail::sql::optimizer {

// Renders a Rex expression into target-dialect SQL using OptimizerDialectPolicy.
std::string renderRexDialectSql(
    const RexArena &arena, RexId id, const OptimizerDialectPolicy &policy,
    const std::function<std::string(std::size_t)> &resolveInput,
    const std::function<std::string(ExpressionRef)> &renderModelFallback);

} // namespace quesail::sql::optimizer
