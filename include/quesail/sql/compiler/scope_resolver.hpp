// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

struct Compilation;

enum class ScopeSymbolKind {
  TableAlias,
  Cte,
  Column,
  ProjectionAlias,
  Parameter,
  LocalVariable,
  Cursor,
  TriggerRecord
};

struct ScopeEntry {
  std::string name;
  std::string qualifier;
  ScopeSymbolKind kind = ScopeSymbolKind::Column;
  ValueType valueType = ValueType::Unknown;
  TypeFamily typeFamily = TypeFamily::Unknown;
  std::string sqlTypeName;
  std::size_t depth = 0;
  SourceRange declaration{};
};

struct ForeignKeyJoinHint {
  std::string leftAlias;
  std::string leftColumn;
  std::string rightAlias;
  std::string rightColumn;
  std::string constraintName;
  bool inferred = false;
};

struct CstTableScopeEntry {
  std::string alias;
  std::vector<std::string> tableName;
  std::shared_ptr<const TableDefinition> definition;
  std::string oracleDatabaseLink;
  SourceRange oracleDatabaseLinkRange{};
  std::size_t depth = 0;
  bool isCte = false;
};

enum class CstClauseKind {
  Unknown,
  SelectList,
  FromClause,
  JoinCondition,
  WhereClause,
  GroupByClause,
  HavingClause,
  OrderByClause,
  InsertColumns,
  UpdateSet,
  CallArgument,
  ProceduralBody
};

struct CompletionPreparsedHint {
  const Compilation *compilation = nullptr;
  std::size_t baseOffset = 0;
  std::size_t sentinelBegin = 0;
  std::shared_ptr<const cst::GreenNode> cachedCst = {};
  std::string_view cachedCstSource = {};
};

struct CompletionCstContext {
  CstClauseKind clause = CstClauseKind::Unknown;
  std::string qualifier;
  std::string callName;
  std::size_t callArgIndex = 0;
  ValueType expectedType = ValueType::Unknown;
  TypeFamily expectedTypeFamily = TypeFamily::Unknown;
  std::string comparisonColumn;
  std::string comparisonQualifier;
  std::string insertTargetColumn;
  bool insideRoutine = false;
  bool partialSelectExpression = false;
  bool partialOrderOrGroupClause = false;
  bool setFinalOrderBy = false;
  bool resolvedFromAstOrCst = false;
  bool reusedPreparsedModel = false;
  bool reusedCachedCst = false;
  std::vector<ScopeEntry> visibleSymbols;
  std::vector<ForeignKeyJoinHint> joinHints;
  std::vector<CstTableScopeEntry> visibleRelations;
  std::vector<std::string> visibleCtes;
};

std::vector<ScopeEntry> resolveLexicalScopeAt(Dialect dialect,
                                              const std::string &sql,
                                              std::size_t cursor,
                                              const CatalogSnapshot *catalog = nullptr,
                                              const NameResolutionContext &names = {},
                                              LanguageOptions options = {});

CompletionCstContext analyzeCompletionContext(Dialect dialect,
                                              const std::string &sql,
                                              std::size_t cursor,
                                              const CatalogSnapshot *catalog = nullptr,
                                              const NameResolutionContext &names = {},
                                              LanguageOptions options = {},
                                              const CompletionPreparsedHint *preparsed = nullptr);

} // namespace quesail::sql::compiler
