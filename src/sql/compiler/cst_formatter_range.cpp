// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {
namespace {

bool isSnappableClauseKind(SyntaxKind kind) noexcept {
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
  case SyntaxKind::ValuesClause:
  case SyntaxKind::SetClause:
    return true;
  default:
    return false;
  }
}

bool rangesOverlap(compiler::SourceRange a, compiler::SourceRange b) noexcept {
  return a.end > b.begin && a.begin < b.end;
}

bool rangeEncloses(compiler::SourceRange outer, compiler::SourceRange inner) noexcept {
  return outer.begin <= inner.begin && outer.end >= inner.end && outer.end > outer.begin;
}

std::string_view resolveLineEnding(std::string_view sql) noexcept {
  if (sql.find("\r\n") != std::string_view::npos) {
    return "\r\n";
  }
  return "\n";
}

// Returns leading horizontal whitespace on the line containing `offset` if and
// only if every byte between the start of that line and `offset` is ' ' or '\t'.
std::string_view lineBaseIndentation(std::string_view sql, std::size_t offset) noexcept {
  std::size_t lineStart = offset;
  while (lineStart > 0 && sql[lineStart - 1] != '\n' && sql[lineStart - 1] != '\r') {
    --lineStart;
  }
  for (std::size_t i = lineStart; i < offset; ++i) {
    if (sql[i] != ' ' && sql[i] != '\t') {
      return {};
    }
  }
  return sql.substr(lineStart, offset - lineStart);
}

std::string applyContinuationIndent(std::string_view text,
                                    std::string_view baseIndent,
                                    std::string_view eol) {
  if (baseIndent.empty()) {
    return std::string(text);
  }
  std::string out;
  out.reserve(text.size() + baseIndent.size() * 4);
  std::size_t pos = 0;
  while (pos < text.size()) {
    std::size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) {
      out.append(text.data() + pos, text.size() - pos);
      break;
    }
    const bool hasCr = (nl > pos && text[nl - 1] == '\r');
    const std::size_t lineEnd = hasCr ? nl - 1 : nl;
    out.append(text.data() + pos, lineEnd - pos);
    out.append(eol);
    pos = nl + 1;
    // Indent subsequent non-empty lines to align with the snapped start column.
    if (pos < text.size() && text[pos] != '\n' && text[pos] != '\r') {
      out.append(baseIndent);
    }
  }
  return out;
}

std::shared_ptr<const RedNode> findMinimalEnclosingClause(
    const std::shared_ptr<const RedNode> &node,
    compiler::SourceRange selection) {
  std::shared_ptr<const RedNode> best;
  if (!node || node->isToken()) {
    return best;
  }
  const compiler::SourceRange nodeText = node->textRange();
  if (!rangeEncloses(nodeText, selection)) {
    return best;
  }
  if (isSnappableClauseKind(node->kind())) {
    best = node;
  }
  for (const auto &child : node->children()) {
    if (!child || child->isToken()) continue;
    if (auto deeper = findMinimalEnclosingClause(child, selection)) {
      best = std::move(deeper);
    }
  }
  return best;
}

std::string asciiUpperCopy(std::string_view text) {
  std::string out(text);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

void collectClauseIdentTexts(const std::shared_ptr<const RedNode> &node,
                             bool inIdent,
                             std::vector<std::string> &out) {
  if (!node) return;
  if (node->isToken()) {
    if (inIdent && node->token && node->token->tokenKind == compiler::TokenKind::Word &&
        !node->token->text.empty()) {
      out.push_back(node->token->text);
    }
    return;
  }
  const bool nextInIdent = inIdent ||
                           node->kind() == SyntaxKind::QualifiedName ||
                           node->kind() == SyntaxKind::NameExpr ||
                           node->kind() == SyntaxKind::ParameterExpr;
  for (const auto &child : node->children()) {
    collectClauseIdentTexts(child, nextInIdent, out);
  }
}

// Standalone clause snippets lack enclosing SELECT/FROM context, so a soft
// keyword used as a column name (e.g. `status`) could otherwise be uppercased
// by the fallback formatter. Restore exact original spelling for any identifier
// token confirmed by the full-document CST inside the clause.
std::string restoreClauseIdentifierCase(std::string formatted,
                                        const std::vector<std::string> &idents) {
  if (idents.empty()) return formatted;
  std::size_t searchFrom = 0;
  for (const auto &orig : idents) {
    const std::string origUp = asciiUpperCopy(orig);
    const std::size_t len = orig.size();
    bool matched = false;
    for (std::size_t pos = searchFrom; pos + len <= formatted.size(); ++pos) {
      // Skip single/double quoted literals and line/block comments crudely by
      // checking token word boundaries on ASCII letters/digits/underscore.
      const char ch = formatted[pos];
      if (ch == '\'') {
        ++pos;
        while (pos < formatted.size()) {
          if (formatted[pos] == '\'' && pos + 1 < formatted.size() && formatted[pos + 1] == '\'') {
            pos += 2;
            continue;
          }
          if (formatted[pos] == '\'') break;
          ++pos;
        }
        continue;
      }
      if (ch == '-' && pos + 1 < formatted.size() && formatted[pos + 1] == '-') {
        while (pos < formatted.size() && formatted[pos] != '\n') ++pos;
        continue;
      }
      if (ch == '/' && pos + 1 < formatted.size() && formatted[pos + 1] == '*') {
        pos += 2;
        while (pos + 1 < formatted.size() && !(formatted[pos] == '*' && formatted[pos + 1] == '/')) {
          ++pos;
        }
        ++pos;
        continue;
      }
      const auto isWordChar = [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return std::isalnum(u) || u == '_' || u == '$';
      };
      if (pos > 0 && isWordChar(formatted[pos - 1])) continue;
      if (pos + len < formatted.size() && isWordChar(formatted[pos + len])) continue;
      bool eq = true;
      for (std::size_t i = 0; i < len; ++i) {
        if (static_cast<char>(std::toupper(static_cast<unsigned char>(formatted[pos + i]))) !=
            origUp[i]) {
          eq = false;
          break;
        }
      }
      if (eq) {
        formatted.replace(pos, len, orig);
        searchFrom = pos + len;
        matched = true;
        break;
      }
    }
    if (!matched) continue;
  }
  return formatted;
}

std::string formatSnappedSlice(compiler::Dialect dialect,
                               std::string_view sql,
                               compiler::SourceRange span,
                               const compiler::FormatOptions &options,
                               bool &okOut,
                               const std::vector<std::string> *clauseIdents = nullptr) {
  okOut = false;
  if (span.end <= span.begin || span.end > sql.size()) {
    return {};
  }
  compiler::FormatStyle style;
  style.finalNewline = false;
  compiler::FormatOptions sliceOpts = options;
  const std::string_view slice = sql.substr(span.begin, span.end - span.begin);
  const auto res = formatSqlPreferred(dialect, std::string(slice), style, sliceOpts);
  if (!res.ok() || res.sql.empty()) {
    return {};
  }
  std::string body = res.sql;
  if (clauseIdents && !clauseIdents->empty()) {
    body = restoreClauseIdentifierCase(std::move(body), *clauseIdents);
  }
  while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) {
    body.pop_back();
  }
  const std::string_view baseIndent = lineBaseIndentation(sql, span.begin);
  const std::string_view eol = resolveLineEnding(sql);
  std::string indented = applyContinuationIndent(body, baseIndent, eol);
  const std::size_t finalSize = span.begin + indented.size() + (sql.size() - span.end);
  if (finalSize > options.maxOutputBytes) {
    return {};
  }
  std::string out;
  out.reserve(finalSize);
  out.append(sql.data(), span.begin);
  out.append(indented);
  out.append(sql.data() + span.end, sql.size() - span.end);
  okOut = true;
  return out;
}

} // namespace

std::string formatSqlRange(compiler::Dialect dialect,
                           std::string_view sql,
                           compiler::SourceRange selection,
                           const compiler::FormatOptions &options) {
  if (sql.empty()) {
    return {};
  }
  if ((options.shouldStop && options.shouldStop()) ||
      (options.language.shouldStop && options.language.shouldStop())) {
    return std::string(sql);
  }
  const std::size_t n = sql.size();
  if (selection.begin >= n || selection.end == 0 || selection.begin >= selection.end) {
    return std::string(sql);
  }
  const compiler::SourceRange clamped{
      selection.begin,
      std::min(selection.end, n)};

  const CstParseResult parsed = parseSqlCst(dialect, sql, options.language);
  const std::shared_ptr<const RedNode> root = parsed.redRoot();
  if (!root) {
    return std::string(sql);
  }

  std::vector<std::shared_ptr<const RedNode>> overlappingStatements;
  for (const auto &child : root->children()) {
    if (!child || child->isToken() || child->kind() != SyntaxKind::Statement) {
      continue;
    }
    const compiler::SourceRange text = child->textRange();
    if (text.end <= text.begin) {
      continue;
    }
    if (rangesOverlap(text, clamped)) {
      overlappingStatements.push_back(child);
    }
  }

  if (overlappingStatements.empty()) {
    return std::string(sql);
  }

  if (overlappingStatements.size() == 1) {
    const auto &stmt = overlappingStatements.front();
    const bool stmtHasError = stmt->containsError();
    if (stmtHasError && !options.bestEffortOnSyntaxError) {
      return std::string(sql);
    }

    // Prefer snapping to the minimal enclosing clause node when strictly
    // inside a single healthy statement. If the clause cannot be formatted
    // cleanly on its own (e.g. missing statement context), fall back to the
    // enclosing statement node.
    if (!stmtHasError) {
      if (const auto clause = findMinimalEnclosingClause(stmt, clamped)) {
        const compiler::SourceRange clauseRange = clause->textRange();
        const compiler::SourceRange stmtRange = stmt->textRange();
        if (clauseRange.begin > stmtRange.begin || clauseRange.end < stmtRange.end) {
          std::vector<std::string> clauseIdents;
          collectClauseIdentTexts(clause, false, clauseIdents);
          bool ok = false;
          std::string formatted =
              formatSnappedSlice(dialect, sql, clauseRange, options, ok, &clauseIdents);
          if (ok) {
            return formatted;
          }
        }
      }
    }

    bool ok = false;
    std::string formatted = formatSnappedSlice(dialect, sql, stmt->textRange(), options, ok);
    return ok ? std::move(formatted) : std::string(sql);
  }

  // Multi-statement selection: snap to [first.text.begin, last.text.end).
  if (!options.bestEffortOnSyntaxError) {
    for (const auto &stmt : overlappingStatements) {
      if (stmt->containsError()) {
        return std::string(sql);
      }
    }
  }
  const compiler::SourceRange multiSpan{
      overlappingStatements.front()->textRange().begin,
      overlappingStatements.back()->textRange().end};
  bool ok = false;
  std::string formatted = formatSnappedSlice(dialect, sql, multiSpan, options, ok);
  return ok ? std::move(formatted) : std::string(sql);
}

} // namespace quesail::sql::cst
