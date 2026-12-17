#pragma once

#include "compiler.hpp"
#include <cstddef>
#include <vector>

namespace quesail::sql::compiler {

std::vector<QuickFix> computeSqlQuickFixes(Dialect dialect,
                                           const std::string &source,
                                           const Compilation &compilation,
                                           const CatalogSnapshot *catalog,
                                           const NameResolutionContext &names,
                                           std::size_t cursor = std::string::npos);

} // namespace quesail::sql::compiler
