// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/doc_ir.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst::fmt_doc {

using compiler::FormatStyle;

inline std::string renderDoc(const DocArena &arena,
                             int rootDoc,
                             const FormatStyle &style,
                             std::string_view eol = "\n") {
  DocLayoutOptions opts;
  opts.columnLimit = style.columnLimit;
  opts.tabWidth = style.tabWidth;
  opts.useTabs = style.useTabs;
  return renderDoc(arena, rootDoc, opts, eol);
}

bool triviaHasNewlineBefore(const std::vector<GreenTrivia> &trivia, std::size_t idx);
bool triviaHasNewlineAfter(const std::vector<GreenTrivia> &trivia, std::size_t idx);

struct NodeMetrics {
  unsigned flatWidth = 0;
  bool hasComment = false;
  bool hasSubquery = false;
  bool hasCase = false;
  bool hasOverClause = false;
  bool hasMultiValueRows = false;
  unsigned tokenCount = 0;
};

bool hasCommentTrivia(const GreenToken &tok);
bool nodeContainsKind(const GreenNode &node, SyntaxKind target);
NodeMetrics measureNode(const GreenNode &node);
bool isDirectSubqueryParen(const GreenNode &node);
bool hasDirectTopLevelComma(const GreenNode &node);
void scanParenTopOps(const GreenNode &parenNode, bool &hasTopBool, bool &hasTopConcat);

struct WhenClauseShape {
  bool condHasCase = false;
  bool thenHasCase = false;
  bool thenStartsWithBareCase = false;
};

WhenClauseShape analyzeWhenClause(const GreenNode &whenNode);

bool isNonSqlRoutineLanguage(std::string_view lowerLang);
bool isDollarQuotedToken(std::string_view text, std::string_view &delimOut, std::string_view &bodyOut);
bool containsErrorNodeOrFlag(const GreenNode &node);
std::string trimOuterWhitespacePreservingComments(std::string_view text);

} // namespace quesail::sql::cst::fmt_doc
