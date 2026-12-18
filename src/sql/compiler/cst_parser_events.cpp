#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::NameResolutionContext;
using compiler::TokenKind;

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

struct TokenSpanEntry {
  std::shared_ptr<const GreenToken> token;
  std::size_t textBegin = 0;
  std::size_t textEnd = 0;
};

struct MappedSpan {
  SyntaxKind kind = SyntaxKind::Statement;
  std::size_t loTok = 0;
  std::size_t hiTok = 0;
  std::size_t order = 0;
};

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

std::vector<GreenNode::Child> buildSpanRange(
    const std::vector<TokenSpanEntry> &tokens,
    const std::vector<MappedSpan> &spans,
    std::size_t rangeStartTok,
    std::size_t rangeEndTok,
    std::size_t &spanIdx,
    GreenNodeCache *cache) {
  std::vector<GreenNode::Child> children;
  std::size_t tokPos = rangeStartTok;

  while (tokPos < rangeEndTok) {
    while (spanIdx < spans.size() && spans[spanIdx].loTok < tokPos) {
      ++spanIdx;
    }
    while (spanIdx < spans.size() && spans[spanIdx].loTok == tokPos &&
           spans[spanIdx].hiTok > rangeEndTok) {
      ++spanIdx;
    }
    if (spanIdx < spans.size() && spans[spanIdx].loTok == tokPos &&
        spans[spanIdx].hiTok <= rangeEndTok && spans[spanIdx].loTok < spans[spanIdx].hiTok) {
      const MappedSpan span = spans[spanIdx++];
      auto sub = buildSpanRange(tokens, spans, span.loTok, span.hiTok, spanIdx, cache);
      bool hasErr = false;
      for (std::size_t ti = span.loTok; ti < span.hiTok; ++ti) {
        if (tokens[ti].token->hasError) {
          hasErr = true;
          break;
        }
      }
      const bool endsSemi = span.kind == SyntaxKind::Statement &&
                            tokens[span.hiTok - 1].token->kind == SyntaxKind::Semicolon;
      children.push_back(makeNodeWithCache(cache, span.kind, std::move(sub), {}, hasErr,
                                           endsSemi, true));
      tokPos = span.hiTok;
      continue;
    }
    children.push_back(tokens[tokPos].token);
    ++tokPos;
  }

  return children;
}

} // namespace

std::size_t ParserCstEventRecorder::openSpan(SyntaxKind kind, std::size_t beginByte) {
  const std::size_t handle = spans_.size();
  spans_.push_back({kind, {beginByte, beginByte}, handle, false});
  return handle;
}

void ParserCstEventRecorder::finishSpan(std::size_t handle, std::size_t endByte) {
  if (handle >= spans_.size()) return;
  auto &s = spans_[handle];
  if (s.completed) return;
  if (endByte <= s.range.begin) return;
  s.range.end = endByte;
  s.completed = true;
  ++completedCount_;
}

void ParserCstEventRecorder::abandonSpan(std::size_t handle) {
  if (handle >= spans_.size()) return;
  auto &s = spans_[handle];
  if (s.completed && completedCount_ > 0) --completedCount_;
  s.completed = false;
  s.range.end = s.range.begin;
}

void ParserCstEventRecorder::recordSpan(SyntaxKind kind, compiler::SourceRange range) {
  if (range.end <= range.begin) return;
  const std::size_t handle = spans_.size();
  spans_.push_back({kind, range, handle, true});
  ++completedCount_;
}

CstParseResult buildGreenCstFromParserEvents(Dialect dialect,
                                             std::string_view source,
                                             const ParserCstEventRecorder &recorder,
                                             LanguageOptions options,
                                             GreenNodeCache *cache) {
  Compilation comp(dialect, std::string(source), options, "<cst-events>");
  try {
    lex(comp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &ex) {
    comp.diagnostics.push_back({DiagnosticCode::LexicalError, {0, source.size()}, ex.what()});
  }

  std::size_t cursor = 0;
  std::vector<GreenTrivia> pendingTrivia;
  bool pendingOpaque = false;
  std::vector<TokenSpanEntry> entries;

  auto buildTok = [&](SyntaxKind kind, TokenKind tk, std::string_view text, std::string_view val,
                      std::vector<GreenTrivia> lead, std::vector<GreenTrivia> trail, bool err) {
    if (cache) {
      return cache->internToken(kind, tk, text, val, std::move(lead), std::move(trail), err);
    }
    return GreenToken::make(kind, tk, std::string(text), std::string(val), std::move(lead),
                            std::move(trail), err);
  };

  for (const auto &tok : comp.tokens) {
    if (tok.kind == TokenKind::End) continue;
    const std::size_t tokBegin = std::max(cursor, std::min(tok.range.begin, source.size()));
    const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, source.size()));
    if (tokBegin > cursor) {
      appendGapTrivia(source.substr(cursor, tokBegin - cursor), pendingTrivia, pendingOpaque);
    }
    if (tok.kind == TokenKind::Comment) {
      const std::string_view raw = source.substr(tokBegin, tokEnd - tokBegin);
      pendingTrivia.push_back({classifyComment(raw), std::string(raw)});
      cursor = tokEnd;
      continue;
    }
    const std::string_view raw = source.substr(tokBegin, tokEnd - tokBegin);
    const SyntaxKind leafKind =
        (tok.kind == TokenKind::Symbol && raw == ";") ? SyntaxKind::Semicolon : SyntaxKind::Token;
    auto gt = buildTok(leafKind, tok.kind, raw, tok.value, std::move(pendingTrivia), {},
                       pendingOpaque);
    pendingTrivia.clear();
    pendingOpaque = false;
    entries.push_back({std::move(gt), tokBegin, tokEnd});
    cursor = tokEnd;
  }

  if (cursor < source.size()) {
    appendGapTrivia(source.substr(cursor, source.size() - cursor), pendingTrivia, pendingOpaque);
  }
  auto eofTok = buildTok(SyntaxKind::EndOfFile, TokenKind::End, "", "", {},
                         std::move(pendingTrivia), pendingOpaque);

  std::vector<MappedSpan> mapped;
  mapped.reserve(recorder.spans().size());
  if (!entries.empty()) {
    for (const auto &sp : recorder.spans()) {
      if (!sp.completed || sp.range.end <= sp.range.begin || sp.range.end > source.size()) {
        continue;
      }
      auto itLo = std::lower_bound(entries.begin(), entries.end(), sp.range.begin,
                                   [](const TokenSpanEntry &e, std::size_t pos) {
                                     return e.textEnd <= pos;
                                   });
      if (itLo == entries.end()) continue;
      auto itHi = std::lower_bound(itLo, entries.end(), sp.range.end,
                                   [](const TokenSpanEntry &e, std::size_t pos) {
                                     return e.textBegin < pos;
                                   });
      const std::size_t loIdx = static_cast<std::size_t>(itLo - entries.begin());
      const std::size_t hiIdx = static_cast<std::size_t>(itHi - entries.begin());
      if (loIdx < hiIdx) {
        mapped.push_back({sp.kind, loIdx, hiIdx, sp.order});
      }
    }
  }

  std::sort(mapped.begin(), mapped.end(), [](const MappedSpan &a, const MappedSpan &b) {
    if (a.loTok != b.loTok) return a.loTok < b.loTok;
    if (a.hiTok != b.hiTok) return a.hiTok > b.hiTok;
    return a.order < b.order;
  });
  mapped.erase(std::unique(mapped.begin(), mapped.end(),
                           [](const MappedSpan &a, const MappedSpan &b) {
                             return a.loTok == b.loTok && a.hiTok == b.hiTok && a.kind == b.kind;
                           }),
               mapped.end());

  std::size_t spanIdx = 0;
  auto rootChildren =
      buildSpanRange(entries, mapped, 0, entries.size(), spanIdx, cache);
  bool anyErr = !comp.diagnostics.empty() || eofTok->hasError;
  for (const auto &e : entries) {
    if (e.token->hasError) {
      anyErr = true;
      break;
    }
  }
  rootChildren.push_back(std::move(eofTok));

  CstParseResult out;
  out.diagnostics = std::move(comp.diagnostics);
  out.green = GreenNode::make(SyntaxKind::Script, std::move(rootChildren), out.diagnostics, anyErr,
                              false, true);
  return out;
}

MainParserCstOutput parseSqlCstWithMainParser(Dialect dialect,
                                              std::string_view source,
                                              LanguageOptions options,
                                              const compiler::CatalogSnapshot *catalog,
                                              NameResolutionContext names,
                                              GreenNodeCache *cache) {
  ParserCstEventRecorder recorder;
  MainParserCstOutput out;
  out.compilation = compiler::compileWithCstEvents(
      dialect, std::string(source), std::move(options), catalog, std::move(names), &recorder);
  out.parserEventCount = recorder.recordedCount();
  out.cst = buildGreenCstFromParserEvents(dialect, source, recorder, options, cache);
  return out;
}

} // namespace quesail::sql::cst
