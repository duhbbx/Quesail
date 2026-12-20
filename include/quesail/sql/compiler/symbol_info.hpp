// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "compiler.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class SqlSymbolKind { None, Table, View, Cte, Alias, Column, Function, Parameter };

struct SymbolInfo {
  SqlSymbolKind kind = SqlSymbolKind::None;
  std::string name;
  std::string qualifiedName;
  std::string typeName;
  std::string detail;
  std::string documentation;
  SourceRange symbolRange = {};
  SourceRange definitionRange = {};
  bool canJumpToDefinition = false;
};

SymbolInfo inspectSqlSymbol(Dialect dialect,
                            const std::string &source,
                            const Compilation &compilation,
                            const CatalogSnapshot *catalog,
                            const NameResolutionContext &names,
                            std::size_t offset);

std::vector<SourceRange> collectSymbolOccurrences(Dialect dialect,
                                                  const std::string &source,
                                                  const Compilation &compilation,
                                                  std::size_t offset);

} // namespace quesail::sql::compiler
