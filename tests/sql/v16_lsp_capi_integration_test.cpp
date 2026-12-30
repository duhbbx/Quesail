// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/c_api.h"
#include "quesail/sql/lsp/server.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql;

namespace {

std::shared_ptr<compiler::SqlType> intType(compiler::Nullability n) {
  auto st = std::make_shared<compiler::SqlType>();
  st->family = compiler::TypeFamily::Integer;
  st->nullability = n;
  st->bits = 32;
  return st;
}

std::shared_ptr<compiler::SqlType> textType(compiler::Nullability n) {
  auto st = std::make_shared<compiler::SqlType>();
  st->family = compiler::TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

lsp::LspServerOptions makeServerOptions() {
  lsp::LspServerOptions opts;
  opts.defaultDialect = compiler::Dialect::PostgreSQL;

  compiler::TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  users.columns = {
      compiler::ColumnDefinition{"id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
      compiler::ColumnDefinition{"name", compiler::ValueType::String, textType(compiler::Nullability::Nullable), false},
      compiler::ColumnDefinition{"email", compiler::ValueType::String, textType(compiler::Nullability::Nullable), false},
  };
  opts.catalog.tables.push_back(users);

  compiler::TableDefinition products;
  products.name = "products";
  products.primaryKeyKnown = true;
  products.primaryKey = {"id"};
  products.columns = {
      compiler::ColumnDefinition{"id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
      compiler::ColumnDefinition{"title", compiler::ValueType::String, textType(compiler::Nullability::Nullable), false},
  };
  opts.catalog.tables.push_back(products);

  compiler::TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      compiler::ColumnDefinition{"id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
      compiler::ColumnDefinition{"user_id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
      compiler::ColumnDefinition{"amount", compiler::ValueType::Integer, intType(compiler::Nullability::Nullable), false},
      compiler::ColumnDefinition{"created_at", compiler::ValueType::String, textType(compiler::Nullability::Nullable), false},
  };
  compiler::ForeignKeyDefinition fkUser;
  fkUser.columns = {"user_id"};
  fkUser.refTable = "users";
  fkUser.refColumns = {"id"};
  orders.foreignKeys.push_back(fkUser);
  opts.catalog.tables.push_back(orders);

  compiler::TableDefinition items;
  items.name = "order_items";
  items.primaryKeyKnown = true;
  items.primaryKey = {"id"};
  items.columns = {
      compiler::ColumnDefinition{"id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
      compiler::ColumnDefinition{"order_id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
      compiler::ColumnDefinition{"product_id", compiler::ValueType::Integer, intType(compiler::Nullability::NotNull), true},
  };
  compiler::ForeignKeyDefinition fkOrder;
  fkOrder.columns = {"order_id"};
  fkOrder.refTable = "orders";
  fkOrder.refColumns = {"id"};
  compiler::ForeignKeyDefinition fkProd;
  fkProd.columns = {"product_id"};
  fkProd.refTable = "products";
  fkProd.refColumns = {"id"};
  items.foreignKeys = {fkOrder, fkProd};
  opts.catalog.tables.push_back(items);

  return opts;
}

std::string invokeStr(const char *op, const char *json) {
  char *raw = quesail_sql_invoke(op, json);
  CHECK(raw != nullptr);
  std::string out(raw);
  quesail_sql_free(raw);
  return out;
}

void testLspV16Integration() {
  lsp::SqlLspServer srv(makeServerOptions());

  // 1. OverlayCatalog + AI validator resolves uncommitted DDL cleanly.
  srv.openOrUpdateDocument(
      "file:///draft.sql",
      compiler::Dialect::PostgreSQL,
      1,
      "CREATE TABLE draft_metrics (id INT PRIMARY KEY, score INT);\n"
      "ALTER TABLE draft_metrics ADD COLUMN tag VARCHAR(16);\n");
  const auto aiOk = srv.validateAiSql("file:///draft.sql", "SELECT id, score, tag FROM draft_metrics");
  CHECK(aiOk.valid);
  const auto aiFix = srv.validateAiSql("file:///draft.sql", "SELECT usr_id, amnt FROM orders");
  CHECK(aiFix.autoRepaired && aiFix.repairedSql == "SELECT user_id, amount FROM orders");

  // 2. Postfix completion (.sel) & multi-hop FK JOIN completion.
  srv.openOrUpdateDocument("file:///post.sql", compiler::Dialect::PostgreSQL, 1, "orders.sel");
  const auto postComp = srv.completeAt("file:///post.sql", 10);
  CHECK(!postComp.items.empty() && postComp.items.front().insertText == "SELECT * FROM orders");

  srv.openOrUpdateDocument("file:///join.sql", compiler::Dialect::PostgreSQL, 1, "SELECT * FROM orders JOIN ");
  const auto joinComp = srv.completeAt("file:///join.sql", 26);
  bool sawFkUsers = false, sawFkProducts = false;
  for (const auto &it : joinComp.items) {
    if (it.label == "FK JOIN users") sawFkUsers = true;
    if (it.label == "FK JOIN products") sawFkProducts = true;
  }
  CHECK(sawFkUsers && sawFkProducts);

  // 3. Diagnostics: deep semantic lint + JSON conflict + Inlay Hints.
  srv.openOrUpdateDocument(
      "file:///diag.sql",
      compiler::Dialect::MySQL,
      1,
      "SELECT id FROM orders WHERE YEAR(created_at) = 2025 AND payload->>'age' > 10 AND payload->>'age' = 'ten'");
  const auto bundle = srv.diagnosticsAndFixes("file:///diag.sql", true);
  bool sawSarg = false, sawJsonConflict = false;
  for (const auto &d : bundle.diagnostics) {
    if (d.ruleId == "V16_LINT_NONSARGABLE_RANGE") sawSarg = true;
    if (d.ruleId == "V16_JSON_TYPE_CONFLICT") sawJsonConflict = true;
  }
  CHECK(sawSarg && sawJsonConflict);

  srv.openOrUpdateDocument(
      "file:///hints.sql",
      compiler::Dialect::PostgreSQL,
      1,
      "INSERT INTO users VALUES (1, 'Alice', 'a@b.com');");
  const auto hintsBundle = srv.diagnosticsAndFixes("file:///hints.sql", false);
  bool sawIdHint = false;
  for (const auto &h : hintsBundle.inlayHints) {
    if (h.label.rfind("id:", 0) == 0) sawIdHint = true;
  }
  CHECK(sawIdHint);

  // 4. Dirty-range formatting preserves untouched statements byte-for-byte.
  const std::string multi = "select   a,b   from   untouched_one;\nselect   id,amount   from   dirty_two where id=1;\n";
  const std::size_t pos = multi.find("dirty_two");
  srv.openOrUpdateDocument("file:///fmt.sql", compiler::Dialect::PostgreSQL, 1, multi);
  const std::string fmtOut = srv.formatDirtyRanges("file:///fmt.sql", {compiler::SourceRange{pos, pos + 9}});
  CHECK(fmtOut.find("select   a,b   from   untouched_one;") != std::string::npos);
  CHECK(fmtOut.find("SELECT") != std::string::npos);

  // 5. Counterexample equivalence proof.
  const auto eq = srv.checkEquivalenceWithWitness(
      "file:///diag.sql", "SELECT COUNT(*) FROM orders", "SELECT COUNT(amount) FROM orders");
  CHECK(eq.verdict.provenNotEquivalent() && eq.counterexample.found);

  // 6. Pattern DSL lint.
  srv.openOrUpdateDocument("file:///dsl.sql", compiler::Dialect::PostgreSQL, 1, "SELECT NVL(amount, 0) FROM orders");
  const auto dslDiags = srv.lintWithPatternDsl(
      "file:///dsl.sql",
      "rule no-nvl\ntitle: Use COALESCE\npattern: NVL($A, $B)\nrewrite: COALESCE($A, $B)\n");
  CHECK(dslDiags.size() == 1 && dslDiags[0].ruleId == "no-nvl");

  std::cout << "[PASS] LSP v16 integration (overlay, postfix, FK JOIN, lint, JSON, hints, dirty format, counterexample, DSL)\n";
}

void testCApiV16Ops() {
  const char *catJson = R"JSON(
    "catalog": {
      "tables": [
        {"name": "users", "primaryKey": ["id"], "columns": [{"name": "id", "type": "int", "nullable": false}]},
        {"name": "orders", "primaryKey": ["id"], "columns": [{"name": "id", "type": "int", "nullable": false}, {"name": "user_id", "type": "int", "nullable": false}, {"name": "amount", "type": "int", "nullable": true}, {"name": "created_at", "type": "varchar", "nullable": true}], "foreignKeys": [{"columns": ["user_id"], "refTable": "users", "refColumns": ["id"]}]}
      ]
    }
  )JSON";

  const std::string aiResp = invokeStr(
      "validate_ai_sql",
      (std::string(R"({"dialect":"postgresql","sql":"SELECT usr_id, amnt FROM orders",)") + catJson + "}").c_str());
  CHECK(aiResp.find(R"("autoRepaired":true)") != std::string::npos);
  CHECK(aiResp.find("SELECT user_id, amount FROM orders") != std::string::npos);

  const std::string eqResp = invokeStr(
      "check_equivalence",
      (std::string(R"({"dialect":"postgresql","lhsSql":"SELECT COUNT(*) FROM orders","rhsSql":"SELECT COUNT(amount) FROM orders",)") + catJson + "}").c_str());
  CHECK(eqResp.find(R"("found":true)") != std::string::npos);
  CHECK(eqResp.find("proven_not_equivalent") != std::string::npos);

  const std::string lintResp = invokeStr(
      "deep_lint",
      (std::string(R"({"dialect":"mysql","sql":"SELECT NVL(amount, 0) FROM orders WHERE YEAR(created_at) = 2025","patternDsl":"rule no-nvl\npattern: NVL($A, $B)\nrewrite: COALESCE($A, $B)\n",)") + catJson + "}").c_str());
  CHECK(lintResp.find("V16_LINT_NONSARGABLE_RANGE") != std::string::npos);
  CHECK(lintResp.find("no-nvl") != std::string::npos);

  const std::string styleResp = invokeStr(
      "infer_format_style",
      R"({"dialect":"postgresql","samples":["select\n    id\n    , name\nfrom users\nwhere id = 1;\n"]})");
  CHECK(styleResp.find(R"("ok":true)") != std::string::npos);
  CHECK(styleResp.find("styleJson") != std::string::npos);

  const std::string fkResp = invokeStr(
      "fk_join_suggestions",
      (std::string(R"({"dialect":"postgresql","sql":"SELECT * FROM orders",)") + catJson + "}").c_str());
  CHECK(fkResp.find(R"("targetTable":"users")") != std::string::npos);

  const std::string fmtResp = invokeStr(
      "dirty_format",
      R"({"dialect":"postgresql","sql":"select a,b from keep_one;\nselect id,amount from fmt_two where id=1;\n","dirtyRanges":[{"begin":42,"end":49}]})");
  CHECK(fmtResp.find("select a,b from keep_one;") != std::string::npos);
  CHECK(fmtResp.find(R"("formattedStatementCount":1)") != std::string::npos);

  std::cout << "[PASS] C API v16 ops (6/6 verified via quesail_sql_invoke)\n";
}

} // namespace

int main() {
  testLspV16Integration();
  testCApiV16Ops();
  std::cout << "ALL v16 LSP + C API integration tests passed.\n";
  return 0;
}
