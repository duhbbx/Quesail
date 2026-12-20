#include "quesail/sql/cst/formatter.hpp"
#include "cst_formatter_doc.hpp"
#include "cst_formatter_postprocess.hpp"
#include "cst_formatter_recovery.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::cst {
namespace {
using namespace fmt_doc;

using compiler::Dialect;
using compiler::FormatOptions;
using compiler::FormatStyle;
using compiler::KeywordCase;
using compiler::LineEnding;
using compiler::TokenKind;


CstFormatResult formatSqlCstPreservingTriviaImpl(Dialect dialect,
                                                 std::string_view source,
                                                 const FormatStyle &style,
                                                 const FormatOptions &options,
                                                 GreenNodeCache *cache,
                                                 unsigned depth);

int formatHealthyStatement(Dialect dialect,
                           const GreenNode &stmtNode,
                           const FormatStyle &style,
                           const FormatOptions &options,
                           unsigned depth,
                           DocArena &arena,
                           std::vector<int> &leadingFileParts,
                           bool *isRoutineOut = nullptr) {
  std::vector<FlatToken> tokens;
  collectFlatTokens(stmtNode, SyntaxKind::Statement, false, tokens);
  if (tokens.empty()) {
    return arena.text("");
  }

  const bool isCreateDdl = isCreateDdlHeader(tokens);
  const bool isRoutineStmt = isRoutineCreateHeader(tokens);
  const std::string routineLang = isRoutineStmt ? routineLanguageLower(tokens) : std::string{};
  const bool formatDollarBody =
      style.formatRoutineBodies && depth < 4 && !isNonSqlRoutineLanguage(routineLang);

  // Detect standalone procedural block (e.g. DECLARE ... BEGIN ... END; or BEGIN ... END;)
  bool hasProceduralRoot = false;
  bool hasAnyComment = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (!tokens[i].token->leadingTrivia.empty() || !tokens[i].token->trailingTrivia.empty()) {
      for (const auto &tr : tokens[i].token->leadingTrivia)
        if (tr.kind == SyntaxKind::LineCommentTrivia || tr.kind == SyntaxKind::BlockCommentTrivia) hasAnyComment = true;
      for (const auto &tr : tokens[i].token->trailingTrivia)
        if (tr.kind == SyntaxKind::LineCommentTrivia || tr.kind == SyntaxKind::BlockCommentTrivia) hasAnyComment = true;
    }
    if (!hasProceduralRoot && tokens[i].token->tokenKind == TokenKind::Word) {
      const std::string w = upperAscii(tokens[i].token->text);
      if (w == "DECLARE" || (w == "BEGIN" && isProceduralBlockStart(tokens, i))) {
        hasProceduralRoot = true;
      }
    }
  }
  if (isRoutineOut)
    *isRoutineOut = (isRoutineStmt || hasProceduralRoot);

  // Short-statement single-line fast path.
  if (style.shortStatementSingleLineLimit > 0 && !hasAnyComment && !hasProceduralRoot) {
    std::string flat;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      if (i > 0 && needsSpaceBetween(tokens, i - 1, i, style)) flat.push_back(' ');
      flat += formatTokenSpelling(tokens, i, style);
    }
    if (flat.size() <= style.shortStatementSingleLineLimit) {
      return arena.text(std::move(flat));
    }
  }

  const int iw = static_cast<int>(std::clamp<unsigned>(style.indentWidth, 1, 16));
  const int ciw = static_cast<int>(std::clamp<unsigned>(style.continuationIndentWidth, 0, 16));
  // Precompute matching parens, flat width, and whether a paren group contains comments/subqueries.
  std::vector<std::size_t> matchingClose(tokens.size(), tokens.size());
  std::vector<unsigned> parenFlatWidth(tokens.size(), 0);
  std::vector<bool> parenHasCommentOrSubquery(tokens.size(), false);
  {
    std::vector<std::size_t> openIdxStack;
    for (std::size_t k = 0; k < tokens.size(); ++k) {
      const auto *tk = tokens[k].token;
      if (isOpenParen(tk->text)) {
        openIdxStack.push_back(k);
      } else if (isCloseParen(tk->text) && !openIdxStack.empty()) {
        const std::size_t o = openIdxStack.back();
        openIdxStack.pop_back();
        matchingClose[o] = k;
        unsigned w = 0;
        bool complex = false;
        for (std::size_t m = o + 1; m < k; ++m) {
          w += static_cast<unsigned>(tokens[m].token->text.size());
          if (m + 1 < k) w += 1;
          for (const auto &tr : tokens[m].token->leadingTrivia) {
            if (tr.kind == SyntaxKind::LineCommentTrivia ||
                tr.kind == SyntaxKind::BlockCommentTrivia)
              complex = true;
          }
          for (const auto &tr : tokens[m].token->trailingTrivia) {
            if (tr.kind == SyntaxKind::LineCommentTrivia ||
                tr.kind == SyntaxKind::BlockCommentTrivia)
              complex = true;
          }
          if (tokens[m].token->tokenKind == TokenKind::Word) {
            const std::string kw = upperAscii(tokens[m].token->text);
            if (kw == "SELECT" || kw == "WITH") complex = true;
          }
        }
        parenFlatWidth[o] = w;
        parenHasCommentOrSubquery[o] = complex;
      }
    }
  }
  const bool isWithCteStmt =
      !tokens.empty() && tokens[0].token->tokenKind == TokenKind::Word &&
      upperAscii(tokens[0].token->text) == "WITH";
  // Mark SELECT/RETURNING item spans that should break vertically in Fit mode
  // (e.g. contains CASE with indentCaseBranches, comments, subquery, or exceeds columnLimit).
  std::vector<bool> selectListMultiline(tokens.size(), false);
  for (std::size_t s = 0; s < tokens.size(); ++s) {
    if (tokens[s].token->tokenKind != TokenKind::Word) continue;
    const std::string sw = upperAscii(tokens[s].token->text);
    if (sw != "SELECT" && sw != "RETURNING") continue;
    int d = 0;
    unsigned flatWidth = static_cast<unsigned>(sw.size());
    bool multi = false;
    std::size_t end = s + 1;
    for (; end < tokens.size(); ++end) {
      const auto *tk = tokens[end].token;
      if (d == 0 && tk->kind == SyntaxKind::Semicolon) break;
      if (d == 0 && isCloseParen(tk->text)) break;
      if (d == 0 && tk->tokenKind == TokenKind::Word) {
        const std::string kw = upperAscii(tk->text);
        if (kw == "FROM" || kw == "INTO" || kw == "WHERE" || kw == "GROUP" ||
            kw == "HAVING" || kw == "ORDER" || kw == "WINDOW" || kw == "QUALIFY" ||
            kw == "LIMIT" || kw == "OFFSET" || kw == "FETCH" || kw == "UNION" ||
            kw == "INTERSECT" || kw == "EXCEPT" || kw == "FOR")
          break;
      }
      if (isOpenParen(tk->text)) ++d;
      else if (isCloseParen(tk->text) && d > 0) --d;
      flatWidth += static_cast<unsigned>(tk->text.size()) + 1;
      for (const auto &tr : tk->leadingTrivia) {
        if (tr.kind == SyntaxKind::LineCommentTrivia ||
            tr.kind == SyntaxKind::BlockCommentTrivia)
          multi = true;
      }
      for (const auto &tr : tk->trailingTrivia) {
        if (tr.kind == SyntaxKind::LineCommentTrivia ||
            tr.kind == SyntaxKind::BlockCommentTrivia)
          multi = true;
      }
      if (tk->tokenKind == TokenKind::Word) {
        const std::string kw = upperAscii(tk->text);
        if (style.indentCaseBranches && kw == "CASE") multi = true;
        if (d > 0 && (kw == "SELECT" || kw == "WITH")) multi = true;
      }
    }
    if (style.columnLimit > 0 && flatWidth > style.columnLimit) multi = true;
    if (multi) {
      for (std::size_t k = s + 1; k < end; ++k) selectListMultiline[k] = true;
    }
  }
  // Precompute whether each VALUES keyword introduces multiple row tuples: VALUES (...), (...)
  std::vector<bool> valuesIsMultiRow(tokens.size(), false);
  for (std::size_t v = 0; v < tokens.size(); ++v) {
    if (tokens[v].token->tokenKind != TokenKind::Word ||
        upperAscii(tokens[v].token->text) != "VALUES")
      continue;
    int d = 0;
    for (std::size_t k = v + 1; k < tokens.size(); ++k) {
      const auto *tk = tokens[k].token;
      if (d == 0 && tk->kind == SyntaxKind::Semicolon) break;
      if (d == 0 && isCloseParen(tk->text)) break;
      if (isOpenParen(tk->text)) ++d;
      else if (isCloseParen(tk->text) && d > 0) --d;
      else if (d == 0 && tk->text == "," && k + 1 < tokens.size() &&
               isOpenParen(tokens[k + 1].token->text)) {
        valuesIsMultiRow[v] = true;
        break;
      }
    }
  }
  enum class ParenKind { Other, SelectSub, InsertCols, ValuesRow, RoutineParams, FuncArgs, DdlCols, TypeMod, OverWindow, InList };
  std::vector<ParenKind> parenStack;
  std::vector<unsigned> inListCommaCount;
  std::vector<bool> overWindowHasClauses;
  std::vector<bool> parenKeepInline;
  std::vector<bool> parenWasMultiline;
  std::vector<std::string> clauseAtDepth(1);
  auto overHasKeywords = [&](std::size_t openIdx) {
    int d = 1;
    for (std::size_t k = openIdx + 1; k < tokens.size() && d > 0; ++k) {
      if (isOpenParen(tokens[k].token->text)) { ++d; continue; }
      if (isCloseParen(tokens[k].token->text)) { --d; continue; }
      if (d == 1 && tokens[k].token->tokenKind == TokenKind::Word) {
        const std::string kw = upperAscii(tokens[k].token->text);
        if (kw == "PARTITION" || kw == "ORDER" || kw == "ROWS" || kw == "RANGE" || kw == "GROUPS")
          return true;
      }
    }
    return false;
  };
  auto activeListLayout = [&](std::size_t idx) -> std::optional<compiler::ListLayout> {
    if (!parenStack.empty()) {
      switch (parenStack.back()) {
      case ParenKind::InsertCols: return style.insertColumns;
      case ParenKind::ValuesRow:
        if (!parenKeepInline.empty() && parenKeepInline.back())
          return compiler::ListLayout::Inline;
        return style.functionArguments;
      case ParenKind::RoutineParams: return style.routineParameters;
      case ParenKind::FuncArgs:
        if (!parenKeepInline.empty() && parenKeepInline.back())
          return compiler::ListLayout::Inline;
        return style.functionArguments;
      case ParenKind::DdlCols: return style.ddlColumns;
      case ParenKind::TypeMod:
      case ParenKind::OverWindow:
      case ParenKind::InList:
        return std::nullopt;
      default: break;
      }
    }
    if (parenStack.empty() || parenStack.back() == ParenKind::SelectSub) {
      const auto pk = tokens[idx].parentKind;
      const auto prevPk =
          (idx > 0 && tokens[idx - 1].token->text == ",")
              ? tokens[idx - 1].parentKind
              : SyntaxKind::ErrorNode;
      const std::string &curClause = clauseAtDepth.back();
      if (pk == SyntaxKind::SelectItemList || prevPk == SyntaxKind::SelectItemList ||
          curClause == "SELECT" || curClause == "RETURNING") {
        if (style.selectList == compiler::ListLayout::Fit && selectListMultiline[idx])
          return compiler::ListLayout::Vertical;
        return style.selectList;
      }
      if (pk == SyntaxKind::SetClause || prevPk == SyntaxKind::SetClause ||
          curClause == "SET") {
        return style.updateAssignments;
      }
    }
    const auto pk = tokens[idx].parentKind;
    if (pk == SyntaxKind::ColumnDefList) return style.ddlColumns;
    if (pk == SyntaxKind::ArgumentList) return style.functionArguments;
    return std::nullopt;
  };
  auto isSetOpWord = [](std::string_view up) {
    return up == "UNION" || up == "INTERSECT" || up == "EXCEPT";
  };
  std::string topClause;
  bool afterSetOpBreak = false;
  bool sawInsertInto = false;
  bool sawValuesKw = false;
  bool sawRoutineHeaderParen = false;
  bool sawJoinSinceFrom = false;

  std::vector<int> docs;
  bool atLineStart = true;
  bool firstTokenPending = true;
  int parenDepth = 0;
  int typeModParenDepth = -1;
  bool betweenPending = false;
  int caseDepth = 0;
  std::vector<int> caseBaseIndentStack;
  int currentLineIndent = 0;
  int blockDepth = 0;
  bool inDeclareSection = false;
  bool sawBodyCloseParen = false;
  bool forceBreakNext = false;
  int forceBreakIndent = 0;

  auto emitCommentTrivia = [&](const GreenTrivia &tr,
                               bool isLeading,
                               std::size_t idxInTrivia,
                               const std::vector<GreenTrivia> &allTrivia,
                               bool beforeFirstToken) {
    if (tr.kind == SyntaxKind::LineCommentTrivia) {
      if (!atLineStart) {
        docs.push_back(arena.text(" "));
      }
      if (beforeFirstToken) {
        leadingFileParts.push_back(arena.text(tr.text));
        leadingFileParts.push_back(arena.hardLine());
      } else {
        docs.push_back(arena.text(tr.text));
        docs.push_back(arena.hardLine());
      }
      atLineStart = true;
      return;
    }
    if (tr.kind == SyntaxKind::BlockCommentTrivia) {
      bool hasNewlineAfter = false;
      for (std::size_t j = idxInTrivia + 1; j < allTrivia.size(); ++j) {
        if (allTrivia[j].kind == SyntaxKind::NewlineTrivia) {
          hasNewlineAfter = true;
          break;
        }
        if (allTrivia[j].kind != SyntaxKind::WhitespaceTrivia) break;
      }
      if (beforeFirstToken) {
        leadingFileParts.push_back(arena.text(tr.text));
        if (hasNewlineAfter) {
          leadingFileParts.push_back(arena.hardLine());
          atLineStart = true;
        } else {
          leadingFileParts.push_back(arena.text(" "));
          atLineStart = false;
        }
        return;
      }
      if (!atLineStart) {
        docs.push_back(arena.text(" "));
      }
      docs.push_back(arena.text(tr.text));
      if (hasNewlineAfter && !isLeading) {
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else if (hasNewlineAfter) {
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else {
        atLineStart = false;
      }
    }
  };

  // Emit leading comments of first token at base indent before opening the statement body.
  if (!tokens.empty()) {
    const auto &lead = tokens[0].token->leadingTrivia;
    for (std::size_t j = 0; j < lead.size(); ++j) {
      if (lead[j].kind == SyntaxKind::LineCommentTrivia ||
          lead[j].kind == SyntaxKind::BlockCommentTrivia) {
        emitCommentTrivia(lead[j], true, j, lead, /*beforeFirstToken=*/true);
      }
    }
  }

  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const GreenToken *tok = tokens[i].token;
    const std::string up =
        tok->tokenKind == TokenKind::Word ? upperAscii(tok->text) : std::string{};
    const std::optional<compiler::ListLayout> curList = activeListLayout(i);
    const bool isLeadingCommaTarget =
        style.commaPosition == compiler::CommaPosition::Leading &&
        tok->text == "," && typeModParenDepth < 0 && curList.has_value() &&
        *curList != compiler::ListLayout::Inline;
    const bool isEmptyParenOpen =
        isOpenParen(tok->text) && i + 1 < tokens.size() && isCloseParen(tokens[i + 1].token->text);
    const bool isEmptyParenClose =
        isCloseParen(tok->text) && i > 0 && isOpenParen(tokens[i - 1].token->text);
    const bool isLeadingValuesRowComma =
        style.commaPosition == compiler::CommaPosition::Leading &&
        tok->text == "," && sawValuesKw && parenDepth == 0 && i + 1 < tokens.size() &&
        tokens[i + 1].token->text == "(";
    const bool isTrailingValuesRowBreak =
        style.commaPosition != compiler::CommaPosition::Leading &&
        sawValuesKw && parenDepth == 0 && i > 0 && tokens[i - 1].token->text == "," &&
        tok->text == "(" && style.valuesRows != compiler::ListLayout::Inline;
    const bool isVertParenOpen =
        i > 0 && typeModParenDepth < 0 && !isEmptyParenOpen && !isEmptyParenClose &&
        tokens[i - 1].token->text == "(" && !parenStack.empty() &&
        (style.breakAfterOpeningParen ||
         (parenStack.back() == ParenKind::DdlCols && style.ddlColumns == compiler::ListLayout::Vertical) ||
         (parenStack.back() == ParenKind::RoutineParams && style.routineParameters == compiler::ListLayout::Vertical) ||
         (parenStack.back() == ParenKind::InsertCols && style.insertColumns == compiler::ListLayout::Vertical) ||
         (parenStack.back() == ParenKind::FuncArgs && style.functionArguments == compiler::ListLayout::Vertical));
    const bool isVertParenClose =
        i > 0 && typeModParenDepth < 0 && !isEmptyParenClose &&
        isCloseParen(tok->text) && !parenStack.empty() && tokens[i - 1].token->text != "(" &&
        (style.breakBeforeClosingParen ||
         (parenStack.back() == ParenKind::DdlCols && style.ddlColumns == compiler::ListLayout::Vertical) ||
         (parenStack.back() == ParenKind::RoutineParams && style.routineParameters == compiler::ListLayout::Vertical) ||
         (parenStack.back() == ParenKind::InsertCols && style.insertColumns == compiler::ListLayout::Vertical) ||
         (parenStack.back() == ParenKind::FuncArgs && style.functionArguments == compiler::ListLayout::Vertical));
    const bool breakVerticalDdl = isVertParenOpen || isVertParenClose;
    const bool isProceduralEnd =
        hasProceduralRoot && up == "END" && caseDepth == 0 && blockDepth > 0;
    const bool isProceduralClauseBreak =
        hasProceduralRoot && i > 0 && parenDepth == 0 &&
        (up == "BEGIN" || up == "DECLARE" || up == "EXCEPTION" || up == "ELSIF" ||
         (up == "ELSE" && caseDepth == 0 && blockDepth > 0) ||
         isProceduralEnd);
    const bool breakAfterInternalSemi =
        hasProceduralRoot && i > 0 && tokens[i - 1].token->kind == SyntaxKind::Semicolon &&
        parenDepth == 0 && (blockDepth > 0 || inDeclareSection);
    const bool isDdlOptionBreak =
        isCreateDdl && i > 0 && parenDepth == 0 &&
        (sawBodyCloseParen || (tokens.size() >= 2 && tokens[1].token->tokenKind == TokenKind::Word &&
                               upperAscii(tokens[1].token->text) == "SEQUENCE")) &&
        isDdlOptionLead(tokens, i);
    const bool breakCaseBranch =
        style.indentCaseBranches && caseDepth > 0 &&
        (up == "WHEN" || up == "ELSE" || up == "END");
    const bool isSetOpBreak =
        style.breakBeforeSetOperator && parenDepth == 0 && isSetOpWord(up);
    if (parenStack.empty() || parenStack.back() == ParenKind::SelectSub) {
      if (up == "FROM" || up == "SELECT" || up == "RETURNING" || up == "SET" ||
          up == "VALUES" || up == "WHERE" || up == "HAVING" || up == "ORDER" ||
          up == "GROUP" || up == "INTO") {
        clauseAtDepth.back() = up;
      }
    }
    if (up == "FROM" && parenDepth == 0) { topClause = "FROM"; sawJoinSinceFrom = false; }
    else if (up == "SELECT" && parenDepth == 0) topClause = "SELECT";
    else if (up == "SET" && parenDepth == 0) topClause = "SET";
    else if (up == "VALUES" && parenDepth == 0) { topClause = "VALUES"; sawValuesKw = true; }
    else if (up == "INSERT" && parenDepth == 0) sawInsertInto = true;
    else if ((up == "WHERE" || up == "HAVING" || up == "ORDER" || up == "GROUP" ||
              up == "WHEN" || up == "ON" || up == "RETURNING") && parenDepth == 0) {
      topClause = up;
      sawValuesKw = false;
    }
    if (tok->kind == SyntaxKind::Semicolon && parenDepth == 0) {
      sawValuesKw = false;
      sawInsertInto = false;
    }

    // Leading comments on subsequent tokens
    bool hadLeadingComment = false;
    if (i > 0) {
      for (std::size_t j = 0; j < tok->leadingTrivia.size(); ++j) {
        const auto &tr = tok->leadingTrivia[j];
        if (tr.kind == SyntaxKind::LineCommentTrivia ||
            tr.kind == SyntaxKind::BlockCommentTrivia) {
          hadLeadingComment = true;
          emitCommentTrivia(tr, true, j, tok->leadingTrivia, false);
        }
      }
    }

    const bool isOverWindowBreak =
        style.breakWindowClauses && !parenStack.empty() &&
        parenStack.back() == ParenKind::OverWindow &&
        !overWindowHasClauses.empty() && overWindowHasClauses.back() &&
        typeModParenDepth < 0 &&
        ((i > 0 && tokens[i - 1].token->text == "(" && !isCloseParen(tok->text)) ||
         (isCloseParen(tok->text) && i > 0 && tokens[i - 1].token->text != "(") ||
         (tok->tokenKind == TokenKind::Word &&
          (((up == "PARTITION" || up == "ORDER") && i + 1 < tokens.size() &&
            tokens[i + 1].token->tokenKind == TokenKind::Word &&
            upperAscii(tokens[i + 1].token->text) == "BY") ||
           up == "ROWS" || up == "RANGE" || up == "GROUPS")));
    const bool isInListBreak =
        style.inListItemsPerLine > 0 && !parenStack.empty() &&
        parenStack.back() == ParenKind::InList && !inListCommaCount.empty() &&
        ((style.commaPosition != compiler::CommaPosition::Leading &&
          i > 0 && tokens[i - 1].token->text == "," &&
          (inListCommaCount.back() > 0 &&
           inListCommaCount.back() % style.inListItemsPerLine == 0)) ||
         (style.commaPosition == compiler::CommaPosition::Leading &&
          tok->text == "," &&
          (inListCommaCount.back() + 1) % style.inListItemsPerLine == 0));
    const bool isBoolGroupBreak =
        style.breakBooleanGroups && style.breakBeforeBooleanOperators &&
        style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Leading &&
        parenDepth > 0 && !parenStack.empty() && parenStack.back() == ParenKind::Other &&
        !betweenPending && tok->tokenKind == TokenKind::Word &&
        (up == "AND" || up == "OR");
    const bool inListSuppressBreak =
        style.inListItemsPerLine > 0 && !parenStack.empty() &&
        parenStack.back() == ParenKind::InList;
    const bool isSubqueryCloseBreak =
        isCloseParen(tok->text) && !isEmptyParenClose && !parenStack.empty() &&
        parenStack.back() == ParenKind::SelectSub &&
        !parenWasMultiline.empty() && parenWasMultiline.back();
    const bool isCteCommaBreak =
        isWithCteStmt && parenDepth == 0 && i > 0 &&
        tokens[i - 1].token->text == "," && i > 1 && isCloseParen(tokens[i - 2].token->text) &&
        style.breakBeforeClauses;
    const bool insideOverWindow =
        std::find(parenStack.begin(), parenStack.end(), ParenKind::OverWindow) != parenStack.end();
    if (isCloseParen(tok->text) && parenDepth > 0) {
      --parenDepth;
      if (!parenStack.empty()) parenStack.pop_back();
      if (!inListCommaCount.empty()) inListCommaCount.pop_back();
      if (!overWindowHasClauses.empty()) overWindowHasClauses.pop_back();
      if (!parenKeepInline.empty()) parenKeepInline.pop_back();
      if (!parenWasMultiline.empty()) parenWasMultiline.pop_back();
      if (clauseAtDepth.size() > 1) clauseAtDepth.pop_back();
      if (typeModParenDepth == parenDepth) typeModParenDepth = -1;
      if (isCreateDdl && parenDepth == 0) sawBodyCloseParen = true;
    }
    int caseEndIndent = 0;
    if (up == "END") {
      if (caseDepth > 0) {
        if (!caseBaseIndentStack.empty()) {
          caseEndIndent = caseBaseIndentStack.back();
          caseBaseIndentStack.pop_back();
        }
        --caseDepth;
      } else if (isProceduralEnd && blockDepth > 0) {
        --blockDepth;
      }
    }

    if (i > 0) {
      if (forceBreakNext) {
        if (!atLineStart) docs.push_back(arena.hardLine());
        atLineStart = true;
      } else if (!atLineStart && isDdlOptionBreak) {
        if (style.ddlOptions == compiler::ListLayout::Vertical) {
          docs.push_back(arena.indent(iw, arena.hardLine()));
          atLineStart = true;
        } else if (style.ddlOptions == compiler::ListLayout::Fit) {
          docs.push_back(arena.indent(iw, arena.softLine()));
          atLineStart = false;
        } else if (needsSpaceBetween(tokens, i - 1, i, style)) {
          docs.push_back(arena.text(" "));
        }
      } else if (!atLineStart && isSetOpBreak) {
        for (unsigned b = 0; b < style.blankLinesAroundSetOperator; ++b)
          docs.push_back(arena.hardLine());
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else if (!atLineStart &&
          (breakVerticalDdl || breakCaseBranch || isProceduralClauseBreak || breakAfterInternalSemi ||
           isOverWindowBreak || isInListBreak || isBoolGroupBreak ||
           isSubqueryCloseBreak || isCteCommaBreak ||
           (!insideOverWindow &&
            shouldBreakBeforeToken(tokens, i, parenDepth, betweenPending, style)))) {
        docs.push_back(arena.hardLine());
        atLineStart = true;
      } else if (!atLineStart && isLeadingCommaTarget) {
        docs.push_back(*curList == compiler::ListLayout::Vertical ? arena.hardLine() : arena.softLine());
        atLineStart = true;
      } else if (!atLineStart && !isLeadingCommaTarget && isLeadingValuesRowComma &&
                 style.valuesRows != compiler::ListLayout::Inline) {
        docs.push_back(style.valuesRows == compiler::ListLayout::Vertical ? arena.hardLine() : arena.softLine());
        atLineStart = true;
      } else if (atLineStart) {
        // Already at new line
      } else if (hadLeadingComment) {
        if (tok->text != "," && tok->kind != SyntaxKind::Semicolon && !isCloseParen(tok->text)) {
          docs.push_back(arena.text(" "));
        }
      } else if (needsSpaceBetween(tokens, i - 1, i, style)) {
        if (typeModParenDepth < 0 && tokens[i - 1].token->text == "," &&
            style.commaPosition != compiler::CommaPosition::Leading &&
            !inListSuppressBreak && (isTrailingValuesRowBreak || curList.has_value())) {
          const compiler::ListLayout ll = isTrailingValuesRowBreak ? style.valuesRows : *curList;
          if (ll == compiler::ListLayout::Inline) {
            docs.push_back(arena.text(" "));
          } else if (ll == compiler::ListLayout::Vertical) {
            docs.push_back(arena.hardLine());
            atLineStart = true;
          } else {
            docs.push_back(arena.softLine());
          }
        } else {
          docs.push_back(arena.text(" "));
        }
      }
    }

    // Track BETWEEN ... AND so the BETWEEN's AND stays inline
    if (up == "BETWEEN") betweenPending = true;
    else if (betweenPending && up == "AND") betweenPending = false;
    else if (up == "SELECT" || up == "WHERE" || up == "HAVING" || up == "OR" ||
             up == "GROUP" || up == "ORDER" || up == "LIMIT") betweenPending = false;

    // Determine indentation in exact spaces using indentWidth / continuationIndentWidth.
    const bool isSoftComma =
        !docs.empty() && arena.nodes[docs.back()].kind == DocArena::Kind::SoftLine;
    int lineIndent = 0;
    if ((atLineStart && !firstTokenPending) || isSoftComma) {
      const bool inSelectSub =
          !parenStack.empty() && parenStack.back() == ParenKind::SelectSub;
      const int subBase = inSelectSub ? (style.indentSubqueries ? parenDepth * iw : 0) : 0;
      if (forceBreakNext) {
        lineIndent = forceBreakIndent;
      } else if (isSubqueryCloseBreak) {
        lineIndent = style.indentSubqueries ? parenDepth * iw : 0;
      } else if (isCteCommaBreak) {
        lineIndent = 0;
      } else if (isProceduralEnd || up == "BEGIN" || up == "DECLARE" || up == "EXCEPTION" ||
                 (isProceduralClauseBreak && (up == "ELSIF" || up == "ELSE"))) {
        lineIndent = std::max(0, blockDepth - (up == "ELSIF" || up == "ELSE" ? 1 : 0)) * iw;
      } else if (inDeclareSection || (hasProceduralRoot && blockDepth > 0)) {
        lineIndent = (inDeclareSection ? 1 : blockDepth) * iw;
      } else if (breakCaseBranch) {
        const int caseBase = caseBaseIndentStack.empty() ? 0 : caseBaseIndentStack.back();
        lineIndent = (up == "END") ? caseEndIndent : (caseBase + iw);
      } else if (isVertParenClose) {
        lineIndent = parenDepth * iw;
      } else if (isLeadingCommaTarget || (isLeadingValuesRowComma && style.commaPosition == compiler::CommaPosition::Leading)) {
        lineIndent = parenDepth > 0 ? parenDepth * iw : ciw;
      } else if (style.indentJoin && parenDepth == 0 && isJoinClauseLead(tokens, i)) {
        lineIndent = iw;
      } else if (style.breakBeforeJoinOn && parenDepth == 0 && up == "ON" && sawJoinSinceFrom) {
        lineIndent = ciw;
      } else if (isBoolGroupBreak) {
        lineIndent = parenDepth * iw + ciw;
      } else if (isOverWindowBreak && isCloseParen(tok->text)) {
        lineIndent = parenDepth * iw;
      } else if (isOverWindowBreak || isInListBreak) {
        lineIndent = parenDepth * iw;
      } else if (inSelectSub) {
        lineIndent = (!insideOverWindow && tok->tokenKind == TokenKind::Word &&
                      isMajorClauseLead(tokens, i, style))
                         ? subBase
                         : subBase + ciw;
      } else if (style.indentSubqueries && parenDepth > 0) {
        lineIndent = parenDepth * iw;
      } else if (up == "AND" || up == "OR") {
        lineIndent = ciw;
      } else if (!insideOverWindow && tok->tokenKind == TokenKind::Word &&
                 isMajorClauseLead(tokens, i, style)) {
        lineIndent = 0;
      } else {
        lineIndent = ciw;
      }
    }
    forceBreakNext = false;
    forceBreakIndent = 0;

    std::string spelled = formatTokenSpelling(tokens, i, style);
    if (formatDollarBody && tok->tokenKind == TokenKind::String) {
      std::string_view delim, body;
      if (isDollarQuotedToken(spelled, delim, body) && !body.empty()) {
        FormatStyle innerStyle = style;
        innerStyle.finalNewline = false;
        innerStyle.blankLinesBetweenStatements = style.routineMaxEmptyLines;
        innerStyle.maxEmptyLines = style.routineMaxEmptyLines;
        const auto innerFmt = formatSqlCstPreservingTriviaImpl(
            dialect, body, innerStyle, options, nullptr, depth + 1);
        if (innerFmt.ok && !innerFmt.sql.empty() && innerFmt.verbatimErrorStatements == 0) {
          std::string rebuilt;
          rebuilt.reserve(delim.size() * 2 + innerFmt.sql.size() + 2);
          rebuilt.append(delim);
          rebuilt.push_back('\n');
          rebuilt.append(innerFmt.sql);
          if (innerFmt.sql.back() != '\n') rebuilt.push_back('\n');
          rebuilt.append(delim);
          spelled = std::move(rebuilt);
        }
      }
    }
    if (atLineStart && lineIndent > 0 && !docs.empty() &&
        arena.nodes[docs.back()].kind == DocArena::Kind::HardLine) {
      docs.back() = arena.indent(lineIndent, arena.hardLine());
    } else if (lineIndent > 0 && !docs.empty() &&
               arena.nodes[docs.back()].kind == DocArena::Kind::SoftLine) {
      docs.back() = arena.indent(lineIndent, arena.softLine());
    }
    if (atLineStart) currentLineIndent = firstTokenPending ? 0 : lineIndent;

    docs.push_back(arena.text(std::move(spelled)));
    atLineStart = false;
    firstTokenPending = false;

    if (style.breakBeforeBooleanOperators &&
        style.booleanOperatorPosition == compiler::BooleanOperatorPosition::Trailing &&
        !betweenPending && (up == "AND" || up == "OR") &&
        (parenDepth == 0 ||
         (style.breakBooleanGroups && !parenStack.empty() && parenStack.back() == ParenKind::Other))) {
      forceBreakNext = true;
      forceBreakIndent = parenDepth == 0 ? ciw : parenDepth * iw + ciw;
    }
    if (style.clauseBodyStyle == compiler::ClauseBodyStyle::NewLineIndented &&
        parenDepth == 0 && i + 1 < tokens.size() &&
        (up == "SELECT" || up == "FROM" || up == "WHERE" || up == "HAVING" ||
         up == "SET" || up == "VALUES" ||
         (up == "BY" && i > 0 && tokens[i - 1].token->tokenKind == TokenKind::Word &&
          (upperAscii(tokens[i - 1].token->text) == "GROUP" ||
           upperAscii(tokens[i - 1].token->text) == "ORDER")))) {
      forceBreakNext = true;
      forceBreakIndent = ciw;
    }
    if (isSetOpBreak && style.blankLinesAroundSetOperator > 0) {
      const std::string nextW =
          i + 1 < tokens.size() && tokens[i + 1].token->tokenKind == TokenKind::Word
              ? upperAscii(tokens[i + 1].token->text)
              : std::string{};
      if (nextW == "ALL" || nextW == "DISTINCT") {
        afterSetOpBreak = true;
      } else {
        for (unsigned b = 0; b < style.blankLinesAroundSetOperator; ++b)
          docs.push_back(arena.hardLine());
        forceBreakNext = true;
        forceBreakIndent = 0;
      }
    } else if (afterSetOpBreak) {
      afterSetOpBreak = false;
      for (unsigned b = 0; b < style.blankLinesAroundSetOperator; ++b)
        docs.push_back(arena.hardLine());
      forceBreakNext = true;
      forceBreakIndent = 0;
    }
    if (isJoinClauseLead(tokens, i) && parenDepth == 0) sawJoinSinceFrom = true;

    if (up == "DECLARE" && hasProceduralRoot) {
      inDeclareSection = true;
    } else if (up == "BEGIN" && hasProceduralRoot && isProceduralBlockStart(tokens, i)) {
      inDeclareSection = false;
      ++blockDepth;
    } else if (hasProceduralRoot && blockDepth > 0 &&
               (up == "IF" || up == "LOOP" || up == "WHILE" || up == "REPEAT" || up == "TRY")) {
      const std::string prevW =
          i > 0 && tokens[i - 1].token->tokenKind == TokenKind::Word
              ? upperAscii(tokens[i - 1].token->text)
              : std::string{};
      if (prevW != "END" && prevW != "ELSIF") ++blockDepth;
    }
    if (up == "VALUES" && parenDepth == 0 && valuesIsMultiRow[i] &&
        style.valuesRows == compiler::ListLayout::Vertical) {
      forceBreakNext = true;
      forceBreakIndent = ciw;
    }
    if (up == "CASE") {
      const int innerBase =
          (caseDepth > 0 && !caseBaseIndentStack.empty() && !atLineStart)
              ? std::max(currentLineIndent, caseBaseIndentStack.back() + iw)
              : currentLineIndent;
      caseBaseIndentStack.push_back(innerBase);
      ++caseDepth;
    }
    if (tok->text == "," && !parenStack.empty() && parenStack.back() == ParenKind::InList &&
        !inListCommaCount.empty()) {
      ++inListCommaCount.back();
    }
    if (isOpenParen(tok->text)) {
      ParenKind pk = ParenKind::Other;
      const std::string prevUp =
          i > 0 && tokens[i - 1].token->tokenKind == TokenKind::Word
              ? upperAscii(tokens[i - 1].token->text)
              : std::string{};
      const std::string nextUpTok =
          i + 1 < tokens.size() && tokens[i + 1].token->tokenKind == TokenKind::Word
              ? upperAscii(tokens[i + 1].token->text)
              : std::string{};
      bool ovHas = false;
      bool keepInline = false;
      bool wasMultiline = false;
      if (typeModParenDepth < 0 && i > 0 && tokens[i - 1].token->tokenKind == TokenKind::Word &&
          isSqlTypeKeywordUpper(prevUp)) {
        typeModParenDepth = parenDepth;
        pk = ParenKind::TypeMod;
      } else if (prevUp == "OVER") {
        pk = ParenKind::OverWindow;
        ovHas = style.breakWindowClauses && overHasKeywords(i);
      } else if (nextUpTok == "SELECT" || nextUpTok == "WITH") {
        pk = ParenKind::SelectSub;
        wasMultiline = style.breakBeforeClauses && style.indentSubqueries &&
                       (parenFlatWidth[i] > 40 || (isWithCteStmt && prevUp == "AS"));
      } else if (prevUp == "IN" && style.inListItemsPerLine > 0 &&
                 nextUpTok != "SELECT" && nextUpTok != "WITH") {
        pk = ParenKind::InList;
      } else if (isRoutineStmt && !sawRoutineHeaderParen && parenDepth == 0) {
        sawRoutineHeaderParen = true;
        pk = ParenKind::RoutineParams;
      } else if (isCreateDdl && !sawBodyCloseParen && parenDepth == 0) {
        pk = ParenKind::DdlCols;
      } else if (sawValuesKw && parenDepth == 0) {
        pk = ParenKind::ValuesRow;
        if (!parenHasCommentOrSubquery[i]) {
          const unsigned budget =
              style.columnLimit == 0
                  ? 1000000u
                  : std::max<unsigned>(
                        style.columnLimit > static_cast<unsigned>(ciw)
                            ? style.columnLimit - static_cast<unsigned>(ciw)
                            : 60u,
                        60u);
          keepInline = parenFlatWidth[i] <= budget;
        }
      } else if (sawInsertInto && !sawValuesKw && parenDepth == 0) {
        pk = ParenKind::InsertCols;
      } else if (i > 0 && (tokens[i - 1].token->tokenKind == TokenKind::Identifier ||
                           (tokens[i - 1].token->tokenKind == TokenKind::Word &&
                            !isExpressionParenPrefixUpper(prevUp)))) {
        pk = ParenKind::FuncArgs;
        if (style.functionArguments == compiler::ListLayout::Fit &&
            !parenHasCommentOrSubquery[i]) {
          const unsigned budget =
              style.columnLimit == 0
                  ? 1000000u
                  : std::max<unsigned>(
                        style.columnLimit > static_cast<unsigned>(parenDepth * iw)
                            ? style.columnLimit - static_cast<unsigned>(parenDepth * iw)
                            : 60u,
                        60u);
          keepInline = parenFlatWidth[i] <= budget;
        }
      }
      parenStack.push_back(pk);
      inListCommaCount.push_back(0);
      overWindowHasClauses.push_back(ovHas);
      parenKeepInline.push_back(keepInline);
      parenWasMultiline.push_back(wasMultiline);
      clauseAtDepth.emplace_back();
      ++parenDepth;
    }

    // Trailing comments attached to this token
    for (std::size_t j = 0; j < tok->trailingTrivia.size(); ++j) {
      const auto &tr = tok->trailingTrivia[j];
      if (tr.kind == SyntaxKind::LineCommentTrivia ||
          tr.kind == SyntaxKind::BlockCommentTrivia) {
        emitCommentTrivia(tr, false, j, tok->trailingTrivia, false);
      }
    }
  }

  // Wrap each HardLine-delimited segment in its own Group so SoftLine inside
  // a clause (e.g. short SELECT a, b) stays flat when it fits within columnLimit,
  // instead of breaking unconditionally whenever the statement has multiple clauses.
  std::vector<int> segments;
  std::vector<int> currentSeg;
  auto flushSeg = [&] {
    if (currentSeg.empty()) return;
    if (currentSeg.size() == 1)
      segments.push_back(currentSeg.front());
    else
      segments.push_back(arena.group(arena.concat(std::move(currentSeg))));
    currentSeg.clear();
  };
  for (int docId : docs) {
    const auto &nd = arena.nodes[docId];
    const bool isHardBreak =
        nd.kind == DocArena::Kind::HardLine ||
        (nd.kind == DocArena::Kind::Indent && nd.children.size() == 1 &&
         arena.nodes[nd.children.front()].kind == DocArena::Kind::HardLine);
    if (isHardBreak) {
      flushSeg();
      segments.push_back(docId);
    } else {
      currentSeg.push_back(docId);
    }
  }
  flushSeg();
  return arena.concat(std::move(segments));
}

CstFormatResult formatSqlCstPreservingTriviaImpl(Dialect dialect,
                                                 std::string_view source,
                                                 const FormatStyle &style,
                                                 const FormatOptions &options,
                                                 GreenNodeCache *cache,
                                                 unsigned depth) {
  CstFormatResult res;
  if (depth > 4) {
    res.error = "Routine body formatting recursion limit exceeded";
    return res;
  }
  if (source.empty()) {
    res.ok = true;
    return res;
  }

  GreenNodeCache localCache;
  GreenNodeCache *useCache = cache ? cache : &localCache;

  std::string_view eol = "\n";
  if (style.lineEnding == LineEnding::CRLF) {
    eol = "\r\n";
  } else if (style.lineEnding == LineEnding::Preserve &&
             source.find("\r\n") != std::string_view::npos) {
    eol = "\r\n";
  }

  if (options.bestEffortOnSyntaxError && depth == 0) {
    const auto segments = cst_recovery::splitAroundMalformedLexLines(source);
    if (segments.size() > 1) {
      const unsigned blankBetween = std::min<unsigned>(style.blankLinesBetweenStatements, 2);
      FormatStyle segStyle = style;
      segStyle.finalNewline = false;
      std::vector<std::string> segChunks;
      segChunks.reserve(segments.size());
      for (const auto &seg : segments) {
        if (options.shouldStop && options.shouldStop()) {
          res.error = "Formatting cancelled or timed out";
          return res;
        }
        if (!seg.hasMalformedLex) {
          const auto sub = formatSqlCstPreservingTriviaImpl(
              dialect, seg.text, segStyle, options, useCache, depth + 1);
          if (sub.ok && !sub.sql.empty()) {
            segChunks.push_back(sub.sql);
            res.formattedStatements += sub.formattedStatements;
            res.bestEffortFormattedStatements += sub.bestEffortFormattedStatements;
            res.verbatimErrorStatements += sub.verbatimErrorStatements;
            res.preservedComments += sub.preservedComments;
            continue;
          }
        }
        const auto rec = cst_recovery::formatBestEffortResilient(
            dialect, seg.text, segStyle, options, eol);
        if (rec.ok && !rec.sql.empty()) {
          segChunks.push_back(rec.sql);
          ++res.bestEffortFormattedStatements;
          ++res.formattedStatements;
        } else {
          std::string verbatim = trimOuterWhitespacePreservingComments(seg.text);
          if (!verbatim.empty()) {
            segChunks.push_back(std::move(verbatim));
            ++res.verbatimErrorStatements;
          }
        }
      }
      std::string assembled;
      assembled.reserve(source.size() + 64);
      for (std::size_t i = 0; i < segChunks.size(); ++i) {
        if (i > 0) {
          assembled += eol;
          for (unsigned b = 0; b < blankBetween; ++b) assembled += eol;
        }
        assembled += segChunks[i];
      }
      if (style.finalNewline && !assembled.empty()) assembled += eol;
      if (assembled.size() > options.maxOutputBytes) {
        res.error = "Formatted output exceeded maxOutputBytes limit";
        return res;
      }
      if (!cst_recovery::verifyBestEffortLossless(source, assembled)) {
        res.error = "Best-effort formatter lossless check failed";
        return res;
      }
      res.ok = true;
      res.sql = std::move(assembled);
      return res;
    }
  }

  const CstParseResult parsed =
      parseSqlCst(dialect, source, options.language, useCache, /*preferMainParserEvents=*/true);
  if (!parsed.green || parsed.green->kind != SyntaxKind::Script) {
    res.error = "Failed to build SQL CST";
    return res;
  }

  std::vector<const GreenNode *> statements;
  std::vector<const GreenToken *> eofTokens;
  for (const auto &ch : parsed.green->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      if (sub && sub->kind == SyntaxKind::Statement) {
        statements.push_back(sub.get());
      }
    } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
      if (tk && tk->kind == SyntaxKind::EndOfFile) {
        eofTokens.push_back(tk.get());
      }
    }
  }

  std::vector<std::string> renderedChunks;
  renderedChunks.reserve(statements.size() + 1);

  bool fmtEnabled = true;
  for (const GreenNode *stmt : statements) {
    if (options.shouldStop && options.shouldStop()) {
      res.error = "Formatting cancelled or timed out";
      return res;
    }

    bool sawDirective = false;
    const bool directiveDisabled =
        style.respectFormatDirectives &&
        fmt_post::updateFormatDirectiveState(*stmt, fmtEnabled, sawDirective);

    if (directiveDisabled || containsErrorNodeOrFlag(*stmt)) {
      std::string verbatim = trimOuterWhitespacePreservingComments(stmt->toText());
      if (!directiveDisabled && options.bestEffortOnSyntaxError && !verbatim.empty()) {
        FormatStyle stmtStyle = style;
        stmtStyle.finalNewline = false;
        if (const auto rec = cst_recovery::formatBestEffortResilient(
                dialect, verbatim, stmtStyle, options, eol);
            rec.ok && !rec.sql.empty()) {
          renderedChunks.push_back(rec.sql);
          ++res.bestEffortFormattedStatements;
          ++res.formattedStatements;
          continue;
        }
      }
      if (!verbatim.empty()) {
        renderedChunks.push_back(std::move(verbatim));
        if (!directiveDisabled) ++res.verbatimErrorStatements;
      }
      continue;
    }

    DocArena arena;
    std::vector<int> leadingParts;
    bool isRoutineChunk = false;
    const int bodyDoc = formatHealthyStatement(
        dialect, *stmt, style, options, depth, arena, leadingParts, &isRoutineChunk);
    std::string chunk;
    if (!leadingParts.empty()) {
      chunk += renderDoc(arena, arena.concat(std::move(leadingParts)), style, eol);
    }
    chunk += renderDoc(arena, bodyDoc, style, eol);
    while (!chunk.empty() && (chunk.back() == '\n' || chunk.back() == '\r')) {
      chunk.pop_back();
    }
    chunk = fmt_post::applyPostLayoutTransforms(std::move(chunk), style, eol, isRoutineChunk);
    if (!chunk.empty()) {
      renderedChunks.push_back(std::move(chunk));
      ++res.formattedStatements;
    }
  }

  // Trailing file-level comments attached to EndOfFile (leading or trailing trivia)
  std::string trailingComments;
  auto appendEofComments = [&](const std::vector<GreenTrivia> &trivia) {
    for (const auto &tr : trivia) {
      if (tr.kind == SyntaxKind::LineCommentTrivia ||
          tr.kind == SyntaxKind::BlockCommentTrivia) {
        if (!trailingComments.empty()) trailingComments += eol;
        trailingComments += tr.text;
      }
    }
  };
  for (const GreenToken *eof : eofTokens) {
    appendEofComments(eof->leadingTrivia);
    appendEofComments(eof->trailingTrivia);
  }
  if (!trailingComments.empty()) {
    renderedChunks.push_back(std::move(trailingComments));
  }

  std::string assembled;
  assembled.reserve(source.size() + 64);
  const unsigned blankBetween = std::min<unsigned>(style.blankLinesBetweenStatements, 2);
  for (std::size_t i = 0; i < renderedChunks.size(); ++i) {
    if (i > 0) {
      assembled += eol;
      // Avoid inserting extra blank lines if previous chunk already ended inside a line comment
      const bool isTrailingCommentBlock =
          (!trailingComments.empty() && i + 1 == renderedChunks.size());
      const unsigned blanks = isTrailingCommentBlock ? 0 : blankBetween;
      for (unsigned b = 0; b < blanks; ++b) {
        assembled += eol;
      }
    }
    assembled += renderedChunks[i];
  }
  if (style.finalNewline && !assembled.empty()) {
    assembled += eol;
  }

  if (assembled.size() > options.maxOutputBytes) {
    res.error = "Formatted output exceeded maxOutputBytes limit";
    return res;
  }

  std::size_t commentCount = 0;
  std::string verifyErr;
  if (options.bestEffortOnSyntaxError && res.bestEffortFormattedStatements > 0) {
    if (!cst_recovery::verifyBestEffortLossless(source, assembled)) {
      res.error = "Best-effort formatter lossless check failed";
      return res;
    }
  } else if (!fmt_post::verifyLosslessOutput(dialect, source, assembled, *parsed.green, options,
                                             commentCount, verifyErr)) {
    res.error = std::move(verifyErr);
    return res;
  }

  res.ok = true;
  res.sql = std::move(assembled);
  res.preservedComments = commentCount;
  return res;
}

} // namespace

std::vector<SqlLexicalSegment> splitSqlAroundMalformedLexLines(std::string_view source) {
  std::vector<SqlLexicalSegment> out;
  const auto segments = cst_recovery::splitAroundMalformedLexLines(source);
  out.reserve(segments.size());
  for (const auto &seg : segments) {
    const std::size_t begin = static_cast<std::size_t>(seg.text.data() - source.data());
    out.push_back({begin, begin + seg.text.size(), seg.hasMalformedLex});
  }
  return out;
}

CstFormatResult formatSqlCstPreservingTrivia(Dialect dialect,
                                             std::string_view source,
                                             const FormatStyle &style,
                                             const FormatOptions &options,
                                             GreenNodeCache *cache) {
  return formatSqlCstPreservingTriviaImpl(dialect, source, style, options, cache, 0);
}

compiler::FormatResult formatSqlPreferred(Dialect dialect,
                                          std::string source,
                                          const FormatStyle &style,
                                          FormatOptions options,
                                          GreenNodeCache *cache) {
  // Tier 1: strict healthy CST formatting (no syntax errors).
  FormatOptions strictOpts = options;
  strictOpts.bestEffortOnSyntaxError = false;
  const auto cstFmt =
      formatSqlCstPreservingTrivia(dialect, source, style, strictOpts, cache);
  if (cstFmt.ok && cstFmt.verbatimErrorStatements == 0) {
    compiler::FormatResult out;
    out.mapping = fmt_post::buildCstTokenMapping(dialect, source, cstFmt.sql, options);
    out.sql = cstFmt.sql;
    out.syntaxSupported = true;
    return out;
  }

  // Tier 2: full dialect-aware layout engine (handles PL/SQL, Dameng, Oracle,
  // SQL Server, MySQL DELIMITER, Firebird SET TERM, SQL*Plus '/', etc.).
  auto fallback = compiler::formatSql(dialect, source, style, options);
  if (fallback.ok()) {
    const bool hasExtraAlign =
        style.alignDdlColumns || style.alignCaseWhen || style.alignDeclareVariables ||
        (style.clauseAlignment == compiler::ClauseAlignment::RiverRight &&
         style.breakBeforeClauses);
    if (hasExtraAlign) {
      std::string_view eol = (style.lineEnding == LineEnding::CRLF ||
                              (style.lineEnding == LineEnding::Preserve &&
                               fallback.sql.find("\r\n") != std::string::npos))
                                 ? "\r\n"
                                 : "\n";
      std::string transformed = fmt_post::applyPostLayoutTransforms(fallback.sql, style, eol);
      if (transformed != fallback.sql &&
          cst_recovery::verifyBestEffortLossless(fallback.sql, transformed)) {
        fallback.sql = std::move(transformed);
      }
    }
    return fallback;
  }

  // Tier 3: resilient best-effort recovery ONLY when Tier 2 failed on a
  // non-fatal (syntax/lexical) error.
  if (options.bestEffortOnSyntaxError && !fallback.diagnostics.empty()) {
    const auto code = fallback.diagnostics.front().code;
    if (code != compiler::DiagnosticCode::Stopped &&
        code != compiler::DiagnosticCode::ResourceLimit &&
        code != compiler::DiagnosticCode::InvalidEncoding) {
      const auto recCst =
          formatSqlCstPreservingTrivia(dialect, source, style, options, cache);
      if (recCst.ok && recCst.formattedStatements > 0) {
        compiler::FormatResult out;
        if (recCst.bestEffortFormattedStatements == 0)
          out.mapping = fmt_post::buildCstTokenMapping(dialect, source, recCst.sql, options);
        out.sql = recCst.sql;
        out.syntaxSupported = false;
        return out;
      }
      std::string_view eol = (style.lineEnding == LineEnding::CRLF ||
                              (style.lineEnding == LineEnding::Preserve &&
                               source.find("\r\n") != std::string::npos))
                                 ? "\r\n"
                                 : "\n";
      if (const auto rec =
              cst_recovery::formatBestEffortResilient(dialect, source, style, options, eol);
          rec.ok) {
        compiler::FormatResult out;
        out.sql = rec.sql;
        out.syntaxSupported = false;
        return out;
      }
    }
  }
  if (!options.bestEffortOnSyntaxError && cstFmt.ok &&
      !(cstFmt.formattedStatements == 0 && cstFmt.verbatimErrorStatements > 0)) {
    compiler::FormatResult out;
    out.mapping = fmt_post::buildCstTokenMapping(dialect, source, cstFmt.sql, options);
    out.sql = cstFmt.sql;
    out.syntaxSupported = true;
    return out;
  }
  return fallback;
}

compiler::FormatResult formatSqlRangePreferred(Dialect dialect,
                                               std::string source,
                                               compiler::SourceRange range,
                                               const FormatStyle &style,
                                               FormatOptions options,
                                               GreenNodeCache *cache) {
  FormatOptions strictOpts = options;
  strictOpts.bestEffortOnSyntaxError = false;
  const auto cstRes =
      formatStatementRangePreservingTrivia(dialect, source, range, style, strictOpts, cache);
  if (cstRes.ok) {
    compiler::FormatResult out;
    out.mapping = fmt_post::buildCstTokenMapping(dialect, source, cstRes.newText, options);
    out.sql = cstRes.newText;
    out.syntaxSupported = true;
    return out;
  }
  if (range.end > range.begin && range.end <= source.size()) {
    const std::string_view slice(source.data() + range.begin, range.end - range.begin);
    std::size_t leadEnd = 0;
    while (leadEnd < slice.size() &&
           (slice[leadEnd] == ' ' || slice[leadEnd] == '\t' ||
            slice[leadEnd] == '\r' || slice[leadEnd] == '\n')) {
      ++leadEnd;
    }
    std::size_t trailStart = slice.size();
    while (trailStart > leadEnd &&
           (slice[trailStart - 1] == ' ' || slice[trailStart - 1] == '\t' ||
            slice[trailStart - 1] == '\r' || slice[trailStart - 1] == '\n')) {
      --trailStart;
    }
    if (trailStart > leadEnd) {
      const std::string_view leadWs = slice.substr(0, leadEnd);
      const std::string_view inner = slice.substr(leadEnd, trailStart - leadEnd);
      const std::string_view trailWs = slice.substr(trailStart);
      FormatStyle sliceStyle = style;
      sliceStyle.finalNewline = false;
      auto sliceRes = formatSqlPreferred(dialect, std::string(inner), sliceStyle, options, cache);
      if (sliceRes.ok()) {
        compiler::FormatResult out;
        out.sql.reserve(range.begin + leadWs.size() + sliceRes.sql.size() + trailWs.size() +
                        (source.size() - range.end));
        out.sql.append(source, 0, range.begin);
        out.sql.append(leadWs);
        out.sql.append(sliceRes.sql);
        out.sql.append(trailWs);
        out.sql.append(source, range.end, source.size() - range.end);
        const std::size_t base = range.begin + leadWs.size();
        for (auto &m : sliceRes.mapping) {
          m.before.begin += base;
          m.before.end += base;
          m.after.begin += base;
          m.after.end += base;
        }
        out.mapping = std::move(sliceRes.mapping);
        out.syntaxSupported = sliceRes.syntaxSupported;
        return out;
      }
    }
  }
  auto fallback = compiler::formatSqlRange(dialect, source, range, style, options);
  if (!fallback.ok() && options.bestEffortOnSyntaxError && !fallback.diagnostics.empty()) {
    const auto code = fallback.diagnostics.front().code;
    if (code != compiler::DiagnosticCode::Stopped &&
        code != compiler::DiagnosticCode::ResourceLimit &&
        code != compiler::DiagnosticCode::InvalidEncoding) {
      const auto recRes =
          formatStatementRangePreservingTrivia(dialect, source, range, style, options, cache);
      if (recRes.ok) {
        compiler::FormatResult out;
        out.sql = recRes.newText;
        out.syntaxSupported = false;
        return out;
      }
    }
  }
  return fallback;
}

} // namespace quesail::sql::cst
