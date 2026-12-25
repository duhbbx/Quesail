#include "cst_incremental_clause.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/direct_parser.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::SourceRange;
using compiler::Token;
using compiler::TokenKind;

bool asciiEqualUpper(std::string_view a, const char *upperB) {
  const std::size_t len = std::strlen(upperB);
  if (a.size() != len) return false;
  for (std::size_t i = 0; i < len; ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

bool containsCaseInsensitive(std::string_view haystack, const char *upperNeedle) {
  const std::size_t nLen = std::strlen(upperNeedle);
  if (nLen == 0 || haystack.size() < nLen) return false;
  for (std::size_t i = 0; i + nLen <= haystack.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < nLen; ++j) {
      if (static_cast<char>(std::toupper(static_cast<unsigned char>(haystack[i + j]))) !=
          upperNeedle[j]) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

std::uint64_t fnv1aHashBytes(std::uint64_t seed, std::string_view bytes) {
  for (unsigned char b : bytes) {
    seed ^= b;
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::uint64_t fnv1aHashU64(std::uint64_t seed, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    seed ^= static_cast<unsigned char>((value >> (i * 8)) & 0xffU);
    seed *= 1099511628211ULL;
  }
  return seed;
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

SyntaxKind classifyCommentTrivia(std::string_view raw) {
  if (raw.size() >= 2 && raw[0] == '/' && raw[1] == '*') return SyntaxKind::BlockCommentTrivia;
  return SyntaxKind::LineCommentTrivia;
}

bool beginsTransactionOnlyRaw(const std::vector<Token> &tokens, std::size_t idx) {
  for (std::size_t j = idx + 1; j < tokens.size(); ++j) {
    const auto &t = tokens[j];
    if (t.kind == TokenKind::Comment) continue;
    if (t.kind == TokenKind::End) return true;
    if (t.kind == TokenKind::Symbol && t.value == ";") return true;
    if (t.kind != TokenKind::Word) return false;
    return asciiEqualUpper(t.value, "TRANSACTION") ||
           asciiEqualUpper(t.value, "WORK") ||
           asciiEqualUpper(t.value, "DEFERRED") ||
           asciiEqualUpper(t.value, "IMMEDIATE") ||
           asciiEqualUpper(t.value, "EXCLUSIVE") ||
           asciiEqualUpper(t.value, "TRY") ||
           asciiEqualUpper(t.value, "CATCH");
  }
  return true;
}

bool isEndSubBlockKeywordRaw(const std::vector<Token> &tokens, std::size_t idx) {
  for (std::size_t j = idx + 1; j < tokens.size(); ++j) {
    const auto &t = tokens[j];
    if (t.kind == TokenKind::Comment) continue;
    if (t.kind != TokenKind::Word) return false;
    return asciiEqualUpper(t.value, "IF") ||
           asciiEqualUpper(t.value, "LOOP") ||
           asciiEqualUpper(t.value, "WHILE") ||
           asciiEqualUpper(t.value, "REPEAT") ||
           asciiEqualUpper(t.value, "FOR");
  }
  return false;
}

struct SliceParseOutput {
  std::vector<std::shared_ptr<const GreenNode>> statements;
  std::shared_ptr<const GreenToken> eofToken;
  std::vector<Diagnostic> unattributedDiagnostics;
  bool lexClean = true;
};

SliceParseOutput parseSlice(Dialect dialect,
                            std::string_view slice,
                            const LanguageOptions &options,
                            GreenNodeCache *cache,
                            bool preferMainParserEvents = false) {
  SliceParseOutput out;
  if (!preferMainParserEvents) {
    CstParseResult direct = parseSqlCstDirect(dialect, slice, options, cache);
    if (direct.green) {
      for (const auto &ch : direct.green->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
          const auto &nd = std::get<std::shared_ptr<const GreenNode>>(ch);
          if (nd && nd->kind == SyntaxKind::Statement) {
            out.statements.push_back(nd);
          }
        } else {
          const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
          if (tk && tk->kind == SyntaxKind::EndOfFile) {
            out.eofToken = tk;
          }
        }
      }
    }
    for (const auto &d : direct.diagnostics) {
      if (d.severity == DiagnosticSeverity::Error) out.lexClean = false;
      if (d.code == DiagnosticCode::LexicalError || out.statements.empty()) {
        out.unattributedDiagnostics.push_back(d);
      }
    }
    if (!out.eofToken) {
      out.eofToken = cache
          ? cache->internToken(SyntaxKind::EndOfFile, TokenKind::End, "", "", {}, {}, !out.lexClean)
          : GreenToken::make(SyntaxKind::EndOfFile, TokenKind::End, "", "", {}, {}, !out.lexClean);
    }
    return out;
  }
  Compilation lexComp(dialect, std::string(slice), options, "<cst-slice>");
  try {
    lex(lexComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &ex) {
    lexComp.diagnostics.push_back({DiagnosticCode::LexicalError, {0, slice.size()}, ex.what()});
  }
  for (const auto &d : lexComp.diagnostics) {
    if (d.severity == DiagnosticSeverity::Error) out.lexClean = false;
  }

  std::vector<std::pair<std::size_t, std::size_t>> stmtSlices;
  {
    std::size_t cursor = 0;
    std::size_t stmtBegin = 0;
    std::size_t lastTokenEnd = 0;
    bool hasNonCommentToken = false;
    int beginEndDepth = 0;
    int caseDepth = 0;
    for (std::size_t i = 0; i < lexComp.tokens.size(); ++i) {
      const auto &tok = lexComp.tokens[i];
      if (tok.kind == TokenKind::End) break;
      const std::size_t tokBegin = std::max(cursor, std::min(tok.range.begin, slice.size()));
      const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, slice.size()));
      if (tokBegin > cursor) {
        std::vector<GreenTrivia> tmp;
        bool gapOpaque = false;
        appendGapTrivia(slice.substr(cursor, tokBegin - cursor), tmp, gapOpaque);
        if (gapOpaque) {
          out.lexClean = false;
          hasNonCommentToken = true;
          lastTokenEnd = tokBegin;
        }
      }
      cursor = tokEnd;
      if (tok.kind == TokenKind::Comment) continue;
      hasNonCommentToken = true;
      lastTokenEnd = tokEnd;
      const std::string_view raw = slice.substr(tokBegin, tokEnd - tokBegin);
      if (tok.kind == TokenKind::Word) {
        if (asciiEqualUpper(tok.value, "CASE")) {
          ++caseDepth;
        } else if (asciiEqualUpper(tok.value, "BEGIN") &&
                   !beginsTransactionOnlyRaw(lexComp.tokens, i)) {
          ++beginEndDepth;
        } else if (asciiEqualUpper(tok.value, "END") &&
                   !isEndSubBlockKeywordRaw(lexComp.tokens, i)) {
          if (caseDepth > 0) --caseDepth;
          else if (beginEndDepth > 0) --beginEndDepth;
        }
      } else if (tok.kind == TokenKind::Symbol && raw == ";" && beginEndDepth == 0) {
        stmtSlices.emplace_back(stmtBegin, tokEnd);
        stmtBegin = tokEnd;
        hasNonCommentToken = false;
        caseDepth = 0;
      }
    }
    if (cursor < slice.size()) {
      std::vector<GreenTrivia> tmp;
      bool tailOpaque = false;
      appendGapTrivia(slice.substr(cursor, slice.size() - cursor), tmp, tailOpaque);
      if (tailOpaque) {
        out.lexClean = false;
      }
    }
    if (hasNonCommentToken && lastTokenEnd > stmtBegin) {
      stmtSlices.emplace_back(stmtBegin, lastTokenEnd);
    }
  }

  struct CachedMainStmt {
    std::unique_ptr<Compilation> comp;
    ParserCstEventRecorder recorder;
  };
  std::unordered_map<std::string_view, CachedMainStmt> sliceCache;
  sliceCache.reserve(std::min<std::size_t>(stmtSlices.size(), 64));

  std::size_t parsedEnd = 0;
  for (const auto &[sBegin, sEnd] : stmtSlices) {
    parsedEnd = sEnd;
    const std::string_view stmtSlice = slice.substr(sBegin, sEnd - sBegin);
    auto [it, inserted] = sliceCache.try_emplace(stmtSlice);
    if (inserted) {
      it->second.comp = compiler::parseSyntaxWithCstEvents(
          dialect, std::string(stmtSlice), options, &it->second.recorder);
    }
    CstParseResult stmtCst = it->second.comp
        ? buildGreenCstFromParserEvents(dialect, stmtSlice, *it->second.comp,
                                        it->second.recorder, cache)
        : buildGreenCstFromParserEvents(dialect, stmtSlice, it->second.recorder, options, cache);

    std::shared_ptr<const GreenNode> stmtNode;
    if (stmtCst.green && stmtCst.green->children.size() == 2 &&
        std::holds_alternative<std::shared_ptr<const GreenNode>>(stmtCst.green->children[0])) {
      const auto &cand = std::get<std::shared_ptr<const GreenNode>>(stmtCst.green->children[0]);
      if (cand && cand->kind == SyntaxKind::Statement && cand->widthBytes == stmtSlice.size()) {
        stmtNode = cand;
      }
    }
    if (!stmtNode && stmtCst.green) {
      std::vector<GreenNode::Child> children;
      bool anyErr = stmtCst.green->hasErrors;
      for (const auto &ch : stmtCst.green->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
          const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
          if (tk && tk->kind == SyntaxKind::EndOfFile && tk->widthBytes() == 0) continue;
        }
        children.push_back(ch);
      }
      stmtNode = cache
          ? cache->internNode(SyntaxKind::Statement, std::move(children),
                              stmtCst.diagnostics, anyErr, false, true)
          : GreenNode::make(SyntaxKind::Statement, std::move(children),
                            stmtCst.diagnostics, anyErr, false, true);
    }
    if (stmtNode) {
      out.statements.push_back(std::move(stmtNode));
    }
  }

  std::vector<GreenTrivia> tailTrivia;
  bool tailOpaque = false;
  std::size_t tailCursor = parsedEnd;
  for (const auto &tok : lexComp.tokens) {
    if (tok.kind == TokenKind::End) break;
    const std::size_t tokBegin = std::min(tok.range.begin, slice.size());
    const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, slice.size()));
    if (tokEnd <= parsedEnd) continue;
    const std::size_t safeBegin = std::max(tailCursor, tokBegin);
    if (safeBegin > tailCursor) {
      appendGapTrivia(slice.substr(tailCursor, safeBegin - tailCursor), tailTrivia, tailOpaque);
    }
    if (tok.kind == TokenKind::Comment) {
      tailTrivia.push_back(
          {classifyCommentTrivia(slice.substr(tokBegin, tokEnd - tokBegin)),
           std::string(slice.substr(tokBegin, tokEnd - tokBegin))});
      tailCursor = tokEnd;
    }
  }
  if (tailCursor < slice.size()) {
    appendGapTrivia(slice.substr(tailCursor, slice.size() - tailCursor), tailTrivia, tailOpaque);
  }
  if (tailOpaque) out.lexClean = false;
  out.eofToken = cache
      ? cache->internToken(SyntaxKind::EndOfFile, TokenKind::End, "", "", {},
                           std::move(tailTrivia), tailOpaque)
      : GreenToken::make(SyntaxKind::EndOfFile, TokenKind::End, "", "", {},
                         std::move(tailTrivia), tailOpaque);

  for (const auto &d : lexComp.diagnostics) {
    if (d.range.begin >= parsedEnd) {
      Diagnostic rel = d;
      rel.range.begin -= parsedEnd;
      rel.range.end = (d.range.end >= parsedEnd) ? (d.range.end - parsedEnd) : 0;
      out.unattributedDiagnostics.push_back(std::move(rel));
    }
  }
  return out;
}

std::shared_ptr<const GreenNode> assembleScriptRoot(
    std::vector<std::shared_ptr<const GreenNode>> statements,
    std::shared_ptr<const GreenToken> eofToken,
    std::vector<Diagnostic> tailDiagsRelativeToEof,
    std::vector<Diagnostic> &outAbsoluteDiagnostics) {
  outAbsoluteDiagnostics.clear();
  std::vector<GreenNode::Child> children;
  children.reserve(statements.size() + 1);
  bool anyError = false;
  std::size_t stmtOffset = 0;
  for (auto &stmt : statements) {
    for (const auto &d : stmt->diagnostics) {
      Diagnostic absD = d;
      absD.range.begin += stmtOffset;
      absD.range.end += stmtOffset;
      outAbsoluteDiagnostics.push_back(std::move(absD));
    }
    if (stmt->hasErrors) anyError = true;
    stmtOffset += stmt->widthBytes;
    children.push_back(std::move(stmt));
  }
  if (eofToken) {
    if (eofToken->hasError) anyError = true;
    children.push_back(std::move(eofToken));
  }
  for (const auto &d : tailDiagsRelativeToEof) {
    Diagnostic absD = d;
    absD.range.begin += stmtOffset;
    absD.range.end += stmtOffset;
    if (absD.severity == DiagnosticSeverity::Error) anyError = true;
    outAbsoluteDiagnostics.push_back(std::move(absD));
  }
  return GreenNode::make(SyntaxKind::Script, std::move(children),
                         std::move(tailDiagsRelativeToEof), anyError, false, true);
}

std::optional<std::pair<std::size_t, std::size_t>> firstAndLastNonTriviaRange(
    const GreenNode::Child &child, std::size_t offset) {
  if (std::holds_alternative<std::shared_ptr<const GreenToken>>(child)) {
    const auto &tok = std::get<std::shared_ptr<const GreenToken>>(child);
    if (tok->kind == SyntaxKind::EndOfFile || tok->text.empty()) return std::nullopt;
    const std::size_t begin = offset + tok->leadingWidthBytes();
    const std::size_t end = begin + tok->text.size();
    return std::make_pair(begin, end);
  }
  const auto &node = std::get<std::shared_ptr<const GreenNode>>(child);
  std::optional<std::pair<std::size_t, std::size_t>> result;
  std::size_t childOff = offset;
  for (const auto &c : node->children) {
    const std::size_t w = std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
                              ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
                              : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
    if (auto sub = firstAndLastNonTriviaRange(c, childOff)) {
      if (!result) result = sub;
      else result->second = sub->second;
    }
    childOff += w;
  }
  return result;
}

bool containsCrossBoundaryTrigger(std::string_view text, std::size_t begin, std::size_t end) {
  if (begin >= end || end > text.size()) return false;
  return containsCaseInsensitive(text.substr(begin, end - begin), "DELIMITER");
}

bool isValidUtf8Buffer(std::string_view input) {
  for (std::size_t i = 0; i < input.size();) {
    const unsigned char c0 = static_cast<unsigned char>(input[i]);
    if (c0 < 0x80) {
      if (c0 == 0) return false;
      ++i;
      continue;
    }
    std::size_t len = 0;
    std::uint32_t cp = 0;
    if (c0 >= 0xc2 && c0 <= 0xdf) {
      len = 2;
      cp = c0 & 0x1fu;
    } else if (c0 >= 0xe0 && c0 <= 0xef) {
      len = 3;
      cp = c0 & 0x0fu;
    } else if (c0 >= 0xf0 && c0 <= 0xf4) {
      len = 4;
      cp = c0 & 0x07u;
    } else {
      return false;
    }
    if (i + len > input.size()) return false;
    for (std::size_t k = 1; k < len; ++k) {
      const unsigned char ck = static_cast<unsigned char>(input[i + k]);
      if ((ck & 0xc0u) != 0x80u) return false;
      cp = (cp << 6) | (ck & 0x3fu);
    }
    if ((len == 2 && cp < 0x80u) || (len == 3 && (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu))) ||
        (len == 4 && (cp < 0x10000u || cp > 0x10ffffu))) {
      return false;
    }
    i += len;
  }
  return true;
}

std::size_t childWidthBytes(const GreenNode::Child &c) {
  return std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
}

bool hasSubBlockEditHazard(std::string_view s) {
  if (s.find('\'') != std::string::npos ||
      s.find('"') != std::string::npos ||
      s.find('`') != std::string::npos ||
      s.find('(') != std::string::npos ||
      s.find(')') != std::string::npos ||
      s.find(';') != std::string::npos ||
      s.find("--") != std::string::npos ||
      s.find("/*") != std::string::npos ||
      s.find("*/") != std::string::npos) {
    return true;
  }
  return containsCaseInsensitive(s, "BEGIN") ||
         containsCaseInsensitive(s, "END") ||
         containsCaseInsensitive(s, "DELIMITER");
}

struct SubBlockSpliceOutcome {
  bool matched = false;
  std::shared_ptr<const GreenNode> newNode;
  std::size_t reusedInnerBlocks = 0;
  std::size_t reparsedInnerBlocks = 0;
};

SubBlockSpliceOutcome trySpliceInnerContainer(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    Dialect dialect,
    const std::string &newText,
    const LanguageOptions &options,
    GreenNodeCache *cache,
    bool preferMainParserEvents = false) {
  if (!node) return {};

  auto makeRebuiltNode = [&](const GreenNode &orig,
                             std::vector<GreenNode::Child> children) {
    bool childErr = false;
    for (const auto &ch : children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
        const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
        if (sub && sub->hasErrors) {
          childErr = true;
          break;
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        if (tk && tk->hasError) {
          childErr = true;
          break;
        }
      }
    }
    return cache
               ? cache->internNode(orig.kind, std::move(children), {}, childErr,
                                   orig.endsWithSemicolon, orig.cleanBoundary)
               : GreenNode::make(orig.kind, std::move(children), {}, childErr,
                                 orig.endsWithSemicolon, orig.cleanBoundary);
  };

  // First try deepest child covering [editBegin, editEnd].
  std::size_t off = nodeAbsBegin;
  std::size_t enclosingIdx = std::size_t(-1);
  std::size_t enclosingBegin = 0;
  std::size_t enclosingEnd = 0;
  for (std::size_t i = 0; i < node->children.size(); ++i) {
    const std::size_t w = childWidthBytes(node->children[i]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(node->children[i])) {
      if (off <= editBegin && editEnd <= off + w) {
        enclosingIdx = i;
        enclosingBegin = off;
        enclosingEnd = off + w;
        break;
      }
    }
    off += w;
  }

  if (enclosingIdx != std::size_t(-1)) {
    const auto &childNode =
        std::get<std::shared_ptr<const GreenNode>>(node->children[enclosingIdx]);
    auto deeper = trySpliceInnerContainer(childNode, enclosingBegin, editBegin, editEnd,
                                          delta, dialect, newText, options, cache,
                                          preferMainParserEvents);
    if (deeper.matched) {
      if (node->kind == SyntaxKind::WithClause &&
          childNode->kind == SyntaxKind::CteDefinition) {
        std::size_t cteCount = 0;
        for (const auto &c : node->children) {
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
            const auto &g = std::get<std::shared_ptr<const GreenNode>>(c);
            if (g && g->kind == SyntaxKind::CteDefinition) ++cteCount;
          }
        }
        if (cteCount >= 2) deeper.reusedInnerBlocks += (cteCount - 1);
      }
      std::vector<GreenNode::Child> updated = node->children;
      updated[enclosingIdx] = std::move(deeper.newNode);
      deeper.newNode = makeRebuiltNode(*node, std::move(updated));
      return deeper;
    }

    // Case 1: WithClause containing >= 2 CteDefinitions -> reparse only inner subquery (...) of edited CTE.
    if (node->kind == SyntaxKind::WithClause &&
        childNode->kind == SyntaxKind::CteDefinition &&
        enclosingBegin < editBegin && editEnd < enclosingEnd) {
      std::size_t cteCount = 0;
      for (const auto &c : node->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
          const auto &g = std::get<std::shared_ptr<const GreenNode>>(c);
          if (g && g->kind == SyntaxKind::CteDefinition) ++cteCount;
        }
      }
      if (cteCount >= 2) {
        std::size_t pOff = enclosingBegin;
        for (std::size_t pi = 0; pi < childNode->children.size(); ++pi) {
          const std::size_t pw = childWidthBytes(childNode->children[pi]);
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(
                  childNode->children[pi])) {
            const auto &pNode =
                std::get<std::shared_ptr<const GreenNode>>(childNode->children[pi]);
            if (pNode &&
                (pNode->kind == SyntaxKind::SubqueryExpression ||
                 pNode->kind == SyntaxKind::ParenthesizedGroup) &&
                pOff < editBegin && editEnd < pOff + pw &&
                pNode->children.size() >= 2 &&
                std::holds_alternative<std::shared_ptr<const GreenToken>>(
                    pNode->children.front()) &&
                std::holds_alternative<std::shared_ptr<const GreenToken>>(
                    pNode->children.back())) {
              const auto &openTok =
                  std::get<std::shared_ptr<const GreenToken>>(pNode->children.front());
              const auto &closeTok =
                  std::get<std::shared_ptr<const GreenToken>>(pNode->children.back());
              const std::size_t innerSafeStart =
                  pOff + openTok->leadingWidthBytes() + openTok->text.size();
              const std::size_t innerSafeEnd =
                  pOff + pw - closeTok->trailingWidthBytes() - closeTok->text.size();
              const std::ptrdiff_t newParenLenS =
                  static_cast<std::ptrdiff_t>(pw) + delta;
              if (innerSafeStart <= editBegin && editEnd <= innerSafeEnd &&
                  newParenLenS > 0 && pOff + static_cast<std::size_t>(newParenLenS) <= newText.size()) {
                const std::size_t newParenLen = static_cast<std::size_t>(newParenLenS);
                const std::string_view slice(newText.data() + pOff, newParenLen);
                SliceParseOutput sub =
                    parseSlice(dialect, slice, options, cache, preferMainParserEvents);
                if (sub.lexClean && sub.statements.size() == 1 && sub.eofToken &&
                    sub.eofToken->widthBytes() == 0 &&
                    sub.unattributedDiagnostics.empty() &&
                    !sub.statements[0]->hasErrors &&
                    sub.statements[0]->children.size() == 1 &&
                    std::holds_alternative<std::shared_ptr<const GreenNode>>(
                        sub.statements[0]->children[0])) {
                  const auto &newParen =
                      std::get<std::shared_ptr<const GreenNode>>(sub.statements[0]->children[0]);
                  if (newParen &&
                      (newParen->kind == SyntaxKind::SubqueryExpression ||
                       newParen->kind == SyntaxKind::ParenthesizedGroup) &&
                      newParen->widthBytes == newParenLen) {
                    std::vector<GreenNode::Child> cteUpdated = childNode->children;
                    cteUpdated[pi] = newParen;
                    auto rebuiltCte = makeRebuiltNode(*childNode, std::move(cteUpdated));
                    std::vector<GreenNode::Child> withUpdated = node->children;
                    withUpdated[enclosingIdx] = std::move(rebuiltCte);
                    return SubBlockSpliceOutcome{
                        true, makeRebuiltNode(*node, std::move(withUpdated)),
                        cteCount - 1, 1};
                  }
                }
              }
              break;
            }
          }
          pOff += pw;
        }
      }
    }

    // Case 2: Container holding >= 2 BeginEndBlocks -> reparse only the edited BeginEndBlock.
    if (childNode->kind == SyntaxKind::BeginEndBlock &&
        enclosingBegin < editBegin && editEnd < enclosingEnd &&
        childNode->children.size() >= 2 &&
        std::holds_alternative<std::shared_ptr<const GreenToken>>(
            childNode->children.front()) &&
        std::holds_alternative<std::shared_ptr<const GreenToken>>(
            childNode->children.back())) {
      std::size_t blockCount = 0;
      for (const auto &c : node->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
          const auto &g = std::get<std::shared_ptr<const GreenNode>>(c);
          if (g && g->kind == SyntaxKind::BeginEndBlock) ++blockCount;
        }
      }
      if (blockCount >= 2) {
        const auto &openTok =
            std::get<std::shared_ptr<const GreenToken>>(childNode->children.front());
        const auto &closeTok =
            std::get<std::shared_ptr<const GreenToken>>(childNode->children.back());
        const std::size_t bodyStart =
            enclosingBegin + openTok->leadingWidthBytes() + openTok->text.size();
        const std::size_t bodyEnd =
            enclosingEnd - closeTok->trailingWidthBytes() - closeTok->text.size();
        const std::ptrdiff_t newBlkLenS =
            static_cast<std::ptrdiff_t>(enclosingEnd - enclosingBegin) + delta;
        if (bodyStart <= editBegin && editEnd <= bodyEnd && newBlkLenS > 0 &&
            enclosingBegin + static_cast<std::size_t>(newBlkLenS) <= newText.size()) {
          const std::size_t newBlkLen = static_cast<std::size_t>(newBlkLenS);
          const std::string_view slice(newText.data() + enclosingBegin, newBlkLen);
          std::string wrapped(slice);
          wrapped.push_back(';');
          ParserCstEventRecorder blkRecorder;
          auto blkComp = compiler::parseSyntaxWithCstEvents(dialect, wrapped, options, &blkRecorder);
          CstParseResult blkCst = blkComp
              ? buildGreenCstFromParserEvents(dialect, wrapped, *blkComp, blkRecorder, cache)
              : buildGreenCstFromParserEvents(dialect, wrapped, blkRecorder, options, cache);
          if (blkCst.green) {
            std::shared_ptr<const GreenNode> newBlk;
            const auto findMatchingBlk = [&](auto &&self, const GreenNode &g) -> void {
              if (newBlk) return;
              if (g.kind == SyntaxKind::BeginEndBlock && g.widthBytes == newBlkLen) {
                newBlk = g.shared_from_this();
                return;
              }
              for (const auto &ch : g.children) {
                if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
                  if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch))
                    self(self, *sub);
                }
              }
            };
            findMatchingBlk(findMatchingBlk, *blkCst.green);
            if (newBlk && newBlk->toText() == slice) {
              std::vector<GreenNode::Child> updated = node->children;
              updated[enclosingIdx] = std::move(newBlk);
              return SubBlockSpliceOutcome{
                  true, makeRebuiltNode(*node, std::move(updated)), blockCount - 1, 1};
            }
          }
        }
      }
    }
  }

  // Case 3: Single-SELECT clause-level Split & Splice (reuse untouched sibling clauses).
  if (node->kind == SyntaxKind::Statement) {
    auto cs = detail::trySpliceQueryClauses(
        node, nodeAbsBegin, editBegin, editEnd, delta, dialect, newText, options, cache,
        preferMainParserEvents);
    if (cs.matched && cs.newNode) {
      return SubBlockSpliceOutcome{true, std::move(cs.newNode), cs.reusedClauses, cs.reparsedClauses};
    }
  }

  return {};
}

} // namespace

const char *syntaxKindName(SyntaxKind kind) {
  switch (kind) {
  case SyntaxKind::WhitespaceTrivia: return "WhitespaceTrivia";
  case SyntaxKind::NewlineTrivia: return "NewlineTrivia";
  case SyntaxKind::LineCommentTrivia: return "LineCommentTrivia";
  case SyntaxKind::BlockCommentTrivia: return "BlockCommentTrivia";
  case SyntaxKind::OpaqueTrivia: return "OpaqueTrivia";
  case SyntaxKind::Token: return "Token";
  case SyntaxKind::Semicolon: return "Semicolon";
  case SyntaxKind::EndOfFile: return "EndOfFile";
  case SyntaxKind::Script: return "Script";
  case SyntaxKind::Statement: return "Statement";
  case SyntaxKind::WithClause: return "WithClause";
  case SyntaxKind::CteDefinition: return "CteDefinition";
  case SyntaxKind::SelectClause: return "SelectClause";
  case SyntaxKind::FromClause: return "FromClause";
  case SyntaxKind::JoinClause: return "JoinClause";
  case SyntaxKind::WhereClause: return "WhereClause";
  case SyntaxKind::GroupByClause: return "GroupByClause";
  case SyntaxKind::HavingClause: return "HavingClause";
  case SyntaxKind::WindowClause: return "WindowClause";
  case SyntaxKind::OrderByClause: return "OrderByClause";
  case SyntaxKind::LimitClause: return "LimitClause";
  case SyntaxKind::ReturningClause: return "ReturningClause";
  case SyntaxKind::SetOperationClause: return "SetOperationClause";
  case SyntaxKind::InsertClause: return "InsertClause";
  case SyntaxKind::UpdateClause: return "UpdateClause";
  case SyntaxKind::DeleteClause: return "DeleteClause";
  case SyntaxKind::MergeClause: return "MergeClause";
  case SyntaxKind::CreateClause: return "CreateClause";
  case SyntaxKind::AlterClause: return "AlterClause";
  case SyntaxKind::DropClause: return "DropClause";
  case SyntaxKind::BeginEndBlock: return "BeginEndBlock";
  case SyntaxKind::ParenthesizedGroup: return "ParenthesizedGroup";
  case SyntaxKind::SubqueryExpression: return "SubqueryExpression";
  case SyntaxKind::SelectItemList: return "SelectItemList";
  case SyntaxKind::SelectItem: return "SelectItem";
  case SyntaxKind::FunctionCall: return "FunctionCall";
  case SyntaxKind::ArgumentList: return "ArgumentList";
  case SyntaxKind::CaseExpression: return "CaseExpression";
  case SyntaxKind::BinaryExpression: return "BinaryExpression";
  case SyntaxKind::UnaryExpression: return "UnaryExpression";
  case SyntaxKind::QualifiedName: return "QualifiedName";
  case SyntaxKind::OverClause: return "OverClause";
  case SyntaxKind::ColumnDefList: return "ColumnDefList";
  case SyntaxKind::ColumnDef: return "ColumnDef";
  case SyntaxKind::ConstraintDef: return "ConstraintDef";
  case SyntaxKind::InsertColumnList: return "InsertColumnList";
  case SyntaxKind::ValuesClause: return "ValuesClause";
  case SyntaxKind::SetClause: return "SetClause";
  case SyntaxKind::Assignment: return "Assignment";
  case SyntaxKind::CreateTableClause: return "CreateTableClause";
  case SyntaxKind::PartitionClause: return "PartitionClause";
  case SyntaxKind::StorageClause: return "StorageClause";
  case SyntaxKind::IndexDef: return "IndexDef";
  case SyntaxKind::AlterAction: return "AlterAction";
  case SyntaxKind::ViewClause: return "ViewClause";
  case SyntaxKind::TriggerClause: return "TriggerClause";
  case SyntaxKind::PackageSpec: return "PackageSpec";
  case SyntaxKind::RoutineHeader: return "RoutineHeader";
  case SyntaxKind::ParameterList: return "ParameterList";
  case SyntaxKind::DeclareSection: return "DeclareSection";
  case SyntaxKind::IfStatement: return "IfStatement";
  case SyntaxKind::LoopStatement: return "LoopStatement";
  case SyntaxKind::ExceptionBlock: return "ExceptionBlock";
  case SyntaxKind::CursorDecl: return "CursorDecl";
  case SyntaxKind::PackageBody: return "PackageBody";
  case SyntaxKind::DialectClause: return "DialectClause";
  case SyntaxKind::DialectStatement: return "DialectStatement";
  case SyntaxKind::TruncateClause: return "TruncateClause";
  case SyntaxKind::TransactionClause: return "TransactionClause";
  case SyntaxKind::ConflictClause: return "ConflictClause";
  case SyntaxKind::MergeActionClause: return "MergeActionClause";
  case SyntaxKind::OptionClause: return "OptionClause";
  case SyntaxKind::TypeSpec: return "TypeSpec";
  case SyntaxKind::CastExpression: return "CastExpression";
  case SyntaxKind::LiteralExpression: return "LiteralExpression";
  case SyntaxKind::VarDecl: return "VarDecl";
  case SyntaxKind::ReturnStatement: return "ReturnStatement";
  case SyntaxKind::AssignStatement: return "AssignStatement";
  case SyntaxKind::CallStatement: return "CallStatement";
  case SyntaxKind::EmbeddedSqlStatement: return "EmbeddedSqlStatement";
  case SyntaxKind::ErrorNode: return "ErrorNode";
  case SyntaxKind::Missing: return "Missing";
  }
  return "Unknown";
}

std::shared_ptr<const GreenToken> GreenToken::make(
    SyntaxKind kind,
    compiler::TokenKind tokenKind,
    std::string text,
    std::string value,
    std::vector<GreenTrivia> leadingTrivia,
    std::vector<GreenTrivia> trailingTrivia,
    bool hasError,
    std::uint32_t textSymbol,
    std::uint32_t valueSymbol) {
  auto tok = std::make_shared<GreenToken>();
  tok->kind = kind;
  tok->tokenKind = tokenKind;
  tok->text = std::move(text);
  tok->value = std::move(value);
  tok->leadingTrivia = std::move(leadingTrivia);
  tok->trailingTrivia = std::move(trailingTrivia);
  tok->hasError = hasError;
  tok->textSymbol = textSymbol;
  tok->valueSymbol = valueSymbol;
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(tok->kind));
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(tok->tokenKind));
  h = fnv1aHashU64(h, tok->hasError ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, tok->text.size());
  h = fnv1aHashBytes(h, tok->text);
  h = fnv1aHashU64(h, tok->value.size());
  h = fnv1aHashBytes(h, tok->value);
  h = fnv1aHashU64(h, tok->leadingTrivia.size());
  for (const auto &t : tok->leadingTrivia) {
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(t.kind));
    h = fnv1aHashU64(h, t.text.size());
    h = fnv1aHashBytes(h, t.text);
  }
  h = fnv1aHashU64(h, tok->trailingTrivia.size());
  for (const auto &t : tok->trailingTrivia) {
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(t.kind));
    h = fnv1aHashU64(h, t.text.size());
    h = fnv1aHashBytes(h, t.text);
  }
  tok->contentHash = h;
  return tok;
}

std::size_t GreenToken::leadingWidthBytes() const {
  std::size_t sum = 0;
  for (const auto &t : leadingTrivia) sum += t.widthBytes();
  return sum;
}

std::size_t GreenToken::trailingWidthBytes() const {
  std::size_t sum = 0;
  for (const auto &t : trailingTrivia) sum += t.widthBytes();
  return sum;
}

std::size_t GreenToken::widthBytes() const {
  return leadingWidthBytes() + text.size() + trailingWidthBytes();
}

void GreenToken::appendText(std::string &out) const {
  for (const auto &t : leadingTrivia) out.append(t.text);
  out.append(text);
  for (const auto &t : trailingTrivia) out.append(t.text);
}

std::string GreenToken::toText() const {
  std::string out;
  out.reserve(widthBytes());
  appendText(out);
  return out;
}

std::shared_ptr<const GreenNode> GreenNode::make(SyntaxKind kind,
                                                 std::vector<Child> children,
                                                 std::vector<Diagnostic> diagnostics,
                                                 bool hasErrors,
                                                 bool endsWithSemicolon,
                                                 bool cleanBoundary) {
  auto node = std::make_shared<GreenNode>();
  node->kind = kind;
  node->children = std::move(children);
  node->diagnostics = std::move(diagnostics);
  node->endsWithSemicolon = endsWithSemicolon;
  node->cleanBoundary = cleanBoundary;
  bool err = hasErrors;
  std::size_t totalWidth = 0;
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(kind));
  for (const auto &c : node->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      const auto &tok = std::get<std::shared_ptr<const GreenToken>>(c);
      totalWidth += tok->widthBytes();
      if (tok->hasError) err = true;
      h = fnv1aHashU64(h, 0ULL);
      h = fnv1aHashU64(h, tok->contentHash);
    } else {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c);
      totalWidth += sub->widthBytes;
      if (sub->hasErrors) err = true;
      h = fnv1aHashU64(h, 1ULL);
      h = fnv1aHashU64(h, sub->contentHash);
    }
  }
  node->widthBytes = totalWidth;
  node->hasErrors = err;
  const std::uint64_t flags = (err ? 1ULL : 0ULL) |
                              ((endsWithSemicolon ? 1ULL : 0ULL) << 1) |
                              ((cleanBoundary ? 1ULL : 0ULL) << 2);
  node->contentHash = fnv1aHashU64(h, flags);
  return node;
}

void GreenNode::appendText(std::string &out) const {
  for (const auto &c : children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      std::get<std::shared_ptr<const GreenToken>>(c)->appendText(out);
    } else {
      std::get<std::shared_ptr<const GreenNode>>(c)->appendText(out);
    }
  }
}

std::string GreenNode::toText() const {
  std::string out;
  out.reserve(widthBytes);
  appendText(out);
  return out;
}

std::shared_ptr<const RedNode> RedNode::makeRoot(std::shared_ptr<const GreenNode> root) {
  auto red = std::make_shared<RedNode>();
  red->green = std::move(root);
  red->offset = 0;
  return red;
}

SyntaxKind RedNode::kind() const {
  if (token) return token->kind;
  if (green) return green->kind;
  return SyntaxKind::EndOfFile;
}

std::size_t RedNode::widthBytes() const {
  if (token) return token->widthBytes();
  if (green) return green->widthBytes;
  return 0;
}

SourceRange RedNode::fullRange() const { return {offset, offset + widthBytes()}; }

SourceRange RedNode::textRange() const {
  if (token) {
    const std::size_t begin = offset + token->leadingWidthBytes();
    return {begin, begin + token->text.size()};
  }
  if (!green) return {offset, offset};
  if (auto span = firstAndLastNonTriviaRange(green, offset)) {
    return {span->first, span->second};
  }
  return {offset, offset};
}

bool RedNode::containsError() const {
  if (token) return token->hasError || kind() == SyntaxKind::ErrorNode;
  if (green) return green->hasErrors || green->kind == SyntaxKind::ErrorNode;
  return false;
}

std::vector<std::shared_ptr<const RedNode>> RedNode::children() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!green) return out;
  out.reserve(green->children.size());
  std::size_t childOffset = offset;
  auto selfPtr = shared_from_this();
  for (const auto &c : green->children) {
    auto child = std::make_shared<RedNode>();
    child->parent = selfPtr;
    child->offset = childOffset;
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      child->token = std::get<std::shared_ptr<const GreenToken>>(c);
      childOffset += child->token->widthBytes();
    } else {
      child->green = std::get<std::shared_ptr<const GreenNode>>(c);
      childOffset += child->green->widthBytes;
    }
    out.push_back(std::move(child));
  }
  return out;
}

std::string RedNode::toText() const {
  if (token) return token->toText();
  if (green) return green->toText();
  return {};
}

std::shared_ptr<const RedNode> RedNode::deepestNodeAt(std::size_t byteOffset) const {
  const auto selfPtr = shared_from_this();
  for (const auto &c : children()) {
    const SourceRange full = c->fullRange();
    if (full.begin < full.end && byteOffset >= full.begin && byteOffset < full.end) {
      return c->deepestNodeAt(byteOffset);
    }
  }
  // If cursor sits right at EOF / end of node, prefer last non-EOF token if touching.
  if (byteOffset == offset + widthBytes()) {
    const auto kids = children();
    for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
      if ((*it)->kind() == SyntaxKind::EndOfFile) continue;
      if ((*it)->widthBytes() > 0) return (*it)->deepestNodeAt(byteOffset);
    }
  }
  return selfPtr;
}

std::shared_ptr<const RedNode> RedNode::deepestTokenAt(std::size_t byteOffset) const {
  auto node = deepestNodeAt(byteOffset);
  if (node && node->isToken()) return node;
  if (node) {
    const auto kids = node->children();
    if (!kids.empty()) return kids.front()->deepestTokenAt(byteOffset);
  }
  return node;
}

CstParseResult parseSqlCst(Dialect dialect,
                           std::string_view source,
                           LanguageOptions options,
                           GreenNodeCache *cache,
                           bool preferMainParserEvents) {
  if (!preferMainParserEvents) {
    return parseSqlCstDirect(dialect, source, options, cache);
  }
  SliceParseOutput sliceOut =
      parseSlice(dialect, source, options, cache, preferMainParserEvents);
  CstParseResult result;
  result.green = assembleScriptRoot(std::move(sliceOut.statements),
                                    std::move(sliceOut.eofToken),
                                    std::move(sliceOut.unattributedDiagnostics),
                                    result.diagnostics);
  return result;
}

CstParseResult parseSqlCst(Dialect dialect,
                           std::string_view source,
                           LanguageOptions options) {
  GreenNodeCache localCache;
  return parseSqlCst(dialect, source, options, &localCache);
}

namespace {

bool hasNewlineInside(std::string_view text) {
  return text.find('\n') != std::string_view::npos || text.find('\r') != std::string_view::npos;
}

std::string foldPlaceholder(SyntaxKind kind, std::string_view slice) {
  if (kind == SyntaxKind::CteDefinition) {
    // Extract CTE name cleanly if possible
    std::size_t i = 0;
    while (i < slice.size() && std::isspace(static_cast<unsigned char>(slice[i]))) ++i;
    std::size_t j = i;
    while (j < slice.size() && !std::isspace(static_cast<unsigned char>(slice[j])) &&
           slice[j] != '(') {
      ++j;
    }
    if (j > i) return std::string(slice.substr(i, j - i)) + " (...)";
  }
  if (kind == SyntaxKind::BeginEndBlock) return "BEGIN ... END";
  if (kind == SyntaxKind::SubqueryExpression) return "(SELECT ...)";
  if (kind == SyntaxKind::WithClause) return "WITH ...";
  return "...";
}

void collectFoldRegions(const RedNode &node,
                        std::string_view source,
                        std::vector<CstFoldRegion> &out) {
  const SyntaxKind k = node.kind();
  const bool foldableKind = k == SyntaxKind::Statement || k == SyntaxKind::WithClause ||
                            k == SyntaxKind::CteDefinition || k == SyntaxKind::SubqueryExpression ||
                            k == SyntaxKind::BeginEndBlock || k == SyntaxKind::ParenthesizedGroup ||
                            k == SyntaxKind::ColumnDefList;
  if (foldableKind) {
    const SourceRange r = node.textRange();
    if (r.end > r.begin && r.end <= source.size()) {
      const std::string_view slice = source.substr(r.begin, r.end - r.begin);
      if (hasNewlineInside(slice) && slice.size() > 16) {
        out.push_back({k, r, foldPlaceholder(k, slice)});
      }
    }
  }
  for (const auto &c : node.children()) {
    if (!c->isToken()) collectFoldRegions(*c, source, out);
  }
}

std::string makeBreadcrumbLabel(const RedNode &node, std::string_view source) {
  const SourceRange r = node.textRange();
  std::string preview;
  if (r.end > r.begin && r.end <= source.size()) {
    std::string_view sv = source.substr(r.begin, std::min<std::size_t>(r.end - r.begin, 48));
    for (char ch : sv) {
      if (ch == '\r' || ch == '\n' || ch == '\t') {
        if (!preview.empty() && preview.back() != ' ') preview.push_back(' ');
      } else {
        preview.push_back(ch);
      }
    }
  }
  switch (node.kind()) {
  case SyntaxKind::Statement: return preview.empty() ? "Statement" : preview;
  case SyntaxKind::WithClause: return "WITH";
  case SyntaxKind::CteDefinition: {
    std::size_t sp = preview.find_first_of(" \t(");
    return sp != std::string::npos ? "CTE " + preview.substr(0, sp) : "CTE";
  }
  case SyntaxKind::SelectClause: return "SELECT";
  case SyntaxKind::FromClause: return "FROM";
  case SyntaxKind::JoinClause: return "JOIN";
  case SyntaxKind::WhereClause: return "WHERE";
  case SyntaxKind::GroupByClause: return "GROUP BY";
  case SyntaxKind::HavingClause: return "HAVING";
  case SyntaxKind::WindowClause: return "WINDOW";
  case SyntaxKind::OrderByClause: return "ORDER BY";
  case SyntaxKind::LimitClause: return "LIMIT";
  case SyntaxKind::ReturningClause: return "RETURNING";
  case SyntaxKind::SetOperationClause: return "SET OP";
  case SyntaxKind::BeginEndBlock: return "BEGIN ... END";
  case SyntaxKind::SubqueryExpression: return "(SELECT ...)";
  case SyntaxKind::ParenthesizedGroup: return "(...)";
  case SyntaxKind::SelectItemList: return "SelectItems";
  case SyntaxKind::SelectItem: return preview.empty() ? "SelectItem" : preview;
  case SyntaxKind::FunctionCall: return preview.empty() ? "Call" : preview;
  case SyntaxKind::ArgumentList: return "(args)";
  case SyntaxKind::CaseExpression: return "CASE ... END";
  case SyntaxKind::BinaryExpression: return preview.empty() ? "BinaryExpr" : preview;
  case SyntaxKind::UnaryExpression: return preview.empty() ? "UnaryExpr" : preview;
  case SyntaxKind::QualifiedName: return preview.empty() ? "Name" : preview;
  case SyntaxKind::OverClause: return "OVER";
  case SyntaxKind::ColumnDefList: return "(Columns)";
  case SyntaxKind::ColumnDef: {
    std::size_t sp = preview.find_first_of(" \t");
    return sp != std::string::npos ? "Column " + preview.substr(0, sp) : "Column";
  }
  case SyntaxKind::ConstraintDef: return "Constraint";
  case SyntaxKind::InsertColumnList: return "(Columns)";
  case SyntaxKind::ValuesClause: return "VALUES";
  case SyntaxKind::SetClause: return "SET";
  case SyntaxKind::Assignment: return preview.empty() ? "Assignment" : preview;
  case SyntaxKind::CreateTableClause: return "CREATE TABLE";
  case SyntaxKind::PartitionClause: return "PARTITION";
  case SyntaxKind::StorageClause: return "STORAGE";
  case SyntaxKind::IndexDef: return "INDEX";
  case SyntaxKind::AlterAction: return preview.empty() ? "ALTER ACTION" : preview;
  case SyntaxKind::ViewClause: return "VIEW";
  case SyntaxKind::TriggerClause: return "TRIGGER";
  case SyntaxKind::PackageSpec: return "PACKAGE";
  case SyntaxKind::RoutineHeader: return "HEADER";
  case SyntaxKind::ParameterList: return "(params)";
  case SyntaxKind::DeclareSection: return "DECLARE";
  case SyntaxKind::IfStatement: return "IF";
  case SyntaxKind::LoopStatement: return "LOOP";
  case SyntaxKind::ExceptionBlock: return "EXCEPTION";
  case SyntaxKind::CursorDecl: return "CURSOR";
  case SyntaxKind::PackageBody: return "PACKAGE BODY";
  case SyntaxKind::DialectClause: return "DIALECT CLAUSE";
  case SyntaxKind::DialectStatement: return "DIALECT STMT";
  case SyntaxKind::TruncateClause: return "TRUNCATE";
  case SyntaxKind::TransactionClause: return "TRANSACTION";
  case SyntaxKind::ConflictClause: return "ON CONFLICT";
  case SyntaxKind::MergeActionClause: return "MERGE ACTION";
  case SyntaxKind::OptionClause: return "OPTIONS";
  case SyntaxKind::TypeSpec: return "TYPE";
  case SyntaxKind::CastExpression: return "CAST";
  case SyntaxKind::LiteralExpression: return "LITERAL";
  case SyntaxKind::VarDecl: return "VAR DECL";
  case SyntaxKind::ReturnStatement: return "RETURN";
  case SyntaxKind::AssignStatement: return "ASSIGN";
  case SyntaxKind::CallStatement: return "CALL";
  case SyntaxKind::EmbeddedSqlStatement: return "SQL";
  case SyntaxKind::ErrorNode: return "Error";
  case SyntaxKind::Missing: return "Missing";
  default: return syntaxKindName(node.kind());
  }
}

} // namespace

std::vector<CstFoldRegion> computeCstFoldRegions(const RedNode &root, std::string_view source) {
  std::vector<CstFoldRegion> regions;
  collectFoldRegions(root, source, regions);
  return regions;
}

std::vector<CstBreadcrumb> computeCstBreadcrumbs(const RedNode &root,
                                                 std::size_t byteOffset,
                                                 std::string_view source) {
  std::vector<CstBreadcrumb> crumbs;
  auto leaf = root.deepestNodeAt(byteOffset);
  std::vector<std::shared_ptr<const RedNode>> chain;
  for (auto cur = leaf; cur != nullptr; cur = cur->parentNode()) {
    if (cur->isToken() || cur->kind() == SyntaxKind::Script) continue;
    chain.push_back(cur);
  }
  std::reverse(chain.begin(), chain.end());
  for (const auto &n : chain) {
    const SourceRange r = n->textRange();
    if (r.begin < r.end) crumbs.push_back({n->kind(), r, makeBreadcrumbLabel(*n, source)});
  }
  return crumbs;
}

std::vector<SourceRange> computeCstSelectionChain(const RedNode &root, SourceRange selection) {
  std::vector<SourceRange> chain;
  auto pushUnique = [&](SourceRange r) {
    if (r.end <= r.begin) return;
    if (chain.empty() || chain.back().begin != r.begin || chain.back().end != r.end) {
      chain.push_back(r);
    }
  };
  auto leaf = root.deepestNodeAt(selection.begin);
  for (auto cur = leaf; cur != nullptr; cur = cur->parentNode()) {
    const SourceRange tr = cur->textRange();
    const SourceRange fr = cur->fullRange();
    if (tr.begin <= selection.begin && selection.end <= tr.end) pushUnique(tr);
    if (fr.begin <= selection.begin && selection.end <= fr.end &&
        cur->kind() == SyntaxKind::Statement) {
      pushUnique(fr);
    }
  }
  const SourceRange rootRange = root.fullRange();
  pushUnique(rootRange);
  return chain;
}

IncrementalCstSession::IncrementalCstSession(Dialect dialect,
                                             std::string initialSql,
                                             LanguageOptions options,
                                             bool preferMainParserEvents)
    : dialect_(dialect),
      options_(options),
      preferMainParserEvents_(preferMainParserEvents),
      cache_(std::make_shared<GreenNodeCache>()) {
  reset(std::move(initialSql));
}

void IncrementalCstSession::setPreferMainParserEvents(bool enabled) {
  if (preferMainParserEvents_ == enabled) return;
  preferMainParserEvents_ = enabled;
  reset(text_);
}

GreenCacheStats IncrementalCstSession::cacheStats() const {
  return cache_ ? cache_->stats() : GreenCacheStats{};
}

void IncrementalCstSession::reset(std::string sql) {
  text_ = std::move(sql);
  SliceParseOutput sliceOut =
      parseSlice(dialect_, text_, options_, cache_.get(), preferMainParserEvents_);
  green_ = assembleScriptRoot(std::move(sliceOut.statements),
                              std::move(sliceOut.eofToken),
                              std::move(sliceOut.unattributedDiagnostics),
                              diagnostics_);
  std::size_t stmts = 0;
  for (const auto &c : green_->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) ++stmts;
  }
  stats_ = {stmts, 0, stmts};
}

IncrementalCstStats IncrementalCstSession::applyEdit(const TextChange &change) {
  const std::size_t clampedBegin = std::min(change.range.begin, text_.size());
  const std::size_t clampedEnd = std::max(clampedBegin, std::min(change.range.end, text_.size()));
  const std::string oldText = text_;
  text_.replace(clampedBegin, clampedEnd - clampedBegin, change.replacement);

  const std::ptrdiff_t delta = static_cast<std::ptrdiff_t>(change.replacement.size()) -
                               static_cast<std::ptrdiff_t>(clampedEnd - clampedBegin);

  // Extract old top-level statements + trailing EOF token.
  std::vector<std::shared_ptr<const GreenNode>> oldStmts;
  std::shared_ptr<const GreenToken> oldEof;
  if (green_) {
    for (const auto &c : green_->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
        oldStmts.push_back(std::get<std::shared_ptr<const GreenNode>>(c));
      } else {
        oldEof = std::get<std::shared_ptr<const GreenToken>>(c);
      }
    }
  }

  // Single-statement sub-block incremental path (multi-CTE / multi-BEGIN..END blocks).
  const bool hasDelimiter = containsCaseInsensitive(oldText, "DELIMITER") ||
                            containsCaseInsensitive(text_, "DELIMITER");
  if (oldStmts.size() == 1 && !hasDelimiter &&
      isValidUtf8Buffer(oldText) && isValidUtf8Buffer(text_) &&
      !hasSubBlockEditHazard(change.replacement) &&
      !hasSubBlockEditHazard(
          std::string_view(oldText).substr(clampedBegin, clampedEnd - clampedBegin))) {
    const std::size_t oldStmtWidth = oldStmts[0]->widthBytes;
    if (clampedEnd <= oldStmtWidth) {
      auto spliced = trySpliceInnerContainer(oldStmts[0], 0, clampedBegin, clampedEnd, delta,
                                             dialect_, text_, options_, cache_.get(),
                                             preferMainParserEvents_);
      const std::size_t oldEofWidth = oldEof ? oldEof->widthBytes() : 0;
      if (spliced.matched && spliced.newNode &&
          spliced.newNode->widthBytes + oldEofWidth == text_.size()) {
        std::vector<Diagnostic> nextDiags;
        std::vector<Diagnostic> tailDiags =
            green_ ? green_->diagnostics : std::vector<Diagnostic>{};
        auto candidateRoot = assembleScriptRoot(
            {spliced.newNode}, oldEof, std::move(tailDiags), nextDiags);
        if (candidateRoot && candidateRoot->toText() == text_) {
          green_ = std::move(candidateRoot);
          diagnostics_ = std::move(nextDiags);
          stats_ = {1, 0, 1, spliced.reusedInnerBlocks, spliced.reparsedInnerBlocks};
          return stats_;
        }
      }
    }
  }

  // Fallback to full reparse when empty, single statement, invalid UTF-8, or DELIMITER directive.
  if (oldStmts.size() <= 1 || hasDelimiter ||
      !isValidUtf8Buffer(oldText) || !isValidUtf8Buffer(text_)) {
    SliceParseOutput full =
        parseSlice(dialect_, text_, options_, cache_.get(), preferMainParserEvents_);
    green_ = assembleScriptRoot(std::move(full.statements),
                                std::move(full.eofToken),
                                std::move(full.unattributedDiagnostics),
                                diagnostics_);
    std::size_t stmts = 0;
    for (const auto &c : green_->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) ++stmts;
    }
    stats_ = {stmts, 0, stmts};
    return stats_;
  }

  // Compute statement byte start/end offsets in oldText.
  std::vector<std::size_t> oldStmtBegin(oldStmts.size(), 0);
  std::vector<std::size_t> oldStmtEnd(oldStmts.size(), 0);
  {
    std::size_t off = 0;
    for (std::size_t i = 0; i < oldStmts.size(); ++i) {
      oldStmtBegin[i] = off;
      off += oldStmts[i]->widthBytes;
      oldStmtEnd[i] = off;
    }
  }

  // Reuse clean prefix statements strictly before clampedBegin.
  std::size_t prefixCount = 0;
  while (prefixCount < oldStmts.size() &&
         oldStmtEnd[prefixCount] <= clampedBegin &&
         oldStmts[prefixCount]->endsWithSemicolon &&
         oldStmts[prefixCount]->cleanBoundary &&
         !containsCrossBoundaryTrigger(oldText, oldStmtBegin[prefixCount],
                                       oldStmtEnd[prefixCount])) {
    ++prefixCount;
  }

  const std::size_t reparseStart =
      prefixCount < oldStmts.size() ? oldStmtBegin[prefixCount] : oldStmtEnd.back();

  // Fast path: edit strictly inside trailing EOF whitespace/comments after all statements.
  if (prefixCount == oldStmts.size() && clampedBegin >= oldStmtEnd.back()) {
    SliceParseOutput tail = parseSlice(dialect_,
                                       std::string_view(text_).substr(reparseStart),
                                       options_,
                                       cache_.get(),
                                       preferMainParserEvents_);
    std::vector<std::shared_ptr<const GreenNode>> finalStmts = oldStmts;
    const std::size_t reparsedCount = tail.statements.size();
    for (auto &s : tail.statements) finalStmts.push_back(std::move(s));
    green_ = assembleScriptRoot(std::move(finalStmts), std::move(tail.eofToken),
                                std::move(tail.unattributedDiagnostics), diagnostics_);
    stats_ = {green_->children.size() - 1, oldStmts.size(), reparsedCount};
    return stats_;
  }

  // Find candidate suffix index >= prefixCount strictly starting at/after clampedEnd.
  std::size_t candidateSuffixIdx = prefixCount;
  while (candidateSuffixIdx < oldStmts.size() && oldStmtBegin[candidateSuffixIdx] < clampedEnd) {
    ++candidateSuffixIdx;
  }
  // Never start suffix on an unclosed/dirty previous boundary.
  while (candidateSuffixIdx < oldStmts.size() && candidateSuffixIdx > 0 &&
         (!oldStmts[candidateSuffixIdx - 1]->endsWithSemicolon ||
          !oldStmts[candidateSuffixIdx - 1]->cleanBoundary)) {
    ++candidateSuffixIdx;
  }

  while (candidateSuffixIdx <= oldStmts.size()) {
    const std::size_t newReparseEnd =
        candidateSuffixIdx < oldStmts.size()
            ? static_cast<std::size_t>(
                  static_cast<std::ptrdiff_t>(oldStmtBegin[candidateSuffixIdx]) + delta)
            : text_.size();

    if (newReparseEnd > text_.size() || newReparseEnd < reparseStart) {
      candidateSuffixIdx = oldStmts.size();
      continue;
    }

    const std::string_view midSlice(text_.data() + reparseStart, newReparseEnd - reparseStart);
    SliceParseOutput mid = parseSlice(
        dialect_, midSlice, options_, cache_.get(), preferMainParserEvents_);

    const bool atFullEof = (candidateSuffixIdx == oldStmts.size());
    const bool cleanSuffixSplice =
        !atFullEof && mid.lexClean && !mid.statements.empty() &&
        mid.statements.back()->endsWithSemicolon && mid.statements.back()->cleanBoundary &&
        mid.eofToken && mid.eofToken->widthBytes() == 0 && mid.unattributedDiagnostics.empty();

    if (atFullEof || cleanSuffixSplice) {
      std::vector<std::shared_ptr<const GreenNode>> finalStmts;
      const std::size_t suffixCount = atFullEof ? 0 : (oldStmts.size() - candidateSuffixIdx);
      finalStmts.reserve(prefixCount + mid.statements.size() + suffixCount);

      for (std::size_t i = 0; i < prefixCount; ++i) finalStmts.push_back(oldStmts[i]);
      for (auto &s : mid.statements) finalStmts.push_back(std::move(s));
      for (std::size_t i = candidateSuffixIdx; i < oldStmts.size(); ++i)
        finalStmts.push_back(oldStmts[i]);

      std::shared_ptr<const GreenToken> finalEof = atFullEof ? std::move(mid.eofToken) : oldEof;
      std::vector<Diagnostic> tailDiags =
          atFullEof ? std::move(mid.unattributedDiagnostics)
                    : (green_ ? green_->diagnostics : std::vector<Diagnostic>{});

      green_ = assembleScriptRoot(std::move(finalStmts), std::move(finalEof),
                                  std::move(tailDiags), diagnostics_);
      stats_ = {
          prefixCount + mid.statements.size() + suffixCount,
          prefixCount + suffixCount,
          mid.statements.size()};
      return stats_;
    }

    ++candidateSuffixIdx;
  }

  // Defensive fallback (unreachable because atFullEof always accepts).
  reset(text_);
  return stats_;
}

} // namespace quesail::sql::cst
