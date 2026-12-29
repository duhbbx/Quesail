// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_incremental_subtree.hpp"
#include "cst_incremental_clause.hpp"
#include "parser.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>

namespace quesail::sql::cst::detail {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::TokenKind;

std::size_t childWidthBytes(const GreenNode::Child &c) {
  return std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
}

bool asciiEqUpper(std::string_view a, const char *upperB) {
  const std::size_t len = std::strlen(upperB);
  if (a.size() != len) return false;
  for (std::size_t i = 0; i < len; ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

bool isWordTok(const GreenToken &tok, const char *upperWord) {
  if (tok.tokenKind != TokenKind::Word) return false;
  const std::string_view cand =
      tok.value.empty() ? std::string_view(tok.text) : std::string_view(tok.value);
  return asciiEqUpper(cand, upperWord);
}

bool isCompoundControlKeyword(std::string_view word) {
  static constexpr const char *kDisallowed[] = {
      "BEGIN",     "END",       "IF",        "ELSE",      "ELSEIF",   "ELSIF",
      "THEN",      "LOOP",      "WHILE",     "REPEAT",    "UNTIL",    "FOR",
      "CASE",      "WHEN",      "DECLARE",   "HANDLER",   "CURSOR",   "EXCEPTION",
      "DELIMITER", "PACKAGE",   "PROCEDURE", "FUNCTION",  "TRIGGER",  "LEAVE",
      "ITERATE",   "CREATE",    "DROP",      "ALTER",     "TRY",      "CATCH"};
  for (const char *kw : kDisallowed) {
    if (asciiEqUpper(word, kw)) return true;
  }
  return false;
}

SyntaxKind classifyComment(std::string_view raw) {
  if (raw.size() >= 2 && raw[0] == '/' && raw[1] == '*') return SyntaxKind::BlockCommentTrivia;
  return SyntaxKind::LineCommentTrivia;
}

void appendGapTrivia(std::string_view gap, std::vector<GreenTrivia> &out, bool &hadOpaque) {
  std::size_t i = 0;
  while (i < gap.size()) {
    const char ch = gap[i];
    if (ch == '\r' || ch == '\n') {
      const std::size_t start = i;
      while (i < gap.size() && (gap[i] == '\r' || gap[i] == '\n')) ++i;
      out.push_back({SyntaxKind::NewlineTrivia, std::string(gap.substr(start, i - start))});
    } else if (ch == ' ' || ch == '\t' || ch == '\f' || ch == '\v') {
      const std::size_t start = i;
      while (i < gap.size() &&
             (gap[i] == ' ' || gap[i] == '\t' || gap[i] == '\f' || gap[i] == '\v')) {
        ++i;
      }
      out.push_back({SyntaxKind::WhitespaceTrivia, std::string(gap.substr(start, i - start))});
    } else {
      const std::size_t start = i;
      while (i < gap.size() && gap[i] != '\r' && gap[i] != '\n' && gap[i] != ' ' &&
             gap[i] != '\t' && gap[i] != '\f' && gap[i] != '\v') {
        ++i;
      }
      out.push_back({SyntaxKind::OpaqueTrivia, std::string(gap.substr(start, i - start))});
      hadOpaque = true;
    }
  }
}

std::shared_ptr<const GreenNode> makeNode(
    GreenNodeCache *cache,
    SyntaxKind kind,
    std::vector<GreenNode::Child> children,
    std::vector<Diagnostic> diagnostics = {},
    bool hasErrors = false,
    bool endsWithSemicolon = false,
    bool cleanBoundary = true) {
  if (cache) {
    return cache->internNode(kind, std::move(children), std::move(diagnostics), hasErrors,
                             endsWithSemicolon, cleanBoundary);
  }
  return GreenNode::make(kind, std::move(children), std::move(diagnostics), hasErrors,
                         endsWithSemicolon, cleanBoundary);
}

std::shared_ptr<const GreenToken> makeToken(
    GreenNodeCache *cache,
    SyntaxKind kind,
    TokenKind tokenKind,
    std::string_view text,
    std::string_view value,
    std::vector<GreenTrivia> leading,
    std::vector<GreenTrivia> trailing,
    bool hasError) {
  if (cache) {
    return cache->internToken(kind, tokenKind, text, value, std::move(leading),
                              std::move(trailing), hasError);
  }
  return GreenToken::make(kind, tokenKind, std::string(text), std::string(value),
                          std::move(leading), std::move(trailing), hasError);
}

bool lexFlatSegmentTokens(
    Dialect dialect,
    std::string_view slice,
    const LanguageOptions &options,
    bool expectTrailingSemicolon,
    GreenNodeCache *nodeCache,
    std::vector<std::shared_ptr<const GreenToken>> &outTokens) {
  outTokens.clear();
  Compilation comp(dialect, std::string(slice), options, "<cst-subtree-seg>");
  try {
    compiler::lex(comp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &) {
    return false;
  }
  if (!comp.diagnostics.empty()) return false;

  int parenDepth = 0;
  int bracketDepth = 0;
  std::size_t cursor = 0;
  std::vector<GreenTrivia> pendingTrivia;
  bool pendingOpaque = false;

  for (const auto &tok : comp.tokens) {
    if (tok.kind == TokenKind::End) break;
    const std::size_t tokBegin = std::max(cursor, std::min(tok.range.begin, slice.size()));
    const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, slice.size()));
    if (tokBegin > cursor) {
      appendGapTrivia(slice.substr(cursor, tokBegin - cursor), pendingTrivia, pendingOpaque);
      if (pendingOpaque) return false;
    }
    const std::string_view raw = slice.substr(tokBegin, tokEnd - tokBegin);
    if (tok.kind == TokenKind::Comment) {
      pendingTrivia.push_back({classifyComment(raw), std::string(raw)});
      cursor = tokEnd;
      continue;
    }
    if (tok.kind == TokenKind::Word) {
      const std::string_view word = tok.value.empty() ? raw : std::string_view(tok.value);
      if (isCompoundControlKeyword(word)) return false;
    } else if (tok.kind == TokenKind::Symbol) {
      if (raw == "(") ++parenDepth;
      else if (raw == ")") {
        if (--parenDepth < 0) return false;
      } else if (raw == "[") {
        ++bracketDepth;
      } else if (raw == "]") {
        if (--bracketDepth < 0) return false;
      }
    }
    const SyntaxKind leafKind =
        (tok.kind == TokenKind::Symbol && raw == ";") ? SyntaxKind::Semicolon : SyntaxKind::Token;
    outTokens.push_back(
        makeToken(nodeCache, leafKind, tok.kind, raw, tok.value, std::move(pendingTrivia), {},
                  false));
    pendingTrivia.clear();
    cursor = tokEnd;
  }

  // Trailing trivia after the last token must be empty so it does not leak to the next sibling.
  if (cursor != slice.size() || !pendingTrivia.empty()) return false;
  if (parenDepth != 0 || bracketDepth != 0 || outTokens.empty()) return false;

  if (expectTrailingSemicolon) {
    if (outTokens.back()->kind != SyntaxKind::Semicolon) return false;
    for (std::size_t i = 0; i + 1 < outTokens.size(); ++i) {
      if (outTokens[i]->kind == SyntaxKind::Semicolon) return false;
    }
  } else {
    for (const auto &tk : outTokens) {
      if (tk->kind == SyntaxKind::Semicolon) return false;
    }
  }
  return true;
}

bool segmentTokensSafeAndUnnested(const std::vector<GreenNode::Child> &children,
                                  std::size_t segBeginIdx,
                                  std::size_t segEndIdx,
                                  std::size_t editedSegBeginIdx) {
  auto isTxFollower = [&](std::size_t i) -> bool {
    for (std::size_t j = i + 1; j < editedSegBeginIdx; ++j) {
      if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(children[j])) return false;
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(children[j]);
      if (!tk || tk->tokenKind == TokenKind::Comment) continue;
      if (tk->kind == SyntaxKind::Semicolon) return true;
      if (tk->tokenKind != TokenKind::Word) return false;
      return isWordTok(*tk, "TRANSACTION") || isWordTok(*tk, "WORK") ||
             isWordTok(*tk, "DEFERRED") || isWordTok(*tk, "IMMEDIATE") ||
             isWordTok(*tk, "EXCLUSIVE") || isWordTok(*tk, "TRY") ||
             isWordTok(*tk, "CATCH");
    }
    return false;
  };

  // Check prior segments [1 .. editedSegBeginIdx) have zero open compound control blocks.
  int openCompoundDepth = 0;
  std::vector<const GreenToken *> priorToks;
  for (std::size_t i = 1; i < editedSegBeginIdx; ++i) {
    if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(children[i])) continue;
    const auto &tk = std::get<std::shared_ptr<const GreenToken>>(children[i]);
    if (!tk || tk->tokenKind != TokenKind::Word) continue;
    priorToks.push_back(tk.get());
    if (isWordTok(*tk, "IF") || isWordTok(*tk, "LOOP") || isWordTok(*tk, "WHILE") ||
        isWordTok(*tk, "REPEAT") || isWordTok(*tk, "CASE")) {
      // Skip "END IF", "END LOOP", etc.
      if (priorToks.size() >= 2 && isWordTok(*priorToks[priorToks.size() - 2], "END")) {
        openCompoundDepth = std::max(0, openCompoundDepth - 1);
      } else {
        ++openCompoundDepth;
      }
    } else if (isWordTok(*tk, "BEGIN") && !isTxFollower(i)) {
      ++openCompoundDepth;
    } else if (isWordTok(*tk, "END")) {
      // Will be adjusted if followed by IF/LOOP/WHILE/REPEAT/CASE; otherwise close one.
      bool subEnd = false;
      for (std::size_t j = i + 1; j < editedSegBeginIdx; ++j) {
        if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(children[j])) break;
        const auto &nt = std::get<std::shared_ptr<const GreenToken>>(children[j]);
        if (!nt || nt->tokenKind == TokenKind::Comment) continue;
        if (isWordTok(*nt, "IF") || isWordTok(*nt, "LOOP") || isWordTok(*nt, "WHILE") ||
            isWordTok(*nt, "REPEAT") || isWordTok(*nt, "CASE")) {
          subEnd = true;
        }
        break;
      }
      if (!subEnd && openCompoundDepth > 0) --openCompoundDepth;
    }
  }
  if (openCompoundDepth != 0) return false;

  // Check edited segment contains zero compound/control keywords or errors.
  int parenDepth = 0;
  int bracketDepth = 0;
  for (std::size_t i = segBeginIdx; i < segEndIdx; ++i) {
    if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(children[i])) return false;
    const auto &tk = std::get<std::shared_ptr<const GreenToken>>(children[i]);
    if (!tk || tk->hasError) return false;
    if (tk->tokenKind == TokenKind::Word) {
      const std::string_view word =
          tk->value.empty() ? std::string_view(tk->text) : std::string_view(tk->value);
      if (isCompoundControlKeyword(word)) return false;
    } else if (tk->tokenKind == TokenKind::Symbol) {
      if (tk->text == "(") ++parenDepth;
      else if (tk->text == ")") {
        if (--parenDepth < 0) return false;
      } else if (tk->text == "[") {
        ++bracketDepth;
      } else if (tk->text == "]") {
        if (--bracketDepth < 0) return false;
      }
    }
  }
  return parenDepth == 0 && bracketDepth == 0;
}

bool isQueryClauseKind(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::SelectClause:
  case SyntaxKind::FromClause:
  case SyntaxKind::JoinClause:
  case SyntaxKind::WhereClause:
  case SyntaxKind::GroupByClause:
  case SyntaxKind::HavingClause:
  case SyntaxKind::WindowClause:
  case SyntaxKind::OrderByClause:
  case SyntaxKind::LimitClause:
  case SyntaxKind::ReturningClause:
  case SyntaxKind::SetOperationClause:
    return true;
  default:
    return false;
  }
}

bool isSingleInnerStmtNodeKind(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::SelectClause:
  case SyntaxKind::InsertClause:
  case SyntaxKind::UpdateClause:
  case SyntaxKind::DeleteClause:
  case SyntaxKind::MergeClause:
  case SyntaxKind::TruncateClause:
  case SyntaxKind::CallStatement:
  case SyntaxKind::ReturnStatement:
  case SyntaxKind::AssignStatement:
  case SyntaxKind::SetClause:
    return true;
  default:
    return false;
  }
}

SubBlockSpliceResult trySpliceSingleBeginEndBlock(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    Dialect dialect,
    std::string_view newText,
    const LanguageOptions &options,
    GreenNodeCache *nodeCache) {
  if (!node || node->kind != SyntaxKind::BeginEndBlock || node->hasErrors ||
      !node->diagnostics.empty() || node->children.size() < 3) {
    return {};
  }
  if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(node->children.front()) ||
      !std::holds_alternative<std::shared_ptr<const GreenToken>>(node->children.back())) {
    return {};
  }
  const auto &openTok = std::get<std::shared_ptr<const GreenToken>>(node->children.front());
  const auto &closeTok = std::get<std::shared_ptr<const GreenToken>>(node->children.back());
  if (!openTok || !closeTok || !isWordTok(*openTok, "BEGIN") || !isWordTok(*closeTok, "END")) {
    return {};
  }

  const std::size_t bodyBegin = nodeAbsBegin + openTok->widthBytes();
  const std::size_t bodyEnd = nodeAbsBegin + node->widthBytes - closeTok->widthBytes();
  if (editBegin < bodyBegin || editEnd > bodyEnd) return {};

  struct Segment {
    std::size_t childBegin = 0;
    std::size_t childEnd = 0;
    std::size_t byteBegin = 0;
    std::size_t byteEnd = 0;
    bool endsWithSemi = false;
    bool hasGreenNode = false;
    std::size_t nodeCount = 0;
  };
  std::vector<Segment> segments;
  std::size_t curChildBegin = 1;
  std::size_t curByteBegin = bodyBegin;
  std::size_t curByte = bodyBegin;
  bool curHasNode = false;
  std::size_t curNodeCount = 0;
  const std::size_t bodyLast = node->children.size() - 1;

  for (std::size_t i = 1; i < bodyLast; ++i) {
    const auto &ch = node->children[i];
    const std::size_t w = childWidthBytes(ch);
    bool isSemi = false;
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      isSemi = (tk && tk->kind == SyntaxKind::Semicolon);
    } else {
      curHasNode = true;
      ++curNodeCount;
    }
    curByte += w;
    if (isSemi) {
      segments.push_back(
          {curChildBegin, i + 1, curByteBegin, curByte, true, curHasNode, curNodeCount});
      curChildBegin = i + 1;
      curByteBegin = curByte;
      curHasNode = false;
      curNodeCount = 0;
    }
  }
  if (curChildBegin < bodyLast) {
    segments.push_back(
        {curChildBegin, bodyLast, curByteBegin, curByte, false, curHasNode, curNodeCount});
  }
  if (segments.size() < 2) return {};

  std::size_t targetIdx = std::size_t(-1);
  for (std::size_t s = 0; s < segments.size(); ++s) {
    if (segments[s].byteBegin <= editBegin && editEnd <= segments[s].byteEnd) {
      targetIdx = s;
      break;
    }
  }
  if (targetIdx == std::size_t(-1)) return {};
  const Segment &seg = segments[targetIdx];

  const std::ptrdiff_t newSegLenS =
      static_cast<std::ptrdiff_t>(seg.byteEnd - seg.byteBegin) + delta;
  const std::ptrdiff_t newBlkLenS = static_cast<std::ptrdiff_t>(node->widthBytes) + delta;
  if (newSegLenS <= 0 || newBlkLenS <= 0 ||
      nodeAbsBegin + static_cast<std::size_t>(newBlkLenS) > newText.size()) {
    return {};
  }
  const std::size_t newSegLen = static_cast<std::size_t>(newSegLenS);
  const std::size_t newBlkLen = static_cast<std::size_t>(newBlkLenS);
  const std::string_view newSegSlice(newText.data() + seg.byteBegin, newSegLen);
  const std::string_view newBlkSlice(newText.data() + nodeAbsBegin, newBlkLen);

  // Path 1A: Node-bearing inner statement (e.g. Oracle / SQL Server UpdateClause/InsertClause).
  if (seg.hasGreenNode) {
    if (seg.nodeCount != 1) return {};
    if (!std::holds_alternative<std::shared_ptr<const GreenNode>>(node->children[seg.childBegin])) {
      return {};
    }
    const auto &origInner =
        std::get<std::shared_ptr<const GreenNode>>(node->children[seg.childBegin]);
    if (!origInner || origInner->hasErrors || !origInner->diagnostics.empty() ||
        !isSingleInnerStmtNodeKind(origInner->kind)) {
      return {};
    }
    // Trailing sibling in segment (if any) must be just the semicolon token.
    std::size_t semiWidth = 0;
    if (seg.childEnd == seg.childBegin + 2) {
      if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(
              node->children[seg.childBegin + 1])) {
        return {};
      }
      const auto &semiTk =
          std::get<std::shared_ptr<const GreenToken>>(node->children[seg.childBegin + 1]);
      if (!semiTk || semiTk->kind != SyntaxKind::Semicolon) return {};
      semiWidth = semiTk->widthBytes();
      if (editEnd > seg.byteEnd - semiWidth) return {};
    } else if (seg.childEnd != seg.childBegin + 1) {
      return {};
    }

    const std::ptrdiff_t newInnerLenS =
        static_cast<std::ptrdiff_t>(origInner->widthBytes) + delta;
    if (newInnerLenS <= 0 || newInnerLenS + static_cast<std::ptrdiff_t>(semiWidth) != newSegLenS) {
      return {};
    }
    const std::size_t newInnerLen = static_cast<std::size_t>(newInnerLenS);
    const std::string_view newInnerSlice(newText.data() + seg.byteBegin, newInnerLen);
    if (newInnerSlice.find(';') != std::string_view::npos) return {};

    // Reparse only this single inner statement slice (plus terminating ';').
    std::string wrapped(newInnerSlice);
    wrapped.push_back(';');
    ParserCstEventRecorder recorder;
    auto comp = compiler::parseSyntaxWithCstEvents(dialect, wrapped, options, &recorder);
    CstParseResult reparsed = comp
        ? buildGreenCstFromParserEvents(dialect, wrapped, *comp, recorder, nodeCache)
        : buildGreenCstFromParserEvents(dialect, wrapped, recorder, options, nodeCache);
    if (!reparsed.green || reparsed.green->hasErrors) return {};

    std::shared_ptr<const GreenNode> newInner;
    const auto findMatch = [&](auto &&self, const GreenNode &g) -> void {
      if (newInner) return;
      if (g.kind == origInner->kind && g.widthBytes == newInnerLen &&
          g.cleanBoundary == origInner->cleanBoundary &&
          g.endsWithSemicolon == origInner->endsWithSemicolon &&
          !g.hasErrors && g.toText() == newInnerSlice) {
        newInner = g.shared_from_this();
        return;
      }
      for (const auto &ch : g.children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
          if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
            self(self, *sub);
          }
        }
      }
    };
    findMatch(findMatch, *reparsed.green);
    if (!newInner) return {};

    // Reject if the edit introduced any compound control keywords inside the inner statement.
    Compilation kwCheck(dialect, std::string(newInnerSlice), options, "<cst-subtree-kw>");
    try {
      compiler::lex(kwCheck, /*opaqueComments=*/false, /*recoverSymbols=*/true);
    } catch (const std::exception &) {
      return {};
    }
    if (!kwCheck.diagnostics.empty()) return {};
    for (const auto &tk : kwCheck.tokens) {
      if (tk.kind == TokenKind::End) break;
      if (tk.kind == TokenKind::Word && isCompoundControlKeyword(tk.value)) return {};
    }

    std::vector<GreenNode::Child> updated = node->children;
    updated[seg.childBegin] = std::move(newInner);
    auto rebuilt = makeNode(nodeCache, node->kind, std::move(updated), {}, false,
                            node->endsWithSemicolon, node->cleanBoundary);
    if (!rebuilt || rebuilt->widthBytes != newBlkLen || rebuilt->toText() != newBlkSlice) {
      return {};
    }
    return SubBlockSpliceResult{true, std::move(rebuilt), segments.size() - 1, 1};
  }

  // Path 1B: Flat-token inner statement (only when the entire BeginEndBlock body is flat).
  for (const auto &s : segments) {
    if (s.hasGreenNode) return {};
  }
  if (!segmentTokensSafeAndUnnested(node->children, seg.childBegin, seg.childEnd, seg.childBegin)) {
    return {};
  }
  if (seg.endsWithSemi && seg.childEnd > seg.childBegin) {
    const auto &semiTk =
        std::get<std::shared_ptr<const GreenToken>>(node->children[seg.childEnd - 1]);
    if (!semiTk || semiTk->kind != SyntaxKind::Semicolon) return {};
    if (editEnd > seg.byteEnd - semiTk->text.size()) return {};
  }

  std::vector<std::shared_ptr<const GreenToken>> rebuiltSegToks;
  if (!lexFlatSegmentTokens(dialect, newSegSlice, options, seg.endsWithSemi, nodeCache,
                            rebuiltSegToks)) {
    return {};
  }

  std::vector<GreenNode::Child> updated;
  updated.reserve(seg.childBegin + rebuiltSegToks.size() + (node->children.size() - seg.childEnd));
  for (std::size_t i = 0; i < seg.childBegin; ++i) updated.push_back(node->children[i]);
  for (auto &tk : rebuiltSegToks) updated.push_back(std::move(tk));
  for (std::size_t i = seg.childEnd; i < node->children.size(); ++i) {
    updated.push_back(node->children[i]);
  }

  auto rebuilt = makeNode(nodeCache, node->kind, std::move(updated), {}, false,
                          node->endsWithSemicolon, node->cleanBoundary);
  if (!rebuilt || rebuilt->widthBytes != newBlkLen || rebuilt->toText() != newBlkSlice) {
    return {};
  }
  return SubBlockSpliceResult{true, std::move(rebuilt), segments.size() - 1, 1};
}

SubBlockSpliceResult trySpliceWithMainQuery(
    const std::shared_ptr<const GreenNode> &stmtNode,
    std::size_t stmtAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    Dialect dialect,
    std::string_view newText,
    const LanguageOptions &options,
    GreenNodeCache *nodeCache) {
  if (!stmtNode || stmtNode->kind != SyntaxKind::Statement || stmtNode->hasErrors ||
      !stmtNode->diagnostics.empty() || stmtNode->children.size() < 2) {
    return {};
  }
  std::size_t withIdx = std::size_t(-1);
  std::size_t withEnd = stmtAbsBegin;
  std::size_t off = stmtAbsBegin;
  std::size_t cteCount = 0;
  for (std::size_t i = 0; i < stmtNode->children.size(); ++i) {
    const std::size_t w = childWidthBytes(stmtNode->children[i]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(stmtNode->children[i])) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(stmtNode->children[i]);
      if (sub && sub->kind == SyntaxKind::WithClause) {
        withIdx = i;
        withEnd = off + w;
        for (const auto &wc : sub->children) {
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(wc)) {
            const auto &wn = std::get<std::shared_ptr<const GreenNode>>(wc);
            if (wn && wn->kind == SyntaxKind::CteDefinition) ++cteCount;
          }
        }
        break;
      }
      // Must be the leading clause node in the Statement.
      return {};
    }
    off += w;
  }
  if (withIdx == std::size_t(-1) || editBegin < withEnd) return {};

  // First try single-clause splice within the trailing main query (reuses WithClause + all sibling clauses).
  {
    const std::string newTextStr(newText);
    auto cs = trySpliceQueryClauses(stmtNode, stmtAbsBegin, editBegin, editEnd, delta, dialect,
                                    newTextStr, options, nodeCache);
    if (cs.matched && cs.newNode) {
      return SubBlockSpliceResult{true, std::move(cs.newNode),
                                  cs.reusedClauses + (cteCount > 0 ? cteCount - 1 : 0),
                                  cs.reparsedClauses};
    }
  }

  // Fallback: reparse the entire trailing main query strictly after WithClause while reusing
  // the exact WithClause (and every CteDefinition GreenNode pointer inside it) verbatim.
  const std::size_t stmtEnd = stmtAbsBegin + stmtNode->widthBytes;
  if (editEnd > stmtEnd) return {};
  std::size_t trailingSemiWidth = 0;
  std::size_t mainEndChild = stmtNode->children.size();
  if (std::holds_alternative<std::shared_ptr<const GreenToken>>(stmtNode->children.back())) {
    const auto &lastTok = std::get<std::shared_ptr<const GreenToken>>(stmtNode->children.back());
    if (lastTok && lastTok->kind == SyntaxKind::Semicolon) {
      trailingSemiWidth = lastTok->widthBytes();
      mainEndChild = stmtNode->children.size() - 1;
    }
  }
  const std::size_t oldMainEnd = stmtEnd - trailingSemiWidth;
  if (editEnd > oldMainEnd || withEnd >= oldMainEnd) return {};

  const std::ptrdiff_t newMainLenS = static_cast<std::ptrdiff_t>(oldMainEnd - withEnd) + delta;
  const std::ptrdiff_t newStmtLenS = static_cast<std::ptrdiff_t>(stmtNode->widthBytes) + delta;
  if (newMainLenS <= 0 || newStmtLenS <= 0 ||
      stmtAbsBegin + static_cast<std::size_t>(newStmtLenS) > newText.size()) {
    return {};
  }
  const std::size_t newMainLen = static_cast<std::size_t>(newMainLenS);
  const std::size_t newStmtLen = static_cast<std::size_t>(newStmtLenS);
  const std::string_view newMainSlice(newText.data() + withEnd, newMainLen);
  const std::string_view newStmtSlice(newText.data() + stmtAbsBegin, newStmtLen);
  if (newMainSlice.find(';') != std::string_view::npos) return {};

  // Wrap trailing main query with a dummy WITH clause containing zero trailing trivia so
  // leading whitespace/comments on the main SELECT token match the original parse verbatim.
  const std::string dummyPrefix = "WITH _q_ AS (SELECT 1)";
  std::string wrapped = dummyPrefix;
  wrapped.append(newMainSlice);
  if (trailingSemiWidth > 0) wrapped.push_back(';');

  ParserCstEventRecorder recorder;
  auto comp = compiler::parseSyntaxWithCstEvents(dialect, wrapped, options, &recorder);
  CstParseResult reparsed = comp
      ? buildGreenCstFromParserEvents(dialect, wrapped, *comp, recorder, nodeCache)
      : buildGreenCstFromParserEvents(dialect, wrapped, recorder, options, nodeCache);
  if (!reparsed.green || reparsed.green->hasErrors || reparsed.green->children.size() != 2) {
    return {};
  }
  if (!std::holds_alternative<std::shared_ptr<const GreenNode>>(reparsed.green->children[0])) {
    return {};
  }
  const auto &repStmt = std::get<std::shared_ptr<const GreenNode>>(reparsed.green->children[0]);
  if (!repStmt || repStmt->kind != SyntaxKind::Statement || repStmt->hasErrors ||
      repStmt->children.size() < 2) {
    return {};
  }

  std::size_t repWithIdx = std::size_t(-1);
  for (std::size_t i = 0; i < repStmt->children.size(); ++i) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(repStmt->children[i])) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(repStmt->children[i]);
      if (sub && sub->kind == SyntaxKind::WithClause && sub->widthBytes == dummyPrefix.size()) {
        repWithIdx = i;
        break;
      }
      return {};
    }
  }
  if (repWithIdx == std::size_t(-1)) return {};

  std::size_t repEndChild = repStmt->children.size();
  if (trailingSemiWidth > 0) {
    if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(repStmt->children.back())) {
      return {};
    }
    const auto &rt = std::get<std::shared_ptr<const GreenToken>>(repStmt->children.back());
    if (!rt || rt->kind != SyntaxKind::Semicolon) return {};
    repEndChild = repStmt->children.size() - 1;
  }
  if (repWithIdx + 1 >= repEndChild) return {};

  std::vector<GreenNode::Child> updated;
  updated.reserve(withIdx + 1 + (repEndChild - (repWithIdx + 1)) +
                  (stmtNode->children.size() - mainEndChild));
  for (std::size_t i = 0; i <= withIdx; ++i) updated.push_back(stmtNode->children[i]);
  for (std::size_t i = repWithIdx + 1; i < repEndChild; ++i) {
    updated.push_back(repStmt->children[i]);
  }
  for (std::size_t i = mainEndChild; i < stmtNode->children.size(); ++i) {
    updated.push_back(stmtNode->children[i]);
  }

  auto rebuilt = makeNode(nodeCache, stmtNode->kind, std::move(updated), {}, false,
                          stmtNode->endsWithSemicolon, stmtNode->cleanBoundary);
  if (!rebuilt || rebuilt->widthBytes != newStmtLen || rebuilt->toText() != newStmtSlice) {
    return {};
  }
  return SubBlockSpliceResult{true, std::move(rebuilt), std::max<std::size_t>(1, cteCount), 1};
}

SubBlockSpliceResult trySpliceSingleCteBody(
    const std::shared_ptr<const GreenNode> &withNode,
    std::size_t withAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    Dialect dialect,
    std::string_view newText,
    const LanguageOptions &options,
    std::uint64_t contextDigest,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache) {
  if (!withNode || withNode->kind != SyntaxKind::WithClause || withNode->hasErrors ||
      !withNode->diagnostics.empty()) {
    return {};
  }
  std::size_t off = withAbsBegin;
  std::size_t cteIdx = std::size_t(-1);
  std::size_t cteBegin = 0;
  std::size_t cteEnd = 0;
  std::size_t cteCount = 0;
  for (std::size_t i = 0; i < withNode->children.size(); ++i) {
    const std::size_t w = childWidthBytes(withNode->children[i]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(withNode->children[i])) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(withNode->children[i]);
      if (sub && sub->kind == SyntaxKind::CteDefinition) {
        ++cteCount;
        if (off <= editBegin && editEnd <= off + w) {
          cteIdx = i;
          cteBegin = off;
          cteEnd = off + w;
        }
      }
    }
    off += w;
  }
  if (cteCount == 0 || cteIdx == std::size_t(-1)) return {};
  const auto &cteNode = std::get<std::shared_ptr<const GreenNode>>(withNode->children[cteIdx]);
  if (!cteNode || cteNode->hasErrors || !cteNode->diagnostics.empty() ||
      !(cteBegin < editBegin && editEnd < cteEnd)) {
    return {};
  }

  std::size_t pOff = cteBegin;
  for (std::size_t pi = 0; pi < cteNode->children.size(); ++pi) {
    const std::size_t pw = childWidthBytes(cteNode->children[pi]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(cteNode->children[pi])) {
      const auto &pNode = std::get<std::shared_ptr<const GreenNode>>(cteNode->children[pi]);
      if (pNode &&
          (pNode->kind == SyntaxKind::SubqueryExpression ||
           pNode->kind == SyntaxKind::ParenthesizedGroup) &&
          pOff < editBegin && editEnd < pOff + pw &&
          pNode->children.size() >= 2 &&
          std::holds_alternative<std::shared_ptr<const GreenToken>>(pNode->children.front()) &&
          std::holds_alternative<std::shared_ptr<const GreenToken>>(pNode->children.back())) {
        const auto &openTok = std::get<std::shared_ptr<const GreenToken>>(pNode->children.front());
        const auto &closeTok = std::get<std::shared_ptr<const GreenToken>>(pNode->children.back());
        const std::size_t innerStart = pOff + openTok->widthBytes();
        const std::size_t innerEnd = pOff + pw - closeTok->widthBytes();
        if (editBegin < innerStart || editEnd > innerEnd) return {};

        const std::ptrdiff_t newParenLenS = static_cast<std::ptrdiff_t>(pw) + delta;
        if (newParenLenS <= 0 ||
            pOff + static_cast<std::size_t>(newParenLenS) > newText.size()) {
          return {};
        }
        const std::size_t newParenLen = static_cast<std::size_t>(newParenLenS);
        const std::string_view slice(newText.data() + pOff, newParenLen);

        // First try clause-level reuse inside the CTE subquery itself so untouched clauses
        // inside a single-CTE query remain exact shared GreenNode pointers.
        std::shared_ptr<const GreenNode> newParen;
        std::size_t innerReused = 0;
        std::size_t innerReparsed = 1;
        std::size_t clauseCount = 0;
        std::size_t cOff = innerStart;
        std::size_t editedClauseIdx = std::size_t(-1);
        std::size_t editedClauseBegin = 0;
        std::size_t editedClauseEnd = 0;
        for (std::size_t ci = 1; ci + 1 < pNode->children.size(); ++ci) {
          const std::size_t cw = childWidthBytes(pNode->children[ci]);
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(pNode->children[ci])) {
            const auto &cNode = std::get<std::shared_ptr<const GreenNode>>(pNode->children[ci]);
            if (cNode && isQueryClauseKind(cNode->kind)) {
              ++clauseCount;
              if (editedClauseIdx == std::size_t(-1) && cOff <= editBegin && editEnd <= cOff + cw) {
                editedClauseIdx = ci;
                editedClauseBegin = cOff;
                editedClauseEnd = cOff + cw;
              }
            }
          }
          cOff += cw;
        }
        if (clauseCount >= 2 && editedClauseIdx != std::size_t(-1)) {
          const auto &oldClause =
              std::get<std::shared_ptr<const GreenNode>>(pNode->children[editedClauseIdx]);
          const std::ptrdiff_t newClauseLenS =
              static_cast<std::ptrdiff_t>(oldClause->widthBytes) + delta;
          if (oldClause && !oldClause->hasErrors && oldClause->diagnostics.empty() &&
              newClauseLenS > 0 && editedClauseBegin + static_cast<std::size_t>(newClauseLenS) <= newText.size()) {
            const std::size_t newClauseLen = static_cast<std::size_t>(newClauseLenS);
            const std::string_view clauseSlice(newText.data() + editedClauseBegin, newClauseLen);
            std::string wrapped;
            switch (oldClause->kind) {
            case SyntaxKind::WhereClause:
            case SyntaxKind::GroupByClause:
            case SyntaxKind::HavingClause:
            case SyntaxKind::WindowClause:
            case SyntaxKind::OrderByClause:
            case SyntaxKind::LimitClause:
              wrapped = "SELECT 1 FROM (t)" + std::string(clauseSlice) + ";";
              break;
            case SyntaxKind::FromClause:
              wrapped = "SELECT (1)" + std::string(clauseSlice) + ";";
              break;
            case SyntaxKind::SelectClause:
              wrapped = std::string(clauseSlice) + " FROM (t);";
              break;
            default:
              break;
            }
            if (!wrapped.empty() && clauseSlice.find(';') == std::string_view::npos &&
                editEnd <= editedClauseEnd) {
              const auto reparsed = parseSqlCst(dialect, wrapped, options, nodeCache);
              if (reparsed.green && !reparsed.green->hasErrors) {
                std::shared_ptr<const GreenNode> newClause;
                const auto findClause = [&](auto &&self, const GreenNode &g) -> void {
                  if (newClause) return;
                  if (g.kind == oldClause->kind && g.widthBytes == newClauseLen &&
                      !g.hasErrors && g.toText() == clauseSlice) {
                    newClause = g.shared_from_this();
                    return;
                  }
                  for (const auto &ch : g.children) {
                    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
                      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
                        self(self, *sub);
                      }
                    }
                  }
                };
                findClause(findClause, *reparsed.green);
                if (newClause) {
                  std::vector<GreenNode::Child> pUpdated = pNode->children;
                  pUpdated[editedClauseIdx] = std::move(newClause);
                  newParen = makeNode(nodeCache, pNode->kind, std::move(pUpdated), {}, false,
                                      pNode->endsWithSemicolon, pNode->cleanBoundary);
                  if (newParen && newParen->widthBytes == newParenLen &&
                      newParen->toText() == slice) {
                    innerReused = clauseCount - 1;
                    innerReparsed = 1;
                  } else {
                    newParen.reset();
                  }
                }
              }
            }
          }
        }

        if (!newParen && blockCache) {
          if (!pNode->hasErrors) {
            blockCache->insert(contextDigest, CstBlockKind::CteDefinition, pNode->toText(), pNode);
          }
          auto cached = blockCache->lookup(contextDigest, CstBlockKind::CteDefinition, slice);
          if (cached && cached->kind == pNode->kind && cached->widthBytes == newParenLen &&
              cached->toText() == slice) {
            newParen = std::move(cached);
          }
        }
        if (!newParen) {
          const std::string wrapped = "WITH _q_ AS" + std::string(slice) + " SELECT 1;";
          auto sub = parseIncrementalSlice(dialect, wrapped, options, nodeCache, nullptr,
                                           contextDigest);
          if (sub.lexClean && sub.statements.size() == 1 && !sub.statements[0]->hasErrors) {
            std::shared_ptr<const GreenNode> cand;
            const auto findMatch = [&](auto &&self, const GreenNode &g) -> void {
              if (cand) return;
              if (g.kind == pNode->kind && g.widthBytes == newParenLen && g.toText() == slice) {
                cand = g.shared_from_this();
                return;
              }
              for (const auto &ch : g.children) {
                if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
                  if (const auto &n = std::get<std::shared_ptr<const GreenNode>>(ch)) {
                    self(self, *n);
                  }
                }
              }
            };
            findMatch(findMatch, *sub.statements[0]);
            if (cand) {
              newParen = cand;
              if (blockCache) {
                blockCache->insert(contextDigest, CstBlockKind::CteDefinition, slice, newParen);
              }
            }
          }
        }
        if (!newParen) return {};

        std::vector<GreenNode::Child> cteUpdated = cteNode->children;
        cteUpdated[pi] = std::move(newParen);
        auto rebuiltCte = makeNode(nodeCache, cteNode->kind, std::move(cteUpdated), {}, false,
                                   cteNode->endsWithSemicolon, cteNode->cleanBoundary);
        std::vector<GreenNode::Child> withUpdated = withNode->children;
        withUpdated[cteIdx] = std::move(rebuiltCte);
        auto rebuiltWith = makeNode(nodeCache, withNode->kind, std::move(withUpdated), {}, false,
                                    withNode->endsWithSemicolon, withNode->cleanBoundary);
        return SubBlockSpliceResult{true, std::move(rebuiltWith),
                                    (cteCount - 1) + innerReused, innerReparsed};
      }
    }
    pOff += pw;
  }
  return {};
}

} // namespace

SubBlockSpliceResult trySpliceSubtreeEnhanced(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    bool /*insidePackageBody*/,
    Dialect dialect,
    std::string_view newText,
    const LanguageOptions &options,
    std::uint64_t contextDigest,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache) {
  if (!node) return {};

  // Path 1: Inner-statement splicing inside a single BeginEndBlock.
  if (node->kind == SyntaxKind::BeginEndBlock) {
    return trySpliceSingleBeginEndBlock(node, nodeAbsBegin, editBegin, editEnd, delta, dialect,
                                        newText, options, nodeCache);
  }

  // Path 2(a): Trailing main query splicing strictly after WithClause.
  if (node->kind == SyntaxKind::Statement) {
    return trySpliceWithMainQuery(node, nodeAbsBegin, editBegin, editEnd, delta, dialect, newText,
                                  options, nodeCache);
  }

  // Path 2(b): Single-CTE (cteCount == 1) & inner-CTE clause splicing.
  if (node->kind == SyntaxKind::WithClause) {
    return trySpliceSingleCteBody(node, nodeAbsBegin, editBegin, editEnd, delta, dialect, newText,
                                  options, contextDigest, nodeCache, blockCache);
  }

  return {};
}

} // namespace quesail::sql::cst::detail
