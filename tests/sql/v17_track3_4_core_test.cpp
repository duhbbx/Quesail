// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/compiler/parser_symbol_index.hpp"
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/optimizer/smt_arithmetic_solver.hpp"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

std::shared_ptr<sc::SqlType> makeType(sc::TypeFamily fam, sc::Nullability n) {
  auto st = std::make_shared<sc::SqlType>();
  st->family = fam;
  st->nullability = n;
  return st;
}

void testTrack3SymbolIndexAndParserBench() {
  const auto selId = sc::lookupStaticParserSymbol("SELECT");
  require(selId != sc::kDynamicParserSymId, "SELECT must have static SymbolId");
  require(sc::lookupFoldedParserSymbol("select") == selId, "case-folded 'select' must match SELECT");
  require(sc::lookupFoldedParserSymbol("SeLeCt") == selId, "mixed-case 'SeLeCt' must match SELECT");
  require(sc::lookupStaticParserSymbol("NONEXISTENT_KW_XYZ") == sc::kDynamicParserSymId,
          "unknown keyword must return 0");
  require(sc::asciiEqualUpperSpan("WhErE", "WHERE"), "asciiEqualUpperSpan must match");

  sc::Token t1; t1.kind = sc::TokenKind::Word; t1.value = "select";
  sc::Token t2; t2.kind = sc::TokenKind::Symbol; t2.value = "::";
  sc::Token t3; t3.kind = sc::TokenKind::Word; t3.value = "user_col";
  const std::vector<sc::Token> toks{t1, t2, t3};
  sc::ParserTokenIndex idx;
  idx.build(toks);
  require(idx.matchesAt(0, toks[0], "SELECT"), "index must match SELECT");
  require(!idx.matchesAt(0, toks[0], "FROM"), "index must reject FROM");
  require(idx.matchesAt(1, toks[1], "::"), "index must match ::");
  require(idx.isReserved(0), "SELECT must be marked reserved");
  require(!idx.isReserved(2), "user_col must not be marked reserved");

  // Benchmark 1,500 parses including malformed SQL drafts.
  const std::string qOk =
      "SELECT o.id, o.amount, u.name FROM orders o "
      "INNER JOIN users u ON o.user_id = u.id "
      "WHERE o.amount >= 10 AND o.status = 'paid' ORDER BY o.id DESC LIMIT 50;";
  const std::string qBad = "SELECT , FROM orders WHERE amount = ;";
  const auto t0 = std::chrono::steady_clock::now();
  std::size_t okCount = 0;
  for (int i = 0; i < 1000; ++i) {
    auto c = sc::compile(sc::Dialect::PostgreSQL, (i % 5 == 0) ? qBad : qOk);
    if (c && c->ok()) ++okCount;
  }
  const auto t1End = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(t1End - t0).count();
  require(okCount == 800, "expected 800/1000 clean parses and 200 recovered malformed parses");
  std::cout << "[PASS] Track 3 ParserTokenIndex + failAt bench: 1000 parses in "
            << ms << " ms (ok=" << okCount << ")\n";
}

void testTrack4AMigrationSafetyProver() {
  sc::MemoryCatalog cat;
  sc::TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  users.columns = {
      sc::ColumnDefinition{"id", sc::ValueType::Integer, makeType(sc::TypeFamily::Integer, sc::Nullability::NotNull), true},
      sc::ColumnDefinition{"email", sc::ValueType::String, makeType(sc::TypeFamily::VarCharacter, sc::Nullability::Nullable), false},
  };
  sc::TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      sc::ColumnDefinition{"id", sc::ValueType::Integer, makeType(sc::TypeFamily::Integer, sc::Nullability::NotNull), true},
      sc::ColumnDefinition{"user_id", sc::ValueType::Integer, makeType(sc::TypeFamily::Integer, sc::Nullability::NotNull), true},
  };
  sc::ForeignKeyDefinition fk;
  fk.name = "fk_orders_user";
  fk.columns = {"user_id"};
  fk.refTable = "users";
  fk.refColumns = {"id"};
  orders.foreignKeys.push_back(fk);
  cat.tables = {users, orders};

  const sc::DialectProfile pg{sc::Dialect::PostgreSQL, sc::SqlExtension::None};

  // Case 1: Safe, zero-downtime, round-trip reversible migration.
  const std::string safeSql =
      "CREATE TABLE audit_logs (id BIGINT NOT NULL);\n"
      "ALTER TABLE users ADD COLUMN nickname VARCHAR(64) DEFAULT '';\n"
      "CREATE INDEX CONCURRENTLY idx_audit_id ON audit_logs (id);\n";
  const auto safeRep = opt::proveMigrationSafety(pg, safeSql, &cat);
  require(safeRep.zeroDowntimeSafe, "safe migration must be zeroDowntimeSafe");
  require(safeRep.reversible, "safe migration must be reversible");
  require(safeRep.roundTripEquivalent, "safe migration Up+Down must round-trip cleanly");
  require(safeRep.roundTripDiffs.empty(), "safe migration must have no round-trip diffs");

  // Case 2: Unsafe migration covering all hazards.
  opt::MigrationSafetyOptions opts;
  opts.existingViews.push_back({"v_active_users", "SELECT id, email FROM users"});
  const std::string unsafeSql =
      "ALTER TABLE users ADD COLUMN tenant_id BIGINT NOT NULL;\n"
      "CREATE INDEX idx_users_email ON users (email);\n"
      "ALTER TABLE users ALTER COLUMN email TYPE TEXT;\n"
      "DROP TABLE users;\n";
  const auto unsafeRep = opt::proveMigrationSafety(pg, unsafeSql, &cat, opts);
  require(!unsafeRep.zeroDowntimeSafe, "unsafe migration must not be zeroDowntimeSafe");
  require(!unsafeRep.reversible, "unsafe migration with DROP TABLE must not be reversible");
  auto hasCode = [&](const std::string &code) {
    for (const auto &h : unsafeRep.hazards) if (h.code == code) return true;
    return false;
  };
  require(hasCode("MIG_NOT_NULL_NO_DEFAULT"), "must flag NOT NULL without DEFAULT");
  require(hasCode("MIG_INDEX_BLOCKING_LOCK"), "must flag PG CREATE INDEX without CONCURRENTLY");
  require(hasCode("MIG_LOCK_REWRITE_ALTER_TYPE"), "must flag PG ALTER COLUMN TYPE rewrite");
  require(hasCode("MIG_DESTRUCTIVE_DROP"), "must flag DROP TABLE");
  require(hasCode("MIG_BROKEN_DOWNSTREAM_FK"), "must flag broken downstream FK");
  require(hasCode("MIG_BROKEN_DOWNSTREAM_VIEW"), "must flag broken downstream View");

  std::cout << "[PASS] Track 4A MigrationSafetyProver: safeRoundTrip=" << safeRep.roundTripEquivalent
            << " unsafeHazards=" << unsafeRep.hazards.size()
            << " downStmts=" << safeRep.downMigrationStatements.size() << "\n";
}

void testTrack4BSmtSolverAndIntegration() {
  // 1. BETWEEN 6 AND 9 vs > 5 AND < 10: INT equivalent, DECIMAL non-equivalent!
  const auto intEq = opt::checkPredicateEquivalenceSmt(
      "a BETWEEN 6 AND 9", "a > 5 AND a < 10",
      {{"a", opt::SmtDomainKind::Integer, false}});
  require(intEq.status == opt::SmtStatus::ProvenEquivalent, "INT: BETWEEN 6..9 == (>5 AND <10)");

  const auto decNe = opt::checkPredicateEquivalenceSmt(
      "a BETWEEN 6 AND 9", "a > 5 AND a < 10",
      {{"a", opt::SmtDomainKind::Real, false}});
  require(decNe.status == opt::SmtStatus::ProvenNotEquivalent, "REAL: BETWEEN 6..9 != (>5 AND <10)");
  require(!decNe.witnessAssignment.empty(), "REAL witness must be present");

  // 2. Linear arithmetic shift: x + 10 > 20 vs x > 10
  const auto shiftEq = opt::checkPredicateEquivalenceSmt(
      "x + 10 > 20", "x > 10",
      {{"x", opt::SmtDomainKind::Integer, true}});
  require(shiftEq.status == opt::SmtStatus::ProvenEquivalent, "x + 10 > 20 == x > 10");

  // 3. Transitive cycle UNSAT: x > y AND y > z AND z >= x
  require(opt::isPredicateUnsatisfiableSmt(
              "x > y AND y > z AND z >= x",
              {{"x", opt::SmtDomainKind::Integer, true},
               {"y", opt::SmtDomainKind::Integer, true},
               {"z", opt::SmtDomainKind::Integer, true}}),
          "transitive cycle must be UNSAT");

  // 4. 3VL NULL trap: (x = 1 OR x <> 1) vs (1 = 1)
  const auto nnEq = opt::checkPredicateEquivalenceSmt(
      "x = 1 OR x <> 1", "1 = 1",
      {{"x", opt::SmtDomainKind::Integer, false}});
  require(nnEq.status == opt::SmtStatus::ProvenEquivalent, "NOT NULL: (x=1 OR x<>1) == TRUE");

  const auto nullNe = opt::checkPredicateEquivalenceSmt(
      "x = 1 OR x <> 1", "1 = 1",
      {{"x", opt::SmtDomainKind::Integer, true}});
  require(nullNe.status == opt::SmtStatus::ProvenNotEquivalent, "NULLABLE: (x=1 OR x<>1) != TRUE");
  require(nullNe.witnessAssignment.size() == 1 && nullNe.witnessAssignment[0].second.isNull,
          "NULLABLE witness must assign x = NULL");

  // 5. CASE WHEN lifting
  const auto caseEq = opt::checkPredicateEquivalenceSmt(
      "CASE WHEN x >= 10 THEN 1 ELSE 0 END = 1", "x > 9",
      {{"x", opt::SmtDomainKind::Integer, false}});
  require(caseEq.status == opt::SmtStatus::ProvenEquivalent, "INT CASE WHEN >=10 == >9");

  const auto caseNe = opt::checkPredicateEquivalenceSmt(
      "CASE WHEN x >= 10 THEN 1 ELSE 0 END = 1", "x > 9",
      {{"x", opt::SmtDomainKind::Real, false}});
  require(caseNe.status == opt::SmtStatus::ProvenNotEquivalent, "REAL CASE WHEN >=10 != >9");

  // 6. End-to-end counterexample_generator integration with DECIMAL column
  sc::MemoryCatalog cat;
  sc::TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      sc::ColumnDefinition{"id", sc::ValueType::Integer, makeType(sc::TypeFamily::Integer, sc::Nullability::NotNull), true},
      sc::ColumnDefinition{"amount", sc::ValueType::Decimal, makeType(sc::TypeFamily::Decimal, sc::Nullability::NotNull), true},
  };
  cat.tables.push_back(orders);
  sc::NameResolutionContext ctx;
  ctx.dialect = sc::Dialect::PostgreSQL;
  const auto e2e = opt::checkEquivalenceWithCounterexample(
      sc::DialectProfile{sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      "SELECT id FROM orders WHERE amount BETWEEN 6 AND 9",
      "SELECT id FROM orders WHERE amount > 5 AND amount < 10",
      cat, ctx);
  require(e2e.counterexample.found && e2e.counterexample.divergenceCategory == "smt_predicate_divergence",
          "e2e counterexample_generator must use SMT witness on DECIMAL range divergence");

  std::cout << "[PASS] Track 4B SMT Solver + e2e: " << decNe.explanation << "\n";
}

} // namespace

int main() {
  testTrack3SymbolIndexAndParserBench();
  testTrack4AMigrationSafetyProver();
  testTrack4BSmtSolverAndIntegration();
  std::cout << "All v17 Wave A core checks passed.\n";
  return 0;
}
