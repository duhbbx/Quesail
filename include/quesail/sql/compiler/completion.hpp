// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "catalog.hpp"
#include "formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <unordered_map>
namespace quesail::sql::compiler {
enum class CompletionKind {
  Keyword,
  Snippet,
  Schema,
  Table,
  View,
  Column,
  Alias,
  Function,
  Procedure,
  Variable,
  RoutineParameter,
  Type,
  Database, MaterializedView, Index, Sequence, Trigger, Synonym, Package, Event, Cursor, Label, PreparedStatement, Statistic, TableGroup
};
struct CompletionItem {
  std::string label, insertText, detail;
  CompletionKind kind = CompletionKind::Keyword;
  SourceRange replacement;
  std::size_t cursor = 0, selection = 0; // UTF-8 offsets in insertText.
  int priority = 0;
  std::string comment;
};
struct CompletionProviderTrace {
  std::string providerId;
  std::string stage;
  bool claimed = false;
};
enum class AutoTableAliasMode {
  Off,
  JoinOnly,
  AlwaysDmlSource,
};
enum class TableAliasStyle {
  Initials,
  ShortPrefix,
};
struct CompletionOptions {
  LanguageOptions language;
  std::size_t maxItems = 128, maxCatalogEntries = 4096;
  bool snippets = true;
  bool columnListOnly = false; // Punctuation in a recognized list or SQL clause.
  // Contiguous new text immediately left of the caret, in UTF-8 bytes.
  // Without edit history, never split an existing name such as valid_from.
  std::size_t recentInputBytes = 0;
  // Prefer a declared relation alias in SELECT expressions even when
  // the short column name would be unambiguous.
  bool qualifyColumnsWithAlias = false;
  // Grammar-site-driven table alias generation on FROM/JOIN/MERGE/UPDATE/DELETE sources.
  AutoTableAliasMode autoTableAlias = AutoTableAliasMode::Off;
  TableAliasStyle tableAliasStyle = TableAliasStyle::Initials;
  bool tableAliasUseAs = false;
  bool tableAliasUppercase = false;
  KeywordCase keywordCase = KeywordCase::Upper;
  // Expression names only. Explicit sequence members and DDL targets stay available.
  bool suggestSequenceNames = true;
  // Automatic popups must leave Enter available when naming a new alias.
  bool automatic = false;
  // Record which CompletionProvider stage claimed the completion site.
  bool enableTrace = false;
  // Optional lower-case object/column MRU weights from host session history.
  std::unordered_map<std::string, int> recentUsage = {};
  // Optional pre-built lossless CST matching the exact source text passed to completeSql.
  std::shared_ptr<const cst::GreenNode> cachedCst = {};
  std::string cachedCstSource = {};
  // Optional pre-built lossless CST root (works with or without cachedCstSource;
  // when cachedCstSource is empty, the enclosing statement text is verified directly).
  std::shared_ptr<const cst::GreenNode> cachedCstRoot = {};
};
struct CompletionResult {
  std::vector<CompletionItem> items;
  std::vector<Diagnostic> diagnostics;
  SourceRange replacement;
  bool suppressed = false, truncated = false, parsedScope = false,
       metadataFresh = false;
  // A complete, isolated word at the beginning of a statement. Hosts can
  // match their own abbreviations without exposing snippet contents to SQL.
  bool statementAbbreviation = false;
  // Unquoted placeholder qualifiers in a standalone single-source projection.
  // A host may offer a separate table + linked alias snippet. Never edit the
  // projection as a side effect of accepting ordinary relation completions.
  std::vector<SourceRange> projectionAliasSites;
  // Populated only when CompletionOptions::enableTrace is enabled.
  std::vector<CompletionProviderTrace> providerTrace;
};
// Read-only completion against an immutable, in-memory catalog. UTF-8 cursor
// and replacement ranges; no connection, execution, or persistence.
CompletionResult completeSql(Dialect, std::string, std::size_t cursor,
                             const CatalogSnapshot * = nullptr,
                             NameResolutionContext = {},
                             CompletionOptions = {});
const char *completionKindName(CompletionKind);
} // namespace quesail::sql::compiler
