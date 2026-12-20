#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst::fmt_doc {

using compiler::FormatStyle;
using compiler::KeywordCase;
using compiler::TokenKind;

struct FlatToken {
  const GreenToken *token = nullptr;
  SyntaxKind parentKind = SyntaxKind::Statement;
  bool insideSubquery = false;
};

struct DocArena {
  enum class Kind { Text, HardLine, SoftLine, SoftBreak, Indent, Group, Concat };
  struct Node {
    Kind kind = Kind::Concat;
    std::string text;
    int indentDelta = 0;
    std::vector<int> children;
  };
  std::vector<Node> nodes;
  int text(std::string s);
  int hardLine();
  int softLine();
  int softBreak();
  int indent(int delta, int child);
  int group(int child);
  int concat(std::vector<int> children);
};

std::string upperAscii(std::string_view s);
std::string lowerAscii(std::string_view s);
bool isSqlKeywordUpper(std::string_view up);
bool isSqlTypeKeywordUpper(std::string_view up);
bool isNonSqlRoutineLanguage(std::string_view lowerLang);
bool isDollarQuotedToken(std::string_view text, std::string_view &delimOut, std::string_view &bodyOut);
bool containsErrorNodeOrFlag(const GreenNode &node);
void collectFlatTokens(const GreenNode &node, SyntaxKind currentParentKind, bool insideSubquery, std::vector<FlatToken> &out);
std::string renderDoc(const DocArena &arena, int rootDoc, const FormatStyle &style, std::string_view eol);
bool isExpressionParenPrefixUpper(std::string_view up);
std::string formatTokenSpelling(const std::vector<FlatToken> &tokens, std::size_t idx, const FormatStyle &style);
bool isBinaryOpSymbol(std::string_view s);
bool isOpenParen(std::string_view s);
bool isCloseParen(std::string_view s);
bool isValueLikePrev(const GreenToken *prev);
bool isUnaryMinusOrPlus(const std::vector<FlatToken> &tokens, std::size_t idx);
bool isJoinClauseLead(const std::vector<FlatToken> &tokens, std::size_t idx);
bool isMajorClauseLead(const std::vector<FlatToken> &tokens, std::size_t idx, const FormatStyle &style);
bool isDdlOptionLead(const std::vector<FlatToken> &tokens, std::size_t idx);
bool isCreateDdlHeader(const std::vector<FlatToken> &tokens);
bool isRoutineCreateHeader(const std::vector<FlatToken> &tokens);
std::string routineLanguageLower(const std::vector<FlatToken> &tokens);
bool isProceduralBlockStart(const std::vector<FlatToken> &tokens, std::size_t idx);
bool shouldBreakBeforeToken(const std::vector<FlatToken> &tokens, std::size_t idx, int parenDepth, bool betweenPending, const FormatStyle &style);
std::string trimOuterWhitespacePreservingComments(std::string_view text);
bool needsSpaceBetween(const std::vector<FlatToken> &tokens, std::size_t prevIdx, std::size_t curIdx, const FormatStyle &style);

} // namespace quesail::sql::cst::fmt_doc
