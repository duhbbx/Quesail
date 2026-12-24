#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct LintOptions;

void collectOptimizerRewriteQuickFixes(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names,
    std::vector<compiler::Diagnostic> &out);

void collectSemanticTrapDiagnostics(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    std::vector<compiler::Diagnostic> &out);

void collectDorisOptimizerDiagnostics(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::Compilation &compilation,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names,
    const LintOptions &options,
    std::vector<compiler::Diagnostic> &out);

} // namespace quesail::sql::optimizer
