// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/pratt_precedence.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cassert>
#include <iostream>
#include <string>

namespace {
using namespace quesail::sql::compiler;
using namespace quesail::sql::cst;

void testBindingPowerTable() {
  const PrattSessionFlags defaultFlags{};
  PrattSessionFlags pipesFlags{};
  pipesFlags.pipesAsConcat = true;

  // Core SQL precedence ordering.
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "OR").lbp == 10);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "AND").lbp == 20);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "LIKE").lbp == 40);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "=").lbp == 50);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "!=").canonicalOp == "<>");
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "+").lbp == 80);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "*").lbp == 90);
  assert(lookupPrefixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, "NOT") == 30);
  assert(lookupPrefixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, "UNARY") == 110);

  // Dynamic MySQL PIPES_AS_CONCAT switches `||` between OR (10) and CONCAT (80).
  const auto mysqlOr = lookupInfixBindingPower({Dialect::MySQL, SqlExtension::None}, defaultFlags, "||");
  assert(mysqlOr.valid() && mysqlOr.lbp == 10 && mysqlOr.canonicalOp == "OR");
  const auto mysqlConcat = lookupInfixBindingPower({Dialect::MySQL, SqlExtension::None}, pipesFlags, "||");
  assert(mysqlConcat.valid() && mysqlConcat.lbp == 80 && mysqlConcat.canonicalOp == "||");

  // Dialect-specific operators.
  assert(lookupInfixBindingPower({Dialect::MySQL, SqlExtension::None}, defaultFlags, "<=>").canonicalOp == "NULL_SAFE_EQUAL");
  assert(lookupInfixBindingPower({Dialect::MySQL, SqlExtension::None}, defaultFlags, "DIV").lbp == 90);
  assert(lookupInfixBindingPower({Dialect::MySQL, SqlExtension::None}, defaultFlags, "XOR").lbp == 15);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "::").lbp == 105);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "@>").lbp == 50);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::None}, defaultFlags, "->>").lbp == 80);
  assert(lookupInfixBindingPower({Dialect::PostgreSQL, SqlExtension::ClickHouse}, defaultFlags, "->").rightAssoc);
  assert(lookupInfixBindingPower({Dialect::SparkSql, SqlExtension::None}, defaultFlags, "||").lbp == 80);
  assert(lookupInfixBindingPower({Dialect::Snowflake, SqlExtension::None}, defaultFlags, "%").lbp == 90);
  std::cout << "  Pratt table lookup OK\n";
}

void testDynamicPipesAsConcatCompileAndEventSink() {
  // Verify live compile respects mysqlPipesAsConcat without breaking parser invariants.
  {
    LanguageOptions opts;
    opts.mysqlPipesAsConcat = false;
    const auto comp = compile(Dialect::MySQL, "SELECT a || b FROM t", opts);
    assert(comp && comp->ok());
  }
  {
    LanguageOptions opts;
    opts.mysqlPipesAsConcat = true;
    const auto comp = compile(Dialect::MySQL, "SELECT a || b FROM t", opts);
    assert(comp && comp->ok());
  }

  // Verify ScopedExprEventSink receives live BinaryExpression/UnaryExpression events.
  {
    CstEventStream stream;
    ScopedExprEventSink guard(&stream);
    assert(currentExprEventSink() == &stream);
    const std::string sql = "SELECT -a + b * c FROM t";
    const auto comp = compile(Dialect::PostgreSQL, sql);
    assert(comp && comp->ok());
    assert(!stream.empty());
    bool sawBinary = false;
    bool sawUnary = false;
    for (const auto &ev : stream.events()) {
      if (ev.kind == CstEventKind::StartNode && ev.syntaxKind == SyntaxKind::BinaryExpression) {
        sawBinary = true;
      }
      if (ev.kind == CstEventKind::StartNode && ev.syntaxKind == SyntaxKind::UnaryExpression) {
        sawUnary = true;
      }
    }
    assert(sawBinary && sawUnary);
  }
  assert(currentExprEventSink() == nullptr);
  std::cout << "  Pratt live compile & ScopedExprEventSink OK\n";
}

} // namespace

int main() {
  testBindingPowerTable();
  testDynamicPipesAsConcatCompileAndEventSink();
  std::cout << "quesail-sql-pratt-precedence passed\n";
  return 0;
}
