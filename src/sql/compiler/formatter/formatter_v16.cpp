// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/simd_structural_index.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

std::string trimAscii(std::string_view s) {
  std::size_t b = 0;
  std::size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) --e;
  return std::string(s.substr(b, e - b));
}

bool rangesIntersect(std::size_t aBegin, std::size_t aEnd, SourceRange r) noexcept {
  if (r.begin == r.end) {
    return r.begin >= aBegin && r.begin <= aEnd;
  }
  return r.begin < aEnd && r.end > aBegin;
}

std::vector<std::size_t> buildLineStarts(std::string_view sql) {
  std::vector<std::size_t> starts;
  starts.push_back(0);
  for (std::size_t i = 0; i < sql.size(); ++i) {
    if (sql[i] == '\n') starts.push_back(i + 1);
  }
  return starts;
}

std::size_t lineOfOffset(const std::vector<std::size_t> &starts, std::size_t off) {
  auto it = std::upper_bound(starts.begin(), starts.end(), off);
  if (it == starts.begin()) return 1;
  return static_cast<std::size_t>(std::distance(starts.begin(), it));
}

bool isAllUpperKeyword(std::string_view s) {
  bool sawAlpha = false;
  for (unsigned char c : s) {
    if (std::isalpha(c) != 0) {
      sawAlpha = true;
      if (std::islower(c) != 0) return false;
    }
  }
  return sawAlpha;
}

bool isAllLowerKeyword(std::string_view s) {
  bool sawAlpha = false;
  for (unsigned char c : s) {
    if (std::isalpha(c) != 0) {
      sawAlpha = true;
      if (std::isupper(c) != 0) return false;
    }
  }
  return sawAlpha;
}

bool isCoreSqlKeyword(std::string_view upperWord) {
  static constexpr std::array<std::string_view, 42> kKeywords{{"ALL","AND","AS","ASC","BY","CASE","CREATE","CROSS","DELETE","DESC","DISTINCT","ELSE","END","FROM","FULL","GROUP","HAVING","IN","INNER","INSERT","INTO","IS","JOIN","LEFT","LIMIT","NOT","NULL","ON","OR","ORDER","OUTER","RIGHT","SELECT","SET","TABLE","THEN","UNION","UPDATE","VALUES","WHEN","WHERE","WITH"}};
  static_assert(quesail::sql::compiler::isSortedWords(kKeywords));
  return quesail::sql::compiler::containsSortedWord(kKeywords, upperWord) > 0;
}

std::string stripTrailingWhitespace(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
    s.pop_back();
  }
  return s;
}

} // namespace

DirtyFormatResult formatDirtyStatementsOnly(
    Dialect dialect,
    std::string_view sql,
    const std::vector<SourceRange> &dirtyRanges,
    const FormatStyle &style,
    const FormatOptions &options) {
  DirtyFormatResult result;
  result.sql = std::string(sql);
  result.ok = true;

  if (sql.empty() || dirtyRanges.empty()) {
    return result;
  }

  const auto spans = simd::splitStatementsFast(sql, dialect);
  if (spans.empty()) {
    return result;
  }

  // Collect replacement slices (non-overlapping in statement order).
  struct Replacement {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string text;
  };
  std::vector<Replacement> replacements;

  for (std::size_t i = 0; i < spans.size(); ++i) {
    const auto &sp = spans[i];
    bool isDirty = false;
    for (const auto &dr : dirtyRanges) {
      if (rangesIntersect(sp.begin, sp.end, dr)) {
        isDirty = true;
        break;
      }
    }
    if (!isDirty) {
      ++result.untouchedStatementCount;
      continue;
    }

    // Preserve exact leading/trailing trivia around statement slice.
    std::size_t coreBegin = sp.begin;
    std::size_t coreEnd = sp.end;
    while (coreBegin < coreEnd && std::isspace(static_cast<unsigned char>(sql[coreBegin])) != 0) {
      ++coreBegin;
    }
    while (coreEnd > coreBegin && std::isspace(static_cast<unsigned char>(sql[coreEnd - 1])) != 0) {
      --coreEnd;
    }
    if (coreBegin >= coreEnd) {
      ++result.untouchedStatementCount;
      continue;
    }

    const std::string_view coreSlice = sql.substr(coreBegin, coreEnd - coreBegin);
    const auto fmt = cst::formatSqlCstPreservingTrivia(dialect, coreSlice, style, options);
    result.dirtyStatementIndices.push_back(i);
    if (fmt.ok && !fmt.sql.empty()) {
      std::string formatted = stripTrailingWhitespace(fmt.sql);
      // Preserve trailing semicolon state of original slice.
      const bool origHasSemi = (coreSlice.back() == ';');
      const bool fmtHasSemi = (!formatted.empty() && formatted.back() == ';');
      if (origHasSemi && !fmtHasSemi) formatted.push_back(';');
      if (!origHasSemi && fmtHasSemi) formatted.pop_back();
      replacements.push_back(Replacement{coreBegin, coreEnd, std::move(formatted)});
      result.preservedComments += fmt.preservedComments;
      ++result.formattedStatementCount;
    } else {
      ++result.untouchedStatementCount;
    }
  }

  // Build output stitching untouched byte spans verbatim.
  if (!replacements.empty()) {
    std::string out;
    out.reserve(sql.size() + 64);
    std::size_t cursor = 0;
    for (const auto &r : replacements) {
      out.append(sql.substr(cursor, r.begin - cursor));
      out.append(r.text);
      cursor = r.end;
    }
    out.append(sql.substr(cursor));
    result.sql = std::move(out);
  }

  return result;
}

CommentAttachmentReport attachCommentsThreeState(DialectProfile profile, std::string_view sql) {
  CommentAttachmentReport report;
  const auto lex = lexer_bridge::lexForClient(sql, profile);
  const auto lineStarts = buildLineStarts(sql);
  const auto &toks = lex.tokens;

  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != lexer_bridge::BridgeTokenKind::Comment) continue;
    AttachedComment ac;
    ac.commentRange = SourceRange{toks[i].begin, toks[i].end};
    ac.text = std::string(sql.substr(toks[i].begin, toks[i].end - toks[i].begin));
    ac.line = lineOfOffset(lineStarts, toks[i].begin);

    // Find preceding non-comment token.
    std::optional<std::size_t> prevTok;
    for (std::size_t p = i; p > 0; --p) {
      if (toks[p - 1].kind != lexer_bridge::BridgeTokenKind::Comment) {
        prevTok = p - 1;
        break;
      }
    }

    // Rule 1: Trailing — same physical line as a preceding non-comment token.
    if (prevTok.has_value() && lineOfOffset(lineStarts, toks[*prevTok].end > 0 ? toks[*prevTok].end - 1 : 0) == ac.line) {
      ac.kind = CommentAttachmentKind::Trailing;
      ac.ownerTokenRange = SourceRange{toks[*prevTok].begin, toks[*prevTok].end};
      ++report.trailingCount;
      report.comments.push_back(std::move(ac));
      continue;
    }

    // Find next non-comment token.
    std::optional<std::size_t> nextTok;
    for (std::size_t n = i + 1; n < toks.size(); ++n) {
      if (toks[n].kind != lexer_bridge::BridgeTokenKind::Comment) {
        nextTok = n;
        break;
      }
    }

    // Rule 2: Leading — followed by a non-closing/non-separator token.
    if (nextTok.has_value()) {
      const std::string_view nextText = sql.substr(toks[*nextTok].begin, toks[*nextTok].end - toks[*nextTok].begin);
      const bool isCloser = (toks[*nextTok].kind == lexer_bridge::BridgeTokenKind::Symbol &&
                             (nextText == ")" || nextText == ";" || nextText == "]"));
      if (!isCloser) {
        ac.kind = CommentAttachmentKind::Leading;
        ac.ownerTokenRange = SourceRange{toks[*nextTok].begin, toks[*nextTok].end};
        ++report.leadingCount;
        report.comments.push_back(std::move(ac));
        continue;
      }
    }

    // Rule 3: Dangling — inside empty parens, before `;`/`)`, or trailing EOF.
    ac.kind = CommentAttachmentKind::Dangling;
    if (prevTok.has_value()) {
      ac.ownerTokenRange = SourceRange{toks[*prevTok].begin, toks[*prevTok].end};
    } else if (nextTok.has_value()) {
      ac.ownerTokenRange = SourceRange{toks[*nextTok].begin, toks[*nextTok].end};
    } else {
      ac.ownerTokenRange = SourceRange{0, 0};
    }
    ++report.danglingCount;
    report.comments.push_back(std::move(ac));
  }

  return report;
}

bool verifyCommentsPreserved(DialectProfile profile,
                             std::string_view beforeSql,
                             std::string_view afterSql) {
  auto extractNormalizedComments = [&](std::string_view text) {
    std::vector<std::string> out;
    const auto lex = lexer_bridge::lexForClient(text, profile);
    for (const auto &t : lex.tokens) {
      if (t.kind == lexer_bridge::BridgeTokenKind::Comment) {
        out.push_back(trimAscii(text.substr(t.begin, t.end - t.begin)));
      }
    }
    return out;
  };
  const auto before = extractNormalizedComments(beforeSql);
  const auto after = extractNormalizedComments(afterSql);
  if (before.size() != after.size()) return false;
  for (std::size_t i = 0; i < before.size(); ++i) {
    if (before[i] != after[i]) return false;
  }
  return true;
}

StyleInferenceReport inferFormatStyleFromCorpus(DialectProfile profile,
                                                const std::vector<std::string_view> &samples) {
  StyleInferenceReport report;
  report.stats.samplesAnalyzed = samples.size();
  std::map<unsigned, std::size_t> spaceIndentHist;
  std::vector<std::size_t> lineLengths;
  std::size_t leadingBoolOps = 0;
  std::size_t trailingBoolOps = 0;

  for (const auto sample : samples) {
    const auto lex = lexer_bridge::lexForClient(sample, profile);
    for (const auto &t : lex.tokens) {
      if (t.kind != lexer_bridge::BridgeTokenKind::Word) continue;
      const std::string_view word = sample.substr(t.begin, t.end - t.begin);
      const std::string up = lexer_bridge::toAsciiUpper(word);
      if (!isCoreSqlKeyword(up)) continue;
      if (isAllUpperKeyword(word)) ++report.stats.upperKeywords;
      else if (isAllLowerKeyword(word)) ++report.stats.lowerKeywords;
    }

    // Line-level analysis: CRLF/LF, indentation, leading/trailing comma, boolean ops, line length.
    std::size_t pos = 0;
    while (pos < sample.size()) {
      std::size_t nl = sample.find('\n', pos);
      const bool hasNl = (nl != std::string_view::npos);
      std::size_t end = hasNl ? nl : sample.size();
      if (hasNl && end > pos && sample[end - 1] == '\r') {
        ++report.stats.crlfLines;
        --end;
      } else if (hasNl) {
        ++report.stats.lfLines;
      }
      const std::string_view line = sample.substr(pos, end - pos);
      pos = hasNl ? (nl + 1) : sample.size();
      if (line.empty()) continue;

      std::size_t lead = 0;
      bool sawTab = false;
      while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) {
        if (line[lead] == '\t') sawTab = true;
        ++lead;
      }
      if (lead >= line.size()) continue;
      lineLengths.push_back(line.size());

      if (sawTab) {
        ++report.stats.tabIndentedLines;
      } else if (lead >= 2) {
        ++report.stats.spaceIndentedLines;
        const unsigned bucket = static_cast<unsigned>(lead <= 3 ? 2 : (lead <= 6 ? 4 : 8));
        ++spaceIndentHist[bucket];
      }

      const std::string_view trimmed = lexer_bridge::trimAsciiSpace(line.substr(lead));
      if (!trimmed.empty()) {
        if (trimmed.front() == ',') ++report.stats.leadingCommas;
        if (trimmed.back() == ',') ++report.stats.trailingCommas;
        const std::string upTrim = lexer_bridge::toAsciiUpper(trimmed);
        if (upTrim.rfind("AND ", 0) == 0 || upTrim.rfind("OR ", 0) == 0) {
          ++leadingBoolOps;
        } else if (upTrim.size() >= 4 &&
                   (upTrim.substr(upTrim.size() - 4) == " AND" ||
                    upTrim.substr(upTrim.size() - 3) == " OR")) {
          ++trailingBoolOps;
        }
      }
    }
  }

  // Decide keyword case.
  const std::size_t totalKw = report.stats.upperKeywords + report.stats.lowerKeywords;
  if (totalKw > 0) {
    report.style.keywordCase =
        (report.stats.lowerKeywords > report.stats.upperKeywords)
            ? KeywordCase::Lower
            : KeywordCase::Upper;
    const double dom = static_cast<double>(std::max(report.stats.upperKeywords, report.stats.lowerKeywords));
    report.confidence = dom / static_cast<double>(totalKw);
  } else {
    report.confidence = 0.0;
  }

  // Decide tabs vs spaces and indent width.
  if (report.stats.tabIndentedLines > report.stats.spaceIndentedLines) {
    report.style.useTabs = true;
  } else {
    report.style.useTabs = false;
    unsigned bestWidth = 2;
    std::size_t bestCount = 0;
    for (const auto &kv : spaceIndentHist) {
      if (kv.second > bestCount) {
        bestCount = kv.second;
        bestWidth = kv.first;
      }
    }
    report.style.indentWidth = bestWidth;
    report.style.continuationIndentWidth = bestWidth;
  }

  // Decide comma position.
  if (report.stats.leadingCommas > report.stats.trailingCommas) {
    report.style.commaPosition = CommaPosition::Leading;
  } else {
    report.style.commaPosition = CommaPosition::Trailing;
  }

  // Decide line ending.
  if (report.stats.crlfLines > report.stats.lfLines) {
    report.style.lineEnding = LineEnding::CRLF;
  } else if (report.stats.lfLines > 0) {
    report.style.lineEnding = LineEnding::LF;
  }

  // Decide boolean operator position.
  if (trailingBoolOps > leadingBoolOps) {
    report.style.booleanOperatorPosition = BooleanOperatorPosition::Trailing;
  } else {
    report.style.booleanOperatorPosition = BooleanOperatorPosition::Leading;
  }

  // Column limit from 95th percentile clamped to [80, 140].
  if (!lineLengths.empty()) {
    std::sort(lineLengths.begin(), lineLengths.end());
    const std::size_t p95Idx = std::min(lineLengths.size() - 1,
                                        static_cast<std::size_t>(lineLengths.size() * 95 / 100));
    const unsigned rounded = static_cast<unsigned>(((lineLengths[p95Idx] + 9) / 10) * 10);
    report.style.columnLimit = std::max(80u, std::min(140u, rounded));
  }

  report.jsonConfig = dumpFormatStyleJson(report.style);
  return report;
}

const char *commentAttachmentKindName(CommentAttachmentKind kind) noexcept {
  switch (kind) {
  case CommentAttachmentKind::Leading: return "Leading";
  case CommentAttachmentKind::Trailing: return "Trailing";
  case CommentAttachmentKind::Dangling: return "Dangling";
  }
  return "Unknown";
}

} // namespace quesail::sql::compiler
