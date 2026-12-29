// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/completion_contributors.hpp"
#include "quesail/sql/lsp/server.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define REQUIRE_TRUE(cond)                                                     \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::cerr << "REQUIRE_TRUE failed at line " << __LINE__ << ": " #cond    \
                << '\n';                                                       \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace quesail::sql::compiler {
void registerDefaultBuiltinCompletionContributors(
    CompletionContributorRegistry &registry);
} // namespace quesail::sql::compiler

using namespace quesail::sql;

namespace {

compiler::MemoryCatalog makeSampleCatalog() {
  compiler::MemoryCatalog cat;
  compiler::TableDefinition users;
  users.schema = "public";
  users.name = "users";

  compiler::ColumnDefinition idCol;
  idCol.name = "id";
  idCol.type = compiler::ValueType::Integer;

  compiler::ColumnDefinition emailCol;
  emailCol.name = "email";
  emailCol.type = compiler::ValueType::String;

  compiler::ColumnDefinition activeCol;
  activeCol.name = "is_active";
  activeCol.type = compiler::ValueType::Boolean;

  compiler::ColumnDefinition createdCol;
  createdCol.name = "created_at";
  compiler::SqlType tsType;
  tsType.family = compiler::TypeFamily::Timestamp;
  createdCol.sqlType = std::make_shared<compiler::SqlType>(tsType);

  compiler::ColumnDefinition ageCol;
  ageCol.name = "age";
  ageCol.type = compiler::ValueType::Integer;

  users.columns = {idCol, emailCol, activeCol, createdCol, ageCol};
  cat.tables.push_back(std::move(users));
  return cat;
}

lsp::SqlLspServer makeServer() {
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  opts.names.schema = "public";
  opts.names.dialect = compiler::Dialect::PostgreSQL;
  opts.catalog = makeSampleCatalog();
  return lsp::SqlLspServer(std::move(opts));
}

bool hasCompletionLabel(const compiler::CompletionResult &res,
                        const std::string &label) {
  for (const auto &item : res.items) {
    if (item.label == label) return true;
  }
  return false;
}

void testOpenIncrementalEditAndClose() {
  auto server = makeServer();
  const std::string uri = "mem://tab-edit.sql";
  const std::string initial = "SELECT u.id FROM users u;\nSELECT u.email FROM users u;";
  server.openOrUpdateDocument(uri, compiler::Dialect::PostgreSQL, 1, initial);

  const auto statsBefore = server.lastCstStats(uri);
  REQUIRE_TRUE(statsBefore.has_value());
  REQUIRE_TRUE(statsBefore->totalNodeCount > 0);

  // Replace "email" with "id" incrementally.
  const std::size_t pos = initial.find("email");
  REQUIRE_TRUE(pos != std::string::npos);
  REQUIRE_TRUE(server.applyIncrementalEdit(uri, pos, pos + 5, "id", 2));

  const auto statsAfter = server.lastCstStats(uri);
  REQUIRE_TRUE(statsAfter.has_value());
  REQUIRE_TRUE(statsAfter->totalNodeCount > 0);

  // Clamped out-of-range edit must not crash.
  REQUIRE_TRUE(server.applyIncrementalEdit(uri, 99999, 100000, " ", 3));

  // Unknown URI returns false.
  REQUIRE_TRUE(!server.applyIncrementalEdit("mem://missing.sql", 0, 1, "x", 1));

  server.closeDocument(uri);
  REQUIRE_TRUE(!server.lastCstStats(uri).has_value());
  REQUIRE_TRUE(!server.hoverAt(uri, 0).found);
  REQUIRE_TRUE(!server.definitionAt(uri, 0).has_value());
  REQUIRE_TRUE(server.completeAt(uri, 0).items.empty());
  REQUIRE_TRUE(server.formatDocument(uri).empty());
}

void testCompleteAtAndBuiltinContributors() {
  auto server = makeServer();
  const std::string uri = "mem://tab-complete.sql";
  const std::string sql = "SELECT u. FROM users u";
  server.openOrUpdateDocument(uri, compiler::Dialect::PostgreSQL, 1, sql);

  const std::size_t cursor = sql.find("u.") + 2;
  const auto res = server.completeAt(uri, cursor);
  REQUIRE_TRUE(!res.suppressed);
  REQUIRE_TRUE(hasCompletionLabel(res, "id"));
  REQUIRE_TRUE(hasCompletionLabel(res, "email"));

  // Exercise the 3 modular built-in contributors directly on an isolated registry.
  compiler::CompletionContributorRegistry registry;
  compiler::registerDefaultBuiltinCompletionContributors(registry);
  REQUIRE_TRUE(registry.count() == 3);

  const auto cat = makeSampleCatalog();
  compiler::CompletionContributorContext ctx;
  ctx.profile = compiler::DialectProfile{compiler::Dialect::PostgreSQL};
  ctx.source = "sf";
  ctx.cursor = 2;
  ctx.prefix = "sf";
  ctx.keywordCase = compiler::KeywordCase::Upper;
  ctx.siteKind = compiler::CompletionSiteKind::Statement;

  std::vector<compiler::CompletionItem> snippetItems;
  REQUIRE_TRUE(registry.runPipeline(ctx, snippetItems) >= 1);
  REQUIRE_TRUE(std::any_of(snippetItems.begin(), snippetItems.end(),
                           [](const compiler::CompletionItem &it) {
                             return it.kind == compiler::CompletionKind::Snippet &&
                                    it.label == "sf";
                           }));

  // Case normalization + keyword stage.
  compiler::CompletionContributorContext kwCtx;
  kwCtx.profile = compiler::DialectProfile{compiler::Dialect::PostgreSQL};
  kwCtx.prefix = "wh";
  kwCtx.keywordCase = compiler::KeywordCase::Lower;
  kwCtx.siteKind = compiler::CompletionSiteKind::Expression;
  std::vector<compiler::CompletionItem> kwItems;
  REQUIRE_TRUE(registry.runPipeline(kwCtx, kwItems) >= 1);
  REQUIRE_TRUE(std::any_of(kwItems.begin(), kwItems.end(),
                           [](const compiler::CompletionItem &it) {
                             return it.kind == compiler::CompletionKind::Keyword &&
                                    it.label == "where";
                           }));

  // Expected-type boost stage.
  compiler::CompletionContributorContext typeCtx;
  typeCtx.profile = compiler::DialectProfile{compiler::Dialect::PostgreSQL};
  typeCtx.catalog = &cat;
  typeCtx.visibleTables = {"public.users"};
  typeCtx.expectedTypeName = "boolean";
  std::vector<compiler::CompletionItem> typeItems;
  REQUIRE_TRUE(registry.runPipeline(typeCtx, typeItems) >= 2);
  REQUIRE_TRUE(std::any_of(typeItems.begin(), typeItems.end(),
                           [](const compiler::CompletionItem &it) {
                             return it.label == "is_active" &&
                                    it.kind == compiler::CompletionKind::Column;
                           }));
  REQUIRE_TRUE(std::any_of(typeItems.begin(), typeItems.end(),
                           [](const compiler::CompletionItem &it) {
                             return it.label == "TRUE" &&
                                    it.kind == compiler::CompletionKind::Keyword;
                           }));
}

void testHoverAndDefinitionLocalAndWorkspace() {
  auto server = makeServer();

  // Local CTE definition.
  const std::string cteUri = "mem://tab-cte.sql";
  const std::string cteSql =
      "WITH active_users AS (SELECT id, email FROM users WHERE is_active = true)\n"
      "SELECT email FROM active_users;";
  server.openOrUpdateDocument(cteUri, compiler::Dialect::PostgreSQL, 1, cteSql);

  const std::size_t colOffset = cteSql.find("email");
  const auto hover = server.hoverAt(cteUri, colOffset);
  REQUIRE_TRUE(hover.found);
  REQUIRE_TRUE(!hover.symbolName.empty());
  REQUIRE_TRUE(!hover.markdown.empty());
  REQUIRE_TRUE(hover.range.end > hover.range.begin);

  const std::size_t cteRefOffset = cteSql.rfind("active_users");
  const auto localDef = server.definitionAt(cteUri, cteRefOffset);
  REQUIRE_TRUE(localDef.has_value());
  REQUIRE_TRUE(!localDef->fromWorkspaceIndex);
  REQUIRE_TRUE(localDef->uri == cteUri);
  REQUIRE_TRUE(localDef->range.begin < cteRefOffset);

  // Cross-tab DDL definition via workspaceIndex().
  const std::string ddlUri = "mem://schema-accounts.sql";
  const std::string ddlSql = "CREATE TABLE accounts (id INT PRIMARY KEY, title TEXT);";
  server.workspaceIndex().upsertDocument(
      ddlUri, compiler::WorkspaceDocKind::ScriptFile,
      compiler::Dialect::PostgreSQL, ddlSql);

  const std::string queryUri = "mem://query-accounts.sql";
  const std::string querySql = "SELECT id FROM accounts;";
  server.openOrUpdateDocument(queryUri, compiler::Dialect::PostgreSQL, 1, querySql);

  const std::size_t tblOffset = querySql.find("accounts");
  const auto crossDef = server.definitionAt(queryUri, tblOffset);
  REQUIRE_TRUE(crossDef.has_value());
  REQUIRE_TRUE(crossDef->fromWorkspaceIndex);
  REQUIRE_TRUE(crossDef->uri == ddlUri);
  REQUIRE_TRUE(crossDef->range.end > crossDef->range.begin);
}

void testDiagnosticsAndAdvisorQuickFixes() {
  auto server = makeServer();
  const std::string uri = "mem://tab-advisor.sql";
  const std::string sql = "SELECT * FROM users;";
  server.openOrUpdateDocument(uri, compiler::Dialect::PostgreSQL, 1, sql);

  const auto withoutAdvisor = server.diagnosticsAndFixes(uri, false);
  const auto withAdvisor = server.diagnosticsAndFixes(uri, true);

  REQUIRE_TRUE(withAdvisor.diagnostics.size() >= withoutAdvisor.diagnostics.size());
  REQUIRE_TRUE(!withAdvisor.quickFixes.empty());

  const bool hasSelectStarFix = std::any_of(
      withAdvisor.quickFixes.begin(), withAdvisor.quickFixes.end(),
      [&](const compiler::QuickFix &qf) {
        if (qf.edits.empty()) return false;
        const auto &ed = qf.edits.front();
        return ed.range.begin <= ed.range.end && ed.range.end <= sql.size() &&
               ed.replacement.find("id") != std::string::npos &&
               ed.replacement.find("email") != std::string::npos;
      });
  REQUIRE_TRUE(hasSelectStarFix);
}

void testDiagnosticsEgglogAndAutoCteQuickFix() {
  auto server = makeServer();

  // Contradictory WHERE predicate should emit egglog.empty_predicate warning.
  const std::string emptyUri = "mem://tab-egglog-empty.sql";
  const std::string emptySql = "SELECT id FROM users WHERE age > 100 AND age < 10";
  server.openOrUpdateDocument(emptyUri, compiler::Dialect::PostgreSQL, 1, emptySql);

  const auto emptyBundle = server.diagnosticsAndFixes(emptyUri, true);
  const bool hasEmptyDiag = std::any_of(
      emptyBundle.diagnostics.begin(), emptyBundle.diagnostics.end(),
      [](const compiler::Diagnostic &d) {
        return d.ruleId == "egglog.empty_predicate" &&
               d.severity == compiler::DiagnosticSeverity::Warning;
      });
  REQUIRE_TRUE(hasEmptyDiag);

  // Duplicated derived-table subquery should emit egglog.extract_shared_cte QuickFix.
  const std::string cteUri = "mem://tab-egglog-cte.sql";
  const std::string cteSql =
      "SELECT t1.id, t2.age "
      "FROM (SELECT id, age FROM users WHERE age > 18) t1 "
      "INNER JOIN (SELECT id, age FROM users WHERE age > 18) t2 ON t1.id = t2.id";
  server.openOrUpdateDocument(cteUri, compiler::Dialect::PostgreSQL, 1, cteSql);

  const auto cteBundle = server.diagnosticsAndFixes(cteUri, true);
  const bool hasCteDiag = std::any_of(
      cteBundle.diagnostics.begin(), cteBundle.diagnostics.end(),
      [](const compiler::Diagnostic &d) {
        return d.ruleId == "egglog.extract_shared_cte" &&
               d.severity == compiler::DiagnosticSeverity::Hint;
      });
  const bool hasCteFix = std::any_of(
      cteBundle.quickFixes.begin(), cteBundle.quickFixes.end(),
      [&](const compiler::QuickFix &qf) {
        if (qf.id != "egglog.extract_shared_cte" || qf.edits.empty()) return false;
        const auto &ed = qf.edits.front();
        return ed.range.begin == 0 && ed.range.end == cteSql.size() &&
               ed.replacement.find("WITH ") != std::string::npos;
      });
  REQUIRE_TRUE(hasCteDiag);
  REQUIRE_TRUE(hasCteFix);
}

void testFormatDocumentFullAndRange() {
  auto server = makeServer();
  const std::string uri = "mem://tab-format.sql";
  const std::string sql =
      "select id,email from users where id=1;\n"
      "select   id   from   users;";
  server.openOrUpdateDocument(uri, compiler::Dialect::PostgreSQL, 1, sql);

  const std::string fullFormatted = server.formatDocument(uri);
  REQUIRE_TRUE(!fullFormatted.empty());
  REQUIRE_TRUE(fullFormatted.find("SELECT") != std::string::npos);

  const std::size_t firstLineEnd = sql.find('\n');
  REQUIRE_TRUE(firstLineEnd != std::string::npos);
  const std::string rangeFormatted =
      server.formatDocument(uri, compiler::SourceRange{0, firstLineEnd});
  REQUIRE_TRUE(!rangeFormatted.empty());
  // Second statement should remain untouched verbatim.
  REQUIRE_TRUE(rangeFormatted.find("select   id   from   users;") != std::string::npos);
}

} // namespace

int main() {
  testOpenIncrementalEditAndClose();
  testCompleteAtAndBuiltinContributors();
  testHoverAndDefinitionLocalAndWorkspace();
  testDiagnosticsAndAdvisorQuickFixes();
  testDiagnosticsEgglogAndAutoCteQuickFix();
  testFormatDocumentFullAndRange();
  std::cout << "lsp_inprocess_pipeline_test: ALL PASSED\n";
  return 0;
}
