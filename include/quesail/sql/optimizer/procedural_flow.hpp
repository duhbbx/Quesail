// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <string_view>
#include <vector>

namespace quesail::sql::cst {
struct GreenNode;
}

namespace quesail::sql::optimizer {

/**
 * CFG and dataflow static analyzer over compiled procedural SQL routines
 * (PL/SQL, T-SQL, PL/pgSQL, MySQL/MariaDB, Dameng, Firebird).
 * Produces QSQL041-QSQL044:
 *   - lint.proc_unused_variable (QSQL041)
 *   - lint.proc_uninitialized_variable (QSQL042)
 *   - lint.proc_unreachable_code (QSQL043)
 *   - lint.proc_unclosed_cursor (QSQL044)
 */
std::vector<compiler::Diagnostic> analyzeProceduralFlow(
    const compiler::RoutineCompilation &rc,
    std::string_view source,
    const LintOptions &opts = {});

std::vector<compiler::Diagnostic> analyzeProceduralCst(
    const cst::GreenNode &root,
    std::string_view source,
    const LintOptions &opts = {});

std::vector<compiler::Diagnostic> analyzeProceduralMemberFlow(
    const compiler::RoutineCompilation &rc,
    std::size_t declarationIndex,
    std::string_view source,
    const LintOptions &opts = {});

std::vector<compiler::Diagnostic> analyzeProceduralSql(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &langOpts = {},
    const compiler::CatalogSnapshot *catalog = nullptr,
    const compiler::NameResolutionContext &names = {},
    const LintOptions &opts = {});

} // namespace quesail::sql::optimizer
