// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "symbol_info.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

using ScopeId = std::uint32_t;
using SymbolId = std::uint32_t;

enum class ScopeKind { Script, Statement, Cte, Subquery, RoutineBlock };

enum class SymbolRole { Declaration, Read, Write, Qualifier };

struct ScopeNode {
  ScopeId id = 0;
  ScopeId parent = 0;
  ScopeKind kind = ScopeKind::Statement;
  QueryId queryId = 0;
  SourceRange range{};
};

struct SymbolDef {
  SymbolId id = 0;
  ScopeId scope = 0;
  SqlSymbolKind kind = SqlSymbolKind::None;
  std::string name;
  std::string canonicalName;
  SourceRange declarationRange{};
  QueryId ownerQuery = 0;
  std::size_t tableIndex = std::size_t(-1);
  bool isImplicit = false;
};

struct SymbolRef {
  SymbolId symbol = 0;
  ScopeId scope = 0;
  SourceRange range{};
  SymbolRole role = SymbolRole::Read;
  bool quoted = false;
};

struct RenamePlan {
  bool ok = false;
  std::string error;
  SymbolId symbol = 0;
  SqlSymbolKind kind = SqlSymbolKind::None;
  std::string oldName;
  std::string newName;
  std::vector<TextEdit> edits;
};

class SqlSymbolGraph {
public:
  static SqlSymbolGraph build(Dialect dialect,
                              const std::string &source,
                              const Compilation &compilation);

  const std::vector<ScopeNode> &scopes() const noexcept { return scopes_; }
  const std::vector<SymbolDef> &symbols() const noexcept { return symbols_; }
  const std::vector<SymbolRef> &references() const noexcept { return references_; }

  const ScopeNode *findScope(ScopeId id) const noexcept;
  const SymbolDef *findSymbol(SymbolId id) const noexcept;
  const SymbolDef *symbolAtOffset(std::size_t offset) const noexcept;
  std::vector<SymbolRef> referencesFor(SymbolId id) const;
  std::vector<const SymbolDef *> unusedSymbols() const;

private:
  std::vector<ScopeNode> scopes_;
  std::vector<SymbolDef> symbols_;
  std::vector<SymbolRef> references_;
};

RenamePlan computeSqlRenameEdits(Dialect dialect,
                                 const std::string &source,
                                 const Compilation &compilation,
                                 std::size_t offset,
                                 const std::string &newName,
                                 SqlExtension extension = SqlExtension::None);

RenamePlan computeSqlRenameEditsInScript(Dialect dialect,
                                         const std::string &source,
                                         const LanguageOptions &options,
                                         const CatalogSnapshot *catalog,
                                         const NameResolutionContext &names,
                                         std::size_t offset,
                                         const std::string &newName);

enum class SqlInlayHintKind { InsertColumn, OrderByAlias, ParameterName };

struct SqlInlayHint {
  std::size_t offset = 0; // UTF-8 byte offset
  SqlInlayHintKind kind = SqlInlayHintKind::InsertColumn;
  std::string label;
};

std::vector<SqlInlayHint> computeSqlInlayHints(Dialect dialect,
                                               std::string_view source,
                                               const Compilation &compilation,
                                               const CatalogSnapshot *catalog = nullptr);

} // namespace quesail::sql::compiler
