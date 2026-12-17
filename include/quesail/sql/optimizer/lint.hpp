#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {

struct LintOptions {
  bool enabled = true;
  std::unordered_set<std::string> disabledRules;
  std::size_t maxDiagnostics = 64;
};

std::vector<compiler::Diagnostic> lintSql(compiler::Dialect dialect,
                                          const std::string &source,
                                          const compiler::Compilation &compilation,
                                          const compiler::CatalogSnapshot *catalog = nullptr,
                                          const compiler::NameResolutionContext &names = {},
                                          const LintOptions &options = {});

std::optional<std::string> formatColumnLineage(const compiler::ModelStatement &stmt,
                                               std::size_t projectionIndex,
                                               const compiler::ModelProgram &program);

} // namespace quesail::sql::optimizer
