// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "compilation.hpp"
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
