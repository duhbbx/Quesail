// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/lsp/server.hpp"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace lsp = quesail::sql::lsp;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

std::string frame(const std::string &json) {
  return "Content-Length: " + std::to_string(json.size()) + "\r\n\r\n" + json;
}

} // namespace

int main() {
  std::stringstream in;
  std::stringstream out;

  in << frame(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"capabilities":{}}})");
  in << frame(R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///ci_check.sql","languageId":"sql","version":1,"text":"SELECT * FROM orders WHERE YEAR(created_at) = 2025;"}}})");
  in << frame(R"({"jsonrpc":"2.0","id":2,"method":"shutdown","params":null})");
  in << frame(R"({"jsonrpc":"2.0","method":"exit","params":null})");

  lsp::LspServerOptions opts;
  opts.defaultDialect = quesail::sql::compiler::Dialect::MySQL;
  lsp::SqlLspServer server(opts);
  const int code = server.runStdioLoop(in, out);
  require(code == 0, "expected stdio LSP loop exit code 0");

  std::string payload;
  bool sawInitResult = false;
  bool sawPublishDiag = false;
  bool sawNonSargable = false;
  while (lsp::SqlLspServer::readFramedMessage(out, payload)) {
    if (payload.find("\"id\":1") != std::string::npos && payload.find("\"capabilities\"") != std::string::npos) {
      sawInitResult = true;
    }
    if (payload.find("textDocument/publishDiagnostics") != std::string::npos) {
      sawPublishDiag = true;
      if (payload.find("V16_LINT_NONSARGABLE_RANGE") != std::string::npos ||
          payload.find("YEAR(") != std::string::npos ||
          payload.find("SARGable") != std::string::npos) {
        sawNonSargable = true;
      }
    }
  }
  require(sawInitResult, "expected JSON-RPC initialize response");
  require(sawPublishDiag, "expected textDocument/publishDiagnostics notification");
  require(sawNonSargable, "expected V16_LINT_NONSARGABLE_RANGE diagnostic over stdio LSP");
  std::cout << "[PASS] stdio JSON-RPC LSP handshake + v16 deep lint publishDiagnostics verified.\n";
  return 0;
}
