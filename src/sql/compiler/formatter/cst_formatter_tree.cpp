// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_formatter_tree.hpp"
#include "cst_formatter_tokens.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::cst::fmt_tree {
namespace {

using compiler::BooleanOperatorPosition;
using compiler::CaseThenStyle;
using compiler::CaseWhenIndent;
using compiler::ClauseBodyStyle;
using compiler::CommaPosition;
using compiler::FormatStyle;
using compiler::ListLayout;
using compiler::TokenKind;
using fmt_doc::DocArena;
using fmt_doc::NodeMetrics;
using fmt_doc::hasCommentTrivia;
using fmt_doc::measureNode;
using fmt_doc::nodeContainsKind;
using fmt_tokens::AtomKind;
using fmt_tokens::TokenAtom;
using fmt_tokens::isAfterTableTargetKeyword;
using fmt_tokens::isDdlOptionLeadWord;
using fmt_tokens::isJoinStartWord;
using fmt_tokens::isProceduralBlockStartWord;
using fmt_tokens::isSetOpWord;

TokenAtom tokenToAtom(const GreenToken *tk, std::string &upperBuf) {
  if (!tk) return {};
  AtomKind ak = AtomKind::Other;
  if (tk->kind == SyntaxKind::Semicolon) {
    ak = AtomKind::Semicolon;
  } else if (tk->tokenKind == TokenKind::Word) {
    ak = AtomKind::Word;
    upperBuf = fmt_tokens::upperAscii(tk->text);
  } else if (tk->tokenKind == TokenKind::Identifier) {
    ak = AtomKind::QuotedIdent;
  } else if (tk->tokenKind == TokenKind::String || tk->tokenKind == TokenKind::BinaryLiteral) {
    ak = AtomKind::String;
  } else if (tk->tokenKind == TokenKind::Number) {
    ak = AtomKind::Number;
  } else if (tk->tokenKind == TokenKind::Symbol) {
    ak = AtomKind::Symbol;
  }
  return {ak, tk->text, upperBuf};
}

class TreeFormatter {
public:
  TreeFormatter(const GreenNode &stmtNode,
                const FormatStyle &style,
                unsigned depth,
                DocArena &arena,
                std::vector<int> &leadingFileParts,
                const TreeFormatCallbacks &callbacks)
      : stmt_(stmtNode),
        style_(style),
        depth_(depth),
        arena_(arena),
        leadingFileParts_(leadingFileParts),
        callbacks_(callbacks),
        iw_(static_cast<int>(std::clamp<unsigned>(style.indentWidth, 1, 16))),
        ciw_(static_cast<int>(std::clamp<unsigned>(style.continuationIndentWidth, 0, 16))) {
    collectPreorderTokens(stmtNode);
    detectStatementRole();
  }

  bool isRoutine() const { return isRoutineStmt_ || hasProceduralRoot_; }
  int proceduralBaseIndent() const { return hasProceduralRoot_ ? std::max(inDeclare_ ? 1 : 0, blockDepth_) * iw_ : 0; }

  int run() {
    if (tokens_.empty()) return arena_.text("");

    // Short-statement single-line fast path.
    if (style_.shortStatementSingleLineLimit > 0 && !hasAnyComment_ && !isRoutine()) {
      std::string flat;
      for (std::size_t i = 0; i < tokens_.size(); ++i) {
        if (i > 0 && needsSpaceAt(i)) flat.push_back(' ');
        flat += spellToken(i);
      }
      if (flat.size() <= style_.shortStatementSingleLineLimit) {
        return arena_.text(std::move(flat));
      }
    }

    // Emit leading file comments attached to the very first token before body.
    if (!tokens_.empty()) {
      const auto &lead = tokens_.front()->leadingTrivia;
      for (std::size_t j = 0; j < lead.size(); ++j) {
        if (lead[j].kind == SyntaxKind::LineCommentTrivia ||
            lead[j].kind == SyntaxKind::BlockCommentTrivia) {
          emitCommentTrivia(lead[j], 0, j, lead, /*beforeFirstToken=*/true);
        }
      }
    }

    formatNode(stmt_, /*baseIndent=*/0);
    return buildGroupedSegments();
  }

private:
  // Active layout context carried strictly on the C++ recursion stack (not global stacks).
  struct Scope {
    int indent = 0;
    SyntaxKind listKind = SyntaxKind::ErrorNode;
    std::optional<ListLayout> listLayout;
    bool insideOverWindow = false;
    bool insideJoinClause = false;
    bool insideSubquery = false;
    bool insideValuesClause = false;
    bool insideTypeMod = false;
    bool insideInList = false;
    unsigned inListCount = 0;
    unsigned inListLimit = 0;
    bool isDdlBody = false;
    bool suppressOuterBreak = false;
  };

  void collectPreorderTokens(const GreenNode &node) {
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
          if (tk->kind != SyntaxKind::EndOfFile) tokens_.push_back(tk.get());
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub) collectPreorderTokens(*sub);
      }
    }
  }

  void detectStatementRole() {
    for (std::size_t i = 0; i < tokens_.size(); ++i) {
      if (hasCommentTrivia(*tokens_[i])) hasAnyComment_ = true;
      if (tokens_[i]->tokenKind == TokenKind::Word) {
        const std::string up = fmt_tokens::upperAscii(tokens_[i]->text);
        if (up == "LANGUAGE" && i + 1 < tokens_.size() &&
            tokens_[i + 1]->tokenKind == TokenKind::Word && routineLang_.empty()) {
          routineLang_ = fmt_tokens::lowerAscii(tokens_[i + 1]->text);
        }
        if (up == "DECLARE") hasProceduralRoot_ = true;
        else if (up == "BEGIN") {
          const std::string nx = nextWordUpper(i);
          const bool nextSemi = (i + 1 < tokens_.size() && tokens_[i + 1]->kind == SyntaxKind::Semicolon);
          if (isProceduralBlockStartWord(up, nx, nextSemi)) hasProceduralRoot_ = true;
        }
      }
    }
    if (!tokens_.empty() && tokens_[0]->tokenKind == TokenKind::Word) {
      const std::string head = fmt_tokens::upperAscii(tokens_[0]->text);
      if (head == "CREATE") {
        for (std::size_t i = 1; i < std::min<std::size_t>(tokens_.size(), 6); ++i) {
          if (tokens_[i]->tokenKind != TokenKind::Word) continue;
          const std::string w = fmt_tokens::upperAscii(tokens_[i]->text);
          if (w == "TABLE" || w == "SEQUENCE") { isCreateDdl_ = true; break; }
          if (w == "FUNCTION" || w == "PROCEDURE" || w == "TRIGGER") {
            isRoutineStmt_ = true;
            if (w == "TRIGGER") { isTriggerStmt_ = true; isEventTrigger_ = (prevWordUpper(i) == "EVENT"); }
            break;
          }
          if (w == "VIEW") { isViewStmt_ = true; viewKwIdx_ = i; break; }
        }
      }
      if (!isViewStmt_ && !isEventStmt_ && !isCreateDdl_ && !isRoutineStmt_ &&
          (head == "CREATE" || head == "ALTER")) {
        int localDepth = 0;
        const std::size_t limit = std::min<std::size_t>(tokens_.size(), 64);
        for (std::size_t i = 1; i < limit; ++i) {
          if (tokens_[i]->text == "(") { ++localDepth; continue; }
          if (tokens_[i]->text == ")") { if (localDepth > 0) --localDepth; continue; }
          if (localDepth > 0) continue;
          if (tokens_[i]->kind == SyntaxKind::Semicolon) break;
          if (tokens_[i]->tokenKind != TokenKind::Word) continue;
          const std::string w = fmt_tokens::upperAscii(tokens_[i]->text);
          if (w == "VIEW") { isViewStmt_ = true; viewKwIdx_ = i; break; }
          if (w == "TRIGGER") { isRoutineStmt_ = isTriggerStmt_ = true; isEventTrigger_ = (prevWordUpper(i) == "EVENT"); break; }
          if (w == "EVENT" && nextWordUpper(i) != "TRIGGER") { isEventStmt_ = true; break; }
          if (w == "AS" || w == "IS" || w == "SELECT" || w == "WITH" || w == "BEGIN") break;
        }
      }
    }
    if (isViewStmt_ && viewKwIdx_ != std::string::npos) detectViewColumnList();
    if (!tokens_.empty() && tokens_[0]->tokenKind == TokenKind::Word &&
        fmt_tokens::upperAscii(tokens_[0]->text) == "WITH") {
      isWithCteStmt_ = true;
    }
    if (!tokens_.empty() && tokens_[0]->tokenKind == TokenKind::Word &&
        fmt_tokens::upperAscii(tokens_[0]->text) == "MERGE") {
      isMergeStmt_ = true;
    }
    if (tokens_.size() >= 2 &&
        tokens_[0]->tokenKind == TokenKind::Word &&
        tokens_[1]->tokenKind == TokenKind::Word &&
        fmt_tokens::upperAscii(tokens_[0]->text) == "ALTER" &&
        fmt_tokens::upperAscii(tokens_[1]->text) == "TABLE") {
      isAlterTable_ = true;
    }
    if (!tokens_.empty() && tokens_[0]->tokenKind == TokenKind::Word &&
        fmt_tokens::upperAscii(tokens_[0]->text) == "CREATE" &&
        tokens_.size() >= 2 && tokens_[1]->tokenKind == TokenKind::Word &&
        fmt_tokens::upperAscii(tokens_[1]->text) == "SEQUENCE") {
      sawCreateDdlBodyClose_ = true;
    }
    formatDollarBody_ =
        style_.formatRoutineBodies && depth_ < 4 &&
        !fmt_doc::isNonSqlRoutineLanguage(routineLang_);
  }

  std::string wordUpper(std::size_t idx) const {
    if (idx >= tokens_.size() || tokens_[idx]->tokenKind != TokenKind::Word) return {};
    return fmt_tokens::upperAscii(tokens_[idx]->text);
  }
  std::string prevWordUpper(std::size_t idx) const { return idx > 0 ? wordUpper(idx - 1) : std::string{}; }
  std::string nextWordUpper(std::size_t idx) const { return idx + 1 < tokens_.size() ? wordUpper(idx + 1) : std::string{}; }

  bool isUnaryAt(std::size_t idx) const {
    if (idx >= tokens_.size()) return false;
    const std::string_view txt = tokens_[idx]->text;
    if (txt != "-" && txt != "+") return false;
    if (idx == 0) return true;
    std::string prevUp;
    const TokenAtom prev = tokenToAtom(tokens_[idx - 1], prevUp);
    return fmt_tokens::isUnarySignContext(txt, &prev);
  }

  bool needsSpaceAt(std::size_t idx) const {
    if (idx == 0 || idx >= tokens_.size()) return false;
    if (idx == viewColListOpenIdx_) return true;
    std::string prevUp, curUp, nextUp;
    const TokenAtom prev = tokenToAtom(tokens_[idx - 1], prevUp);
    const TokenAtom cur = tokenToAtom(tokens_[idx], curUp);
    TokenAtom next;
    const TokenAtom *nextPtr = nullptr;
    if (idx + 1 < tokens_.size()) {
      next = tokenToAtom(tokens_[idx + 1], nextUp);
      nextPtr = &next;
    }
    const bool adjacent =
        tokens_[idx - 1]->trailingTrivia.empty() && tokens_[idx]->leadingTrivia.empty();
    return fmt_tokens::needsSpaceBetweenAtoms(
        prev, cur, nextPtr, isUnaryAt(idx - 1), isUnaryAt(idx), adjacent, style_);
  }

  std::string spellToken(std::size_t idx) const {
    const GreenToken *tok = tokens_[idx];
    if (tok->tokenKind != TokenKind::Word) return tok->text;
    const std::string up = fmt_tokens::upperAscii(tok->text);
    if (up == "OFFSET" && !isPaginationOffsetToken(idx, nullptr)) return tok->text;
    const bool followedByParen = idx + 1 < tokens_.size() && tokens_[idx + 1]->text == "(";
    const bool afterTableTarget = isAfterTableTargetKeyword(prevWordUpper(idx));
    return fmt_tokens::formatWordCase(tok->text, up, followedByParen, afterTableTarget, style_);
  }

  void pushHardBreak(int indent) {
    if (!atLineStart_) {
      docs_.push_back(indent > 0 ? arena_.indent(indent, arena_.hardLine()) : arena_.hardLine());
      atLineStart_ = true; currentLineIndent_ = currentLineCol_ = indent;
    } else if (!docs_.empty() && indent > 0) {
      auto &last = arena_.nodes[docs_.back()];
      if (last.kind == DocArena::Kind::HardLine) {
        docs_.back() = arena_.indent(indent, arena_.hardLine());
        currentLineIndent_ = currentLineCol_ = indent;
      } else if (last.kind == DocArena::Kind::Indent && last.children.size() == 1 &&
                 arena_.nodes[last.children.front()].kind == DocArena::Kind::HardLine) {
        last.indentDelta = indent; currentLineIndent_ = currentLineCol_ = indent;
      }
    }
  }

  void pushSoftBreak(int indent) {
    docs_.push_back(indent > 0 ? arena_.indent(indent, arena_.softLine()) : arena_.softLine());
    currentLineIndent_ = indent;
  }

  void emitCommentTrivia(const GreenTrivia &tr, int nextIndent, std::size_t idxInTrivia,
                         const std::vector<GreenTrivia> &allTrivia, bool beforeFirstToken) {
    const bool hasNlBefore = fmt_doc::triviaHasNewlineBefore(allTrivia, idxInTrivia);
    const int commentIndent = std::max(currentLineIndent_, nextIndent);
    if (tr.kind == SyntaxKind::LineCommentTrivia) {
      if (beforeFirstToken) {
        leadingFileParts_.push_back(arena_.text(tr.text));
        leadingFileParts_.push_back(arena_.hardLine());
      } else if (hasNlBefore || atLineStart_) {
        pushHardBreak(commentIndent);
        docs_.push_back(arena_.text(tr.text));
        docs_.push_back(arena_.hardLine());
      } else {
        docs_.push_back(arena_.trailingComment(commentIndent, tr.text));
        docs_.push_back(arena_.hardLine());
      }
      atLineStart_ = true; currentLineCol_ = 0;
      return;
    }
    if (tr.kind == SyntaxKind::BlockCommentTrivia) {
      const bool hasNlAfter = fmt_doc::triviaHasNewlineAfter(allTrivia, idxInTrivia);
      if (beforeFirstToken) {
        leadingFileParts_.push_back(arena_.text(tr.text));
        leadingFileParts_.push_back(hasNlAfter ? arena_.hardLine() : arena_.text(" "));
        atLineStart_ = hasNlAfter; if (hasNlAfter) currentLineCol_ = 0;
        return;
      }
      if (hasNlBefore && hasNlAfter) pushHardBreak(commentIndent);
      else if (!atLineStart_) { docs_.push_back(arena_.text(" ")); ++currentLineCol_; }
      docs_.push_back(arena_.text(tr.text));
      if (hasNlAfter) { docs_.push_back(arena_.hardLine()); atLineStart_ = true; currentLineCol_ = 0; }
      else { atLineStart_ = false; const auto nl = tr.text.rfind('\n'); currentLineCol_ = nl == std::string::npos ? currentLineCol_ + static_cast<int>(tr.text.size()) : static_cast<int>(tr.text.size() - nl - 1); }
    }
  }

  bool emitLeadingComments(std::size_t idx, int targetIndent) {
    if (idx == 0) return false;
    bool had = false;
    const auto &lead = tokens_[idx]->leadingTrivia;
    for (std::size_t j = 0; j < lead.size(); ++j) {
      if (lead[j].kind == SyntaxKind::LineCommentTrivia ||
          lead[j].kind == SyntaxKind::BlockCommentTrivia) {
        had = true;
        emitCommentTrivia(lead[j], targetIndent, j, lead, false);
      }
    }
    return had;
  }

  void emitTrailingComments(std::size_t idx) {
    const auto &trail = tokens_[idx]->trailingTrivia;
    for (std::size_t j = 0; j < trail.size(); ++j) {
      if (trail[j].kind == SyntaxKind::LineCommentTrivia ||
          trail[j].kind == SyntaxKind::BlockCommentTrivia) {
        emitCommentTrivia(trail[j], currentLineIndent_, j, trail, false);
      }
    }
  }

  std::string formatDollarIfNeeded(const GreenToken *tok, std::string spelled) {
    if (!formatDollarBody_ || tok->tokenKind != TokenKind::String || !callbacks_.formatEmbeddedSql)
      return spelled;
    std::string_view delim, body;
    if (!fmt_doc::isDollarQuotedToken(spelled, delim, body) || body.empty())
      return spelled;
    const std::string inner = callbacks_.formatEmbeddedSql(body, depth_ + 1);
    if (inner.empty()) return spelled;
    std::string rebuilt;
    rebuilt.reserve(delim.size() * 2 + inner.size() + 2);
    rebuilt.append(delim);
    rebuilt.push_back('\n');
    rebuilt.append(inner);
    if (inner.back() != '\n') rebuilt.push_back('\n');
    rebuilt.append(delim);
    return rebuilt;
  }

  void updateBetweenState(std::string_view up) {
    if (up == "BETWEEN") betweenPending_ = true;
    else if (betweenPending_ && up == "AND") betweenPending_ = false;
    else if (up == "SELECT" || up == "WHERE" || up == "HAVING" || up == "OR" ||
             up == "GROUP" || up == "ORDER" || up == "LIMIT")
      betweenPending_ = false;
  }

  std::size_t peekTokenIndex(const GreenToken *tok) const {
    if (cursor_ < tokens_.size() && tokens_[cursor_] == tok) return cursor_;
    for (std::size_t i = cursor_; i < tokens_.size(); ++i) {
      if (tokens_[i] == tok) return i;
    }
    return tokens_.size();
  }

  void emitRawToken(const GreenToken *tok,
                    int targetIndent,
                    bool forceBreakBefore,
                    bool forceSoftBreakBefore = false,
                    bool allowSpaceAfterPrev = true) {
    if (!tok || tok->kind == SyntaxKind::EndOfFile) return;
    const std::size_t idx = peekTokenIndex(tok);
    if (idx >= tokens_.size()) return;
    cursor_ = idx + 1;
    const std::string up = wordUpper(idx);

    const bool hadLeadingComment = emitLeadingComments(idx, targetIndent);

    if (idx > 0) {
      if (forceBreakBefore && isRoutine() && style_.routineMaxEmptyLines > 0 &&
          tokens_[idx - 1]->kind == SyntaxKind::Semicolon) {
        auto countLineBreaks = [](const std::vector<GreenTrivia> &trivia) {
          unsigned n = 0;
          for (const auto &tr : trivia) {
            if (tr.kind != SyntaxKind::NewlineTrivia) continue;
            for (std::size_t k = 0; k < tr.text.size(); ++k) {
              if (tr.text[k] == '\n') ++n;
              else if (tr.text[k] == '\r' && (k + 1 >= tr.text.size() || tr.text[k + 1] != '\n')) ++n;
            }
          }
          return n;
        };
        const unsigned nlCount = countLineBreaks(tokens_[idx - 1]->trailingTrivia) +
                                 countLineBreaks(tokens_[idx]->leadingTrivia);
        if (nlCount >= 2) {
          const unsigned blanks = std::min<unsigned>(nlCount - 1, style_.routineMaxEmptyLines);
          for (unsigned b = 0; b < blanks; ++b) docs_.push_back(arena_.hardLine());
        }
      }
      if (forceBreakBefore) {
        pendingBreak_ = false;
        pendingBreakIndent_ = 0;
        pushHardBreak(targetIndent);
      } else if (forceSoftBreakBefore && !atLineStart_) {
        pushSoftBreak(targetIndent);
      } else if (atLineStart_) {
        pushHardBreak(targetIndent);
      } else if (hadLeadingComment) {
        if (tok->text != "," && tok->kind != SyntaxKind::Semicolon && !fmt_tokens::isCloseParen(tok->text)) {
          docs_.push_back(arena_.text(" ")); ++currentLineCol_;
        }
      } else if (allowSpaceAfterPrev && needsSpaceAt(idx)) {
        docs_.push_back(arena_.text(" ")); ++currentLineCol_;
      }
    }
    if (atLineStart_) {
      currentLineIndent_ = currentLineCol_ = firstTokenPending_ ? 0 : targetIndent;
      if (!firstTokenPending_ && targetIndent > 0 && !docs_.empty()) {
        auto &last = arena_.nodes[docs_.back()];
        if (last.kind == DocArena::Kind::HardLine) docs_.back() = arena_.indent(targetIndent, arena_.hardLine());
      }
    }
    std::string spelled = formatDollarIfNeeded(tok, spellToken(idx));
    const auto nlPos = spelled.rfind('\n');
    currentLineCol_ = nlPos == std::string::npos ? currentLineCol_ + static_cast<int>(spelled.size()) : static_cast<int>(spelled.size() - nlPos - 1);
    docs_.push_back(arena_.text(std::move(spelled)));
    atLineStart_ = false;
    firstTokenPending_ = false;
    updateBetweenState(up);

    // Handle trailing boolean operators (e.g. WHERE a = 1 AND\n    b = 2)
    const ActiveParenWrap *activeWrap =
        (!parenWrapStack_.empty() && parenWrapStack_.back().parenDepth == parenDepth_)
            ? &parenWrapStack_.back()
            : nullptr;
    if (style_.breakBeforeBooleanOperators &&
        style_.booleanOperatorPosition == BooleanOperatorPosition::Trailing &&
        !betweenPending_ &&
        (up == "AND" || (up == "OR" && !fmt_tokens::isNonPredicateOr(
            prevWordUpper(idx), nextWordUpper(idx), isTriggerStmt_ && !sawTriggerBody_ && parenDepth_ == 0))) &&
        (relParenDepth() == 0 || style_.breakBooleanGroups || (activeWrap && activeWrap->wrapBool))) {
      pendingBreak_ = true;
      pendingBreakIndent_ = (activeWrap && activeWrap->wrapBool) ? activeWrap->indent : (targetIndent + ciw_);
    }

    // Handle ClauseBodyStyle::NewLineIndented
    if (style_.clauseBodyStyle == ClauseBodyStyle::NewLineIndented &&
        relParenDepth() == 0 && idx + 1 < tokens_.size() &&
        (up == "SELECT" || up == "FROM" || up == "WHERE" || up == "HAVING" ||
         up == "SET" || up == "VALUES" ||
         (up == "BY" && idx > 0 &&
          (prevWordUpper(idx) == "GROUP" || prevWordUpper(idx) == "ORDER")))) {
      pendingBreak_ = true;
      pendingBreakIndent_ = std::max(currentLineIndent_, proceduralBaseIndent()) + ciw_;
    }

    // Track paren depth only for top-level clause/boolean helpers & DDL close
    if (fmt_tokens::isOpenParen(tok->text)) ++parenDepth_;
    else if (fmt_tokens::isCloseParen(tok->text) && parenDepth_ > 0) {
      --parenDepth_;
      if (isCreateDdl_ && parenDepth_ == 0) sawCreateDdlBodyClose_ = true;
    }
    if (tok->kind == SyntaxKind::Semicolon && parenDepth_ == 0) {
      sawValuesKw_ = false;
      sawInsertInto_ = false;
      if (hasProceduralRoot_ && (blockDepth_ > 0 || inDeclare_)) {
        pendingBreak_ = true;
        pendingBreakIndent_ = proceduralBaseIndent();
      }
    }

    emitTrailingComments(idx);
  }

  void consumePendingBreak(bool &breakNow, int &indent) {
    if (pendingBreak_) {
      breakNow = true;
      indent = pendingBreakIndent_;
      pendingBreak_ = false;
      pendingBreakIndent_ = 0;
    }
  }

  bool isPaginationOffsetToken(std::size_t idx, const Scope *scope) const {
    if (scope && (scope->listKind == SyntaxKind::ColumnDefList ||
                  scope->listKind == SyntaxKind::SelectItemList ||
                  scope->listKind == SyntaxKind::InsertColumnList))
      return false;
    if (idx == 0 || idx + 1 >= tokens_.size()) return false;
    const std::string_view prevTxt = tokens_[idx - 1]->text;
    if (prevTxt == "," || prevTxt == "(" || prevTxt == "." || prevTxt == "=" ||
        prevTxt == "<>" || prevTxt == "!=" || prevTxt == "<" || prevTxt == ">" ||
        prevTxt == "<=" || prevTxt == ">=" || prevTxt == "+" || prevTxt == "-" ||
        prevTxt == "*" || prevTxt == "/" || prevTxt == "||")
      return false;
    const std::string prevUp = prevWordUpper(idx);
    if (prevUp == "SELECT" || prevUp == "DISTINCT" || prevUp == "ALL" ||
        prevUp == "WHERE" || prevUp == "AND" || prevUp == "OR" || prevUp == "NOT" ||
        prevUp == "ON" || prevUp == "BY" || prevUp == "SET" || prevUp == "AS" ||
        prevUp == "FROM" || prevUp == "JOIN" || prevUp == "INTO" || prevUp == "TABLE" ||
        prevUp == "CASE" || prevUp == "WHEN" || prevUp == "THEN" || prevUp == "ELSE" ||
        prevUp == "UPDATE" || prevUp == "GROUP" || prevUp == "ORDER" ||
        prevUp == "HAVING" || prevUp == "VALUES")
      return false;
    const std::string_view nextTxt = tokens_[idx + 1]->text;
    if (nextTxt == "," || nextTxt == ")" || nextTxt == ";" || nextTxt == "=" ||
        nextTxt == "<>" || nextTxt == "!=" || nextTxt == "<" || nextTxt == ">" ||
        nextTxt == "<=" || nextTxt == ">=" || nextTxt == "+" || nextTxt == "-" ||
        nextTxt == "*" || nextTxt == "/")
      return false;
    const std::string nextUp = nextWordUpper(idx);
    if (nextUp == "FROM" || nextUp == "WHERE" || nextUp == "GROUP" || nextUp == "ORDER" ||
        nextUp == "HAVING" || nextUp == "LIMIT" || nextUp == "UNION" ||
        nextUp == "INTERSECT" || nextUp == "EXCEPT" || nextUp == "AS" ||
        nextUp == "IN" || nextUp == "IS" || nextUp == "LIKE" || nextUp == "BETWEEN" ||
        nextUp == "AND" || nextUp == "OR")
      return false;
    return true;
  }

  bool isMajorBreakWord(std::size_t idx, const Scope &scope) const {
    if (idx == 0 || idx >= tokens_.size() || tokens_[idx]->tokenKind != TokenKind::Word)
      return false;
    const std::string up = wordUpper(idx);
    const std::string prevUp = prevWordUpper(idx);
    const std::string nextUp = nextWordUpper(idx);
    if (scope.insideOverWindow || inOverWindow_) return false;
    if (up == "SELECT") {
      return tokens_[idx - 1]->text != "(";
    }
    if (up == "FROM") return prevUp != "DELETE";
    if (up == "WHERE" || up == "HAVING" || up == "WINDOW" || up == "RETURNING" ||
        up == "QUALIFY" || up == "VALUES" || up == "USING")
      return true;
    if (up == "SET") return true;
    if (isMergeStmt_ && parenDepth_ == 0) {
      if (up == "ON") return true;
      if (up == "WHEN" && (nextUp == "MATCHED" || nextUp == "NOT")) return true;
    }
    if ((up == "GROUP" || up == "ORDER") && nextUp == "BY") return true;
    if (up == "START" && nextUp == "WITH" && !isCreateDdl_) return true;
    if (up == "CONNECT" && nextUp == "BY") return true;
    if (up == "ORDER" && nextUp == "SIBLINGS") return true;
    if (up == "LIMIT" || up == "FETCH") return true;
    if (up == "OFFSET") return isPaginationOffsetToken(idx, &scope);
    if (isSetOpWord(up)) return style_.breakBeforeSetOperator;
    if (style_.breakBeforeJoin && isJoinStartWord(up, prevUp, nextUp)) return true;
    if (up == "WHEN" && (nextUp == "MATCHED" || nextUp == "NOT")) return true;
    return false;
  }

  void formatTokenInScope(const GreenToken *tok, Scope &scope) {
    if (!tok || tok->kind == SyntaxKind::EndOfFile) return;
    const std::size_t idx = peekTokenIndex(tok);
    if (idx >= tokens_.size()) return;
    const std::string up = wordUpper(idx);
    const std::string prevUp = prevWordUpper(idx);
    const std::string nextUp = nextWordUpper(idx);
    const bool isSetOp = isSetOpWord(up);
    const bool isComma = tok->text == ",";
    const bool isSemi = tok->kind == SyntaxKind::Semicolon;

    bool doBreak = false;
    bool doSoftBreak = false;
    int ind = scope.indent;
    consumePendingBreak(doBreak, ind);

    if (hasProceduralRoot_ && parenDepth_ == 0 && idx > 0 &&
        (up == "BEGIN" || up == "DECLARE" || (up == "EXCEPTION" && prevUp != "RAISE") ||
         up == "ELSIF" || (up == "ELSE" && unwrappedCaseBases_.empty() && blockDepth_ > 0) ||
         (up == "END" && unwrappedCaseBases_.empty() && blockDepth_ > 0))) {
      doBreak = true;
      if (up == "END" && blockDepth_ > 0) --blockDepth_;
      ind = std::max(0, blockDepth_ - (up == "ELSIF" || up == "ELSE" ? 1 : 0)) * iw_;
    }

    if (up == "VALUES" && parenDepth_ == 0) sawValuesKw_ = true;
    if (up == "INSERT" && parenDepth_ == 0) sawInsertInto_ = true;

    // Leading comma handling inside active list scopes
    if (isComma && scope.listLayout && *scope.listLayout != ListLayout::Inline &&
        !scope.insideTypeMod && !scope.insideInList) {
      if (style_.commaPosition == CommaPosition::Leading) {
        if (*scope.listLayout == ListLayout::Vertical) { doBreak = true; ind = scope.indent; }
        else { doSoftBreak = true; ind = scope.indent; }
      }
    } else if (isAlterTable_ && parenDepth_ == 0 && !scope.listLayout && isComma &&
               style_.ddlColumns == ListLayout::Vertical &&
               style_.commaPosition == CommaPosition::Leading) {
      doBreak = true;
      ind = scope.indent + iw_;
    }

    // IN (...) list wrapping
    if (scope.insideInList && scope.inListLimit > 0 && isComma) {
      if (style_.commaPosition == CommaPosition::Leading &&
          (scope.inListCount + 1) % scope.inListLimit == 0) {
        doBreak = true;
        ind = scope.indent;
      }
    }

    if (style_.breakBeforeSemicolon && isSemi && !doBreak) {
      doBreak = true;
      ind = scope.indent;
    }

    // Unwrapped clause / join / boolean / procedural breaks (local fallback safety)
    if (!doBreak && !scope.suppressOuterBreak && idx > 0) {
      const int baseInd = std::max(scope.indent, proceduralBaseIndent());
      if (isSetOp && style_.breakBeforeSetOperator && parenDepth_ == 0) {
        for (unsigned b = 0; b < style_.blankLinesAroundSetOperator; ++b)
          docs_.push_back(arena_.hardLine());
        doBreak = true;
        ind = baseInd;
      } else if (viewColListVertical_ && idx == viewColListCloseIdx_) {
        doBreak = true;
        ind = scope.indent;
      } else if (viewColListVertical_ && idx > viewColListOpenIdx_ && idx < viewColListCloseIdx_ &&
                 parenDepth_ == 1 && isComma && style_.commaPosition == CommaPosition::Leading) {
        doBreak = true;
        ind = scope.indent + iw_;
      } else if (isTriggerStmt_ && !sawTriggerBody_ && parenDepth_ == 0 &&
                 style_.breakBeforeClauses &&
                 fmt_tokens::isTriggerHeaderBreakWord(up, prevUp, nextUp, isEventTrigger_)) {
        doBreak = true;
        ind = scope.indent + iw_;
      } else if (isViewStmt_ && !sawViewBodyBoundary_ && parenDepth_ == 0 &&
                 style_.breakBeforeClauses &&
                 fmt_tokens::isViewHeaderBreakWord(up, idx + 1 < tokens_.size() && tokens_[idx + 1]->text == "(")) {
        doBreak = true;
        ind = scope.indent;
        viewHeaderMultiline_ = true;
      } else if (isViewStmt_ && !sawViewBodyBoundary_ && viewHeaderMultiline_ &&
                 parenDepth_ == 0 && style_.breakBeforeClauses &&
                 fmt_tokens::isViewBodyBoundaryAsIs(up, nextUp, idx + 1 == tokens_.size(),
                                                    idx + 1 < tokens_.size() && tokens_[idx + 1]->text == "(")) {
        doBreak = true;
        ind = scope.indent;
      } else if (isViewStmt_ && sawViewBodyBoundary_ && parenDepth_ == 0 &&
                 style_.breakBeforeClauses &&
                 fmt_tokens::isViewPostQueryWithData(up, nextUp, idx + 2 < tokens_.size() ? wordUpper(idx + 2) : std::string{})) {
        doBreak = true;
        ind = scope.indent;
      } else if (isEventStmt_ && !sawEventDo_ && parenDepth_ == 0 && style_.breakBeforeClauses &&
                 ((up == "ON" && (nextUp == "SCHEDULE" || nextUp == "COMPLETION")) ||
                  up == "ENABLE" || up == "DISABLE" ||
                  (up == "COMMENT" && idx + 1 < tokens_.size() &&
                   tokens_[idx + 1]->tokenKind == TokenKind::String))) {
        doBreak = true;
        ind = scope.indent + iw_;
      } else if (isEventStmt_ && !sawEventDo_ && parenDepth_ == 0 &&
                 style_.breakBeforeClauses && up == "DO") {
        doBreak = true;
        ind = scope.indent;
      } else if (isCreateDdl_ && parenDepth_ == 0 && sawCreateDdlBodyClose_ &&
                 isDdlOptionLeadWord(up, prevUp, nextUp)) {
        if (style_.ddlOptions == ListLayout::Vertical) { doBreak = true; ind = scope.indent + iw_; }
        else if (style_.ddlOptions == ListLayout::Fit) { doSoftBreak = true; ind = scope.indent + iw_; }
      } else if (style_.breakBeforeClauses && !(scope.insideOverWindow || inOverWindow_) &&
                 isMajorBreakWord(idx, scope)) {
        doBreak = true;
        if (isMergeStmt_ && parenDepth_ == 0 && (up == "SET" || up == "VALUES"))
          ind = baseInd + iw_;
        else if (style_.indentJoin && !scope.insideJoinClause && isJoinStartWord(up, prevUp, nextUp))
          ind = baseInd + iw_;
        else
          ind = baseInd;
      } else if (isMergeStmt_ && parenDepth_ == 0 && prevUp == "THEN" &&
                 (up == "UPDATE" || up == "INSERT" || up == "DELETE")) {
        doBreak = true;
        ind = baseInd + iw_;
      } else if (style_.breakBeforeJoinOn && up == "ON" && sawJoinSinceFrom_ && !(scope.insideOverWindow || inOverWindow_)) {
        doBreak = true;
        ind = (scope.insideJoinClause && style_.indentJoin) ? baseInd : baseInd + ciw_;
      } else if (style_.breakBeforeBooleanOperators &&
                 style_.booleanOperatorPosition == BooleanOperatorPosition::Leading &&
                 !betweenPending_ && prevUp != "WHEN" &&
                 (up == "AND" || (up == "OR" && !fmt_tokens::isNonPredicateOr(
                     prevUp, nextUp, isTriggerStmt_ && !sawTriggerBody_ && parenDepth_ == 0))) &&
                 (relParenDepth() == 0 || style_.breakBooleanGroups ||
                  (!parenWrapStack_.empty() && parenWrapStack_.back().wrapBool &&
                   parenWrapStack_.back().parenDepth == parenDepth_))) {
        doBreak = true;
        ind = (!parenWrapStack_.empty() && parenWrapStack_.back().wrapBool &&
               parenWrapStack_.back().parenDepth == parenDepth_)
                  ? parenWrapStack_.back().indent
                  : baseInd + ciw_;
      } else if (!parenWrapStack_.empty() && parenWrapStack_.back().wrapConcat &&
                 parenWrapStack_.back().parenDepth == parenDepth_ && tok->text == "||") {
        doSoftBreak = true;
        ind = parenWrapStack_.back().indent;
      } else if ((scope.insideOverWindow || inOverWindow_) && style_.breakWindowClauses &&
                 (((up == "PARTITION" || up == "ORDER") && nextUp == "BY") ||
                  up == "ROWS" || up == "RANGE" || up == "GROUPS")) {
        doBreak = true;
        ind = scope.indent;
      } else if (style_.indentCaseBranches && !unwrappedCaseBases_.empty() && (up == "WHEN" || up == "ELSE" || up == "END")) {
        const int wd = style_.caseWhenIndent == CaseWhenIndent::SameColumn ? 0 : iw_;
        doBreak = true;
        ind = (up == "END") ? unwrappedCaseBases_.back() : unwrappedCaseBases_.back() + wd;
      } else if (style_.indentCaseBranches && !unwrappedCaseBases_.empty() && up == "THEN" &&
                 (style_.caseThenStyle == CaseThenStyle::NewLine ||
                  style_.caseThenStyle == CaseThenStyle::NewLineIndented)) {
        const int wd = style_.caseWhenIndent == CaseWhenIndent::SameColumn ? 0 : iw_;
        doBreak = true;
        ind = unwrappedCaseBases_.back() + wd +
              (style_.caseThenStyle == CaseThenStyle::NewLineIndented ? iw_ : 0);
      }
    }

    if (up == "FROM") sawJoinSinceFrom_ = false;
    if (isJoinStartWord(up, prevUp, nextUp)) sawJoinSinceFrom_ = true;

    const bool caseWasAtStart = atLineStart_;
    emitRawToken(tok, ind, doBreak, doSoftBreak);

    if (viewColListVertical_ &&
        (idx == viewColListOpenIdx_ ||
         (idx > viewColListOpenIdx_ && idx < viewColListCloseIdx_ && parenDepth_ == 1 &&
          isComma && style_.commaPosition != CommaPosition::Leading))) {
      viewHeaderMultiline_ = true;
      pendingBreak_ = true;
      pendingBreakIndent_ = scope.indent + iw_;
    }
    if (isTriggerStmt_ && !sawTriggerBody_ && parenDepth_ == 0 &&
        (up == "EXECUTE" || up == "BEGIN" || up == "DECLARE" || up == "AS" || up == "IS")) {
      sawTriggerBody_ = true;
    }

    if (isEventStmt_ && !sawEventDo_ && parenDepth_ == 0 && up == "DO" &&
        style_.breakBeforeClauses && idx + 1 < tokens_.size()) {
      sawEventDo_ = true;
      pendingBreak_ = true;
      pendingBreakIndent_ = scope.indent;
    }
    if (isViewStmt_ && !sawViewBodyBoundary_ && parenDepth_ == 0 && (up == "AS" || up == "IS") &&
        idx + 1 < tokens_.size()) {
      const std::string nx = nextWordUpper(idx);
      const bool nextOpensQuery =
          nx == "SELECT" || nx == "WITH" || nx == "VALUES" || nx == "TABLE" ||
          tokens_[idx + 1]->text == "(";
      if (nextOpensQuery) {
        sawViewBodyBoundary_ = true;
        pendingBreak_ = true;
        pendingBreakIndent_ = scope.indent;
      }
    }

    // Post-token state updates for trailing-comma lists & procedural blocks
    if (afterSetOpBreak_) {
      afterSetOpBreak_ = false;
      if (up == "ALL" || up == "DISTINCT") {
        for (unsigned b = 0; b < style_.blankLinesAroundSetOperator; ++b)
          docs_.push_back(arena_.hardLine());
        pendingBreak_ = true;
        pendingBreakIndent_ = scope.indent;
      }
    }
    if (isSetOp && style_.blankLinesAroundSetOperator > 0) {
      if (nextUp == "ALL" || nextUp == "DISTINCT") afterSetOpBreak_ = true;
      else {
        for (unsigned b = 0; b < style_.blankLinesAroundSetOperator; ++b)
          docs_.push_back(arena_.hardLine());
        pendingBreak_ = true;
        pendingBreakIndent_ = scope.indent;
      }
    }
    if (scope.insideInList && isComma) {
      ++scope.inListCount;
      if (scope.inListLimit > 0 && style_.commaPosition != CommaPosition::Leading &&
          scope.inListCount % scope.inListLimit == 0) {
        pendingBreak_ = true;
        pendingBreakIndent_ = scope.indent;
      }
    } else if (isComma && scope.listLayout && *scope.listLayout != ListLayout::Inline &&
               !scope.insideTypeMod && style_.commaPosition != CommaPosition::Leading) {
      if (*scope.listLayout == ListLayout::Vertical) {
        pendingBreak_ = true;
        pendingBreakIndent_ = scope.indent;
      } else if (*scope.listLayout == ListLayout::Fit) {
        pushSoftBreak(scope.indent);
      }
    } else if (isAlterTable_ && parenDepth_ == 0 && !scope.listLayout && isComma &&
               style_.ddlColumns == ListLayout::Vertical &&
               style_.commaPosition != CommaPosition::Leading) {
      pendingBreak_ = true;
      pendingBreakIndent_ = scope.indent + iw_;
    }
    if (hasProceduralRoot_ && parenDepth_ == 0) {
      if (up == "DECLARE") {
        inDeclare_ = true;
        if (style_.alignDeclareVariables) {
          pendingBreak_ = true;
          pendingBreakIndent_ = (blockDepth_ + 1) * iw_;
        }
      }
      else if (up == "BEGIN" && isProceduralBlockStartWord(up, nextUp, idx + 1 < tokens_.size() && tokens_[idx + 1]->kind == SyntaxKind::Semicolon)) {
        inDeclare_ = false;
        ++blockDepth_;
        pendingBreak_ = true;
        pendingBreakIndent_ = blockDepth_ * iw_;
      } else if (blockDepth_ > 0 && (up == "IF" || up == "LOOP" || up == "WHILE" || up == "REPEAT" || up == "TRY") &&
                 prevUp != "END" && prevUp != "ELSIF") {
        ++blockDepth_;
      }
    }
    if (up == "CASE") {
      const bool blocked = idx == 0 || fmt_tokens::isCaseColumnAlignBlockedPrev(tokens_[idx - 1]->text, false, style_.commaPosition == CommaPosition::Leading && currentLineCol_ <= currentLineIndent_ + 2);
      unwrappedCaseBases_.push_back((!caseWasAtStart && !doBreak && !blocked && currentLineCol_ >= 4) ? currentLineCol_ - 4 : std::max(scope.indent, proceduralBaseIndent()));
    } else if (up == "END" && !unwrappedCaseBases_.empty()) unwrappedCaseBases_.pop_back();
  }

  void formatChildren(const GreenNode &node, Scope &scope) {
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
          formatTokenInScope(tk.get(), scope);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub) formatNode(*sub, std::max(scope.indent, proceduralBaseIndent()));
      }
    }
  }

  void formatCaseExpression(const GreenNode &node, int enclosingIndent) {
    // Discard an outer '(' break (e.g. COUNT(CASE ... END)) so WHEN doesn't break after itself,
    // while keeping comma/list breaks (e.g. SELECT ..., CASE ... END).
    const bool afterOpenParen = cursor_ > 0 && fmt_tokens::isOpenParen(tokens_[cursor_ - 1]->text);
    const bool hadOuterBreak = pendingBreak_;
    const bool breakBeforeCase = hadOuterBreak && !afterOpenParen;
    const int breakCaseIndent = pendingBreakIndent_;
    pendingBreak_ = false;
    pendingBreakIndent_ = 0;
    const bool alignToCaseCol =
        !atLineStart_ && !breakBeforeCase && cursor_ > 0 &&
        !fmt_tokens::isCaseColumnAlignBlockedPrev(
            tokens_[cursor_ - 1]->text, false,
            style_.commaPosition == CommaPosition::Leading &&
                currentLineCol_ <= currentLineIndent_ + 2);
    int caseBase = breakBeforeCase
                       ? breakCaseIndent
                       : (atLineStart_ ? enclosingIndent : std::max(currentLineIndent_, enclosingIndent));
    const bool indentBranches = style_.indentCaseBranches;
    const int whenDelta = (style_.caseWhenIndent == CaseWhenIndent::SameColumn) ? 0 : iw_;
    bool seenFirstWhenOrElse = false;
    Scope hdrScope; hdrScope.indent = caseBase;
    Scope branchScope; branchScope.indent = indentBranches ? caseBase + whenDelta : caseBase;
    int branchExprIndent = indentBranches ? branchScope.indent + iw_ : branchScope.indent;
    auto syncBranchIndents = [&] {
      branchScope.indent = indentBranches ? caseBase + whenDelta : caseBase;
      branchExprIndent = indentBranches ? branchScope.indent + iw_ : branchScope.indent;
    };
    auto handleCaseTok = [&](const GreenToken *tk) {
      if (!tk || tk->kind == SyntaxKind::EndOfFile) return;
      const std::string up = tk->tokenKind == TokenKind::Word ? fmt_tokens::upperAscii(tk->text) : std::string{};
      if (up == "WHEN" || up == "ELSE") { seenFirstWhenOrElse = true; emitRawToken(tk, branchScope.indent, indentBranches); }
      else if (up == "END") emitRawToken(tk, caseBase, indentBranches);
      else if (!seenFirstWhenOrElse) {
        emitRawToken(tk, breakBeforeCase && up == "CASE" ? breakCaseIndent : hdrScope.indent, breakBeforeCase && up == "CASE");
        if (up == "CASE" && alignToCaseCol && currentLineCol_ >= 4) { caseBase = currentLineCol_ - 4; hdrScope.indent = caseBase; syncBranchIndents(); }
      } else formatTokenInScope(tk, branchScope);
    };
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) handleCaseTok(std::get<std::shared_ptr<const GreenToken>>(ch).get());
      else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub && (sub->kind == SyntaxKind::WhenClause || sub->kind == SyntaxKind::ElseClause)) {
          const bool isWhen = sub->kind == SyntaxKind::WhenClause;
          const fmt_doc::WhenClauseShape wShape =
              (indentBranches && isWhen) ? fmt_doc::analyzeWhenClause(*sub) : fmt_doc::WhenClauseShape{};
          const int prevQpb = queryParenBase_;
          queryParenBase_ = parenDepth_;
          for (const auto &wc : sub->children) {
            if (std::holds_alternative<std::shared_ptr<const GreenToken>>(wc)) {
              const auto *tk = std::get<std::shared_ptr<const GreenToken>>(wc).get();
              const std::string up = (tk && tk->tokenKind == TokenKind::Word) ? fmt_tokens::upperAscii(tk->text) : std::string{};
              if (indentBranches && isWhen && up == "THEN") {
                const bool breakThen =
                    (style_.caseThenStyle == CaseThenStyle::NewLine) ||
                    (style_.caseThenStyle == CaseThenStyle::NewLineIndented) ||
                    (style_.caseThenStyle == CaseThenStyle::Auto && wShape.condHasCase);
                if (breakThen) {
                  const int thenInd = style_.caseThenStyle == CaseThenStyle::NewLineIndented
                                          ? branchExprIndent
                                          : branchScope.indent;
                  emitRawToken(tk, thenInd, true);
                } else {
                  handleCaseTok(tk);
                }
              } else {
                handleCaseTok(tk);
              }
            } else if (const auto &ws = std::get<std::shared_ptr<const GreenNode>>(wc)) if (ws) formatNode(*ws, branchExprIndent);
          }
          queryParenBase_ = prevQpb;
        } else if (sub) formatNode(*sub, seenFirstWhenOrElse ? branchExprIndent : hdrScope.indent);
      }
    }
  }

  void formatSelectItemList(const GreenNode &node, int baseIndent) {
    const NodeMetrics m = measureNode(node);
    ListLayout eff = style_.selectList;
    if (eff == ListLayout::Fit) {
      const bool mustBreak =
          m.hasComment || m.hasSubquery || (style_.indentCaseBranches && m.hasCase) ||
          (style_.columnLimit > 0 && m.flatWidth + static_cast<unsigned>(baseIndent) + 7 > style_.columnLimit);
      eff = mustBreak ? ListLayout::Vertical : ListLayout::Inline;
    }
    const int itemIndent = baseIndent + ciw_;
    Scope listScope;
    listScope.indent = itemIndent;
    listScope.listKind = SyntaxKind::SelectItemList;
    listScope.listLayout = eff;
    bool firstItem = true;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (tk->text == ",") {
          const bool leadBreak = (style_.commaPosition == CommaPosition::Leading && eff == ListLayout::Vertical);
          emitRawToken(tk.get(), itemIndent, leadBreak,
                       style_.commaPosition == CommaPosition::Leading && eff == ListLayout::Fit);
          if (style_.commaPosition != CommaPosition::Leading && eff == ListLayout::Vertical) {
            pendingBreak_ = true;
            pendingBreakIndent_ = itemIndent;
          }
        } else {
          formatTokenInScope(tk.get(), listScope);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (!sub) continue;
        if (firstItem && style_.clauseBodyStyle == ClauseBodyStyle::NewLineIndented) {
          pendingBreak_ = true;
          pendingBreakIndent_ = itemIndent;
        }
        firstItem = false;
        formatNode(*sub, itemIndent);
      }
    }
  }

  void formatParenList(const GreenNode &node, int baseIndent, ListLayout layout, bool isTypeMod = false) {
    const NodeMetrics m = measureNode(node);
    const unsigned budget = style_.columnLimit == 0
                                ? 1000000u
                                : std::max<unsigned>(
                                      style_.columnLimit > static_cast<unsigned>(baseIndent)
                                          ? style_.columnLimit - static_cast<unsigned>(baseIndent)
                                          : 60u,
                                      60u);
    ListLayout eff = isTypeMod ? ListLayout::Inline : layout;
    if (eff == ListLayout::Fit) {
      const bool mustBreak = m.hasComment || m.hasSubquery || m.hasCase || m.flatWidth > budget;
      eff = mustBreak ? ListLayout::Vertical : ListLayout::Inline;
    }
    const bool hasTopLevelComma = fmt_doc::hasDirectTopLevelComma(node);
    if (node.kind == SyntaxKind::ArgumentList && eff == ListLayout::Fit &&
        !hasTopLevelComma && !m.hasComment) {
      eff = ListLayout::Inline;
    }
    const bool singleArgCase =
        node.kind == SyntaxKind::ArgumentList && m.hasCase && !hasTopLevelComma &&
        !m.hasComment;
    const bool breakOpen =
        !isTypeMod && !singleArgCase && m.tokenCount > 2 &&
        (eff == ListLayout::Vertical || style_.breakAfterOpeningParen);
    const bool breakClose =
        !isTypeMod && !singleArgCase && m.tokenCount > 2 &&
        (eff == ListLayout::Vertical || style_.breakBeforeClosingParen);
    const int parenBase =
        (!atLineStart_ && !pendingBreak_ && currentLineIndent_ > baseIndent)
            ? currentLineIndent_
            : baseIndent;
    const int itemIndent = singleArgCase ? parenBase : parenBase + iw_;
    Scope listScope;
    listScope.indent = itemIndent;
    listScope.listKind = node.kind;
    listScope.listLayout = eff;
    listScope.insideTypeMod = isTypeMod;

    bool sawOpen = false;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (!sawOpen && fmt_tokens::isOpenParen(tk->text)) {
          sawOpen = true;
          const bool openBreak = pendingBreak_;
          const int openIndent = openBreak ? pendingBreakIndent_ : parenBase;
          pendingBreak_ = false;
          pendingBreakIndent_ = 0;
          emitRawToken(tk.get(), openIndent, openBreak);
          if (breakOpen) {
            pendingBreak_ = true;
            pendingBreakIndent_ = itemIndent;
          }
        } else if (fmt_tokens::isCloseParen(tk->text)) {
          emitRawToken(tk.get(), parenBase, breakClose);
        } else if (tk->text == "," && !isTypeMod) {
          const bool leadBreak = (style_.commaPosition == CommaPosition::Leading && eff == ListLayout::Vertical);
          emitRawToken(tk.get(), itemIndent, leadBreak);
          if (style_.commaPosition != CommaPosition::Leading && eff == ListLayout::Vertical) {
            pendingBreak_ = true;
            pendingBreakIndent_ = itemIndent;
          }
        } else {
          formatTokenInScope(tk.get(), listScope);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub) formatNode(*sub, itemIndent);
      }
    }
  }

  void formatFunctionCall(const GreenNode &node, int baseIndent) {
    Scope sc;
    sc.indent = baseIndent;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (tk && tk->kind != SyntaxKind::EndOfFile) formatTokenInScope(tk.get(), sc);
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (!sub) continue;
        if (sub->kind == SyntaxKind::ArgumentList) {
          formatParenList(*sub, baseIndent, style_.functionArguments, false);
        } else {
          formatNode(*sub, baseIndent);
        }
      }
    }
  }

  void formatOverClause(const GreenNode &node, int baseIndent) {
    const NodeMetrics m = measureNode(node);
    bool hasWinKw = false;
    std::vector<const GreenNode *> st{&node};
    while (!st.empty() && !hasWinKw) {
      const GreenNode *cur = st.back();
      st.pop_back();
      for (const auto &ch : cur->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
          if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
            if (tk->tokenKind == TokenKind::Word) {
              const std::string up = fmt_tokens::upperAscii(tk->text);
              if (up == "PARTITION" || up == "ORDER" || up == "ROWS" || up == "RANGE" || up == "GROUPS") {
                hasWinKw = true;
                break;
              }
            }
          }
        } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
          if (sub) st.push_back(sub.get());
        }
      }
    }
    const bool breakWin = style_.breakWindowClauses && hasWinKw && m.tokenCount > 3;
    const int innerIndent = baseIndent + iw_;
    Scope sc;
    sc.indent = innerIndent;
    sc.insideOverWindow = true;
    const bool prevInOver = inOverWindow_; inOverWindow_ = true;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (fmt_tokens::isOpenParen(tk->text)) {
          emitRawToken(tk.get(), baseIndent, false);
          if (breakWin) { pendingBreak_ = true; pendingBreakIndent_ = innerIndent; }
        } else if (fmt_tokens::isCloseParen(tk->text)) {
          emitRawToken(tk.get(), baseIndent, breakWin);
        } else {
          formatTokenInScope(tk.get(), sc);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub) formatNode(*sub, innerIndent);
      }
    }
    inOverWindow_ = prevInOver;
  }

  void formatSubquery(const GreenNode &node, int baseIndent) {
    const NodeMetrics m = measureNode(node);
    const bool hasMultiClause =
        nodeContainsKind(node, SyntaxKind::FromClause) ||
        nodeContainsKind(node, SyntaxKind::WhereClause) ||
        nodeContainsKind(node, SyntaxKind::SetOperationClause) ||
        nodeContainsKind(node, SyntaxKind::WithClause);
    const bool wrap = style_.breakBeforeClauses && style_.indentSubqueries &&
                      (hasMultiClause || m.flatWidth > 40 || isWithCteStmt_ || m.hasComment);
    int effectiveBase = baseIndent;
    int innerIndent = wrap ? effectiveBase + iw_ : effectiveBase;
    Scope sc;
    sc.indent = innerIndent;
    sc.insideSubquery = true;
    const int prevQueryParenBase = queryParenBase_;
    bool pushedQpb = false;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (fmt_tokens::isOpenParen(tk->text)) {
          const bool openBreak = pendingBreak_;
          const int openIndent = openBreak ? pendingBreakIndent_ : baseIndent;
          pendingBreak_ = false;
          pendingBreakIndent_ = 0;
          if (openBreak) {
            effectiveBase = openIndent;
            innerIndent = wrap ? effectiveBase + iw_ : effectiveBase;
            sc.indent = innerIndent;
          }
          emitRawToken(tk.get(), openIndent, openBreak);
          if (!pushedQpb) {
            queryParenBase_ = parenDepth_;
            pushedQpb = true;
          }
          if (wrap) { pendingBreak_ = true; pendingBreakIndent_ = innerIndent; }
        } else if (fmt_tokens::isCloseParen(tk->text)) {
          if (pushedQpb && parenDepth_ == queryParenBase_) {
            queryParenBase_ = prevQueryParenBase;
            pushedQpb = false;
          }
          emitRawToken(tk.get(), effectiveBase, wrap);
        } else {
          formatTokenInScope(tk.get(), sc);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub) formatNode(*sub, innerIndent);
      }
    }
    queryParenBase_ = prevQueryParenBase;
  }

  void formatValuesClause(const GreenNode &node, int baseIndent) {
    const NodeMetrics m = measureNode(node);
    const bool multiRow = m.hasMultiValueRows;
    const ListLayout rowLayout = multiRow ? style_.valuesRows : ListLayout::Inline;
    const int rowIndent = baseIndent + ciw_;
    Scope sc;
    sc.indent = rowIndent;
    sc.insideValuesClause = true;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        const std::string up = tk->tokenKind == TokenKind::Word ? fmt_tokens::upperAscii(tk->text) : std::string{};
        if (up == "VALUES") {
          bool valBreak = false;
          int valIndent = baseIndent;
          consumePendingBreak(valBreak, valIndent);
          emitRawToken(tk.get(), valBreak ? valIndent : baseIndent,
                       valBreak || style_.breakBeforeClauses);
          if (multiRow && rowLayout == ListLayout::Vertical) {
            pendingBreak_ = true;
            pendingBreakIndent_ = rowIndent;
          }
        } else if (tk->text == "," && multiRow) {
          emitRawToken(tk.get(), rowIndent,
                       style_.commaPosition == CommaPosition::Leading && rowLayout == ListLayout::Vertical);
          if (style_.commaPosition != CommaPosition::Leading && rowLayout == ListLayout::Vertical) {
            pendingBreak_ = true;
            pendingBreakIndent_ = rowIndent;
          }
        } else {
          formatTokenInScope(tk.get(), sc);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (!sub) continue;
        if (sub->kind == SyntaxKind::ParenthesizedGroup) {
          formatParenList(*sub, rowIndent, ListLayout::Fit, false);
        } else {
          formatNode(*sub, rowIndent);
        }
      }
    }
  }

  void formatWithClause(const GreenNode &node, int baseIndent) {
    Scope sc;
    sc.indent = baseIndent;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
        const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (tk->text == ",") {
          emitRawToken(tk.get(), baseIndent, false);
          if (style_.breakBeforeClauses) {
            pendingBreak_ = true;
            pendingBreakIndent_ = baseIndent;
          }
        } else {
          formatTokenInScope(tk.get(), sc);
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (sub) formatNode(*sub, baseIndent);
      }
    }
  }

  void formatNode(const GreenNode &node, int baseIndent) {
    switch (node.kind) {
    case SyntaxKind::CaseExpression:
      formatCaseExpression(node, baseIndent);
      return;
    case SyntaxKind::SelectItemList:
      formatSelectItemList(node, baseIndent);
      return;
    case SyntaxKind::FunctionCall:
      formatFunctionCall(node, baseIndent);
      return;
    case SyntaxKind::ArgumentList:
      formatParenList(node, baseIndent, style_.functionArguments, false);
      return;
    case SyntaxKind::OverClause:
      formatOverClause(node, baseIndent);
      return;
    case SyntaxKind::SubqueryExpression:
      formatSubquery(node, baseIndent);
      return;
    case SyntaxKind::ValuesClause:
      formatValuesClause(node, baseIndent);
      return;
    case SyntaxKind::WithClause:
      formatWithClause(node, baseIndent);
      return;
    case SyntaxKind::InsertColumnList:
      formatParenList(node, baseIndent, style_.insertColumns, false);
      return;
    case SyntaxKind::ColumnDefList:
      formatParenList(node, baseIndent, style_.ddlColumns, false);
      return;
    case SyntaxKind::ParameterList:
      formatParenList(node, baseIndent, style_.routineParameters, false);
      return;
    case SyntaxKind::SetClause: {
      Scope sc;
      sc.indent = baseIndent + ciw_;
      sc.listKind = SyntaxKind::SetClause;
      sc.listLayout = style_.updateAssignments;
      formatChildren(node, sc);
      return;
    }
    case SyntaxKind::JoinClause: {
      Scope sc;
      sc.indent = style_.indentJoin ? baseIndent + iw_ : baseIndent;
      sc.insideJoinClause = true;
      formatChildren(node, sc);
      return;
    }
    case SyntaxKind::OnClause:
    case SyntaxKind::UsingClause: { Scope sc; sc.indent = baseIndent; sc.insideJoinClause = true; formatChildren(node, sc); return; }
    case SyntaxKind::BeginEndBlock:
    case SyntaxKind::IfStatement:
    case SyntaxKind::LoopStatement:
    case SyntaxKind::ExceptionBlock:
    case SyntaxKind::DeclareSection: {
      Scope sc;
      sc.indent = baseIndent;
      formatChildren(node, sc);
      return;
    }
    case SyntaxKind::ParenthesizedGroup: {
      if (fmt_doc::isDirectSubqueryParen(node)) {
        formatSubquery(node, baseIndent);
        return;
      }
      Scope sc;
      sc.indent = baseIndent;
      // Detect IN (...) list wrapping directly from preceding token
      const GreenToken *firstTok = nullptr;
      for (const auto &ch : node.children) {
        if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
          firstTok = std::get<std::shared_ptr<const GreenToken>>(ch).get();
          break;
        }
      }
      if (firstTok && style_.inListItemsPerLine > 0) {
        const std::size_t idx = peekTokenIndex(firstTok);
        if (idx > 0 && idx < tokens_.size() && prevWordUpper(idx) == "IN") {
          sc.insideInList = true;
          sc.inListLimit = style_.inListItemsPerLine;
        }
      }
      if (!sc.insideInList) {
        bool hasTopBool = false, hasTopConcat = false;
        fmt_doc::scanParenTopOps(node, hasTopBool, hasTopConcat);
        const NodeMetrics m = measureNode(node);
        const bool shouldWrapBool =
            hasTopBool && style_.breakBeforeBooleanOperators &&
            (style_.breakBooleanGroups ||
             (style_.columnLimit > 0 &&
              m.flatWidth + static_cast<unsigned>(baseIndent) > style_.columnLimit &&
              m.tokenCount >= 9));
        const bool shouldWrapConcat =
            !shouldWrapBool && hasTopConcat && style_.breakBeforeClauses &&
            style_.columnLimit > 0 &&
            m.flatWidth + static_cast<unsigned>(baseIndent) > style_.columnLimit;
        if (shouldWrapBool || shouldWrapConcat) {
          const int innerIndent =
              (!atLineStart_ && !pendingBreak_ && baseIndent > currentLineIndent_)
                  ? baseIndent
                  : (baseIndent + iw_);
          parenWrapStack_.push_back(
              ActiveParenWrap{parenDepth_ + 1, innerIndent, shouldWrapBool, shouldWrapConcat});
          Scope innerScope;
          innerScope.indent = innerIndent;
          int d = 0;
          for (const auto &ch : node.children) {
            if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
              const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
              if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
              if (fmt_tokens::isOpenParen(tk->text)) {
                ++d;
                if (d == 1) {
                  bool br = false;
                  int ind = baseIndent;
                  consumePendingBreak(br, ind);
                  emitRawToken(tk.get(), ind, br);
                  continue;
                }
              } else if (fmt_tokens::isCloseParen(tk->text)) {
                if (d == 1) {
                  --d;
                  emitRawToken(tk.get(), baseIndent, false);
                  continue;
                }
                if (d > 0) --d;
              }
              formatTokenInScope(tk.get(), innerScope);
            } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
              if (sub) formatNode(*sub, innerIndent);
            }
          }
          parenWrapStack_.pop_back();
          return;
        }
      }
      formatChildren(node, sc);
      return;
    }
    default: {
      Scope sc;
      sc.indent = baseIndent;
      formatChildren(node, sc);
      return;
    }
    }
  }

  int buildGroupedSegments() {
    std::vector<int> segments;
    std::vector<int> currentSeg;
    auto flushSeg = [&] {
      if (currentSeg.empty()) return;
      if (currentSeg.size() == 1) segments.push_back(currentSeg.front());
      else segments.push_back(arena_.group(arena_.concat(std::move(currentSeg))));
      currentSeg.clear();
    };
    for (int docId : docs_) {
      const auto &nd = arena_.nodes[docId];
      const bool isHardBreak =
          nd.kind == DocArena::Kind::HardLine ||
          (nd.kind == DocArena::Kind::Indent && nd.children.size() == 1 &&
           arena_.nodes[nd.children.front()].kind == DocArena::Kind::HardLine);
      if (isHardBreak) {
        flushSeg();
        segments.push_back(docId);
      } else {
        currentSeg.push_back(docId);
      }
    }
    flushSeg();
    return arena_.concat(std::move(segments));
  }

  const GreenNode &stmt_;
  const FormatStyle &style_;
  unsigned depth_ = 0;
  DocArena &arena_;
  std::vector<int> &leadingFileParts_;
  const TreeFormatCallbacks &callbacks_;
  int iw_ = 2;
  int ciw_ = 4;

  std::vector<const GreenToken *> tokens_;
  std::size_t cursor_ = 0;
  std::vector<int> docs_;

  bool hasAnyComment_ = false;
  bool isCreateDdl_ = false;
  bool isAlterTable_ = false;
  void detectViewColumnList() {
    int localDepth = 0;
    for (std::size_t i = viewKwIdx_ + 1; i < tokens_.size(); ++i) {
      if (tokens_[i]->text == "(" && localDepth == 0) {
        if (prevWordUpper(i) == "WITH") { ++localDepth; continue; }
        std::size_t closeIdx = tokens_.size();
        bool hasSelect = false, hasComment = false;
        int d = 1;
        for (std::size_t k = i + 1; k < tokens_.size(); ++k) {
          if (hasCommentTrivia(*tokens_[k])) hasComment = true;
          if (tokens_[k]->text == "(") ++d;
          else if (tokens_[k]->text == ")" && --d == 0) { closeIdx = k; break; }
          else if (tokens_[k]->tokenKind == TokenKind::Word && fmt_tokens::upperAscii(tokens_[k]->text) == "SELECT")
            hasSelect = true;
        }
        if (closeIdx < tokens_.size() && !hasSelect) {
          viewColListOpenIdx_ = i;
          viewColListCloseIdx_ = closeIdx;
          unsigned hdrWidth = 0;
          for (std::size_t k = 0; k <= closeIdx; ++k) {
            if (k > 0 && (k == i || needsSpaceAt(k))) ++hdrWidth;
            hdrWidth += static_cast<unsigned>(spellToken(k).size());
          }
          viewColListVertical_ =
              style_.breakBeforeClauses && closeIdx > i + 1 &&
              (style_.ddlColumns == ListLayout::Vertical ||
               (style_.ddlColumns == ListLayout::Fit &&
                (hasComment || (style_.columnLimit > 0 && hdrWidth > style_.columnLimit))));
        }
        return;
      }
      if (tokens_[i]->text == "(") ++localDepth;
      else if (tokens_[i]->text == ")" && localDepth > 0) --localDepth;
      else if (localDepth == 0 && tokens_[i]->kind == SyntaxKind::Semicolon) return;
      else if (localDepth == 0 && tokens_[i]->tokenKind == TokenKind::Word) {
        const std::string w = fmt_tokens::upperAscii(tokens_[i]->text);
        if (w == "AS" || w == "IS") return;
      }
    }
  }

  bool isRoutineStmt_ = false;
  bool isTriggerStmt_ = false;
  bool isEventTrigger_ = false;
  bool sawTriggerBody_ = false;
  bool isViewStmt_ = false;
  bool sawViewBodyBoundary_ = false;
  std::size_t viewKwIdx_ = std::string::npos;
  std::size_t viewColListOpenIdx_ = std::string::npos;
  std::size_t viewColListCloseIdx_ = std::string::npos;
  bool viewColListVertical_ = false;
  bool viewHeaderMultiline_ = false;
  bool isEventStmt_ = false;
  bool sawEventDo_ = false;
  bool isWithCteStmt_ = false;
  bool isMergeStmt_ = false;
  bool hasProceduralRoot_ = false;
  bool formatDollarBody_ = false;
  bool sawCreateDdlBodyClose_ = false;
  bool sawInsertInto_ = false;
  bool sawValuesKw_ = false;
  bool sawJoinSinceFrom_ = false;
  std::string routineLang_;

  bool atLineStart_ = true;
  bool firstTokenPending_ = true;
  bool betweenPending_ = false;
  bool afterSetOpBreak_ = false;
  bool pendingBreak_ = false;
  int pendingBreakIndent_ = 0;
  int currentLineIndent_ = 0, currentLineCol_ = 0;
  int relParenDepth() const { return std::max(0, parenDepth_ - queryParenBase_); }
  struct ActiveParenWrap {
    int parenDepth = 0;
    int indent = 0;
    bool wrapBool = false;
    bool wrapConcat = false;
  };
  int parenDepth_ = 0;
  int queryParenBase_ = 0;
  int blockDepth_ = 0;
  bool inDeclare_ = false;
  bool inOverWindow_ = false;
  std::vector<int> unwrappedCaseBases_;
  std::vector<ActiveParenWrap> parenWrapStack_;
};

} // namespace

int formatStatementTree(const GreenNode &stmtNode,
                        const compiler::FormatStyle &style,
                        unsigned depth,
                        fmt_doc::DocArena &arena,
                        std::vector<int> &leadingFileParts,
                        const TreeFormatCallbacks &callbacks,
                        bool *isRoutineOut) {
  TreeFormatter formatter(stmtNode, style, depth, arena, leadingFileParts, callbacks);
  if (isRoutineOut) *isRoutineOut = formatter.isRoutine();
  return formatter.run();
}

} // namespace quesail::sql::cst::fmt_tree
