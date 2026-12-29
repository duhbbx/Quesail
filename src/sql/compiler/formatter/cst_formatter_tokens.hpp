// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/formatter.hpp"
#include <string>
#include <string_view>

namespace quesail::sql::cst::fmt_tokens {

enum class AtomKind {
  Word,
  QuotedIdent,
  String,
  Number,
  Symbol,
  Template,
  Semicolon,
  Other,
};

struct TokenAtom {
  AtomKind kind = AtomKind::Other;
  std::string_view text;
  std::string_view upper; // populated when kind == AtomKind::Word
};

std::string upperAscii(std::string_view s);
std::string lowerAscii(std::string_view s);

bool isSqlKeywordUpper(std::string_view up);
bool isSqlTypeKeywordUpper(std::string_view up);
bool isExpressionParenPrefixUpper(std::string_view up);
bool isBinaryOpSymbol(std::string_view s);
bool isOpenParen(std::string_view s);
bool isCloseParen(std::string_view s);
bool isPlSqlPercentAttributeUpper(std::string_view up);

bool isValueLikeAtom(const TokenAtom &atom);
bool isUnarySignContext(std::string_view text, const TokenAtom *prevNonComment);

bool isPrefixedStringLiteral(std::string_view prevUpper,
                             bool prevIsWord,
                             bool curIsString,
                             bool originallyAdjacent);
bool isSplitHexOrBinaryLiteral(std::string_view prevText,
                               bool prevIsNumber,
                               std::string_view curText,
                               bool curIsWord,
                               bool originallyAdjacent);

bool isFunctionCallKeywordUpper(std::string_view up);
bool isNonPredicateOr(std::string_view prevUpper,
                      std::string_view nextUpper,
                      bool inTriggerHeader);
bool isTriggerHeaderBreakWord(std::string_view up,
                              std::string_view prevUpper,
                              std::string_view nextUpper,
                              bool isEventTrigger);
bool isViewHeaderBreakWord(std::string_view up, bool nextIsOpenParen);
bool isViewBodyBoundaryAsIs(std::string_view up,
                            std::string_view nextUpper,
                            bool nextIsEnd,
                            bool nextIsOpenParen);
bool isViewPostQueryWithData(std::string_view up,
                             std::string_view nextUpper,
                             std::string_view next2Upper);
bool isSetOpWord(std::string_view up);
bool isJoinStartWord(std::string_view up, std::string_view prevUp, std::string_view nextUp);
bool isDdlOptionLeadWord(std::string_view up, std::string_view prevUp, std::string_view nextUp);
bool isProceduralBlockStartWord(std::string_view up, std::string_view nextUp, bool nextIsSemi);
bool isAfterTableTargetKeyword(std::string_view prevUp);
bool isFuncCallOpenParenBefore(std::string_view beforeParenText,
                               bool beforeParenIsWord,
                               std::string_view beforeParenUpper);
bool isCaseColumnAlignBlockedPrev(std::string_view prevText,
                                  bool prevIsFuncCallOpenParen,
                                  bool prevIsLeadingComma);
std::string formatWordCase(std::string_view text,
                           std::string_view upper,
                           bool followedByParen,
                           bool afterTableTargetKw,
                           const compiler::FormatStyle &style);

bool needsSpaceBetweenAtoms(const TokenAtom &prev,
                            const TokenAtom &cur,
                            const TokenAtom *nextAfterCur,
                            bool prevIsUnarySign,
                            bool curIsUnarySign,
                            bool originallyAdjacent,
                            const compiler::FormatStyle &style);

} // namespace quesail::sql::cst::fmt_tokens
