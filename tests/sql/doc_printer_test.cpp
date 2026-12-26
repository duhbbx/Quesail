// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/doc_printer.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;

int main() {
  const std::string sql =
      "SELECT u.id, u.email, u.status, o.total FROM users u "
      "LEFT JOIN orders o ON o.user_id = u.id "
      "WHERE u.status = 'active' AND o.total > 100 "
      "ORDER BY o.total DESC LIMIT 20 OFFSET 40";
  const auto comp = compile(Dialect::PostgreSQL, sql);
  assert(comp != nullptr && comp->syntaxValid && !comp->model.queries.empty());

  // Narrow width (40 cols) forces clean multi-line wrapping
  DocPrintOptions narrow;
  narrow.layout.columnLimit = 40;
  const std::string narrowOut = printQueryWithDocIr(comp->model, {Dialect::PostgreSQL, SqlExtension::None}, narrow);
  assert(narrowOut.find('\n') != std::string::npos);
  assert(narrowOut.find("LIMIT 20") != std::string::npos);
  assert(narrowOut.find("OFFSET 40") != std::string::npos);
  const auto reNarrow = compile(Dialect::PostgreSQL, narrowOut);
  assert(reNarrow != nullptr && reNarrow->syntaxValid);

  // Wide width (200 cols) produces compact single-line output
  DocPrintOptions wide;
  wide.layout.columnLimit = 200;
  const std::string wideOut = printQueryWithDocIr(comp->model, {Dialect::PostgreSQL, SqlExtension::None}, wide);
  assert(wideOut.find('\n') == std::string::npos);

  // Target Oracle dialect adapts pagination automatically via DialectSpec
  const std::string oracleOut = printQueryWithDocIr(comp->model, {Dialect::Oracle, SqlExtension::None}, wide);
  assert(oracleOut.find("OFFSET 40 ROWS") != std::string::npos);
  assert(oracleOut.find("FETCH NEXT 20 ROWS ONLY") != std::string::npos);

  std::cout << "quesail-sql-doc-printer passed\n";
  return 0;
}
