#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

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

} // namespace quesail::sql::optimizer
