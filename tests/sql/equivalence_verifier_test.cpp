// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/conversion_verifier.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

static std::shared_ptr<SqlType> int32Type(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->unsignedInteger = false;
  st->bits = 32;
  return st;
}

static MemoryCatalog makeCatalog() {
  MemoryCatalog cat;
  TableDefinition t;
  t.database = "testdb";
  t.schema = "public";
  t.name = "orders";
  ColumnDefinition id;
  id.name = "id";
  id.type = ValueType::Integer;
  id.nonNullKnown = true;
  id.sqlType = int32Type(Nullability::NotNull);
  ColumnDefinition amt;
  amt.name = "amt";
  amt.type = ValueType::Integer;
  amt.nonNullKnown = false;
  amt.sqlType = int32Type(Nullability::Nullable);
  ColumnDefinition cid;
  cid.name = "cid";
  cid.type = ValueType::Integer;
  cid.nonNullKnown = false;
  cid.sqlType = int32Type(Nullability::Nullable);
  t.columns = {id, amt, cid};
  cat.tables.push_back(std::move(t));

  TableDefinition c;
  c.database = "testdb";
  c.schema = "public";
  c.name = "customers";
  ColumnDefinition cId;
  cId.name = "id";
  cId.type = ValueType::Integer;
  cId.nonNullKnown = true;
  cId.sqlType = int32Type(Nullability::NotNull);
  ColumnDefinition cName;
  cName.name = "name";
  cName.type = ValueType::String;
  cName.nonNullKnown = false;
  cName.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::VarCharacter, Nullability::Nullable});
  c.columns = {cId, cName};
  cat.tables.push_back(std::move(c));
  return cat;
}

int main() {
  const auto cat = makeCatalog();
  EquivalenceOptions opts;
  opts.names.database = "testdb";
  opts.names.schema = "public";

  // Equivalent expressions
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id, COALESCE(amt, 0) FROM orders",
        Dialect::PostgreSQL,
        "SELECT id, CASE WHEN amt IS NULL THEN 0 ELSE amt END FROM orders",
        &cat, opts);
    if (!v.equivalent()) {
      std::cerr << "case1 status=" << equivalenceStatusName(v.status);
      for (const auto &d : v.diagnostics) std::cerr << " diag=" << d.message;
      if (v.counterexample) std::cerr << " ce=" << v.counterexample->reason << " exp=" << v.counterexample->expectedRow << " act=" << v.counterexample->actualRow;
      std::cerr << "\n";
    }
    assert(v.equivalent());
    assert(v.witnessRowCount > 0);
  }
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt = 1 OR amt = 2",
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt IN (1, 2)",
        &cat, opts);
    assert(v.equivalent());
  }
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id, amt + 0 FROM orders",
        Dialect::PostgreSQL,
        "SELECT id, amt FROM orders",
        &cat, opts);
    assert(v.equivalent());
  }

  // Non-equivalent expressions caught with concrete counterexample
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT COUNT(*) FROM orders",
        Dialect::PostgreSQL,
        "SELECT COUNT(amt) FROM orders",
        &cat, opts);
    assert(v.status == EquivalenceStatus::NotEquivalent);
    assert(v.counterexample.has_value());
  }
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt > 0",
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt >= 0",
        &cat, opts);
    assert(v.status == EquivalenceStatus::NotEquivalent);
    assert(v.counterexample.has_value());
  }
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT o.id FROM orders o INNER JOIN customers c ON o.cid = c.id",
        Dialect::PostgreSQL,
        "SELECT o.id FROM orders o LEFT JOIN customers c ON o.cid = c.id",
        &cat, opts);
    assert(v.status == EquivalenceStatus::NotEquivalent);
    assert(v.counterexample.has_value());
  }

  // Constant-guided boundary witness catches literals outside fixed pool
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt > 42",
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt >= 42",
        &cat, opts);
    assert(v.status == EquivalenceStatus::NotEquivalent);
    assert(v.counterexample.has_value());
  }
  {
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt = 777",
        Dialect::PostgreSQL,
        "SELECT id FROM orders WHERE amt = 778",
        &cat, opts);
    assert(v.status == EquivalenceStatus::NotEquivalent);
    assert(v.counterexample.has_value());
  }
  {
    EquivalenceOptions textOpts = opts;
    textOpts.limits.binaryTextComparison = true;
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL,
        "SELECT id FROM customers WHERE name = 'shipped'",
        Dialect::PostgreSQL,
        "SELECT id FROM customers WHERE name = 'pending'",
        &cat, textOpts);
    assert(v.status == EquivalenceStatus::NotEquivalent);
    assert(v.counterexample.has_value());
  }

  // Phase D-1c: convertAndVerifySql integrates convertSql + verifySqlEquivalence.
  {
    quesail::sql::compiler::ConversionOptions convOpts;
    convOpts.catalog = &cat;
    convOpts.names = opts.names;
    convOpts.preserveCommentsAndLayout = true;
    const auto v = convertAndVerifySql(
        Dialect::PostgreSQL,
        Dialect::PostgreSQL,
        "SELECT id, /* keep */ COALESCE(amt, 0) FROM orders WHERE amt >= 0",
        convOpts, opts);
    assert(v.conversion.ok() && v.conversion.losslessPatched);
    assert(v.conversion.sql.find("/* keep */") != std::string::npos);
    assert(v.verifiedEquivalent == 1 && v.verifiedNotEquivalent == 0);
    assert(v.allVerifiedEquivalent());
  }
  {
    quesail::sql::compiler::ConversionOptions convOpts;
    convOpts.catalog = &cat;
    convOpts.names = opts.names;
    convOpts.enableCanonicalFunctionMatrix = true;
    const auto v = convertAndVerifySql(
        Dialect::PostgreSQL,
        Dialect::SQLite,
        "SELECT id FROM orders WHERE id > 0",
        convOpts, opts);
    assert(v.conversion.ok());
    assert(v.verifiedEquivalent == 1 && v.verifiedNotEquivalent == 0);
    assert(v.allVerifiedEquivalent());
  }
  {
    // P2: SQLite IFNULL/COALESCE local interpreter enables end-to-end equivalence proof.
    quesail::sql::compiler::ConversionOptions convOpts;
    convOpts.catalog = &cat;
    convOpts.names = opts.names;
    convOpts.enableCanonicalFunctionMatrix = true;
    const auto v = convertAndVerifySql(
        Dialect::SQLite,
        Dialect::PostgreSQL,
        "SELECT id, IFNULL(amt, 0) FROM orders WHERE amt >= 0",
        convOpts, opts);
    assert(v.conversion.ok());
    assert(v.verifiedEquivalent == 1 && v.verifiedNotEquivalent == 0);
    assert(v.allVerifiedEquivalent());
  }
  {
    // Non-native interpreter source dialect (MySQL) degrades gracefully to skipped.
    quesail::sql::compiler::ConversionOptions convOpts;
    convOpts.catalog = &cat;
    convOpts.enableCanonicalFunctionMatrix = true;
    convOpts.preserveCommentsAndLayout = true;
    const auto v = convertAndVerifySql(
        Dialect::MySQL,
        Dialect::PostgreSQL,
        "SELECT `id`, /* keep */ IFNULL(`amt`, 0) FROM `orders`",
        convOpts, opts);
    assert(v.conversion.ok() && v.conversion.losslessPatched);
    assert(v.conversion.sql.find("/* keep */") != std::string::npos);
    assert(v.verifiedNotEquivalent == 0 && v.verifiedSkipped == 1);
  }

  std::cout << "quesail-sql-equivalence-verifier passed\n";
  return 0;
}
