#include "quesail/sql/lsp/server.hpp"
#include <cstdio>
#include <cstdlib>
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

} // namespace

int main() {
  testLspLifecycleAndEndpoints();
  testStdioLoopAndSarif();
  std::cout << "quesail-sql-lsp-tests passed\n";
  return 0;
}
