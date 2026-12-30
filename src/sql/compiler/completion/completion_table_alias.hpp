// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "completion_internal.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler::completion_detail {

enum class TableAliasSite {
  None,
  SingleSource,
  MultiSourceJoin,
};

struct TableAliasSiteContext {
  Dialect dialect{};
  NameCompletionKind nameSiteKind = NameCompletionKind::None;
  bool privilegeRelation = false;
  bool routineHeader = false;
  bool parameterPrefix = false;
  bool followingDot = false;
  const std::vector<Token> *before = nullptr;
  const std::vector<VisibleRelation> *visible = nullptr;
  const Token *nextToken = nullptr;
  const CompletionOptions *options = nullptr;
};

TableAliasSite classifyTableAliasSite(const TableAliasSiteContext &ctx);

bool autoTableAliasActive(TableAliasSite site, AutoTableAliasMode mode) noexcept;

std::unordered_set<std::string> collectUsedTableAliasesLower(
    const std::vector<VisibleRelation> &visible);

std::string generateTableAlias(Dialect dialect,
                               std::string_view tableName,
                               const std::unordered_set<std::string> &usedLower,
                               const CompletionOptions &options);

void appendAutoTableAlias(Dialect dialect,
                          std::string_view tableName,
                          const std::unordered_set<std::string> &usedLower,
                          const CompletionOptions &options,
                          std::string &insertText,
                          std::size_t &cursorPos,
                          std::size_t &selectionLen);

} // namespace quesail::sql::compiler::completion_detail
