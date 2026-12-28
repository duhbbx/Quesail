#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/lsp/server.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#define LSP_REQUIRE(cond)                                                     \
  do {                                                                        \
    if (!(cond)) {                                                            \
      std::cerr << "LSP_REQUIRE failed at line " << __LINE__ << ": " #cond    \
                << '\n';                                                      \
      std::exit(1);                                                           \
    }                                                                         \
  } while (0)

using namespace quesail::sql;

namespace {

struct CatalogSetup {
  compiler::MemoryCatalog snapshot;
  CatalogSetup() {
    compiler::ColumnDefinition idCol;
    idCol.name = "id";
    idCol.type = compiler::ValueType::Integer;
    compiler::ColumnDefinition nameCol;
    nameCol.name = "email";
    nameCol.type = compiler::ValueType::String;
    compiler::TableDefinition users;
    users.name = "users";
    users.schema = "public";
    users.columns = {idCol, nameCol};
    snapshot.tables.push_back(users);
  }
};

std::string frame(const std::string &payload) {
  std::ostringstream oss;
  lsp::SqlLspServer::writeFramedMessage(oss, payload);
  return oss.str();
}

void testLspLifecycleAndEndpoints() {
  CatalogSetup cat;
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  opts.names = {"", "public", compiler::Dialect::PostgreSQL};
  opts.catalog = cat.snapshot;
  lsp::SqlLspServer server(opts);

  // 1. initialize + initialized
  {
    const auto r = server.handleMessage(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"processId":1}})");
    LSP_REQUIRE(r.outgoingJsonMessages.size() == 1);
    const std::string &msg = r.outgoingJsonMessages[0];
    LSP_REQUIRE(msg.find("\"completionProvider\"") != std::string::npos);
    LSP_REQUIRE(msg.find("\"hoverProvider\":true") != std::string::npos);
    LSP_REQUIRE(msg.find("\"inlayHintProvider\":true") != std::string::npos);
    LSP_REQUIRE(msg.find("\"selectionRangeProvider\":true") != std::string::npos);
    LSP_REQUIRE(msg.find("\"change\":2") != std::string::npos);
    LSP_REQUIRE(msg.find("\"semanticTokensProvider\"") != std::string::npos);
    LSP_REQUIRE(msg.find("\"workspaceSymbolProvider\":true") != std::string::npos);
  }
  {
    const auto r = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
    LSP_REQUIRE(r.outgoingJsonMessages.empty());
  }

  // 2. didOpen -> publishDiagnostics (SELECT * triggers QSQL001)
  const std::string uri1 = "file:///workspace/query.sql";
  const std::string sql1 =
      "SELECT *\n"
      "FROM users u\n"
      "WHERE u.id = 1;";
  {
    std::ostringstream req;
    req << R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")"
        << uri1 << R"(","languageId":"postgresql","version":1,"text":")"
        << "SELECT *\\nFROM users u\\nWHERE u.id = 1;" << R"("}}})";
    const auto r = server.handleMessage(req.str());
    LSP_REQUIRE(r.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(r.outgoingJsonMessages[0].find("textDocument/publishDiagnostics") !=
                std::string::npos);
    LSP_REQUIRE(r.outgoingJsonMessages[0].find("QSQL002") != std::string::npos);
  }

  // 3. completion at line 2, char 8 (after `u.`)
  {
    const auto r = server.handleMessage(
        R"({"jsonrpc":"2.0","id":2,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"position":{"line":2,"character":8}}})");
    LSP_REQUIRE(r.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(r.outgoingJsonMessages[0].find("\"email\"") != std::string::npos);
  }

  // 4. hover on `users` at line 1, char 6
  {
    const auto r = server.handleMessage(
        R"({"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"position":{"line":1,"character":6}}})");
    LSP_REQUIRE(r.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(r.outgoingJsonMessages[0].find("users") != std::string::npos);
  }

  // 5. foldingRange + selectionRange + documentSymbol + inlayHint
  {
    const auto rFold = server.handleMessage(
        R"({"jsonrpc":"2.0","id":4,"method":"textDocument/foldingRange","params":{"textDocument":{"uri":"file:///workspace/query.sql"}}})");
    LSP_REQUIRE(rFold.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rFold.outgoingJsonMessages[0].find("\"startLine\"") !=
                std::string::npos);

    const auto rSel = server.handleMessage(
        R"({"jsonrpc":"2.0","id":5,"method":"textDocument/selectionRange","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"positions":[{"line":2,"character":8}]}})");
    LSP_REQUIRE(rSel.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rSel.outgoingJsonMessages[0].find("\"parent\"") !=
                std::string::npos);

    const auto rSym = server.handleMessage(
        R"({"jsonrpc":"2.0","id":6,"method":"textDocument/documentSymbol","params":{"textDocument":{"uri":"file:///workspace/query.sql"}}})");
    LSP_REQUIRE(rSym.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rSym.outgoingJsonMessages[0].find("\"selectionRange\"") !=
                std::string::npos);

    const auto rInlay = server.handleMessage(
        R"({"jsonrpc":"2.0","id":7,"method":"textDocument/inlayHint","params":{"textDocument":{"uri":"file:///workspace/query.sql"}}})");
    LSP_REQUIRE(rInlay.outgoingJsonMessages.size() == 1);
  }

  // 6. formatting & codeAction & references & rename
  {
    const auto rFmt = server.handleMessage(
        R"({"jsonrpc":"2.0","id":8,"method":"textDocument/formatting","params":{"textDocument":{"uri":"file:///workspace/query.sql"}}})");
    LSP_REQUIRE(rFmt.outgoingJsonMessages.size() == 1);

    const auto rCa = server.handleMessage(
        R"({"jsonrpc":"2.0","id":9,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"range":{"start":{"line":0,"character":7},"end":{"line":0,"character":8}}}})");
    LSP_REQUIRE(rCa.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rCa.outgoingJsonMessages[0].find("quickfix") != std::string::npos);

    const auto rRef = server.handleMessage(
        R"({"jsonrpc":"2.0","id":10,"method":"textDocument/references","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"position":{"line":1,"character":11}}})");
    LSP_REQUIRE(rRef.outgoingJsonMessages.size() == 1);

    const auto rRen = server.handleMessage(
        R"({"jsonrpc":"2.0","id":11,"method":"textDocument/rename","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"position":{"line":1,"character":11},"newName":"usr"}})");
    LSP_REQUIRE(rRen.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rRen.outgoingJsonMessages[0].find("\"usr\"") != std::string::npos);
  }

  // 7. signatureHelp on function call via didChange
  {
    const auto rCh = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"file:///workspace/query.sql","version":2},"contentChanges":[{"text":"SELECT COALESCE(id, email) FROM users;"}]}})");
    LSP_REQUIRE(rCh.outgoingJsonMessages.size() == 1);
    const auto rSig = server.handleMessage(
        R"({"jsonrpc":"2.0","id":12,"method":"textDocument/signatureHelp","params":{"textDocument":{"uri":"file:///workspace/query.sql"},"position":{"line":0,"character":21}}})");
    LSP_REQUIRE(rSig.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rSig.outgoingJsonMessages[0].find("COALESCE") !=
                std::string::npos);
  }

  // 8. didClose clears diagnostics
  {
    const auto rClose = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didClose","params":{"textDocument":{"uri":"file:///workspace/query.sql"}}})");
    LSP_REQUIRE(rClose.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rClose.outgoingJsonMessages[0].find("\"diagnostics\":[]") !=
                std::string::npos);
  }
}

void testStdioLoopAndSarif() {
  std::string streamIn;
  streamIn += frame(
      R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  streamIn += frame(
      R"({"jsonrpc":"2.0","id":2,"method":"shutdown"})");
  streamIn += frame(R"({"jsonrpc":"2.0","method":"exit"})");

  std::istringstream in(streamIn);
  std::ostringstream out;
  lsp::SqlLspServer server;
  const int code = server.runStdioLoop(in, out);
  LSP_REQUIRE(code == 0);
  const std::string framedOut = out.str();
  LSP_REQUIRE(framedOut.find("Content-Length:") != std::string::npos);
  LSP_REQUIRE(framedOut.find("quesail-sql-lsp") != std::string::npos);

  const std::string sql = "SELECT * FROM users;\n";
  const auto comp = compiler::compile(compiler::Dialect::PostgreSQL, sql);
  const auto lintDiags =
      optimizer::lintSql(compiler::Dialect::PostgreSQL, sql, *comp);
  LSP_REQUIRE(!lintDiags.empty());

  const std::string sarif =
      lsp::formatLintDiagnosticsAsSarif("query.sql", sql, lintDiags);
  LSP_REQUIRE(sarif.find("\"version\":\"2.1.0\"") != std::string::npos);
  LSP_REQUIRE(sarif.find("sarif-schema-2.1.0.json") != std::string::npos);
  LSP_REQUIRE(sarif.find("\"ruleId\":\"QSQL002\"") != std::string::npos);
  LSP_REQUIRE(sarif.find("\"uri\":\"query.sql\"") != std::string::npos);

  const std::string jsonOut =
      lsp::formatLintDiagnosticsAsJson("query.sql", sql, lintDiags);
  LSP_REQUIRE(jsonOut.find("\"QSQL002\"") != std::string::npos);
}

void testIncrementalCstAutoDdlAndSemanticTokens() {
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  opts.names = {"", "public", compiler::Dialect::PostgreSQL};
  lsp::SqlLspServer server(opts);

  // 1. Incremental didChange with range reuses unaffected statement CST subtrees.
  const std::string incUri = "file:///workspace/multi.sql";
  {
    const auto rOpen = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///workspace/multi.sql","languageId":"postgresql","version":1,"text":"SELECT 1;\nSELECT 2;\nSELECT 3;\nSELECT 4;\nSELECT 5;"}}})");
    LSP_REQUIRE(rOpen.outgoingJsonMessages.size() == 1);
    const auto rEdit = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"file:///workspace/multi.sql","version":2},"contentChanges":[{"range":{"start":{"line":2,"character":7},"end":{"line":2,"character":8}},"text":"300"}]}})");
    LSP_REQUIRE(rEdit.outgoingJsonMessages.size() == 1);
    const auto stats = server.lastCstStats(incUri);
    LSP_REQUIRE(stats.has_value());
    LSP_REQUIRE(stats->reusedSubtrees >= 3);
  }

  // 2. Auto-DDL catalog overlay across open workspace documents.
  {
    const auto rSchema = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///workspace/schema.sql","languageId":"postgresql","version":1,"text":"CREATE TABLE orders (order_id INT, customer_email VARCHAR(120));"}}})");
    LSP_REQUIRE(rSchema.outgoingJsonMessages.size() == 1);

    const auto rReport = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///workspace/report.sql","languageId":"postgresql","version":1,"text":"SELECT * FROM orders o WHERE o."}}})");
    LSP_REQUIRE(rReport.outgoingJsonMessages.size() == 1);

    const auto rComp = server.handleMessage(
        R"({"jsonrpc":"2.0","id":20,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///workspace/report.sql"},"position":{"line":0,"character":31}}})");
    LSP_REQUIRE(rComp.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rComp.outgoingJsonMessages[0].find("\"customer_email\"") !=
                std::string::npos);

    const auto rCompleteQuery = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"file:///workspace/report.sql","version":2},"contentChanges":[{"text":"SELECT * FROM orders o WHERE o.order_id = 1;"}]}})");
    LSP_REQUIRE(rCompleteQuery.outgoingJsonMessages.size() == 1);

    const auto rCa = server.handleMessage(
        R"({"jsonrpc":"2.0","id":21,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"file:///workspace/report.sql"},"range":{"start":{"line":0,"character":7},"end":{"line":0,"character":8}}}})");
    LSP_REQUIRE(rCa.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rCa.outgoingJsonMessages[0].find("customer_email") !=
                std::string::npos);
  }

  // 3. semanticTokens/full produces 5-tuple data array.
  {
    const auto rSem = server.handleMessage(
        R"({"jsonrpc":"2.0","id":22,"method":"textDocument/semanticTokens/full","params":{"textDocument":{"uri":"file:///workspace/report.sql"}}})");
    LSP_REQUIRE(rSem.outgoingJsonMessages.size() == 1);
    const std::string &msg = rSem.outgoingJsonMessages[0];
    const std::size_t arrPos = msg.find("\"data\":[");
    LSP_REQUIRE(arrPos != std::string::npos);
    const std::size_t endPos = msg.find(']', arrPos);
    LSP_REQUIRE(endPos != std::string::npos);
    const std::string body = msg.substr(arrPos + 8, endPos - (arrPos + 8));
    LSP_REQUIRE(!body.empty());
    std::size_t commaCount = 0;
    for (char ch : body) {
      if (ch == ',')
        ++commaCount;
    }
    LSP_REQUIRE((commaCount + 1) % 5 == 0);
  }

  // 4. workspace/symbol matches discovered tables/statements across docs.
  {
    const auto rWs = server.handleMessage(
        R"({"jsonrpc":"2.0","id":23,"method":"workspace/symbol","params":{"query":"orders"}})");
    LSP_REQUIRE(rWs.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rWs.outgoingJsonMessages[0].find("orders") !=
                std::string::npos);
    LSP_REQUIRE(rWs.outgoingJsonMessages[0].find("schema.sql") !=
                std::string::npos);
  }

  // 5. $/cancelRequest produces zero outgoing errors/messages.
  {
    const auto rCancel = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"$/cancelRequest","params":{"id":23}})");
    LSP_REQUIRE(rCancel.outgoingJsonMessages.empty());
  }
}

void testPhase38StatementCompilationCacheEarlyCutoff() {
  CatalogSetup cat;
  optimizer::StatementCompilationCache cache;
  optimizer::LintOptions lintOpts;
  compiler::LanguageOptions langOpts;
  compiler::NameResolutionContext names{"", "public", compiler::Dialect::PostgreSQL};

  std::string script;
  for (int i = 0; i < 50; ++i) {
    if (i % 2 == 0) {
      script += "SELECT id, email FROM users WHERE id = " + std::to_string(i + 1) + ";\n";
    } else {
      script += "INSERT INTO users (id, email) VALUES (" + std::to_string(i + 1) + ", 'u@x.com');\n";
    }
  }

  cst::IncrementalCstSession session(compiler::Dialect::PostgreSQL, script, langOpts);

  // 1. Cold analyze -> 50 misses
  const auto a1 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a1.usedEarlyCutoff);
  LSP_REQUIRE(a1.totalStatements == 50);
  LSP_REQUIRE(a1.cacheHits == 0);
  LSP_REQUIRE(a1.cacheMisses == 50);
  LSP_REQUIRE(!a1.inlayHints.empty());

  // 2. Warm analyze -> 50 hits
  const auto a2 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a2.usedEarlyCutoff);
  LSP_REQUIRE(a2.cacheHits == 50);
  LSP_REQUIRE(a2.cacheMisses == 0);
  LSP_REQUIRE(a2.inlayHints.size() == a1.inlayHints.size());

  // 3. Edit 1 statement -> 49 hits + 1 miss via Early Cutoff
  const std::size_t pos = session.text().find("WHERE id = 1;");
  LSP_REQUIRE(pos != std::string::npos);
  session.applyEdit({{pos + 11, pos + 12}, "999"});
  const auto a3 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a3.usedEarlyCutoff);
  LSP_REQUIRE(a3.totalStatements == 50);
  LSP_REQUIRE(a3.cacheHits == 49);
  LSP_REQUIRE(a3.cacheMisses == 1);
  // All shifted inlay hints remain inside edited buffer bounds
  for (const auto &h : a3.inlayHints) {
    LSP_REQUIRE(h.offset <= session.text().size());
  }

  // 4. Bump catalogVersion -> invalidates previous catalog entries (50 misses)
  const auto a4 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 2, names, lintOpts);
  LSP_REQUIRE(a4.cacheHits == 0);
  LSP_REQUIRE(a4.cacheMisses == 50);

  // 5. Non-splittable transaction block script falls back cleanly
  const std::string nonSplittableScript = "BEGIN; SELECT id FROM users; COMMIT;";
  const auto txCst =
      cst::parseSqlCst(compiler::Dialect::PostgreSQL, nonSplittableScript, langOpts);
  const auto a5 = cache.analyzeScript(txCst.green, nonSplittableScript,
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 2, names, lintOpts);
  LSP_REQUIRE(!a5.usedEarlyCutoff);
  for (const auto &d : a5.diagnostics) {
    LSP_REQUIRE(d.code != compiler::DiagnosticCode::UnknownTable);
  }
}

void testPhase38LspEarlyCutoffOnIncrementalDidChange() {
  CatalogSetup cat;
  lsp::LspServerOptions opts;
  opts.catalog = cat.snapshot;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  lsp::SqlLspServer server(opts);

  server.handleMessage(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  server.handleMessage(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");

  std::string body;
  for (int i = 0; i < 40; ++i) {
    body += "INSERT INTO users (id, email) VALUES (" + std::to_string(i + 1) + ", 'a@b.c');\n";
  }
  auto jsonEscape = [](std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char ch : s) {
      if (ch == '\n') out += "\\n";
      else if (ch == '"') out += "\\\"";
      else if (ch == '\\') out += "\\\\";
      else out.push_back(ch);
    }
    return out;
  };

  const std::string uri = "file:///workspace/large40.sql";
  const auto rOpen = server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      uri + R"(","languageId":"postgresql","version":1,"text":")" + jsonEscape(body) + R"("}}})");
  LSP_REQUIRE(rOpen.outgoingJsonMessages.size() == 1);

  const auto stOpen = server.lastAnalysisStats(uri);
  LSP_REQUIRE(stOpen.has_value());
  LSP_REQUIRE(stOpen->totalStatements == 40);
  LSP_REQUIRE(stOpen->usedEarlyCutoff);
  LSP_REQUIRE(stOpen->cacheMisses == 40);

  // Modify line 10 (statement #10: "VALUES (11, 'a@b.c');") incrementally
  const std::size_t valPos = body.find("11,");
  LSP_REQUIRE(valPos != std::string::npos);
  const auto rEdit = server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":")" +
      uri +
      R"(","version":2},"contentChanges":[{"range":{"start":{"line":10,"character":39},"end":{"line":10,"character":41}},"text":"777"}]}})");
  LSP_REQUIRE(rEdit.outgoingJsonMessages.size() == 1);

  const auto stEdit = server.lastAnalysisStats(uri);
  LSP_REQUIRE(stEdit.has_value());
  LSP_REQUIRE(stEdit->totalStatements == 40);
  LSP_REQUIRE(stEdit->usedEarlyCutoff);
  LSP_REQUIRE(stEdit->cacheHits == 39);
  LSP_REQUIRE(stEdit->cacheMisses == 1);

  // Both cached inlayHint and lazy compilation hover work after incremental edit
  const auto rHints = server.handleMessage(
      R"({"jsonrpc":"2.0","id":2,"method":"textDocument/inlayHint","params":{"textDocument":{"uri":")" +
      uri + R"("},"range":{"start":{"line":0,"character":0},"end":{"line":5,"character":0}}}})");
  LSP_REQUIRE(rHints.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rHints.outgoingJsonMessages[0].find("\"id: \"") != std::string::npos);

  const auto rHover = server.handleMessage(
      R"({"jsonrpc":"2.0","id":3,"method":"textDocument/hover","params":{"textDocument":{"uri":")" +
      uri + R"("},"position":{"line":0,"character":13}}})");
  LSP_REQUIRE(rHover.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rHover.outgoingJsonMessages[0].find("users") != std::string::npos);
}

void testPhase40PrefixStateEarlyCutoff() {
  CatalogSetup cat;
  optimizer::StatementCompilationCache cache;
  optimizer::LintOptions lintOpts;
  compiler::LanguageOptions langOpts;
  compiler::NameResolutionContext names{"", "public", compiler::Dialect::PostgreSQL};

  std::string script =
      "SELECT id FROM users WHERE id = 1;\n"
      "SET TIME ZONE 'UTC';\n";
  for (int i = 0; i < 20; ++i) {
    script += "SELECT id, email FROM users WHERE id = " + std::to_string(i + 2) + ";\n";
  }

  cst::IncrementalCstSession session(compiler::Dialect::PostgreSQL, script, langOpts);

  // 1. Cold analyze -> Early Cutoff active even with SET directive (22 misses)
  const auto a1 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a1.usedEarlyCutoff);
  LSP_REQUIRE(a1.totalStatements == 22);
  LSP_REQUIRE(a1.cacheHits == 0);
  LSP_REQUIRE(a1.cacheMisses == 22);

  // 2. Edit the last SELECT -> 21 hits, 1 miss
  const std::size_t lastPos = session.text().rfind("WHERE id = 21;");
  LSP_REQUIRE(lastPos != std::string::npos);
  session.applyEdit({{lastPos + 11, lastPos + 13}, "999"});
  const auto a2 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a2.usedEarlyCutoff);
  LSP_REQUIRE(a2.totalStatements == 22);
  LSP_REQUIRE(a2.cacheHits == 21);
  LSP_REQUIRE(a2.cacheMisses == 1);

  // 3. Edit the SET directive -> upstream SELECT (stmt #0) stays cached (1 hit), SET + 20 downstream misses (21 misses)
  const std::size_t setPos = session.text().find("'UTC'");
  LSP_REQUIRE(setPos != std::string::npos);
  session.applyEdit({{setPos, setPos + 5}, "'Asia/Shanghai'"});
  const auto a3 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a3.usedEarlyCutoff);
  LSP_REQUIRE(a3.totalStatements == 22);
  LSP_REQUIRE(a3.cacheHits == 1);
  LSP_REQUIRE(a3.cacheMisses == 21);
}

void testPhase42LspWorkspacePersistenceLifecycle() {
  namespace fs = std::filesystem;
  const fs::path tempRoot =
      fs::temp_directory_path() / "quesail_phase42_lsp_workspace_test";
  std::error_code ec;
  fs::remove_all(tempRoot, ec);
  fs::create_directories(tempRoot, ec);

  {
    std::ofstream f1(tempRoot / "a.sql");
    f1 << "CREATE TABLE invoices (id INT PRIMARY KEY, total INT);";
    std::ofstream f2(tempRoot / "b.sql");
    f2 << "SELECT i.total FROM invoices i WHERE i.id = 1;";
  }
  const std::string cachePath = (tempRoot / ".quesail_stub.qstb").string();

  // First session: cold scan + shutdown persists cache
  {
    lsp::SqlLspServer srv;
    srv.setWorkspaceRoot(tempRoot.string(), cachePath);
    const auto rInit = srv.handleMessage(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
    LSP_REQUIRE(rInit.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(srv.lastWorkspaceScanStats().has_value());
    LSP_REQUIRE(srv.lastWorkspaceScanStats()->reparsedFiles == 2);
    LSP_REQUIRE(!srv.workspaceIndex().findUsages("invoices").empty());
    srv.handleMessage(R"({"jsonrpc":"2.0","id":2,"method":"shutdown"})");
    LSP_REQUIRE(fs::exists(cachePath, ec));
  }

  // Second session: warm reload hits cache for both files
  {
    lsp::SqlLspServer srv2;
    srv2.setWorkspaceRoot(tempRoot.string(), cachePath);
    const auto rInit2 = srv2.handleMessage(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
    LSP_REQUIRE(rInit2.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(srv2.lastWorkspaceScanStats().has_value());
    LSP_REQUIRE(srv2.lastWorkspaceScanStats()->reparsedFiles == 0);
    LSP_REQUIRE(srv2.lastWorkspaceScanStats()->cacheHitFiles == 2);
  }

  fs::remove_all(tempRoot, ec);
}

void testPhase44LspLosslessRangeFormatting() {
  lsp::SqlLspServer srv;
  const std::string uri = "file:///workspace/fmt.sql";
  const std::string sql =
      "select   1   as   keep_verbatim;\n"
      "-- leading comment stays\n"
      "select id,email from users where id=1;\n"
      "select   2  as  also_verbatim;";
  srv.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      uri + R"(","languageId":"postgresql","version":1,"text":")" +
      std::string("select   1   as   keep_verbatim;\\n-- leading comment stays\\nselect id,email from users where id=1;\\nselect   2  as  also_verbatim;") +
      R"("}}})");

  // Format line 2 ("select id,email from users where id=1;")
  const auto rFmt = srv.handleMessage(
      R"({"jsonrpc":"2.0","id":9,"method":"textDocument/rangeFormatting","params":{"textDocument":{"uri":")" +
      uri +
      R"("},"range":{"start":{"line":2,"character":2},"end":{"line":2,"character":15}}}})");
  LSP_REQUIRE(rFmt.outgoingJsonMessages.size() == 1);
  const std::string &reply = rFmt.outgoingJsonMessages[0];
  // Minimal edit spans ONLY line 2 (not line 0..3), preserving leading comment & siblings
  LSP_REQUIRE(reply.find("\"start\":{\"line\":2,\"character\":0}") != std::string::npos);
  LSP_REQUIRE(reply.find("FROM users") != std::string::npos);
  LSP_REQUIRE(reply.find("keep_verbatim") == std::string::npos);
  (void)sql;
}

void testPhase46TempTableScriptSchemaDeltaEarlyCutoff() {
  CatalogSetup cat;
  compiler::LanguageOptions langOpts;
  compiler::NameResolutionContext names{"", "public", compiler::Dialect::PostgreSQL};
  names.dialect = compiler::Dialect::PostgreSQL;
  optimizer::LintOptions lintOpts;
  optimizer::StatementCompilationCache cache;

  std::string script = "CREATE TEMP TABLE t_tmp (k INT);\n";
  for (int i = 1; i <= 20; ++i) {
    script += "SELECT k FROM t_tmp WHERE k = " + std::to_string(i) + ";\n";
  }
  cst::IncrementalCstSession session(compiler::Dialect::PostgreSQL, script, langOpts);

  // 1. Cold analyze -> Early Cutoff active across CREATE TEMP TABLE + 20 SELECTs (21 misses)
  const auto a1 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a1.usedEarlyCutoff);
  LSP_REQUIRE(a1.totalStatements == 21);
  LSP_REQUIRE(a1.cacheHits == 0);
  LSP_REQUIRE(a1.cacheMisses == 21);
  for (const auto &d : a1.diagnostics) {
    LSP_REQUIRE(d.code != compiler::DiagnosticCode::UnknownTable);
    LSP_REQUIRE(d.code != compiler::DiagnosticCode::UnknownColumn);
  }

  // 2. Edit statement #20 -> 20 hits + 1 miss, downstream ScriptContext overlay still valid
  const std::size_t lastPos = session.text().rfind("WHERE k = 20;");
  LSP_REQUIRE(lastPos != std::string::npos);
  session.applyEdit({{lastPos + 10, lastPos + 12}, "999"});
  const auto a2 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a2.usedEarlyCutoff);
  LSP_REQUIRE(a2.totalStatements == 21);
  LSP_REQUIRE(a2.cacheHits == 20);
  LSP_REQUIRE(a2.cacheMisses == 1);
  for (const auto &d : a2.diagnostics) {
    LSP_REQUIRE(d.code != compiler::DiagnosticCode::UnknownTable);
    LSP_REQUIRE(d.code != compiler::DiagnosticCode::UnknownColumn);
  }

  // 3. Edit CREATE TEMP TABLE schema -> prefixStateHash changes so all 21 statements miss and rebind
  const std::size_t ddlPos = session.text().find("(k INT)");
  LSP_REQUIRE(ddlPos != std::string::npos);
  session.applyEdit({{ddlPos, ddlPos + 7}, "(k INT, m TEXT)"});
  const auto a3 = cache.analyzeScript(session.greenRoot(), session.text(),
                                      compiler::Dialect::PostgreSQL, langOpts,
                                      &cat.snapshot, 1, names, lintOpts);
  LSP_REQUIRE(a3.usedEarlyCutoff);
  LSP_REQUIRE(a3.totalStatements == 21);
  LSP_REQUIRE(a3.cacheHits == 0);
  LSP_REQUIRE(a3.cacheMisses == 21);
}

void testPhase47LspWatchedFilesPrepareRenameAndCallHierarchy() {
  namespace fs = std::filesystem;
  const fs::path tempRoot =
      fs::temp_directory_path() / "quesail_phase47_lsp_ecosystem_test";
  std::error_code ec;
  fs::remove_all(tempRoot, ec);
  fs::create_directories(tempRoot, ec);

  CatalogSetup cat;
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  opts.names = {"", "public", compiler::Dialect::PostgreSQL};
  opts.catalog = cat.snapshot;
  lsp::SqlLspServer server(opts);

  // 1. initialize advertises prepareProvider and callHierarchyProvider
  {
    const auto rInit = server.handleMessage(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
    LSP_REQUIRE(rInit.outgoingJsonMessages.size() == 1);
    const std::string &caps = rInit.outgoingJsonMessages[0];
    LSP_REQUIRE(caps.find("\"prepareProvider\":true") != std::string::npos);
    LSP_REQUIRE(caps.find("\"callHierarchyProvider\":true") != std::string::npos);
    server.handleMessage(R"({"jsonrpc":"2.0","method":"initialized","params":{}})");
  }

  // 2. workspace/didChangeWatchedFiles (Created = 1, Changed = 2, Deleted = 3)
  const fs::path watchedPath = tempRoot / "watched_orders.sql";
  const std::string watchedUri = "file://" + watchedPath.string();
  {
    std::ofstream out(watchedPath);
    out << "CREATE TABLE watched_orders (oid INT, total INT);";
  }
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"workspace/didChangeWatchedFiles","params":{"changes":[{"uri":")" +
      watchedUri + R"(","type":1}]}})");
  LSP_REQUIRE(!server.workspaceIndex().findUsages("watched_orders").empty());

  const std::string queryUri = "file:///workspace/use_watched.sql";
  const auto rOpenWatched = server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      queryUri + R"(","languageId":"postgresql","version":1,"text":"SELECT oid FROM watched_orders;"}}})");
  LSP_REQUIRE(rOpenWatched.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rOpenWatched.outgoingJsonMessages[0].find("watched_orders") == std::string::npos);

  // Modify watched file on disk and send Changed (type = 2) -> catalog rebuilds with new column 'note'
  {
    std::ofstream out(watchedPath);
    out << "CREATE TABLE watched_orders (oid INT, total INT, note TEXT);";
  }
  const auto rChanged = server.handleMessage(
      R"({"jsonrpc":"2.0","method":"workspace/didChangeWatchedFiles","params":{"changes":[{"uri":")" +
      watchedUri + R"(","type":2}]}})");
  LSP_REQUIRE(!rChanged.outgoingJsonMessages.empty());
  const std::string noteQueryUri = "file:///workspace/use_watched_note.sql";
  const auto rOpenNote = server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      noteQueryUri + R"(","languageId":"postgresql","version":1,"text":"SELECT note FROM watched_orders;"}}})");
  LSP_REQUIRE(rOpenNote.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rOpenNote.outgoingJsonMessages[0].find("\"diagnostics\":[]") != std::string::npos);

  const auto rSymBefore = server.handleMessage(
      R"({"jsonrpc":"2.0","id":38,"method":"workspace/symbol","params":{"query":"watched_orders"}})");
  LSP_REQUIRE(rSymBefore.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rSymBefore.outgoingJsonMessages[0].find("watched_orders") != std::string::npos);

  // Delete watched file (type = 3) -> removed from index and catalog
  fs::remove(watchedPath, ec);
  const auto rDeleted = server.handleMessage(
      R"({"jsonrpc":"2.0","method":"workspace/didChangeWatchedFiles","params":{"changes":[{"uri":")" +
      watchedUri + R"(","type":3}]}})");
  LSP_REQUIRE(!rDeleted.outgoingJsonMessages.empty());
  for (const auto &h : server.workspaceIndex().findUsages("watched_orders")) {
    LSP_REQUIRE(h.uri != watchedUri);
  }
  const auto rSymAfter = server.handleMessage(
      R"({"jsonrpc":"2.0","id":39,"method":"workspace/symbol","params":{"query":"watched_orders"}})");
  LSP_REQUIRE(rSymAfter.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rSymAfter.outgoingJsonMessages[0].find("watched_orders") == std::string::npos);

  // 3. textDocument/prepareRename
  const std::string renUri = "file:///workspace/prepare_ren.sql";
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      renUri + R"(","languageId":"postgresql","version":1,"text":"SELECT u.id FROM users u;"}}})");
  // Position on alias 'u' (character 7) -> valid range + placeholder
  const auto rPrepOk = server.handleMessage(
      R"({"jsonrpc":"2.0","id":40,"method":"textDocument/prepareRename","params":{"textDocument":{"uri":")" +
      renUri + R"("},"position":{"line":0,"character":7}}})");
  LSP_REQUIRE(rPrepOk.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rPrepOk.outgoingJsonMessages[0].find("\"placeholder\":\"u\"") != std::string::npos);
  // Position on keyword 'SELECT' (character 1) -> null
  const auto rPrepNull = server.handleMessage(
      R"({"jsonrpc":"2.0","id":41,"method":"textDocument/prepareRename","params":{"textDocument":{"uri":")" +
      renUri + R"("},"position":{"line":0,"character":1}}})");
  LSP_REQUIRE(rPrepNull.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rPrepNull.outgoingJsonMessages[0].find("\"result\":null") != std::string::npos);

  // 4. Call hierarchy (prepareCallHierarchy + incomingCalls + outgoingCalls)
  const std::string viewUri = "file:///workspace/view_def.sql";
  const std::string repUri = "file:///workspace/view_report.sql";
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      viewUri + R"(","languageId":"postgresql","version":1,"text":"CREATE VIEW v_active AS SELECT u.id FROM users u;"}}})");
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      repUri + R"(","languageId":"postgresql","version":1,"text":"SELECT id FROM v_active;"}}})");

  // Cursor on 'v_active' in report (line 0, char 16)
  const auto rPrepCh = server.handleMessage(
      R"({"jsonrpc":"2.0","id":42,"method":"textDocument/prepareCallHierarchy","params":{"textDocument":{"uri":")" +
      repUri + R"("},"position":{"line":0,"character":16}}})");
  LSP_REQUIRE(rPrepCh.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rPrepCh.outgoingJsonMessages[0].find("\"name\":\"v_active\"") != std::string::npos);

  const std::string chItem =
      R"({"name":"v_active","kind":23,"uri":")" + viewUri +
      R"(","range":{"start":{"line":0,"character":12},"end":{"line":0,"character":20}},"selectionRange":{"start":{"line":0,"character":12},"end":{"line":0,"character":20}}})";

  const auto rIncoming = server.handleMessage(
      R"({"jsonrpc":"2.0","id":43,"method":"callHierarchy/incomingCalls","params":{"item":)" +
      chItem + R"(}})");
  LSP_REQUIRE(rIncoming.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rIncoming.outgoingJsonMessages[0].find(repUri) != std::string::npos);

  const auto rOutgoing = server.handleMessage(
      R"({"jsonrpc":"2.0","id":44,"method":"callHierarchy/outgoingCalls","params":{"item":)" +
      chItem + R"(}})");
  LSP_REQUIRE(rOutgoing.outgoingJsonMessages.size() == 1);
  LSP_REQUIRE(rOutgoing.outgoingJsonMessages[0].find("\"name\":\"users\"") != std::string::npos);

  fs::remove_all(tempRoot, ec);
}

void testPhase48LspLosslessFullDocumentFormatting() {
  lsp::SqlLspServer srv;
  const std::string uri = "file:///workspace/full_fmt.sql";
  srv.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")" +
      uri + R"(","languageId":"postgresql","version":1,"text":"-- top banner\nselect /* keep-inline */ id, email -- tail sel\nfrom users where id=1 -- tail where\n;select 2;"}}})");
  const auto rFmt = srv.handleMessage(
      R"({"jsonrpc":"2.0","id":48,"method":"textDocument/formatting","params":{"textDocument":{"uri":")" +
      uri + R"("}}})");
  LSP_REQUIRE(rFmt.outgoingJsonMessages.size() == 1);
  const std::string &reply = rFmt.outgoingJsonMessages[0];
  LSP_REQUIRE(reply.find("-- top banner") != std::string::npos);
  LSP_REQUIRE(reply.find("/* keep-inline */") != std::string::npos);
  LSP_REQUIRE(reply.find("-- tail sel") != std::string::npos);
  LSP_REQUIRE(reply.find("-- tail where") != std::string::npos);
  LSP_REQUIRE(reply.find("SELECT /* keep-inline */") != std::string::npos);
}

void testPhase49MultiCteAndRoutineMemberEarlyCutoff() {
  CatalogSetup cat;
  compiler::LanguageOptions langOpts;
  compiler::NameResolutionContext names{"", "public", compiler::Dialect::PostgreSQL};
  optimizer::LintOptions lintOpts;
  optimizer::StatementCompilationCache cache;

  // 1. 10-CTE query: edit WHERE inside CTE #6 -> 9 hits, 1 miss; change CTE #6 projection -> 5 hits, 5 misses
  {
    std::string sql = "WITH\n";
    for (int i = 1; i <= 10; ++i) {
      sql += "  c" + std::to_string(i) + " AS (SELECT id FROM " +
             (i == 1 ? std::string("users") : ("c" + std::to_string(i - 1))) +
             " WHERE id = " + std::to_string(i) + ")";
      if (i < 10) sql += ",";
      sql += "\n";
    }
    sql += "SELECT id FROM c10;";

    cst::IncrementalCstSession session(compiler::Dialect::PostgreSQL, sql, langOpts);
    const auto stmtNode = [&]() -> std::shared_ptr<const cst::GreenNode> {
      for (const auto &c : session.greenRoot()->children) {
        if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(c)) {
          return std::get<std::shared_ptr<const cst::GreenNode>>(c);
        }
      }
      return nullptr;
    }();
    LSP_REQUIRE(stmtNode != nullptr);

    const auto a1 = cache.analyzeMultiCteStatement(
        stmtNode, session.text(), compiler::Dialect::PostgreSQL, langOpts,
        &cat.snapshot, 1, names, lintOpts);
    LSP_REQUIRE(a1.usedEarlyCutoff);
    LSP_REQUIRE(a1.cteCacheHits == 0);
    LSP_REQUIRE(a1.cteCacheMisses == 10);

    // Edit WHERE filter inside CTE #6 -> output signature unchanged -> 9 hits + 1 miss
    const std::size_t where6 = session.text().find("WHERE id = 6)");
    LSP_REQUIRE(where6 != std::string::npos);
    session.applyEdit({{where6 + 11, where6 + 12}, "666"});
    const auto stmtNode2 =
        std::get<std::shared_ptr<const cst::GreenNode>>(session.greenRoot()->children.front());
    const auto a2 = cache.analyzeMultiCteStatement(
        stmtNode2, session.text(), compiler::Dialect::PostgreSQL, langOpts,
        &cat.snapshot, 1, names, lintOpts);
    LSP_REQUIRE(a2.usedEarlyCutoff);
    LSP_REQUIRE(a2.cteCacheHits == 9);
    LSP_REQUIRE(a2.cteCacheMisses == 1);

    // Edit CTE #6's SELECT projection list (WHERE unchanged) -> c1..c5 stay cached (5 hits), c6..c10 recompute (5 misses)
    // Add email to c1..c6? Only c6 selecting email needs email to exist in c5 (or select literal 'tag' as extra)
    const std::size_t sel6 = session.text().find("SELECT id FROM c5 WHERE id = 666");
    LSP_REQUIRE(sel6 != std::string::npos);
    session.applyEdit({{sel6 + 9, sel6 + 9}, ", 'x' AS tag"});
    const auto stmtNode3 =
        std::get<std::shared_ptr<const cst::GreenNode>>(session.greenRoot()->children.front());
    const auto a3 = cache.analyzeMultiCteStatement(
        stmtNode3, session.text(), compiler::Dialect::PostgreSQL, langOpts,
        &cat.snapshot, 1, names, lintOpts);
    LSP_REQUIRE(a3.usedEarlyCutoff);
    LSP_REQUIRE(a3.cteCacheHits == 5);
    LSP_REQUIRE(a3.cteCacheMisses == 5);
  }

  // 2. Oracle Package Body with 5 procedures: edit proc #3 body -> 4 hits, 1 miss
  {
    auto makePkg = [](int p3DeadVal) {
      std::string s = "CREATE OR REPLACE PACKAGE BODY pkg_ops IS\n";
      for (int i = 1; i <= 5; ++i) {
        const int val = (i == 3) ? p3DeadVal : i;
        s += "  PROCEDURE p" + std::to_string(i) + " IS\n"
             "    v_dead NUMBER := " + std::to_string(val) + ";\n"
             "  BEGIN\n"
             "    NULL;\n"
             "  END p" + std::to_string(i) + ";\n";
      }
      s += "END pkg_ops;";
      return s;
    };

    const compiler::NameResolutionContext oraNames{"", "public", compiler::Dialect::Oracle};
    const std::string pkg1 = makePkg(30);
    const auto r1 = cache.analyzeProceduralRoutineCached(
        compiler::Dialect::Oracle, pkg1, langOpts, &cat.snapshot, oraNames, lintOpts);
    LSP_REQUIRE(r1.usedCache);
    LSP_REQUIRE(r1.blockHits == 0);
    LSP_REQUIRE(r1.blockMisses == 5);
    LSP_REQUIRE(r1.diagnostics.size() >= 5);

    const std::string pkg2 = makePkg(333);
    const auto r2 = cache.analyzeProceduralRoutineCached(
        compiler::Dialect::Oracle, pkg2, langOpts, &cat.snapshot, oraNames, lintOpts);
    LSP_REQUIRE(r2.usedCache);
    LSP_REQUIRE(r2.blockHits == 4);
    LSP_REQUIRE(r2.blockMisses == 1);
    LSP_REQUIRE(r2.diagnostics.size() == r1.diagnostics.size());
    for (const auto &d : r2.diagnostics) {
      LSP_REQUIRE(d.range.end <= pkg2.size());
    }
  }
}

void testPhase50LspSchemaMigrationCodeAction() {
  CatalogSetup cat;
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  opts.names = {"", "public", compiler::Dialect::PostgreSQL};
  opts.catalog = cat.snapshot;
  lsp::SqlLspServer server(opts);

  server.handleMessage(
      R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///mig.sql","languageId":"sql","version":1,"text":"SELECT u.id, u.email FROM users u;\n"}}})");

  const auto rAct = server.handleMessage(
      R"({"jsonrpc":"2.0","id":2,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"file:///mig.sql"},"range":{"start":{"line":0,"character":26},"end":{"line":0,"character":31}},"context":{"diagnostics":[]}}})");
  LSP_REQUIRE(rAct.outgoingJsonMessages.size() == 1);
  const std::string &msg = rAct.outgoingJsonMessages[0];
  LSP_REQUIRE(msg.find("\"kind\":\"refactor.rewrite\"") != std::string::npos);
  LSP_REQUIRE(msg.find("ALTER TABLE") != std::string::npos);
  LSP_REQUIRE(msg.find("RENAME TO") != std::string::npos);
}

void testPhase51LspHighlightLinkedEditingAndCodeLens() {
  CatalogSetup cat;
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;
  opts.names = {"", "public", compiler::Dialect::PostgreSQL};
  opts.catalog = cat.snapshot;
  lsp::SqlLspServer server(opts);

  // 1. initialize advertises documentHighlightProvider, linkedEditingRangeProvider, codeLensProvider
  {
    const auto rInit = server.handleMessage(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
    LSP_REQUIRE(rInit.outgoingJsonMessages.size() == 1);
    const std::string &msg = rInit.outgoingJsonMessages[0];
    LSP_REQUIRE(msg.find("\"documentHighlightProvider\":true") != std::string::npos);
    LSP_REQUIRE(msg.find("\"linkedEditingRangeProvider\":true") != std::string::npos);
    LSP_REQUIRE(msg.find("\"codeLensProvider\"") != std::string::npos);
  }

  const std::string sqlJson =
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///p51.sql","languageId":"sql","version":1,"text":"WITH active_users AS (\n  SELECT u.id, u.email FROM users u\n)\nSELECT a.id FROM active_users a;\n"}}})";
  server.handleMessage(sqlJson);

  // 2. documentHighlight on CTE `active_users` (line 0 col 6) returns Declaration (kind 3) + Read (kind 2)
  {
    const auto rHl = server.handleMessage(
        R"({"jsonrpc":"2.0","id":2,"method":"textDocument/documentHighlight","params":{"textDocument":{"uri":"file:///p51.sql"},"position":{"line":0,"character":6}}})");
    LSP_REQUIRE(rHl.outgoingJsonMessages.size() == 1);
    const std::string &msg = rHl.outgoingJsonMessages[0];
    LSP_REQUIRE(msg.find("\"kind\":3") != std::string::npos);
    LSP_REQUIRE(msg.find("\"kind\":2") != std::string::npos);
  }

  // 3. linkedEditingRange on local alias `u` (line 1 col 9 -> `u.id`) returns synchronized ranges; keyword returns null
  {
    const auto rLink = server.handleMessage(
        R"({"jsonrpc":"2.0","id":3,"method":"textDocument/linkedEditingRange","params":{"textDocument":{"uri":"file:///p51.sql"},"position":{"line":1,"character":9}}})");
    LSP_REQUIRE(rLink.outgoingJsonMessages.size() == 1);
    const std::string &msg = rLink.outgoingJsonMessages[0];
    LSP_REQUIRE(msg.find("\"ranges\":[") != std::string::npos);
    LSP_REQUIRE(msg.find("\"wordPattern\"") != std::string::npos);

    const auto rNull = server.handleMessage(
        R"({"jsonrpc":"2.0","id":4,"method":"textDocument/linkedEditingRange","params":{"textDocument":{"uri":"file:///p51.sql"},"position":{"line":1,"character":3}}})");
    LSP_REQUIRE(rNull.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rNull.outgoingJsonMessages[0].find("\"result\":null") != std::string::npos);
  }

  // 4. codeLens returns reference count lens for CTE `active_users`
  {
    const auto rLens = server.handleMessage(
        R"({"jsonrpc":"2.0","id":5,"method":"textDocument/codeLens","params":{"textDocument":{"uri":"file:///p51.sql"}}})");
    LSP_REQUIRE(rLens.outgoingJsonMessages.size() == 1);
    const std::string &msg = rLens.outgoingJsonMessages[0];
    LSP_REQUIRE(msg.find("\"command\":\"quesail.showReferences\"") != std::string::npos);
    LSP_REQUIRE(msg.find("1 reference") != std::string::npos);
    LSP_REQUIRE(msg.find("\"active_users\"") != std::string::npos);
  }
  // 5. P0: textDocument/completion uses doc.cstSession->greenRoot() cached CST fast path.
  {
    const auto rComp = server.handleMessage(
        R"({"jsonrpc":"2.0","id":6,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///p51.sql"},"position":{"line":3,"character":9}}})");
    LSP_REQUIRE(rComp.outgoingJsonMessages.size() == 1);
    const std::string &msg = rComp.outgoingJsonMessages[0];
    LSP_REQUIRE(msg.find("\"items\"") != std::string::npos);
    LSP_REQUIRE(msg.find("\"id\"") != std::string::npos);
  }
  // 6. P1: textDocument/codeAction surfaces CST lint quick-fixes even on malformed SQL.
  {
    server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///cstqf.sql","languageId":"sql","version":1,"text":"SELECT id FROM users WHERE deleted_at = NULL;\n"}}})");
    const auto rAct = server.handleMessage(
        R"({"jsonrpc":"2.0","id":7,"method":"textDocument/codeAction","params":{"textDocument":{"uri":"file:///cstqf.sql"},"range":{"start":{"line":0,"character":38},"end":{"line":0,"character":44}},"context":{"diagnostics":[]}}})");
    LSP_REQUIRE(rAct.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rAct.outgoingJsonMessages[0].find("IS NULL") != std::string::npos);
  }
  // 7. Unused CTE output column emits DiagnosticTag::Unnecessary (tags: [1])
  {
    const auto rOpen = server.handleMessage(
        R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///unused.sql","languageId":"postgresql","version":1,"text":"WITH c AS (SELECT id, email FROM users) SELECT id FROM c;\n"}}})");
    LSP_REQUIRE(rOpen.outgoingJsonMessages.size() == 1);
    LSP_REQUIRE(rOpen.outgoingJsonMessages[0].find("QSQL085") != std::string::npos);
    LSP_REQUIRE(rOpen.outgoingJsonMessages[0].find("\"tags\":[1]") != std::string::npos);
  }
}

} // namespace

int main() {
  testLspLifecycleAndEndpoints();
  testStdioLoopAndSarif();
  testIncrementalCstAutoDdlAndSemanticTokens();
  testPhase38StatementCompilationCacheEarlyCutoff();
  testPhase38LspEarlyCutoffOnIncrementalDidChange();
  testPhase40PrefixStateEarlyCutoff();
  testPhase42LspWorkspacePersistenceLifecycle();
  testPhase44LspLosslessRangeFormatting();
  testPhase46TempTableScriptSchemaDeltaEarlyCutoff();
  testPhase47LspWatchedFilesPrepareRenameAndCallHierarchy();
  testPhase48LspLosslessFullDocumentFormatting();
  testPhase49MultiCteAndRoutineMemberEarlyCutoff();
  testPhase50LspSchemaMigrationCodeAction();
  testPhase51LspHighlightLinkedEditingAndCodeLens();
  std::cout << "quesail-sql-lsp-tests (Phases 34-51) passed\n";
  return 0;
}
