// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/rewrite_rule_dsl.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

static MemoryCatalog makeCatalog() {
  MemoryCatalog cat;
  TableDefinition t;
  t.name = "USERS";
  ColumnDefinition id;
  id.name = "ID";
  id.type = ValueType::Integer;
  id.nonNullKnown = true;
  id.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::Integer, Nullability::NotNull});
  ColumnDefinition name;
  name.name = "NAME";
  name.type = ValueType::String;
  name.nonNullKnown = false;
  name.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::VarCharacter, Nullability::Nullable});
  ColumnDefinition nickname;
  nickname.name = "NICKNAME";
  nickname.type = ValueType::String;
  nickname.nonNullKnown = true;
  nickname.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::VarCharacter, Nullability::NotNull});
  t.columns = {id, name, nickname};
  cat.tables.push_back(std::move(t));
  return cat;
}

int main() {
  const auto cat = makeCatalog();

  // Parse fidelity + where guard JSON
  RewriteRulePack pack;
  std::string err;
  const char *json = R"json({
    "name": "typed-test",
    "version": "1.0",
    "rules": [
      {
        "id": "safe-nvl-nonnull",
        "title": "NVL on NOT NULL string",
        "sourceDialects": ["oracle"],
        "targetDialects": ["postgresql"],
        "priority": 10,
        "matchKind": "function_call",
        "fidelity": "semantic_diff",
        "where": {
          "minArgs": 2,
          "maxArgs": 2,
          "argTypes": ["string"],
          "nonNullArgs": [0],
          "emptyStringIsNull": true
        },
        "pattern": "NVL",
        "replacement": "COALESCE(${args})"
      }
    ]
  })json";
  assert(parseRewriteRulePackJson(json, pack, &err));
  assert(pack.rules.size() == 1);
  assert(pack.rules[0].fidelity == FidelityRiskLevel::SemanticDiff);
  assert(std::string(fidelityRiskLevelName(pack.rules[0].fidelity)) == "semantic_diff");

  // Nullable arg must be blocked by nonNullArgs guard
  {
    const auto res = applyRewriteRulePackWithContext(
        Dialect::Oracle, Dialect::PostgreSQL,
        "SELECT NVL(name, 'anon') FROM users", pack, &cat);
    assert(res.appliedEdits.empty());
    assert(!res.skippedGuards.empty());
    assert(res.rewrittenSql == "SELECT NVL(name, 'anon') FROM users");
  }

  // Non-null string arg passes guard and carries fidelity tag
  {
    const auto res = applyRewriteRulePackWithContext(
        Dialect::Oracle, Dialect::PostgreSQL,
        "SELECT NVL(nickname, 'anon') FROM users", pack, &cat);
    if (res.appliedEdits.size() != 1) {
      std::cerr << "applied=" << res.appliedEdits.size() << " skippedGuards=" << res.skippedGuards.size() << "\n";
      for (const auto &sg : res.skippedGuards) std::cerr << "  guard: " << sg.reason << "\n";
    }
    assert(res.appliedEdits.size() == 1);
    assert(res.appliedEdits[0].fidelity == FidelityRiskLevel::SemanticDiff);
    assert(res.rewrittenSql == "SELECT COALESCE(nickname, 'anon') FROM users");
  }

  // Built-in migration pack works cleanly
  const auto builtin = builtinMigrationRewritePack();
  assert(builtin.rules.size() >= 4);
  const auto res = applyRewriteRulePackWithContext(
      Dialect::Oracle, Dialect::PostgreSQL,
      "SELECT NVL(name, 'x') FROM users", builtin, &cat);
  assert(res.appliedEdits.size() == 1);
  assert(res.rewrittenSql == "SELECT COALESCE(name, 'x') FROM users");

  std::cout << "quesail-sql-rewrite-dsl-typed passed\n";
  return 0;
}
