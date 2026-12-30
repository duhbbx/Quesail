// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_v16_live_bridge.hpp"
#include "editor_lsp_session.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/ide_v16_intellisense.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/compiler/semistructured_fd_analysis.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/optimizer/lint_cst_query_rules.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_set>

namespace quesail::desktop {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char ch : s) out.push_back(static_cast<char>(std::toupper(ch)));
  return out;
}

bool mayContainDdl(std::string_view s) {
  const std::string up = toUpperAscii(s);
  return up.find("CREATE") != std::string::npos ||
         up.find("ALTER") != std::string::npos ||
         up.find("DROP") != std::string::npos;
}

bool endsWithJoinKeyword(std::string_view prefix) {
  std::size_t end = prefix.size();
  while (end > 0 && std::isspace(static_cast<unsigned char>(prefix[end - 1])) != 0) --end;
  if (end < 4) return false;
  std::size_t begin = end;
  while (begin > 0 && (std::isalpha(static_cast<unsigned char>(prefix[begin - 1])) != 0 ||
                       prefix[begin - 1] == '_')) {
    --begin;
  }
  return toUpperAscii(prefix.substr(begin, end - begin)) == "JOIN";
}

} // namespace

void augmentDesktopCompletionsV16(
    sql::compiler::Dialect dialect,
    sql::compiler::SqlExtension extension,
    std::string_view utf8Sql,
    std::size_t byteCursor,
    const sql::compiler::CatalogSnapshot *catalog,
    const sql::compiler::NameResolutionContext &ctx,
    sql::compiler::CompletionResult &completed) {
  try {
    const sql::compiler::DialectProfile profile{dialect, extension};
    const auto postfix = sql::compiler::expandPostfixTemplate(profile, utf8Sql, byteCursor);
    if (postfix.matched) {
      sql::compiler::CompletionItem item;
      item.label = "." + postfix.templateName;
      item.insertText = postfix.edit.replacement;
      item.replacement = postfix.edit.range;
      item.detail = "Postfix template";
      item.kind = sql::compiler::CompletionKind::Snippet;
      item.priority = 1000;
      item.cursor = item.insertText.size();
      completed.items.insert(completed.items.begin(), std::move(item));
    }

    const std::string_view before = utf8Sql.substr(0, std::min(byteCursor, utf8Sql.size()));
    if (!endsWithJoinKeyword(before)) return;

    sql::compiler::MemoryCatalog emptyCat;
    const sql::compiler::CatalogSnapshot &base = catalog ? *catalog : emptyCat;
    sql::compiler::OverlayCatalog overlay(&base, profile);
    if (mayContainDdl(utf8Sql)) (void)overlay.applyScript(utf8Sql, byteCursor);

    const auto suggestions = sql::compiler::suggestFkGraphJoins(profile, before, overlay, ctx, 3);
    std::unordered_set<std::string> seen;
    for (const auto &it : completed.items) seen.insert(it.label);
    for (const auto &sug : suggestions) {
      const std::string lbl = "FK JOIN " + sug.targetTable;
      if (!seen.insert(lbl).second) continue;
      std::string snippet = sug.joinClauseSql;
      if (snippet.compare(0, 5, "JOIN ") == 0) snippet = snippet.substr(5);
      sql::compiler::CompletionItem item;
      item.label = lbl;
      item.insertText = std::move(snippet);
      item.replacement = sql::compiler::SourceRange{byteCursor, byteCursor};
      item.detail = std::to_string(sug.hopCount) + "-hop FK join";
      item.kind = sql::compiler::CompletionKind::Snippet;
      item.priority = 900 - static_cast<int>(sug.hopCount * 10);
      item.cursor = item.insertText.size();
      completed.items.push_back(std::move(item));
    }
  } catch (...) {
  }
}

void augmentDesktopDiagnosticsV16(
    sql::compiler::Dialect dialect,
    sql::compiler::SqlExtension extension,
    std::string_view stmtSql,
    std::size_t absBegin,
    const sql::compiler::CatalogSnapshot *activeCatalog,
    const sql::compiler::NameResolutionContext &activeNames,
    const std::function<void(const sql::compiler::Diagnostic &, std::size_t, bool)> &appendDiag,
    std::vector<std::pair<std::size_t, sql::compiler::QuickFix>> &quickFixes) {
  if (!appendDiag || stmtSql.empty() || stmtSql.size() > 32768) return;
  const sql::compiler::DialectProfile profile{dialect, extension};
  try {
    const auto deepDiags = sql::optimizer::runDeepSemanticLint(
        profile, stmtSql, activeCatalog, activeNames);
    for (const auto &d : deepDiags) {
      for (const auto &qf : d.quickFixes) quickFixes.emplace_back(absBegin, qf);
      appendDiag(d, absBegin, true);
    }
  } catch (...) {
  }
  try {
    const auto ss = sql::compiler::analyzeSemiStructuredPaths(profile, stmtSql, activeCatalog);
    for (const auto &issue : ss.issues) {
      sql::compiler::Diagnostic d;
      d.code = sql::compiler::DiagnosticCode::InvalidQueryShape;
      d.severity = issue.isError ? sql::compiler::DiagnosticSeverity::Error
                                 : sql::compiler::DiagnosticSeverity::Warning;
      d.ruleId = issue.code;
      d.message = issue.message;
      const std::size_t hit = issue.path.empty() ? std::string_view::npos : stmtSql.find(issue.path);
      d.range = (hit != std::string_view::npos)
                    ? sql::compiler::SourceRange{hit, hit + issue.path.size()}
                    : sql::compiler::SourceRange{0, std::min<std::size_t>(stmtSql.size(), 1)};
      appendDiag(d, absBegin, true);
    }
  } catch (...) {
  }
  try {
    sql::compiler::LanguageOptions langOpts;
    langOpts.extension = extension;
    const auto cstRes = sql::cst::parseSqlCst(dialect, stmtSql, langOpts);
    if (cstRes.green) {
      const auto cstDiags = sql::optimizer::runCstQueryLintRules(*cstRes.green, stmtSql);
      for (const auto &d : cstDiags) appendDiag(d, absBegin, false);
    }
  } catch (...) {
  }
}

std::vector<sql::compiler::SqlInlayHint> collectSemanticInlayHintsV16(
    sql::compiler::Dialect dialect,
    sql::compiler::SqlExtension extension,
    std::string_view utf8Sql,
    const sql::compiler::CatalogSnapshot *catalog,
    const sql::compiler::NameResolutionContext &ctx) {
  std::vector<sql::compiler::SqlInlayHint> out;
  if (utf8Sql.empty() || utf8Sql.size() > 65536) return out;
  try {
    const sql::compiler::DialectProfile profile{dialect, extension};
    sql::compiler::MemoryCatalog emptyCat;
    const sql::compiler::CatalogSnapshot &base = catalog ? *catalog : emptyCat;
    sql::compiler::OverlayCatalog overlay(&base, profile);
    if (mayContainDdl(utf8Sql)) (void)overlay.applyScript(utf8Sql);
    const auto semHints = sql::compiler::computeSemanticInlayHints(profile, utf8Sql, overlay, ctx);
    out.reserve(semHints.size());
    for (const auto &sh : semHints) {
      sql::compiler::SqlInlayHint h;
      h.offset = sh.byteOffset;
      h.kind = (sh.kind == sql::compiler::SemanticInlayHintKind::InsertColumnName)
                   ? sql::compiler::SqlInlayHintKind::InsertColumn
                   : sql::compiler::SqlInlayHintKind::ParameterName;
      h.label = sh.label;
      out.push_back(std::move(h));
    }
  } catch (...) {
  }
  return out;
}

DesktopAiGuardSummary guardAiSqlBlockV16(
    sql::compiler::Dialect,
    const QString &candidateSql) {
  DesktopAiGuardSummary summary;
  const QString trimmed = candidateSql.trimmed();
  if (trimmed.isEmpty() || trimmed.size() > 16384) return summary;
  try {
    const auto rep = EditorLspSession::shared().validateAiSql("", trimmed.toStdString());
    summary.checked = true;
    summary.valid = rep.valid;
    summary.autoRepaired = rep.autoRepaired;
    if (rep.autoRepaired && !rep.repairedSql.empty()) {
      summary.repairedSql = QString::fromStdString(rep.repairedSql);
      summary.badgeText = quesail::trText(QStringLiteral("防幻觉已自动修正 %1 处"))
                              .arg(int(rep.issues.size()));
    } else if (!rep.valid && !rep.issues.empty()) {
      summary.badgeText = quesail::trText(QStringLiteral("待核对 %1 处表/列引用"))
                              .arg(int(rep.issues.size()));
    }
  } catch (...) {
  }
  return summary;
}

} // namespace quesail::desktop
