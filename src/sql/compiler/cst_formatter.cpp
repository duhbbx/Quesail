#include "quesail/sql/cst/formatter.hpp"
#include "cst_formatter_doc.hpp"
#include "cst_formatter_tree.hpp"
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

std::string_view resolveEol(std::string_view text, const FormatStyle &style) {
  if (style.lineEnding == LineEnding::CRLF ||
      (style.lineEnding == LineEnding::Preserve &&
       text.find("\r\n") != std::string_view::npos)) {
    return "\r\n";
  }
  return "\n";
}


bool containsRoutineBodyNode(const GreenNode &node) {
  if (node.kind == SyntaxKind::RoutineHeader ||
      node.kind == SyntaxKind::BeginEndBlock ||
      node.kind == SyntaxKind::DeclareSection ||
      isDialectStatementKind(node.kind)) {
    return true;
  }
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (containsRoutineBodyNode(*sub)) return true;
      }
    }
  }
  return false;
}

CstFormatResult formatSqlCstPreservingTriviaImpl(Dialect dialect,
                                                 std::string_view source,
                                                 const FormatStyle &style,
                                                 const FormatOptions &options,
                                                 GreenNodeCache *cache,
                                                 unsigned depth,
                                                 bool *sawRoutineOut = nullptr);

int formatHealthyStatement(Dialect dialect,
                           const GreenNode &stmtNode,
                           const FormatStyle &style,
                           const FormatOptions &options,
                           unsigned depth,
                           DocArena &arena,
                           std::vector<int> &leadingFileParts,
                           bool *isRoutineOut = nullptr) {
  fmt_tree::TreeFormatCallbacks callbacks;
  callbacks.formatEmbeddedSql = [&](std::string_view body, unsigned nextDepth) -> std::string {
    FormatStyle innerStyle = style;
    innerStyle.finalNewline = false;
    innerStyle.blankLinesBetweenStatements = style.routineMaxEmptyLines;
    innerStyle.maxEmptyLines = style.routineMaxEmptyLines;
    const auto innerFmt = formatSqlCstPreservingTriviaImpl(
        dialect, body, innerStyle, options, nullptr, nextDepth);
    if (innerFmt.ok && !innerFmt.sql.empty() && innerFmt.verbatimErrorStatements == 0) {
      return innerFmt.sql;
    }
    return {};
  };
  return fmt_tree::formatStatementTree(
      stmtNode, style, depth, arena, leadingFileParts, callbacks, isRoutineOut);
}

CstFormatResult formatSqlCstPreservingTriviaImpl(Dialect dialect,
                                                 std::string_view source,
                                                 const FormatStyle &style,
                                                 const FormatOptions &options,
                                                 GreenNodeCache *cache,
                                                 unsigned depth,
                                                 bool *sawRoutineOut) {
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

  const std::string_view eol = resolveEol(source, style);

  if (options.bestEffortOnSyntaxError && depth == 0) {
    const auto segments = cst_recovery::splitAroundMalformedLexLines(source);
    if (segments.size() > 1) {
      const unsigned blankBetween = std::min<unsigned>(style.blankLinesBetweenStatements, 3);
      FormatStyle segStyle = style;
      segStyle.finalNewline = false;
      std::vector<std::string> segChunks;
      segChunks.reserve(segments.size());
      for (const auto &seg : segments) {
        if (options.shouldStop && options.shouldStop()) {
          res.error = "Formatting cancelled or timed out";
          return res;
        }
        if (seg.hasMalformedLex) {
          std::string verbatim = trimOuterWhitespacePreservingComments(seg.text);
          if (!verbatim.empty()) {
            segChunks.push_back(std::move(verbatim));
            ++res.verbatimErrorStatements;
          }
          continue;
        }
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
      parseSqlCst(dialect, source, options.language, useCache);
  if (!parsed.green || parsed.green->kind != SyntaxKind::Script) {
    res.error = "Failed to build SQL CST";
    return res;
  }
  const bool hasLexError = std::any_of(
      parsed.diagnostics.begin(), parsed.diagnostics.end(),
      [](const compiler::Diagnostic &d) { return d.code == compiler::DiagnosticCode::LexicalError; });
  if (hasLexError && !options.bestEffortOnSyntaxError) {
    res.error = "Lexical error in SQL";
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

  if (hasLexError) {
    const bool hasErrorStmt = std::any_of(statements.begin(), statements.end(),
        [](const GreenNode *s) { return containsErrorNodeOrFlag(*s); });
    if (!hasErrorStmt || parsed.green->toText() != source) {
      if (const auto rec = cst_recovery::formatBestEffortResilient(
              dialect, source, style, options, eol);
          rec.ok && !rec.sql.empty()) {
        res.ok = true;
        res.sql = rec.sql;
        res.bestEffortFormattedStatements = 1;
        res.formattedStatements = 1;
        return res;
      }
      res.error = "Lexical error in SQL";
      return res;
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
    if (sawRoutineOut && isRoutineChunk &&
        (options.language.extension == compiler::SqlExtension::Dameng ||
         containsRoutineBodyNode(*stmt))) {
      *sawRoutineOut = true;
    }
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
  const unsigned blankBetween = std::min<unsigned>(style.blankLinesBetweenStatements, 3);
  for (std::size_t i = 0; i < renderedChunks.size(); ++i) {
    if (i > 0) {
      assembled += eol;
      // Avoid inserting extra blank lines if previous chunk already ended inside a line comment
      const bool isTrailingCommentBlock =
          (!trailingComments.empty() && i + 1 == renderedChunks.size());
      const unsigned blanks =
          (isTrailingCommentBlock || renderedChunks[i] == "/") ? 0 : blankBetween;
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

namespace {

bool isFmtDirective(std::string_view line, std::string_view targetWord) {
  std::size_t i = 0;
  while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
  std::string_view body;
  if (i + 2 <= line.size() && line[i] == '-' && line[i + 1] == '-') {
    body = line.substr(i + 2);
  } else if (i + 2 <= line.size() && line[i] == '/' && line[i + 1] == '*') {
    const auto close = line.find("*/", i + 2);
    if (close == std::string_view::npos) return false;
    body = line.substr(i + 2, close - (i + 2));
  } else {
    return false;
  }
  std::size_t b = 0;
  while (b < body.size() && (body[b] == ' ' || body[b] == '\t')) ++b;
  std::string low;
  for (std::size_t k = b; k < body.size(); ++k) {
    low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(body[k]))));
  }
  while (!low.empty() && (low.back() == ' ' || low.back() == '\t' || low.back() == '\r'))
    low.pop_back();
  if (low.rfind("fmt:", 0) != 0) return false;
  std::size_t p = 4;
  while (p < low.size() && (low[p] == ' ' || low[p] == '\t')) ++p;
  return std::string_view(low).substr(p) == targetWord;
}

struct FmtRegion {
  std::string_view text;
  bool disabled = false;
};

std::optional<std::vector<FmtRegion>> splitFmtOffOnRegions(std::string_view source) {
  std::vector<FmtRegion> regions;
  bool hasDirective = false;
  bool disabled = false;
  std::size_t segStart = 0;
  std::size_t pos = 0;
  while (pos <= source.size()) {
    const std::size_t nl = source.find('\n', pos);
    const std::size_t lineEnd = (nl == std::string_view::npos) ? source.size() : (nl + 1);
    const std::string_view line = source.substr(pos, (nl == std::string_view::npos ? source.size() : nl) - pos);
    if (!disabled && isFmtDirective(line, "off")) {
      hasDirective = true;
      if (pos > segStart) regions.push_back({source.substr(segStart, pos - segStart), false});
      segStart = pos;
      disabled = true;
    } else if (disabled && isFmtDirective(line, "on")) {
      hasDirective = true;
      regions.push_back({source.substr(segStart, lineEnd - segStart), true});
      segStart = lineEnd;
      disabled = false;
    }
    if (nl == std::string_view::npos) break;
    pos = lineEnd;
  }
  if (!hasDirective) return std::nullopt;
  if (segStart < source.size()) regions.push_back({source.substr(segStart), disabled});
  return regions;
}

} // namespace

CstFormatResult formatSqlCstPreservingTrivia(Dialect dialect,
                                             std::string_view source,
                                             const FormatStyle &style,
                                             const FormatOptions &options,
                                             GreenNodeCache *cache) {
  if (const auto regions = splitFmtOffOnRegions(source)) {
    CstFormatResult out;
    out.ok = true;
    FormatStyle segStyle = style;
    segStyle.finalNewline = false;
    for (const auto &reg : *regions) {
      if (reg.disabled || reg.text.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        out.sql.append(reg.text);
        continue;
      }
      const auto sub = formatSqlCstPreservingTriviaImpl(dialect, reg.text, segStyle, options, cache, 0);
      if (!sub.ok) return sub;
      out.sql.append(sub.sql);
      if (!reg.text.empty() && reg.text.back() == '\n' &&
          (out.sql.empty() || out.sql.back() != '\n')) {
        out.sql.push_back('\n');
      }
      out.formattedStatements += sub.formattedStatements;
      out.bestEffortFormattedStatements += sub.bestEffortFormattedStatements;
      out.verbatimErrorStatements += sub.verbatimErrorStatements;
      out.preservedComments += sub.preservedComments;
    }
    return out;
  }
  return formatSqlCstPreservingTriviaImpl(dialect, source, style, options, cache, 0);
}

compiler::FormatResult formatSqlPreferred(Dialect dialect,
                                          std::string source,
                                          const FormatStyle &style,
                                          FormatOptions options,
                                          GreenNodeCache *cache) {
  if (const auto regions = splitFmtOffOnRegions(source)) {
    compiler::FormatResult out;
    out.syntaxSupported = true;
    FormatStyle segStyle = style;
    segStyle.finalNewline = false;
    for (const auto &reg : *regions) {
      if (reg.disabled || reg.text.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        out.sql.append(reg.text);
        continue;
      }
      auto sub = formatSqlPreferred(dialect, std::string(reg.text), segStyle, options, cache);
      if (!sub.ok()) return sub;
      out.sql.append(sub.sql);
      if (!reg.text.empty() && reg.text.back() == '\n' &&
          (out.sql.empty() || out.sql.back() != '\n')) {
        out.sql.push_back('\n');
      }
    }
    return out;
  }
  // Tier 1: strict healthy CST formatting (no syntax errors).
  FormatOptions strictOpts = options;
  strictOpts.bestEffortOnSyntaxError = false;
  bool sawRoutine = false;
  const auto cstFmt =
      formatSqlCstPreservingTriviaImpl(dialect, source, style, strictOpts, cache, 0, &sawRoutine);
  if (!sawRoutine && cstFmt.ok && cstFmt.verbatimErrorStatements == 0) {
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
      const std::string_view eol = resolveEol(fallback.sql, style);
      FormatStyle postStyle = style;
      postStyle.maxEmptyLines = std::max(style.maxEmptyLines, style.blankLinesBetweenStatements);
      std::string transformed = fmt_post::applyPostLayoutTransforms(fallback.sql, postStyle, eol);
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
          sawRoutine ? CstFormatResult{}
                     : formatSqlCstPreservingTrivia(dialect, source, style, options, cache);
      if (recCst.ok && recCst.formattedStatements > 0) {
        compiler::FormatResult out;
        if (recCst.bestEffortFormattedStatements == 0)
          out.mapping = fmt_post::buildCstTokenMapping(dialect, source, recCst.sql, options);
        out.sql = recCst.sql;
        out.syntaxSupported = false;
        return out;
      }
      const std::string_view eol = resolveEol(source, style);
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
