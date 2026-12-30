// SPDX-License-Identifier: Apache-2.0
#include "quesail/sql/compiler/speculative_fork.hpp"
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <cassert>
#include <iostream>
#include <vector>

using namespace quesail::sql::compiler;

static Token mk(TokenKind kind, const char *val) {
  Token t;
  t.kind = kind;
  t.value = val;
  return t;
}

int main() {
  SpeculativeForkEngine fork;

  // 1. T-SQL semicolon-less implicit statement boundaries
  const std::vector<Token> tsqlTokens = {
      mk(TokenKind::Word, "UPDATE"), mk(TokenKind::Word, "dbo"), mk(TokenKind::Symbol, "."), mk(TokenKind::Word, "demo"),
      mk(TokenKind::Word, "SET"), mk(TokenKind::Word, "name"), mk(TokenKind::Symbol, "="), mk(TokenKind::String, "x"),
      mk(TokenKind::Word, "WHERE"), mk(TokenKind::Word, "id"), mk(TokenKind::Symbol, "="), mk(TokenKind::Number, "1"),
      mk(TokenKind::Word, "SELECT"), mk(TokenKind::Word, "id"), mk(TokenKind::Symbol, ","), mk(TokenKind::Word, "name"),
      mk(TokenKind::Word, "FROM"), mk(TokenKind::Word, "dbo"), mk(TokenKind::Symbol, "."), mk(TokenKind::Word, "demo"),
      mk(TokenKind::End, ""),
  };
  const auto bounds = fork.findTSqlImplicitBoundaries(tsqlTokens);
  assert(bounds.size() == 2);
  assert(bounds[0] == 0);
  assert(bounds[1] == 12);

  // INSERT ... SELECT must stay a single statement
  const std::vector<Token> insSelTokens = {
      mk(TokenKind::Word, "INSERT"), mk(TokenKind::Word, "INTO"), mk(TokenKind::Word, "t1"),
      mk(TokenKind::Word, "SELECT"), mk(TokenKind::Word, "id"), mk(TokenKind::Word, "FROM"), mk(TokenKind::Word, "t2"),
      mk(TokenKind::End, ""),
  };
  fork.clear();
  const auto insBounds = fork.findTSqlImplicitBoundaries(insSelTokens);
  assert(insBounds.size() == 1);

  // 2. PostgreSQL `::type(10,2)[]` cast probe + memoization check
  const std::vector<Token> pgTokens = {
      mk(TokenKind::Word, "amount"),
      mk(TokenKind::Symbol, "::"),
      mk(TokenKind::Word, "numeric"),
      mk(TokenKind::Symbol, "("),
      mk(TokenKind::Number, "10"),
      mk(TokenKind::Symbol, ","),
      mk(TokenKind::Number, "2"),
      mk(TokenKind::Symbol, ")"),
      mk(TokenKind::Symbol, "["),
      mk(TokenKind::Symbol, "]"),
      mk(TokenKind::End, ""),
  };
  fork.clear();
  const auto cast1 = fork.probe(Dialect::PostgreSQL, pgTokens, 1, SpeculativeForkKind::PostgresTypeCastVsOperator);
  assert(cast1.matched && cast1.endToken == 10 && !cast1.memoHit);
  const auto cast2 = fork.probe(Dialect::PostgreSQL, pgTokens, 1, SpeculativeForkKind::PostgresTypeCastVsOperator);
  assert(cast2.matched && cast2.memoHit);

  // 3. Snowflake semi-structured path chain: payload:user.items[0]:price::NUMBER
  const std::vector<Token> sfTokens = {
      mk(TokenKind::Word, "payload"),
      mk(TokenKind::Symbol, ":"), mk(TokenKind::Word, "user"),
      mk(TokenKind::Symbol, "."), mk(TokenKind::Word, "items"),
      mk(TokenKind::Symbol, "["), mk(TokenKind::Number, "0"), mk(TokenKind::Symbol, "]"),
      mk(TokenKind::Symbol, ":"), mk(TokenKind::Word, "price"),
      mk(TokenKind::Symbol, "::"), mk(TokenKind::Word, "NUMBER"),
      mk(TokenKind::End, ""),
  };
  const auto sf = fork.probe(Dialect::Snowflake, sfTokens, 0, SpeculativeForkKind::SemiStructuredPathChain);
  assert(sf.matched && sf.endToken == sfTokens.size() - 1);

  // 4. Micro-grammar DDL schema 4-in-1 check (new CREATE SCHEMA / SEQUENCE / SYNONYM)
  const auto nextKws = expectedKeywordsForSchemaPrefix({"CREATE"});
  bool hasSchema = false, hasSeq = false, hasSyn = false;
  for (const auto kw : nextKws) {
    if (kw == "SCHEMA") hasSchema = true;
    if (kw == "SEQUENCE") hasSeq = true;
    if (kw == "SYNONYM") hasSyn = true;
  }
  assert(hasSchema && hasSeq && hasSyn);

  const auto synDump = dumpDialectAstBySchema("CreateSynonym", {{"name", "s1"}, {"target", "dbo.t1"}});
  assert(synDump.ok && !synDump.dump.empty());
  const auto synPrint = printDialectAstBySchema("CreateSynonym", {{"name", "s1"}, {"target", "dbo.t1"}}, Dialect::Oracle);
  assert(synPrint.ok && synPrint.sql.find("SYNONYM") != std::string::npos);

  // 5. Verify new DDL statements compile cleanly via PostgreSQL compiler
  LanguageOptions opts;
  const std::vector<std::string> ddlSamples = {
      "CREATE SCHEMA IF NOT EXISTS analytics;",
      "DROP SCHEMA IF EXISTS analytics CASCADE;",
      "CREATE SEQUENCE IF NOT EXISTS order_seq START WITH 100 INCREMENT BY 1;",
      "DROP SEQUENCE IF EXISTS order_seq CASCADE;",
  };
  for (const auto &sql : ddlSamples) {
    const auto comp = compile(Dialect::PostgreSQL, sql, opts);
    assert(comp && comp->ok());
  }

  std::cout << "[v16-1C] createNextKeywords=" << nextKws.size()
            << " probes=" << fork.stats().probes
            << " memoHits=" << fork.stats().memoHits
            << " tokensInspected=" << fork.stats().totalTokensInspected
            << "\n";
  return 0;
}
