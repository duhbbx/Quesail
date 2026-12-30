// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::cst {

enum class CstPredicateKind : std::uint8_t {
  Equals,
  EqualsCaseInsensitive,
  IsMissing,
};

struct CstQueryPredicate {
  CstPredicateKind kind = CstPredicateKind::Equals;
  std::string captureName;
  std::string literal;
};

struct CstQueryPattern {
  bool isWildcard = false;
  bool isAlternation = false;
  SyntaxKind nodeKind = SyntaxKind::Script;
  std::string captureName;
  std::vector<CstQueryPattern> children;
  std::vector<CstQueryPattern> alternatives;
};

/**
 * Compiled declarative S-expression query over zero-copy SyntaxRef CST trees.
 * Supports:
 *   - node patterns:       (SelectClause (SelectItem) @item)
 *   - wildcard patterns:   (_) @any
 *   - alternations:        [ (SelectClause) (WhereClause) ] @clause
 *   - predicates:          (#eq? @cap "lit"), (#match-ci? @cap "select"), (#is-missing? @cap)
 */
struct CstQuery {
  std::vector<CstQueryPattern> patterns;
  std::vector<CstQueryPredicate> predicates;
};

struct CstQueryCapture {
  std::string name;
  SyntaxRef node;
};

struct CstQueryMatch {
  std::size_t patternIndex = 0;
  std::size_t byteBegin = 0;
  std::size_t byteEnd = 0;
  std::vector<CstQueryCapture> captures;

  const SyntaxRef *findCapture(std::string_view name) const noexcept {
    for (const auto &c : captures) {
      if (c.name == name) return &c.node;
    }
    return nullptr;
  }
};

std::optional<SyntaxKind> parseSyntaxKindName(std::string_view name) noexcept;
std::string_view querySyntaxKindName(SyntaxKind kind) noexcept;

bool compileCstQuery(std::string_view source,
                     CstQuery &out,
                     std::string *errorOut = nullptr);

std::vector<CstQueryMatch> runCstQuery(const CstQuery &query,
                                       SyntaxRef root,
                                       std::size_t maxMatches = 10000);

} // namespace quesail::sql::cst
