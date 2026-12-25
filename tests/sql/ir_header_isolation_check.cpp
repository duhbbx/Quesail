// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
// Compile-time isolation proof: pure IR headers MUST NOT pull in legacy Parser AST headers.
#include "quesail/sql/compiler/model_ir.hpp"
#include "quesail/sql/optimizer/cst_to_rel.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rex.hpp"

#if defined(QUESAIL_LEGACY_AST_CONTEXT_HPP_INCLUDED)
#error "Pure IR headers must not transitively include legacy_ast_context.hpp"
#endif

#if defined(QUESAIL_LEGACY_AST_EXPR_HPP_INCLUDED)
#error "Pure IR headers must not transitively include legacy_ast_expr.hpp"
#endif

bool verifyIrHeadersExcludeLegacyAst() {
  quesail::sql::compiler::ModelProgram prog;
  quesail::sql::optimizer::LogicalPlan plan;
  quesail::sql::optimizer::RexArena arena;
  return prog.empty() && plan.nodes.empty() && arena.empty();
}
