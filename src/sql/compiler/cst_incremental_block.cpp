#include "cst_incremental_clause.hpp"
#include "cst_incremental_subtree.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_map>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::TokenKind;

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

bool isWordEntry(const std::shared_ptr<const GreenToken> &tok, const char *upperWord) {
  if (!tok || tok->tokenKind != TokenKind::Word) return false;
  const std::string_view cand =
      tok->value.empty() ? std::string_view(tok->text) : std::string_view(tok->value);
  return asciiEqUpper(cand, upperWord);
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

std::shared_ptr<const GreenNode> makeNodeWithCache(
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

std::uint64_t hashU64Mix(std::uint64_t seed, std::uint64_t value) noexcept {
  for (int i = 0; i < 8; ++i) {
    seed ^= static_cast<unsigned char>((value >> (i * 8)) & 0xffU);
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::size_t childWidthBytesLocal(const GreenNode::Child &c) {
  return std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
}

bool isIdentByte(unsigned char ch) noexcept {
  return std::isalnum(ch) != 0 || ch == '_';
}

bool isStructuralKeyword(std::string_view word) {
  static constexpr const char *kKeywords[] = {
      "BEGIN",       "END",       "AS",       "IS",      "WITH",      "CASE",
      "PACKAGE",     "BODY",      "PROCEDURE","FUNCTION","DECLARE",   "DELIMITER",
      "CREATE",      "REPLACE",   "IF",       "LOOP",    "WHILE",     "REPEAT",
      "FOR",         "TRANSACTION","WORK",    "DEFERRED","IMMEDIATE", "EXCLUSIVE",
      "TRY",         "CATCH"};
  for (const char *kw : kKeywords) {
    if (asciiEqUpper(word, kw)) return true;
  }
  return false;
}

bool containsWordCaseInsensitive(std::string_view text, const char *upperWord) {
  const std::size_t wLen = std::strlen(upperWord);
  if (wLen == 0 || text.size() < wLen) return false;
  for (std::size_t i = 0; i < text.size();) {
    if (!isIdentByte(static_cast<unsigned char>(text[i]))) {
      ++i;
      continue;
    }
    const std::size_t start = i;
    while (i < text.size() && isIdentByte(static_cast<unsigned char>(text[i]))) ++i;
    if (i - start == wLen && asciiEqUpper(text.substr(start, i - start), upperWord)) {
      return true;
    }
  }
  return false;
}

bool hasOverlappingStructuralKeyword(std::string_view text,
                                     std::size_t editBegin,
                                     std::size_t editEnd,
                                     std::string *foundWord) {
  if (text.empty()) return false;
  std::size_t lo = std::min(editBegin, text.size());
  std::size_t hi = std::min(editEnd, text.size());
  while (lo > 0 && isIdentByte(static_cast<unsigned char>(text[lo - 1]))) --lo;
  while (hi < text.size() && isIdentByte(static_cast<unsigned char>(text[hi]))) ++hi;
  const std::string_view expanded = text.substr(lo, hi - lo);
  for (std::size_t i = 0; i < expanded.size();) {
    if (!isIdentByte(static_cast<unsigned char>(expanded[i]))) {
      ++i;
      continue;
    }
    const std::size_t start = i;
    while (i < expanded.size() && isIdentByte(static_cast<unsigned char>(expanded[i]))) ++i;
    const std::string_view word = expanded.substr(start, i - start);
    if (isStructuralKeyword(word)) {
      if (foundWord) *foundWord = std::string(word);
      return true;
    }
  }
  return false;
}

bool containsTwoCharCommentMarker(std::string_view s) {
  return s.find("--") != std::string_view::npos ||
         s.find("/*") != std::string_view::npos ||
         s.find("*/") != std::string_view::npos ||
         s.find("//") != std::string_view::npos;
}

bool touchesOracleAltQuote(std::string_view text, std::size_t begin, std::size_t end) {
  const std::size_t lo = begin > 4 ? begin - 4 : 0;
  const std::size_t hi = std::min(text.size(), end + 4);
  for (std::size_t i = lo; i + 2 < hi; ++i) {
    if ((text[i] == 'q' || text[i] == 'Q') && text[i + 1] == '\'') {
      if (i + 3 >= begin && i <= end) return true;
    }
  }
  for (std::size_t i = lo; i + 1 < hi; ++i) {
    if (text[i + 1] == '\'' && !isIdentByte(static_cast<unsigned char>(text[i])) &&
        !std::isspace(static_cast<unsigned char>(text[i]))) {
      if (i + 2 >= begin && i <= end) return true;
    }
  }
  return false;
}

bool containsStandaloneSlashLine(std::string_view text, std::size_t begin, std::size_t end) {
  const std::size_t spanLo = std::min(begin, text.size());
  const std::size_t spanHi = std::min(end, text.size());
  if (text.substr(spanLo, spanHi - spanLo).find('/') == std::string_view::npos) return false;
  std::size_t lineStart = spanLo;
  while (lineStart > 0 && text[lineStart - 1] != '\n' && text[lineStart - 1] != '\r') --lineStart;
  std::size_t lineEnd = spanHi;
  while (lineEnd < text.size() && text[lineEnd] != '\n' && text[lineEnd] != '\r') ++lineEnd;
  std::size_t pos = lineStart;
  while (pos < lineEnd) {
    std::size_t nl = text.find_first_of("\r\n", pos);
    if (nl == std::string_view::npos || nl > lineEnd) nl = lineEnd;
    std::string_view line = text.substr(pos, nl - pos);
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
    if (line == "/") return true;
    pos = nl + 1;
  }
  return false;
}

bool beginsTransactionOnlyRaw(const std::vector<compiler::Token> &tokens, std::size_t idx) {
  for (std::size_t j = idx + 1; j < tokens.size(); ++j) {
    const auto &t = tokens[j];
    if (t.kind == TokenKind::Comment) continue;
    if (t.kind == TokenKind::End) return true;
    if (t.kind == TokenKind::Symbol && t.value == ";") return true;
    if (t.kind != TokenKind::Word) return false;
    return asciiEqUpper(t.value, "TRANSACTION") ||
           asciiEqUpper(t.value, "WORK") ||
           asciiEqUpper(t.value, "DEFERRED") ||
           asciiEqUpper(t.value, "IMMEDIATE") ||
           asciiEqUpper(t.value, "EXCLUSIVE") ||
           asciiEqUpper(t.value, "TRY") ||
           asciiEqUpper(t.value, "CATCH");
  }
  return true;
}

bool isEndSubBlockKeywordRaw(const std::vector<compiler::Token> &tokens, std::size_t idx) {
  for (std::size_t j = idx + 1; j < tokens.size(); ++j) {
    const auto &t = tokens[j];
    if (t.kind == TokenKind::Comment) continue;
    if (t.kind != TokenKind::Word) return false;
    return asciiEqUpper(t.value, "IF") ||
           asciiEqUpper(t.value, "LOOP") ||
           asciiEqUpper(t.value, "WHILE") ||
           asciiEqUpper(t.value, "REPEAT") ||
           asciiEqUpper(t.value, "FOR");
  }
  return false;
}

bool containsPackageBodyHeader(const GreenNode &node) {
  std::vector<const GreenToken *> tokens;
  auto collect = [&](auto &&self, const GreenNode &n) -> void {
    for (const auto &c : n.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
        const auto &t = std::get<std::shared_ptr<const GreenToken>>(c);
        if (t && t->kind != SyntaxKind::EndOfFile) tokens.push_back(t.get());
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
        self(self, *sub);
      }
    }
  };
  collect(collect, node);
  for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
    if (tokens[i]->tokenKind == TokenKind::Word &&
        tokens[i + 1]->tokenKind == TokenKind::Word) {
      const std::string_view a =
          tokens[i]->value.empty() ? std::string_view(tokens[i]->text)
                                   : std::string_view(tokens[i]->value);
      const std::string_view b =
          tokens[i + 1]->value.empty() ? std::string_view(tokens[i + 1]->text)
                                       : std::string_view(tokens[i + 1]->value);
      if (asciiEqUpper(a, "PACKAGE") && asciiEqUpper(b, "BODY")) return true;
    }
  }
  return false;
}

bool statementStartsRoutineMember(const GreenNode &node) {
  std::shared_ptr<const GreenToken> firstTok;
  auto findFirst = [&](auto &&self, const GreenNode &n) -> void {
    if (firstTok) return;
    for (const auto &c : n.children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
        const auto &t = std::get<std::shared_ptr<const GreenToken>>(c);
        if (t && t->kind != SyntaxKind::EndOfFile && !t->text.empty()) {
          firstTok = t;
          return;
        }
      } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
        self(self, *sub);
        if (firstTok) return;
      }
    }
  };
  findFirst(findFirst, node);
  return firstTok && (isWordEntry(firstTok, "PROCEDURE") || isWordEntry(firstTok, "FUNCTION"));
}

bool blockErrorShapeMatches(const GreenNode &orig, const GreenNode &reparsed) {
  if (orig.hasErrors != reparsed.hasErrors) return false;
  if (!orig.hasErrors) return true;
  auto isSingleInteriorError = [](const GreenNode &n) {
    if (n.children.size() != 3) return false;
    if (!std::holds_alternative<std::shared_ptr<const GreenNode>>(n.children[1])) return false;
    const auto &mid = std::get<std::shared_ptr<const GreenNode>>(n.children[1]);
    return mid && mid->kind == SyntaxKind::ErrorNode;
  };
  return isSingleInteriorError(orig) == isSingleInteriorError(reparsed);
}

} // namespace

detail::SubBlockSpliceResult detail::trySpliceSubBlock(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    bool insidePackageBody,
    Dialect dialect,
    std::string_view newText,
    const LanguageOptions &options,
    std::uint64_t contextDigest,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache) {
  if (!node) return {};
  // Never drop or mutate diagnostics that overlap the edited range.
  for (const auto &d : node->diagnostics) {
    const std::size_t dBegin = nodeAbsBegin + d.range.begin;
    const std::size_t dEnd = nodeAbsBegin + d.range.end;
    if (!(dEnd <= editBegin || dBegin >= editEnd)) return {};
  }

  auto makeRebuilt = [&](const GreenNode &orig, std::vector<GreenNode::Child> children) {
    std::vector<compiler::Diagnostic> rebuiltDiags = orig.diagnostics;
    for (auto &d : rebuiltDiags) {
      if (nodeAbsBegin + d.range.begin >= editEnd) {
        d.range.begin = static_cast<std::size_t>(
            static_cast<std::ptrdiff_t>(d.range.begin) + delta);
        d.range.end = static_cast<std::size_t>(
            static_cast<std::ptrdiff_t>(d.range.end) + delta);
      }
    }
    bool childErr = !rebuiltDiags.empty();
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
    return makeNodeWithCache(nodeCache, orig.kind, std::move(children), std::move(rebuiltDiags),
                             childErr, orig.endsWithSemicolon, orig.cleanBoundary);
  };

  std::size_t off = nodeAbsBegin;
  std::size_t enclosingIdx = std::size_t(-1);
  std::size_t enclosingBegin = 0;
  std::size_t enclosingEnd = 0;
  for (std::size_t i = 0; i < node->children.size(); ++i) {
    const std::size_t w = childWidthBytesLocal(node->children[i]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(node->children[i]) &&
        off <= editBegin && editEnd <= off + w) {
      enclosingIdx = i;
      enclosingBegin = off;
      enclosingEnd = off + w;
      break;
    }
    off += w;
  }

  if (enclosingIdx == std::size_t(-1)) {
    return detail::trySpliceSubtreeEnhanced(node, nodeAbsBegin, editBegin, editEnd, delta,
                                            insidePackageBody, dialect, newText, options,
                                            contextDigest, nodeCache, blockCache);
  }
  const auto &childNode =
      std::get<std::shared_ptr<const GreenNode>>(node->children[enclosingIdx]);

  auto deeper = trySpliceSubBlock(childNode, enclosingBegin, editBegin, editEnd, delta,
                                  insidePackageBody, dialect, newText, options, contextDigest,
                                  nodeCache, blockCache);
  if (deeper.matched) {
    std::vector<GreenNode::Child> updated = node->children;
    updated[enclosingIdx] = std::move(deeper.newNode);
    deeper.newNode = makeRebuilt(*node, std::move(updated));
    return deeper;
  }

  // Case 1: WithClause holding >= 2 CteDefinitions -> reparse only inner subquery (...) of edited CTE.
  if (node->kind == SyntaxKind::WithClause &&
      childNode->kind == SyntaxKind::CteDefinition &&
      childNode->diagnostics.empty() &&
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
        const std::size_t pw = childWidthBytesLocal(childNode->children[pi]);
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(childNode->children[pi])) {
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
            const std::ptrdiff_t newParenLenS = static_cast<std::ptrdiff_t>(pw) + delta;
            if (innerSafeStart <= editBegin && editEnd <= innerSafeEnd &&
                newParenLenS > 0 &&
                pOff + static_cast<std::size_t>(newParenLenS) <= newText.size()) {
              const std::size_t newParenLen = static_cast<std::size_t>(newParenLenS);
              const std::string_view slice(newText.data() + pOff, newParenLen);
              std::shared_ptr<const GreenNode> newParen;
              if (blockCache) {
                if (!pNode->hasErrors) {
                  blockCache->insert(contextDigest, CstBlockKind::CteDefinition, pNode->toText(),
                                     pNode);
                }
                auto cached =
                    blockCache->lookup(contextDigest, CstBlockKind::CteDefinition, slice);
                if (cached && cached->kind == pNode->kind && cached->widthBytes == newParenLen &&
                    cached->toText() == slice) {
                  newParen = std::move(cached);
                }
              }
              if (!newParen) {
                const std::string wrapped = "WITH _q_ AS" + std::string(slice) + " SELECT 1;";
                auto sub = detail::parseIncrementalSlice(
                    dialect, wrapped, options, nodeCache, nullptr, contextDigest);
                if (sub.lexClean && sub.statements.size() == 1 &&
                    !sub.statements[0]->hasErrors) {
                  std::shared_ptr<const GreenNode> cand;
                  const auto findMatch = [&](auto &&self, const GreenNode &g) -> void {
                    if (cand) return;
                    if (g.kind == pNode->kind && g.widthBytes == newParenLen &&
                        g.toText() == slice) {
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
                      blockCache->insert(contextDigest, CstBlockKind::CteDefinition, slice,
                                         newParen);
                    }
                  }
                }
              }
              if (newParen) {
                std::vector<GreenNode::Child> cteUpdated = childNode->children;
                cteUpdated[pi] = std::move(newParen);
                auto rebuiltCte = makeRebuilt(*childNode, std::move(cteUpdated));
                std::vector<GreenNode::Child> withUpdated = node->children;
                withUpdated[enclosingIdx] = std::move(rebuiltCte);
                return detail::SubBlockSpliceResult{
                    true, makeRebuilt(*node, std::move(withUpdated)), cteCount - 1, 1};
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
      std::holds_alternative<std::shared_ptr<const GreenToken>>(childNode->children.front()) &&
      std::holds_alternative<std::shared_ptr<const GreenToken>>(childNode->children.back())) {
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
        const CstBlockKind blkKind =
            insidePackageBody ? CstBlockKind::PackageMember : CstBlockKind::CompoundBeginEnd;
        std::shared_ptr<const GreenNode> newBlk;
        if (blockCache) {
          if (!childNode->hasErrors) {
            blockCache->insert(contextDigest, blkKind, childNode->toText(), childNode);
          }
          auto cached = blockCache->lookup(contextDigest, blkKind, slice);
          if (cached && cached->kind == SyntaxKind::BeginEndBlock &&
              cached->widthBytes == newBlkLen &&
              blockErrorShapeMatches(*childNode, *cached) &&
              cached->toText() == slice) {
            newBlk = std::move(cached);
          }
        }
        if (!newBlk) {
          std::string wrapped(slice);
          wrapped.push_back(';');
          ParserCstEventRecorder blkRecorder;
          auto isPureBeginEndTree = [](auto &&self, const GreenNode &g) -> bool {
            if (g.kind != SyntaxKind::BeginEndBlock || g.hasErrors) return false;
            for (const auto &ch : g.children) {
              if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
                const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
                if (!sub || !self(self, *sub)) return false;
              }
            }
            return true;
          };
          std::shared_ptr<compiler::Compilation> blkComp;
          if (!isPureBeginEndTree(isPureBeginEndTree, *childNode)) {
            blkComp =
                compiler::parseSyntaxWithCstEvents(dialect, wrapped, options, &blkRecorder);
          }
          CstParseResult blkCst = blkComp
              ? buildGreenCstFromParserEvents(dialect, wrapped, *blkComp, blkRecorder, nodeCache)
              : buildGreenCstFromParserEvents(dialect, wrapped, blkRecorder, options, nodeCache);
          if (blkCst.green) {
            const auto findMatchingBlk = [&](auto &&self, const GreenNode &g) -> void {
              if (newBlk) return;
              if (g.kind == SyntaxKind::BeginEndBlock && g.widthBytes == newBlkLen) {
                newBlk = g.shared_from_this();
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
            findMatchingBlk(findMatchingBlk, *blkCst.green);
            if (newBlk && (!blockErrorShapeMatches(*childNode, *newBlk) ||
                           newBlk->toText() != slice)) {
              newBlk.reset();
            }
            if (newBlk && blockCache && !newBlk->hasErrors) {
              blockCache->insert(contextDigest, blkKind, slice, newBlk);
            }
          }
        }
        if (newBlk) {
          std::vector<GreenNode::Child> updated = node->children;
          updated[enclosingIdx] = std::move(newBlk);
          return detail::SubBlockSpliceResult{
              true, makeRebuilt(*node, std::move(updated)), blockCount - 1, 1};
        }
      }
    }
  }

  return detail::trySpliceSubtreeEnhanced(node, nodeAbsBegin, editBegin, editEnd, delta,
                                          insidePackageBody, dialect, newText, options,
                                          contextDigest, nodeCache, blockCache);
}

bool detail::isValidUtf8Strict(std::string_view input) {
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
    if ((len == 2 && cp < 0x80u) ||
        (len == 3 && (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu))) ||
        (len == 4 && (cp < 0x10000u || cp > 0x10ffffu))) {
      return false;
    }
    i += len;
  }
  return true;
}

bool detectBlockEditHazard(std::string_view oldText,
                           std::string_view newText,
                           const CstEditRange &edit,
                           std::string *reasonOut) {
  auto fail = [&](const char *reason) {
    if (reasonOut) *reasonOut = reason;
    return true;
  };

  if (!detail::isValidUtf8Strict(oldText) || !detail::isValidUtf8Strict(newText)) {
    return fail("invalid UTF-8 buffer");
  }
  if (containsWordCaseInsensitive(oldText, "DELIMITER") ||
      containsWordCaseInsensitive(newText, "DELIMITER")) {
    return fail("DELIMITER directive present");
  }

  const std::size_t oldBegin = std::min(edit.oldBegin, oldText.size());
  const std::size_t oldEnd = std::max(oldBegin, std::min(edit.oldEnd, oldText.size()));
  const std::size_t newEnd = std::min(oldBegin + edit.replacement.size(), newText.size());

  const std::string_view removed = oldText.substr(oldBegin, oldEnd - oldBegin);
  const std::string_view inserted = edit.replacement;

  auto hasUnsafeChar = [](std::string_view s, const char *&why) {
    for (char ch : s) {
      if (ch == '\'' || ch == '"' || ch == '`') {
        why = "quote boundary modified";
        return true;
      }
      if (ch == ';') {
        why = "semicolon delimiter modified";
        return true;
      }
      if (ch == '$') {
        why = "dollar-quote delimiter modified";
        return true;
      }
      if (ch == '#') {
        why = "hash comment marker modified";
        return true;
      }
      if (ch == '(' || ch == ')' || ch == '[' || ch == ']') {
        why = "delimiter balance modified";
        return true;
      }
    }
    return false;
  };

  const char *why = nullptr;
  if (hasUnsafeChar(removed, why) || hasUnsafeChar(inserted, why)) {
    return fail(why);
  }

  const std::size_t oldCtxLo = oldBegin > 2 ? oldBegin - 2 : 0;
  const std::size_t oldCtxHi = std::min(oldText.size(), oldEnd + 2);
  const std::size_t newCtxLo = oldBegin > 2 ? oldBegin - 2 : 0;
  const std::size_t newCtxHi = std::min(newText.size(), newEnd + 2);
  const std::string_view oldCtx = oldText.substr(oldCtxLo, oldCtxHi - oldCtxLo);
  const std::string_view newCtx = newText.substr(newCtxLo, newCtxHi - newCtxLo);

  if (containsTwoCharCommentMarker(removed) || containsTwoCharCommentMarker(inserted) ||
      containsTwoCharCommentMarker(oldCtx) || containsTwoCharCommentMarker(newCtx)) {
    return fail("comment boundary modified");
  }
  if (oldCtx.find('$') != std::string_view::npos || newCtx.find('$') != std::string_view::npos) {
    return fail("dollar-quote tag boundary touched");
  }
  if (touchesOracleAltQuote(oldText, oldBegin, oldEnd) ||
      touchesOracleAltQuote(newText, oldBegin, newEnd)) {
    return fail("Oracle alternative quote boundary touched");
  }
  if (containsStandaloneSlashLine(oldText, oldBegin, oldEnd) ||
      containsStandaloneSlashLine(newText, oldBegin, newEnd)) {
    return fail("PL/SQL slash delimiter modified");
  }

  std::string kw;
  if (hasOverlappingStructuralKeyword(oldText, oldBegin, oldEnd, &kw) ||
      hasOverlappingStructuralKeyword(newText, oldBegin, newEnd, &kw)) {
    if (reasonOut) *reasonOut = "structural keyword modified: " + kw;
    return true;
  }

  return false;
}

std::vector<CstBlockSpan> extractReusableCstBlocks(const GreenNode &root,
                                                   std::string_view source) {
  std::vector<CstBlockSpan> blocks;
  const bool scriptHasPackageBody = containsPackageBodyHeader(root);

  auto walk = [&](auto &&self, const GreenNode &node, std::size_t offset, std::size_t depth) -> void {
    const std::size_t endOffset = std::min(offset + node.widthBytes, source.size());
    if (node.kind == SyntaxKind::Statement) {
      const bool isPkgMember = scriptHasPackageBody && statementStartsRoutineMember(node);
      blocks.push_back({
          isPkgMember ? CstBlockKind::PackageMember : CstBlockKind::Statement,
          offset,
          endOffset,
          depth,
          node.contentHash,
          node.cleanBoundary,
          node.shared_from_this()});
    } else if (node.kind == SyntaxKind::BeginEndBlock) {
      blocks.push_back({
          scriptHasPackageBody ? CstBlockKind::PackageMember : CstBlockKind::CompoundBeginEnd,
          offset,
          endOffset,
          depth,
          node.contentHash,
          node.cleanBoundary,
          node.shared_from_this()});
    } else if (node.kind == SyntaxKind::CteDefinition) {
      blocks.push_back({
          CstBlockKind::CteDefinition,
          offset,
          endOffset,
          depth,
          node.contentHash,
          node.cleanBoundary,
          node.shared_from_this()});
    }

    const std::size_t nextDepth =
        (node.kind == SyntaxKind::BeginEndBlock || node.kind == SyntaxKind::CteDefinition)
            ? depth + 1
            : depth;
    std::size_t childOff = offset;
    for (const auto &c : node.children) {
      const std::size_t w = childWidthBytesLocal(c);
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
        if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
          self(self, *sub, childOff, nextDepth);
        }
      }
      childOff += w;
    }
  };

  walk(walk, root, 0, 0);
  return blocks;
}

std::uint64_t detail::computeBlockContextDigest(Dialect dialect,
                                                const LanguageOptions &options) {
  std::uint64_t h = 14695981039346656037ULL;
  h = hashU64Mix(h, static_cast<std::uint64_t>(dialect));
  h = hashU64Mix(h, static_cast<std::uint64_t>(options.extension));
  const std::uint64_t flags =
      (options.mysqlAnsiQuotes ? 1ULL : 0ULL) |
      ((options.mysqlNoBackslashEscapes ? 1ULL : 0ULL) << 1) |
      ((options.mysqlPipesAsConcat ? 1ULL : 0ULL) << 2) |
      ((options.calciteExtensions ? 1ULL : 0ULL) << 3) |
      ((options.describeSelectArity ? 1ULL : 0ULL) << 4) |
      ((options.describeQueryOutput ? 1ULL : 0ULL) << 5) |
      ((options.sqlServerQuotedIdentifier ? 1ULL : 0ULL) << 6) |
      ((options.mysqlIgnoreSpace ? 1ULL : 0ULL) << 7) |
      ((options.postgresPackages ? 1ULL : 0ULL) << 8) |
      ((options.gaussProcedures ? 1ULL : 0ULL) << 9);
  h = hashU64Mix(h, flags);
  if (options.postgresMajor) h = hashU64Mix(h, static_cast<std::uint64_t>(*options.postgresMajor));
  if (options.oracleMajor) h = hashU64Mix(h, static_cast<std::uint64_t>(*options.oracleMajor));
  if (options.sqlServerMajor) h = hashU64Mix(h, static_cast<std::uint64_t>(*options.sqlServerMajor));
  return h;
}

detail::IncrementalSliceResult detail::parseIncrementalSlice(
    Dialect dialect,
    std::string_view slice,
    const LanguageOptions &options,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache,
    std::uint64_t contextDigest) {
  IncrementalSliceResult out;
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
        if (asciiEqUpper(tok.value, "CASE")) {
          ++caseDepth;
        } else if (asciiEqUpper(tok.value, "BEGIN") &&
                   !beginsTransactionOnlyRaw(lexComp.tokens, i)) {
          ++beginEndDepth;
        } else if (asciiEqUpper(tok.value, "END") &&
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
      if (tailOpaque) out.lexClean = false;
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
  for (const auto &stmtSpan : stmtSlices) {
    const std::size_t sBegin = stmtSpan.first;
    const std::size_t sEnd = stmtSpan.second;
    parsedEnd = sEnd;
    const std::string_view stmtSlice = slice.substr(sBegin, sEnd - sBegin);

    if (blockCache) {
      auto cachedStmt = blockCache->lookup(contextDigest, CstBlockKind::Statement, stmtSlice);
      if (cachedStmt && cachedStmt->kind == SyntaxKind::Statement &&
          cachedStmt->widthBytes == stmtSlice.size()) {
        out.statements.push_back(std::move(cachedStmt));
        continue;
      }
    }

    auto [it, inserted] = sliceCache.try_emplace(stmtSlice);
    if (inserted) {
      it->second.comp = compiler::parseSyntaxWithCstEvents(
          dialect, std::string(stmtSlice), options, &it->second.recorder);
    }
    CstParseResult stmtCst = it->second.comp
        ? buildGreenCstFromParserEvents(dialect, stmtSlice, *it->second.comp,
                                        it->second.recorder, nodeCache)
        : buildGreenCstFromParserEvents(dialect, stmtSlice, it->second.recorder, options, nodeCache);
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
      stmtNode = makeNodeWithCache(nodeCache, SyntaxKind::Statement, std::move(children),
                                   stmtCst.diagnostics, anyErr, false, true);
    }
    if (stmtNode) {
      if (blockCache && stmtNode->cleanBoundary && !stmtNode->hasErrors &&
          stmtNode->widthBytes == stmtSlice.size()) {
        blockCache->insert(contextDigest, CstBlockKind::Statement, stmtSlice, stmtNode);
      }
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
      tailTrivia.push_back({classifyComment(slice.substr(tokBegin, tokEnd - tokBegin)),
                            std::string(slice.substr(tokBegin, tokEnd - tokBegin))});
      tailCursor = tokEnd;
    }
  }
  if (tailCursor < slice.size()) {
    appendGapTrivia(slice.substr(tailCursor, slice.size() - tailCursor), tailTrivia, tailOpaque);
  }
  if (tailOpaque) out.lexClean = false;
  out.eofToken = nodeCache
      ? nodeCache->internToken(SyntaxKind::EndOfFile, TokenKind::End, "", "",
                               std::move(tailTrivia), {}, tailOpaque)
      : GreenToken::make(SyntaxKind::EndOfFile, TokenKind::End, "", "",
                         std::move(tailTrivia), {}, tailOpaque);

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

std::shared_ptr<const GreenNode> detail::assembleIncrementalScriptRoot(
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

bool detail::tryBlockLevelIncrementalUpdate(
    Dialect dialect,
    const LanguageOptions &options,
    std::uint64_t contextDigest,
    const std::string &oldText,
    const std::string &newText,
    const CstEditRange &edit,
    const std::shared_ptr<const GreenNode> &oldRoot,
    GreenNodeCache *nodeCache,
    BlockGreenCache *blockCache,
    std::shared_ptr<const GreenNode> &outRoot,
    std::vector<Diagnostic> &outDiagnostics,
    BlockCstReuseStats &outStats) {
  (void)oldText;
  if (!oldRoot) return false;
  const std::ptrdiff_t delta = static_cast<std::ptrdiff_t>(edit.replacement.size()) -
                               static_cast<std::ptrdiff_t>(edit.oldEnd - edit.oldBegin);
  const bool inPkgBody = containsPackageBodyHeader(*oldRoot);

  std::vector<std::shared_ptr<const GreenNode>> oldStmts;
  std::shared_ptr<const GreenToken> oldEof;
  for (const auto &c : oldRoot->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      oldStmts.push_back(std::get<std::shared_ptr<const GreenNode>>(c));
    } else {
      oldEof = std::get<std::shared_ptr<const GreenToken>>(c);
    }
  }
  if (oldStmts.empty()) return false;

  // Path A: Single-statement sub-block splicing (multi-CTE, nested/sequential BEGIN...END).
  if (oldStmts.size() == 1) {
    const std::size_t oldStmtWidth = oldStmts[0]->widthBytes;
    const std::size_t oldEofWidth = oldEof ? oldEof->widthBytes() : 0;
    if (edit.oldEnd <= oldStmtWidth) {
      auto spliced = trySpliceSubBlock(oldStmts[0], 0, edit.oldBegin, edit.oldEnd, delta,
                                       inPkgBody, dialect, newText, options, contextDigest,
                                       nodeCache, blockCache);
      if (!spliced.matched) {
        auto cs = detail::trySpliceQueryClauses(
            oldStmts[0], 0, edit.oldBegin, edit.oldEnd, delta, dialect, newText, options,
            nodeCache);
        if (cs.matched && cs.newNode) {
          spliced = detail::SubBlockSpliceResult{true, std::move(cs.newNode), cs.reusedClauses, cs.reparsedClauses};
        }
      }
      if (spliced.matched && spliced.newNode &&
          spliced.newNode->widthBytes + oldEofWidth == newText.size()) {
        std::vector<Diagnostic> tailDiags = oldRoot->diagnostics;
        outRoot = detail::assembleIncrementalScriptRoot(
            {spliced.newNode}, oldEof, std::move(tailDiags), outDiagnostics);
        outStats = {};
        outStats.totalBlocks = spliced.reusedBlocks + spliced.reparsedBlocks;
        outStats.reusedBlocks = spliced.reusedBlocks;
        outStats.reparsedBlocks = spliced.reparsedBlocks;
        outStats.fellBackToFullReparse = false;
        return true;
      }
    }
    outStats.fallbackReason = "single-statement sub-block splice unavailable";
    return false;
  }

  // Path B: Multi-statement / PACKAGE BODY member-level prefix + suffix + optional inner splice.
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

  std::size_t prefixCount = 0;
  while (prefixCount < oldStmts.size() &&
         oldStmtEnd[prefixCount] <= edit.oldBegin &&
         oldStmts[prefixCount]->endsWithSemicolon &&
         oldStmts[prefixCount]->cleanBoundary) {
    ++prefixCount;
  }
  const std::size_t reparseStart =
      prefixCount < oldStmts.size() ? oldStmtBegin[prefixCount] : oldStmtEnd.back();

  // Fast path: edit strictly inside trailing EOF whitespace/comments.
  if (prefixCount == oldStmts.size() && edit.oldBegin >= oldStmtEnd.back()) {
    auto tail = detail::parseIncrementalSlice(
        dialect, std::string_view(newText).substr(reparseStart), options, nodeCache,
        blockCache, contextDigest);
    std::vector<std::shared_ptr<const GreenNode>> finalStmts = oldStmts;
    const std::size_t reparsedCount = tail.statements.size();
    for (auto &s : tail.statements) finalStmts.push_back(std::move(s));
    outRoot = detail::assembleIncrementalScriptRoot(
        std::move(finalStmts), std::move(tail.eofToken),
        std::move(tail.unattributedDiagnostics), outDiagnostics);
    outStats = {};
    outStats.totalBlocks = oldStmts.size() + reparsedCount;
    outStats.reusedBlocks = oldStmts.size();
    outStats.reparsedBlocks = reparsedCount;
    outStats.fellBackToFullReparse = false;
    return true;
  }

  std::size_t candidateSuffixIdx = prefixCount;
  while (candidateSuffixIdx < oldStmts.size() && oldStmtBegin[candidateSuffixIdx] < edit.oldEnd) {
    ++candidateSuffixIdx;
  }
  while (candidateSuffixIdx < oldStmts.size() && candidateSuffixIdx > 0 &&
         (!oldStmts[candidateSuffixIdx - 1]->endsWithSemicolon ||
          !oldStmts[candidateSuffixIdx - 1]->cleanBoundary)) {
    ++candidateSuffixIdx;
  }

  // Try sub-block splicing inside a single edited Statement before reparsing the whole Statement.
  if (prefixCount + 1 == candidateSuffixIdx && prefixCount < oldStmts.size() &&
      edit.oldBegin >= oldStmtBegin[prefixCount] && edit.oldEnd <= oldStmtEnd[prefixCount]) {
    auto inner = trySpliceSubBlock(
        oldStmts[prefixCount], oldStmtBegin[prefixCount], edit.oldBegin, edit.oldEnd, delta,
        inPkgBody, dialect, newText, options, contextDigest, nodeCache, blockCache);
    const std::ptrdiff_t expectedStmtLen =
        static_cast<std::ptrdiff_t>(oldStmts[prefixCount]->widthBytes) + delta;
    if (inner.matched && inner.newNode && expectedStmtLen > 0 &&
        inner.newNode->widthBytes == static_cast<std::size_t>(expectedStmtLen)) {
      std::vector<std::shared_ptr<const GreenNode>> finalStmts = oldStmts;
      finalStmts[prefixCount] = std::move(inner.newNode);
      std::vector<Diagnostic> tailDiags = oldRoot->diagnostics;
      outRoot = detail::assembleIncrementalScriptRoot(
          std::move(finalStmts), oldEof, std::move(tailDiags), outDiagnostics);
      const std::size_t siblingStmts = oldStmts.size() - 1;
      outStats = {};
      outStats.totalBlocks = siblingStmts + inner.reusedBlocks + inner.reparsedBlocks;
      outStats.reusedBlocks = siblingStmts + inner.reusedBlocks;
      outStats.reparsedBlocks = inner.reparsedBlocks;
      outStats.fellBackToFullReparse = false;
      return true;
    }
  }

  while (candidateSuffixIdx <= oldStmts.size()) {
    const std::size_t newReparseEnd =
        candidateSuffixIdx < oldStmts.size()
            ? static_cast<std::size_t>(
                  static_cast<std::ptrdiff_t>(oldStmtBegin[candidateSuffixIdx]) + delta)
            : newText.size();

    if (newReparseEnd > newText.size() || newReparseEnd < reparseStart) {
      candidateSuffixIdx = oldStmts.size();
      continue;
    }

    const std::string_view midSlice(newText.data() + reparseStart, newReparseEnd - reparseStart);
    auto mid = detail::parseIncrementalSlice(
        dialect, midSlice, options, nodeCache, blockCache, contextDigest);

    const bool atFullEof = (candidateSuffixIdx == oldStmts.size());
    const bool cleanSuffixSplice =
        !atFullEof && mid.lexClean && !mid.statements.empty() &&
        mid.statements.back()->endsWithSemicolon && mid.statements.back()->cleanBoundary &&
        mid.eofToken && mid.eofToken->widthBytes() == 0 && mid.unattributedDiagnostics.empty();

    if (atFullEof || cleanSuffixSplice) {
      const std::size_t suffixCount = atFullEof ? 0 : (oldStmts.size() - candidateSuffixIdx);
      std::vector<std::shared_ptr<const GreenNode>> finalStmts;
      finalStmts.reserve(prefixCount + mid.statements.size() + suffixCount);
      for (std::size_t i = 0; i < prefixCount; ++i) finalStmts.push_back(oldStmts[i]);
      for (auto &s : mid.statements) finalStmts.push_back(std::move(s));
      for (std::size_t i = candidateSuffixIdx; i < oldStmts.size(); ++i) {
        finalStmts.push_back(oldStmts[i]);
      }

      std::shared_ptr<const GreenToken> finalEof = atFullEof ? std::move(mid.eofToken) : oldEof;
      std::vector<Diagnostic> tailDiags =
          atFullEof ? std::move(mid.unattributedDiagnostics) : oldRoot->diagnostics;
      outRoot = detail::assembleIncrementalScriptRoot(
          std::move(finalStmts), std::move(finalEof), std::move(tailDiags), outDiagnostics);
      outStats = {};
      outStats.totalBlocks = prefixCount + mid.statements.size() + suffixCount;
      outStats.reusedBlocks = prefixCount + suffixCount;
      outStats.reparsedBlocks = mid.statements.size();
      outStats.fellBackToFullReparse = false;
      return true;
    }

    ++candidateSuffixIdx;
  }

  outStats.fallbackReason = "no clean statement splice boundary found";
  return false;
}

} // namespace quesail::sql::cst
