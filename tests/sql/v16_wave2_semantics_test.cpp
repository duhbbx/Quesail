// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include "quesail/sql/compiler/procedural_taint_ai.hpp"
#include "quesail/sql/compiler/semistructured_fd_analysis.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

std::shared_ptr<SqlType> intType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->bits = 32;
  return st;
}

std::shared_ptr<SqlType> textType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

MemoryCatalog makeBaseCatalog() {
  MemoryCatalog cat;

  TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  ColumnDefinition uid{"id", ValueType::Integer, intType(Nullability::NotNull), true};
  ColumnDefinition uname{"name", ValueType::String, textType(Nullability::Nullable), false};
  ColumnDefinition uemail{"email", ValueType::String, textType(Nullability::Nullable), false};
  users.columns = {uid, uname, uemail};
  cat.tables.push_back(users);

  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  ColumnDefinition oid{"id", ValueType::Integer, intType(Nullability::NotNull), true};
  ColumnDefinition ouid{"user_id", ValueType::Integer, intType(Nullability::NotNull), true};
  ColumnDefinition oamt{"amount", ValueType::Integer, intType(Nullability::Nullable), false};
  ColumnDefinition ostat{"status", ValueType::String, textType(Nullability::Nullable), false};
  orders.columns = {oid, ouid, oamt, ostat};
  ForeignKeyDefinition fk;
  fk.name = "fk_orders_user";
  fk.columns = {"user_id"};
  fk.refTable = "users";
  fk.refColumns = {"id"};
  orders.foreignKeys.push_back(fk);
  cat.tables.push_back(orders);

  TableDefinition legacy;
  legacy.name = "legacy_tmp";
  legacy.columns = {ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true}};
  cat.tables.push_back(legacy);

  return cat;
}

void testOverlayCatalog() {
  const MemoryCatalog base = makeBaseCatalog();
  OverlayCatalog overlay(&base, DialectProfile{Dialect::PostgreSQL, SqlExtension::None});

  const std::string script = R"SQL(
CREATE TABLE invoices (
  inv_id INT PRIMARY KEY,
  customer_id INT NOT NULL REFERENCES users(id),
  total NUMERIC
);
ALTER TABLE invoices ADD COLUMN currency VARCHAR(8) NOT NULL;
ALTER TABLE invoices RENAME COLUMN total TO gross_total;
ALTER TABLE users ADD COLUMN tier VARCHAR(16);
DROP TABLE legacy_tmp;
CREATE VIEW v_invoices AS SELECT inv_id, gross_total AS amount FROM invoices;
)SQL";

  const auto muts = overlay.applyScript(script);
  CHECK(muts.size() == 6);
  CHECK(overlay.isDropped("legacy_tmp"));
  CHECK(overlay.overlayTableCount() == 3);

  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;
  LanguageOptions lang;

  // Newly created + altered table resolves cleanly with 0 diagnostics.
  const auto c1 = compile(Dialect::PostgreSQL,
                          "SELECT inv_id, customer_id, gross_total, currency FROM invoices",
                          lang, &overlay, ctx);
  CHECK(c1 && c1->ok());
  CHECK(c1->diagnostics.empty());

  // Base table altered in overlay includes new column `tier`.
  const auto c2 = compile(Dialect::PostgreSQL,
                          "SELECT id, name, tier FROM users",
                          lang, &overlay, ctx);
  CHECK(c2 && c2->ok());
  CHECK(c2->diagnostics.empty());

  // Dropped table is tombstoned.
  CHECK(!overlay.findTable(ctx, {"legacy_tmp"}).has_value());

  // Overlay view resolves.
  const auto vDef = overlay.findTable(ctx, {"v_invoices"});
  CHECK(vDef.has_value() && vDef->kind == ObjectKind::View && vDef->columns.size() == 2);

  std::cout << "[PASS] OverlayCatalog: mutations=" << muts.size()
            << " overlayTables=" << overlay.overlayTableCount() << "\n";
}

void testSemiStructuredAnalysis() {
  const std::string sql = R"SQL(
SELECT JSON_OBJECT('email', 'a@b.com', 'age', 25),
       payload->>'emial',
       payload->>'age'
FROM users
WHERE payload->>'age' > 18
  AND payload->>'age' = 'eighteen';
)SQL";

  const auto res = analyzeSemiStructuredPaths(DialectProfile{Dialect::PostgreSQL, SqlExtension::None}, sql);
  CHECK(res.inferredSchema.size() >= 3);
  bool sawConflict = false;
  bool sawTypo = false;
  for (const auto &iss : res.issues) {
    if (iss.code == "V16_JSON_TYPE_CONFLICT") sawConflict = true;
    if (iss.code == "V16_JSON_PATH_TYPO") sawTypo = true;
  }
  CHECK(sawConflict);
  CHECK(sawTypo);

  const auto mysqlRes = analyzeSemiStructuredPaths(
      DialectProfile{Dialect::MySQL, SqlExtension::None},
      "SELECT JSON_EXTRACT(meta, '$.user.score') FROM events WHERE JSON_EXTRACT(meta, '$.user.score') >= 100");
  CHECK(!mysqlRes.inferredSchema.empty());
  CHECK(mysqlRes.inferredSchema.front().inferredType == ValueType::Integer);

  std::cout << "[PASS] SemiStructured: schemaFields=" << res.inferredSchema.size()
            << " issues=" << res.issues.size() << "\n";
}

void testFunctionalDependencies() {
  const MemoryCatalog cat = makeBaseCatalog();
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  // PK-covered GROUP BY is valid under FD propagation.
  const auto fdOk = analyzeFunctionalDependencies(
      pg, "SELECT u.id, u.name, u.email FROM users u GROUP BY u.id", cat, ctx);
  CHECK(fdOk.onlyFullGroupByValid);

  // Non-PK GROUP BY violates ONLY_FULL_GROUP_BY.
  const auto fdBad = analyzeFunctionalDependencies(
      pg, "SELECT u.id, u.name FROM users u GROUP BY u.email", cat, ctx);
  CHECK(!fdBad.onlyFullGroupByValid);
  CHECK(!fdBad.groupByViolations.empty());

  // LEFT JOIN with WHERE r.status = 'paid' downgrades to INNER JOIN.
  const auto fdNullRej = analyzeFunctionalDependencies(
      pg,
      "SELECT u.id, o.id FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.status = 'paid'",
      cat, ctx);
  CHECK(fdNullRej.outerJoinDowngradableToInner);
  CHECK(fdNullRej.joinFanout == JoinFanoutKind::OneToMany);

  // LEFT JOIN with WHERE o.id IS NULL preserves outer join semantics.
  const auto fdNullKeep = analyzeFunctionalDependencies(
      pg,
      "SELECT u.id FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.id IS NULL",
      cat, ctx);
  CHECK(!fdNullKeep.outerJoinDowngradableToInner);

  // Many-to-one (orders -> users PK) is safe!
  const auto fdN1 = analyzeFunctionalDependencies(
      pg,
      "SELECT o.id, u.name FROM orders o INNER JOIN users u ON o.user_id = u.id",
      cat, ctx);
  CHECK(fdN1.joinFanout == JoinFanoutKind::ManyToOne);

  std::cout << "[PASS] FunctionalDep: fanout=" << joinFanoutKindName(fdN1.joinFanout)
            << " nullReject=" << fdNullRej.nullRejectingPredicates.size() << "\n";
}

void testProceduralTaintAndAi() {
  RvsdgRoutineGraph g;
  g.sourceProfile = DialectProfile{Dialect::Oracle, SqlExtension::None};
  g.routineName = "sp_risky";
  g.headerSql = "CREATE PROCEDURE sp_risky(p_user IN VARCHAR2, p_flag IN NUMBER)";
  g.declarations = {"v_uninit NUMBER", "v_sql VARCHAR2(200)"};

  RvsdgNode openCur;
  openCur.id = 1;
  openCur.kind = RvsdgNodeKind::Simple;
  openCur.text = "OPEN cur_orders;";
  openCur.cursorsOpened = {"cur_orders"};
  openCur.touchesTx = true;

  RvsdgNode useUninit;
  useUninit.id = 2;
  useUninit.kind = RvsdgNodeKind::Simple;
  useUninit.text = "UPDATE orders SET amount = v_uninit WHERE id = 1;";

  RvsdgNode deadIf;
  deadIf.id = 3;
  deadIf.kind = RvsdgNodeKind::Gamma;
  deadIf.condition = "1 = 0";

  RvsdgNode buildSql;
  buildSql.id = 4;
  buildSql.kind = RvsdgNodeKind::Simple;
  buildSql.text = "v_sql := 'SELECT * FROM users WHERE name = ' || p_user;";

  RvsdgNode execSql;
  execSql.id = 5;
  execSql.kind = RvsdgNodeKind::Simple;
  execSql.text = "EXECUTE IMMEDIATE v_sql;";

  RvsdgNode exBody;
  exBody.id = 6;
  exBody.kind = RvsdgNodeKind::Simple;
  exBody.text = "DBMS_OUTPUT.PUT_LINE('err');";

  RvsdgNode tryCatch;
  tryCatch.id = 7;
  tryCatch.kind = RvsdgNodeKind::TryCatch;
  tryCatch.exceptionBranches.push_back(RvsdgExceptionBranch{"OTHERS", {6}});

  g.nodes = {openCur, useUninit, deadIf, buildSql, execSql, exBody, tryCatch};
  g.rootChildren = {1, 2, 3, 4, 5, 7};

  const auto ai = analyzeProceduralRvsdg(g);
  bool sawDead = false, sawUninit = false, sawLeak = false, sawNoRb = false, sawSqli = false;
  for (const auto &f : ai.findings) {
    if (f.kind == ProceduralAiKind::DeadBranch) sawDead = true;
    if (f.kind == ProceduralAiKind::UninitializedVariable) sawUninit = true;
    if (f.kind == ProceduralAiKind::CursorLeak) sawLeak = true;
    if (f.kind == ProceduralAiKind::ExceptionMissingRollback) sawNoRb = true;
    if (f.kind == ProceduralAiKind::DynamicSqlInjectionTaint && f.isSecurityCritical) sawSqli = true;
  }
  CHECK(sawDead);
  CHECK(sawUninit);
  CHECK(sawLeak);
  CHECK(sawNoRb);
  CHECK(sawSqli);

  // Verify sanitized variant avoids SQLi finding.
  g.nodes[3].text = "v_sql := 'SELECT * FROM users WHERE name = ' || QUOTE_LITERAL(p_user);";
  const auto aiSafe = analyzeProceduralRvsdg(g);
  bool sawSqliSafe = false;
  for (const auto &f : aiSafe.findings) {
    if (f.kind == ProceduralAiKind::DynamicSqlInjectionTaint) sawSqliSafe = true;
  }
  CHECK(!sawSqliSafe);

  std::cout << "[PASS] ProceduralAI: findings=" << ai.findings.size()
            << " deadBranches=" << ai.deadBranchCount
            << " leakedCursors=" << ai.liveCursorsAtExit.size() << "\n";
}

} // namespace

int main() {
  testOverlayCatalog();
  testSemiStructuredAnalysis();
  testFunctionalDependencies();
  testProceduralTaintAndAi();
  std::cout << "ALL Wave 2A Semantics tests passed.\n";
  return 0;
}
