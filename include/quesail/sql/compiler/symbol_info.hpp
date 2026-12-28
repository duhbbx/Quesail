// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "compilation.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class SqlSymbolKind {
  None, Table, View, Cte, Alias, Column, Function, Parameter,
  Procedure, Trigger, Package, Schema, Database,
  Variable, Constant, Cursor, Sequence, Index, Event, Type
};

struct SymbolColumnInfo {
  std::string name;
  std::string type;
  bool notNull = false;
  bool primaryKey = false;
  std::string defaultValue;
  std::string comment;
};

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
  bool temporary = false;
  std::string ownerDatabase;
  std::string ownerSchema;
  std::string ownerRelation;
  std::string ownerKind;
  bool isPrimaryKey = false;
  bool nullabilityKnown = false;
  bool isNotNull = false;
  bool flowNonNull = false;
  std::vector<SymbolColumnInfo> columns;
};

SymbolInfo inspectSqlSymbol(Dialect dialect,
                            const std::string &source,
                            const Compilation &compilation,
                            const CatalogSnapshot *catalog,
                            const NameResolutionContext &names,
                            std::size_t offset);

SymbolInfo inspectSqlSymbolInScript(Dialect dialect,
                                    const std::string &source,
                                    const LanguageOptions &options,
                                    const CatalogSnapshot *catalog,
                                    const NameResolutionContext &names,
                                    std::size_t offset);

struct SymbolOccurrence {
  SourceRange range = {};
  bool isWrite = false;
};

std::vector<SourceRange> collectSymbolOccurrences(Dialect dialect,
                                                  const std::string &source,
                                                  const Compilation &compilation,
                                                  std::size_t offset);

std::vector<SymbolOccurrence> collectSymbolOccurrencesInScript(
    Dialect dialect,
    const std::string &source,
    const LanguageOptions &options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    std::size_t offset);

} // namespace quesail::sql::compiler
