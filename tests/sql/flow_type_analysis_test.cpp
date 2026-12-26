// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/flow_type_analysis.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;

static MemoryCatalog makeCatalog() {
  MemoryCatalog cat;
  TableDefinition u;
  u.database = "testdb";
  u.schema = "public";
  u.name = "users";
  ColumnDefinition id;
  id.name = "id";
  id.type = ValueType::Integer;
  id.nonNullKnown = true;
  id.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::Integer, Nullability::NotNull});
  ColumnDefinition name;
  name.name = "name";
  name.type = ValueType::String;
  name.nonNullKnown = false;
  name.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::VarCharacter, Nullability::Nullable});
  ColumnDefinition age;
  age.name = "age";
  age.type = ValueType::Integer;
  age.nonNullKnown = false;
  age.sqlType = std::make_shared<SqlType>(SqlType{TypeFamily::Integer, Nullability::Nullable});
  u.columns = {id, name, age};
  cat.tables.push_back(std::move(u));
  return cat;
}

int main() {
  const auto cat = makeCatalog();
  NameResolutionContext names;
  names.dialect = Dialect::PostgreSQL;
  names.database = "testdb";
  names.schema = "public";

  // 1. Flow-sensitive IS NOT NULL narrowing
  {
    const auto comp = compile(Dialect::PostgreSQL, "SELECT name FROM users WHERE name IS NOT NULL", {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const auto flow = analyzeFlowNullability(comp->model);
    assert(!flow.narrowedProjectionNullability.empty());
    assert(flow.narrowedProjectionNullability[0] == Nullability::NotNull);
  }
  // 2. Strict comparison under 3VL proves non-null
  {
    const auto comp = compile(Dialect::PostgreSQL, "SELECT age FROM users WHERE age > 18", {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const auto flow = analyzeFlowNullability(comp->model);
    assert(!flow.narrowedProjectionNullability.empty());
    assert(flow.narrowedProjectionNullability[0] == Nullability::NotNull);
  }
  // 3. Unrelated predicate must NOT narrow nullable column
  {
    const auto comp = compile(Dialect::PostgreSQL, "SELECT name FROM users WHERE id = 1", {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const auto flow = analyzeFlowNullability(comp->model);
    assert(!flow.narrowedProjectionNullability.empty());
    assert(flow.narrowedProjectionNullability[0] == Nullability::Nullable);
  }
  // 4. Bidirectional expected types for parameters in comparisons
  {
    const auto comp = compile(Dialect::PostgreSQL, "SELECT id FROM users WHERE age = $1 AND name = $2", {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const auto expected = inferBidirectionalExpectedTypes(comp->model);
    bool sawInt = false, sawStr = false;
    for (const auto &e : expected) {
      if (e.expectedType.family == TypeFamily::Integer) sawInt = true;
      if (e.expectedType.family == TypeFamily::VarCharacter || e.expectedType.family == TypeFamily::String) sawStr = true;
    }
    assert(sawInt && sawStr);
  }
  // 5. Bidirectional expected types from FunctionSignatureRegistry
  {
    const auto comp = compile(Dialect::PostgreSQL, "SELECT SUBSTRING(name, $1, $2) FROM users", {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const auto expected = inferBidirectionalExpectedTypes(comp->model);
    int intCount = 0;
    for (const auto &e : expected) {
      if (e.expectedType.family == TypeFamily::Integer) ++intCount;
    }
    assert(intCount >= 2);
  }

  // 6. inspectSqlSymbol surfaces flow-narrowed NOT NULL and parameter expected types
  {
    const std::string sql = "SELECT name FROM users WHERE name IS NOT NULL";
    const auto comp = compile(Dialect::PostgreSQL, sql, {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const auto info = inspectSqlSymbol(Dialect::PostgreSQL, sql, *comp, &cat, names, 8);
    assert(info.kind == SqlSymbolKind::Column);
    assert(info.detail.find("NOT NULL [WHERE/JOIN]") != std::string::npos);
  }
  {
    const std::string sql = "SELECT id FROM users WHERE age = $1";
    const auto comp = compile(Dialect::PostgreSQL, sql, {}, &cat, names);
    assert(comp && comp->syntaxValid);
    const std::size_t pOff = sql.find("$1");
    const auto info = inspectSqlSymbol(Dialect::PostgreSQL, sql, *comp, &cat, names, pOff);
    assert(info.kind == SqlSymbolKind::Parameter);
    assert(info.detail.find("expected") == 0);
  }

  std::cout << "quesail-sql-flow-type-analysis passed\n";
  return 0;
}
