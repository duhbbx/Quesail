// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::SourceRange;
using compiler::TokenKind;

struct CstTokenSlice {
  TokenKind kind = TokenKind::Word;
  std::string_view text;
  SourceRange range{};
};

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

std::string lowerCopy(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}

DiagnosticSeverity toDiagSeverity(LintSeverity sev) noexcept {
  switch (sev) {
  case LintSeverity::Error: return DiagnosticSeverity::Error;
  case LintSeverity::Warning: return DiagnosticSeverity::Warning;
  case LintSeverity::Info: return DiagnosticSeverity::Info;
  case LintSeverity::Hint: return DiagnosticSeverity::Hint;
  case LintSeverity::Off: return DiagnosticSeverity::Info;
  }
  return DiagnosticSeverity::Warning;
}

std::optional<DiagnosticSeverity> effectiveSeverity(const LintOptions &options,
                                                    std::string_view ruleId,
                                                    std::string_view ruleCode,
                                                    LintSeverity defaultSev) {
  if (!options.enabled) return std::nullopt;
  const std::string id(ruleId);
  const std::string code(ruleCode);
  if (options.disabledRules.count(id) || options.disabledRules.count(code)) {
    return std::nullopt;
  }
  auto it = options.ruleSeverities.find(id);
  if (it == options.ruleSeverities.end()) it = options.ruleSeverities.find(code);
  const LintSeverity sev = (it != options.ruleSeverities.end()) ? it->second : defaultSev;
  if (sev == LintSeverity::Off) return std::nullopt;
  return toDiagSeverity(sev);
}

bool isInlineSuppressed(std::string_view source,
                        std::size_t byteOffset,
                        std::string_view ruleId,
                        std::string_view ruleCode) {
  if (byteOffset > source.size()) return false;
  const std::size_t lineStart = source.rfind('\n', byteOffset == 0 ? 0 : byteOffset - 1);
  const std::size_t curStart = (lineStart == std::string_view::npos) ? 0 : lineStart + 1;
  std::size_t curEnd = source.find('\n', byteOffset);
  if (curEnd == std::string_view::npos) curEnd = source.size();
  const std::string curLine = lowerCopy(source.substr(curStart, curEnd - curStart));

  auto matchesRule = [&](const std::string &lineLower) {
    if (lineLower.find("quesail-disable") == std::string::npos) return false;
    const std::string idL = lowerCopy(ruleId);
    const std::string codeL = lowerCopy(ruleCode);
    const bool hasSpecific =
        lineLower.find(idL) != std::string::npos || lineLower.find(codeL) != std::string::npos;
    if (hasSpecific) return true;
    const std::size_t pos = lineLower.find("quesail-disable");
    const std::size_t after = pos + std::string("quesail-disable").size();
    const bool nextLineMarker =
        lineLower.compare(after, 10, "-next-line") == 0;
    const std::size_t colon = lineLower.find(':', after);
    return colon == std::string::npos && (nextLineMarker || after >= lineLower.size() ||
           std::isspace(static_cast<unsigned char>(lineLower[after])) ||
           lineLower[after] == '*');
  };

  if (curLine.find("quesail-disable-line") != std::string::npos && matchesRule(curLine)) {
    return true;
  }
  if (curStart > 0) {
    const std::size_t prevEnd = curStart - 1;
    const std::size_t prevStartPos = prevEnd == 0 ? 0 : source.rfind('\n', prevEnd - 1);
    const std::size_t prevStart =
        (prevStartPos == std::string_view::npos) ? 0 : prevStartPos + 1;
    const std::string prevLine = lowerCopy(source.substr(prevStart, prevEnd - prevStart));
    if (prevLine.find("quesail-disable-next-line") != std::string::npos && matchesRule(prevLine)) {
      return true;
    }
  }
  return false;
}

void collectCodeTokens(cst::SyntaxRef ref,
                       std::vector<CstTokenSlice> &out,
                       std::size_t depth = 0) {
  if (!ref || depth > 96) return;
  if (ref.isToken()) {
    const auto k = ref.kind();
    if (k == cst::SyntaxKind::Semicolon || k == cst::SyntaxKind::EndOfFile) return;
    const auto *gt = ref.greenToken();
    if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
    const std::string_view txt = ref.text();
    if (!txt.empty()) out.push_back({gt->tokenKind, txt, ref.textRange()});
    return;
  }
  for (const auto child : ref.children()) {
    collectCodeTokens(child, out, depth + 1);
  }
}

void emitDiag(std::vector<Diagnostic> &out,
              const LintOptions &options,
              std::string_view source,
              std::string_view ruleId,
              std::string_view ruleCode,
              LintSeverity defaultSev,
              SourceRange range,
              std::string message) {
  if (out.size() >= options.maxDiagnostics) return;
  const auto sev = effectiveSeverity(options, ruleId, ruleCode, defaultSev);
  if (!sev) return;
  if (options.respectInlineSuppressions &&
      isInlineSuppressed(source, range.begin, ruleId, ruleCode)) {
    return;
  }
  Diagnostic d;
  d.code = DiagnosticCode::InvalidQueryShape;
  d.severity = *sev;
  d.range = range;
  d.ruleId = std::string(ruleId);
  d.message = "[" + std::string(ruleCode) + "] " + std::move(message);
  out.push_back(std::move(d));
}

void checkSelectStar(cst::SelectClauseRef selRef,
                     std::string_view source,
                     const LintOptions &options,
                     std::vector<Diagnostic> &out) {
  std::vector<CstTokenSlice> toks;
  collectCodeTokens(selRef, toks);
  int parenDepth = 0;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    const auto &t = toks[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++parenDepth;
    } else if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (parenDepth > 0) --parenDepth;
    } else if (parenDepth == 0 && t.kind == TokenKind::Symbol && t.text == "*") {
      bool isWildcard = false;
      if (i == 0) {
        isWildcard = true;
      } else {
        const auto &prev = toks[i - 1];
        if (prev.kind == TokenKind::Symbol && (prev.text == "," || prev.text == ".")) {
          isWildcard = true;
        } else if (prev.kind == TokenKind::Word &&
                   (eqUpper(prev.text, "SELECT") || eqUpper(prev.text, "DISTINCT") ||
                    eqUpper(prev.text, "ALL"))) {
          isWildcard = true;
        }
      }
      if (isWildcard) {
        emitDiag(out, options, source, "select-star", "QSL-CST-001",
                 LintSeverity::Warning, t.range,
                 "Avoid SELECT *; list required columns explicitly");
      }
    }
  }
}

void checkDmlMissingWhere(cst::StatementRef stmt,
                          std::string_view source,
                          const LintOptions &options,
                          std::vector<Diagnostic> &out) {
  if (stmt.whereClause()) return;
  std::vector<CstTokenSlice> toks;
  collectCodeTokens(stmt, toks);
  if (toks.empty()) return;
  const auto &first = toks.front();
  if (first.kind != TokenKind::Word) return;
  const bool isDelete = eqUpper(first.text, "DELETE");
  const bool isUpdate = eqUpper(first.text, "UPDATE");
  if (!isDelete && !isUpdate) return;

  int parenDepth = 0;
  for (const auto &t : toks) {
    if (t.kind == TokenKind::Symbol && t.text == "(") ++parenDepth;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && parenDepth > 0) --parenDepth;
    else if (parenDepth == 0 && t.kind == TokenKind::Word && eqUpper(t.text, "WHERE")) {
      return;
    }
  }
  emitDiag(out, options, source, "dml-missing-where", "QSL-CST-002",
           LintSeverity::Warning, first.range,
           std::string(isDelete ? "DELETE" : "UPDATE") + " statement has no WHERE clause");
}

void checkMissingSyntax(cst::SyntaxRef ref,
                        std::string_view source,
                        const LintOptions &options,
                        std::vector<Diagnostic> &out,
                        std::size_t depth = 0) {
  if (!ref || depth > 96 || out.size() >= options.maxDiagnostics) return;
  if (ref.isMissing()) {
    emitDiag(out, options, source, "cst-missing-syntax", "QSL-CST-003",
             LintSeverity::Error, ref.fullRange(),
             "Missing expected SQL syntax element");
    return;
  }
  if (!ref.isNode()) return;
  for (const auto child : ref.children()) {
    if (child.isNode()) checkMissingSyntax(child, source, options, out, depth + 1);
  }
}

void checkOrderByWithoutLimit(cst::StatementRef stmt,
                              std::string_view source,
                              const LintOptions &options,
                              std::vector<Diagnostic> &out) {
  const auto ob = stmt.orderByClause();
  if (!ob || stmt.limitClause()) return;
  std::vector<CstTokenSlice> toks;
  collectCodeTokens(stmt, toks);
  int parenDepth = 0;
  for (const auto &t : toks) {
    if (t.kind == TokenKind::Symbol && t.text == "(") ++parenDepth;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && parenDepth > 0) --parenDepth;
    else if (parenDepth == 0 && t.kind == TokenKind::Word &&
             (eqUpper(t.text, "LIMIT") || eqUpper(t.text, "TOP") || eqUpper(t.text, "FETCH"))) {
      return;
    }
  }
  emitDiag(out, options, source, "order-by-without-limit", "QSL-CST-004",
           LintSeverity::Info, ob->fullRange(),
           "ORDER BY without LIMIT may sort and transfer unbounded rows");
}

} // namespace

std::vector<Diagnostic> lintSqlCst(const cst::GreenNode &root,
                                   std::string_view source,
                                   const LintOptions &options) {
  std::vector<Diagnostic> out;
  if (!options.enabled || options.maxDiagnostics == 0) return out;

  auto lintOne = [&](cst::StatementRef stmt) {
    if (out.size() >= options.maxDiagnostics) return;
    if (const auto sel = stmt.selectClause()) {
      checkSelectStar(*sel, source, options, out);
      checkOrderByWithoutLimit(stmt, source, options, out);
    }
    checkDmlMissingWhere(stmt, source, options, out);
    checkMissingSyntax(stmt, source, options, out);
  };

  if (root.kind == cst::SyntaxKind::Statement) {
    lintOne(cst::StatementRef(cst::SyntaxRef::root(&root, source)));
  } else {
    const auto script = cst::ScriptRef::root(&root, source);
    for (const auto stmt : script.statements()) {
      if (out.size() >= options.maxDiagnostics) break;
      lintOne(stmt);
    }
  }
  return out;
}

std::vector<Diagnostic> lintSqlCst(Dialect dialect,
                                   std::string_view source,
                                   const LintOptions &options,
                                   LanguageOptions langOptions) {
  if (!options.enabled || options.maxDiagnostics == 0) return {};
  const auto parsed = cst::parseSqlCst(dialect, source, langOptions);
  if (!parsed.green) return {};
  return lintSqlCst(*parsed.green, source, options);
}

} // namespace quesail::sql::optimizer
