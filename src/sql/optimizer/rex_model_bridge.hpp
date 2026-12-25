#pragma once

#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

// Pure-RexId boundary bridge exposing provenance & ModelExpression queries
// without leaking ExpressionRef or modelExpression into optimizer passes.

compiler::QueryId rexQueryId(const LogicalPlan &plan, RexId id);
compiler::ExprId rexExprId(const LogicalPlan &plan, RexId id);
bool rexSameRef(const LogicalPlan &plan, RexId a, RexId b);
bool rexRefsEqual(const LogicalPlan &plan, const std::vector<RexId> &a,
                  const std::vector<RexId> &b);

const compiler::ModelExpression &rexModelExpr(const LogicalPlan &plan, RexId id);
const compiler::ModelExpression *rexTryModelExpr(const LogicalPlan &plan, RexId id);
const compiler::ModelSelect &rexModelQuery(const LogicalPlan &plan, RexId id);

// Create a lightweight ModelRef Rex node preserving exact (query, expr) provenance
// without eagerly lowering to InputRef/pure-Rex before the guarded lowering pass.
RexId rexForModelExpr(LogicalPlan &plan, compiler::QueryId query, compiler::ExprId expr,
                      const std::vector<ColumnRef> &inputs = {});
// Explicitly lower (query, expr) against inputs (guarded for PG operator shadowing),
// stamping modelRef = {query, expr} on the returned node.
RexId rexLowerModelExpr(LogicalPlan &plan, compiler::QueryId query, compiler::ExprId expr,
                        const std::vector<ColumnRef> &inputs = {});
RexId rexForChildExpr(LogicalPlan &plan, RexId parent, compiler::ExprId childExpr,
                      const std::vector<ColumnRef> &inputs = {});
RexId rexForOperand(LogicalPlan &plan, RexId parent, std::size_t operandIndex,
                    const std::vector<ColumnRef> &inputs = {});

// Pure-RexId provenance queries with fallback to RexNode metadata.
compiler::TypeId rexExprSqlType(const LogicalPlan &plan, RexId id);
compiler::SourceRange rexExprOrigin(const LogicalPlan &plan, RexId id);
compiler::ModelExprKind rexExprKind(const LogicalPlan &plan, RexId id);

std::vector<RexId> rexLowerExprList(LogicalPlan &plan, compiler::QueryId query,
                                    const std::vector<compiler::ExprId> &exprs,
                                    const std::vector<ColumnRef> &inputs = {});

// Pure-RexId helpers for updating ModelSelect::expressions cleanly (used by memo/hep/calc).
bool rexHasSubquery(const LogicalPlan &plan, RexId id);
bool rexIsSelfContained(const LogicalPlan &plan, RexId id);

} // namespace quesail::sql::optimizer
