// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler::completion_detail {

enum class CompletionCstSyntaxContext {
  Unknown,
  SelectProjection,
  FromRelation,
  JoinOn,
  WhereExpr,
  GroupBy,
  OrderBy,
  InsertColumns,
  UpdateSet,
  DdlColumnType,
  QualifiedMember,
  FunctionArgs
};

struct CstRelationBinding {
  std::string alias;
  std::vector<std::string> tableName;
  SourceRange range{};
  bool isCte = false;
};

struct CstCursorContext {
  CompletionCstSyntaxContext kind = CompletionCstSyntaxContext::Unknown;
  CompletionCstSyntaxContext enclosingClause = CompletionCstSyntaxContext::Unknown;
  SourceRange statementRange{0, 0};
  SourceRange clauseRange{0, 0};
  std::string qualifier;
  std::vector<std::string> qualifierParts;
  std::string callName;
  std::size_t callArgIndex = 0;
  std::string comparisonQualifier;
  std::string comparisonColumn;
  std::vector<CstRelationBinding> relations;
  std::vector<std::string> ctes;
  bool hasErrorNodes = false;
  bool valid = false;
};

struct CachedCstSlice {
  std::shared_ptr<const cst::GreenNode> statementGreen;
  SourceRange range{0, 0};
  bool valid = false;
};

const char *completionCstSyntaxContextName(CompletionCstSyntaxContext kind) noexcept;

CstClauseKind toScopeClauseKind(CompletionCstSyntaxContext kind) noexcept;

bool cachedCstCoversCursor(const std::shared_ptr<const cst::GreenNode> &cstRoot,
                           std::size_t cursorOffset,
                           std::string_view source,
                           std::string_view cachedSource = {});

std::vector<std::shared_ptr<const cst::RedNode>> buildRedChainAtOffset(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t byteOffset);

std::optional<SourceRange> locateEnclosingStatementRange(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t cursorOffset);

// If cstRoot is a multi-statement Script whose statements before the cursor
// are pure read-only queries with clean boundaries, returns the single active
// Statement subtree and its byte range so completion can run in O(1 statement).
CachedCstSlice trySliceReadOnlyScriptFromCst(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t cursorOffset,
    std::string_view source,
    std::string_view cachedSource = {});

// Classify the syntactic completion context at cursorOffset using the RedNode
// ancestor chain in O(depth), extracting qualifier/table/clause/statement metadata
// directly from the CST without reparsing the document.
CstCursorContext classifyCompletionCstContext(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t cursorOffset,
    std::string_view source);

} // namespace quesail::sql::compiler::completion_detail
