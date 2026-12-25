// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cassert>
#include <iostream>
#include <string>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

static std::shared_ptr<const sc::SqlType> mkSqlType(sc::TypeFamily fam,
                                                    sc::Nullability nul,
                                                    std::optional<int> bits = std::nullopt) {
  auto t = std::make_shared<sc::SqlType>();
  t->family = fam;
  t->nullability = nul;
  t->bits = bits;
  return t;
}

static sc::MemoryCatalog makeDemoCatalog() {
  sc::MemoryCatalog cat;
  sc::TableDefinition users;
  users.name = "users";
  users.columns = {
      {"id", sc::ValueType::Integer,
       mkSqlType(sc::TypeFamily::Integer, sc::Nullability::NotNull, 64), true},
      {"name", sc::ValueType::String,
       mkSqlType(sc::TypeFamily::VarCharacter, sc::Nullability::NotNull), true},
      {"dept", sc::ValueType::String,
       mkSqlType(sc::TypeFamily::VarCharacter, sc::Nullability::Nullable), false},
      {"salary", sc::ValueType::Decimal,
       mkSqlType(sc::TypeFamily::Decimal, sc::Nullability::Nullable), false},
  };
  cat.tables.push_back(std::move(users));

  sc::TableDefinition orders;
  orders.name = "orders";
  orders.columns = {
      {"id", sc::ValueType::Integer,
       mkSqlType(sc::TypeFamily::Integer, sc::Nullability::NotNull, 64), true},
      {"user_id", sc::ValueType::Integer,
       mkSqlType(sc::TypeFamily::Integer, sc::Nullability::NotNull, 64), true},
      {"total", sc::ValueType::Decimal,
       mkSqlType(sc::TypeFamily::Decimal, sc::Nullability::Nullable), false},
  };
  cat.tables.push_back(std::move(orders));
  return cat;
}

static bool hasExprKind(const sc::ModelStatement &q, sc::ExprKind target) {
  for (std::size_t i = 1; i < q.expressions.size(); ++i) {
    if (q.expressions[i].kind == target) return true;
  }
  return false;
}

static void testBasicSelectParityWithLegacy() {
  const auto cat = makeDemoCatalog();
  const std::string sql =
      "SELECT u.id AS user_id, u.name FROM users u WHERE u.id > 10 ORDER BY u.id DESC LIMIT 5 OFFSET 2";
  const auto direct = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
  const auto legacy = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat);

  assert(direct.supported);
  assert(direct.diagnostics.empty());
  assert(direct.program.roots.size() == 1);
  assert(legacy && legacy->ok());
  assert(legacy->model.roots.size() == 1);

  const auto &dq = direct.program.at(direct.program.roots.front() - 1);
  const auto &lq = legacy->model.at(legacy->model.roots.front() - 1);
  assert(dq.kind == lq.kind);
  assert(dq.tables.size() == lq.tables.size());
  assert(dq.tables.front().definition != nullptr);
  assert(dq.projections.size() == lq.projections.size());
  assert(dq.projections[0].alias == "user_id");
  assert(dq.projections[1].alias.empty());
  assert(dq.where != 0);
  assert(dq.orderBy.size() == 1 && dq.orderBy[0].descending);
  assert(dq.limit != 0 && dq.offset != 0);
  assert(dq.expressions[dq.projections[0].expression].binding.has_value());
}

static void testJoinGroupHavingDistinct() {
  const auto cat = makeDemoCatalog();
  const std::string sql =
      "SELECT DISTINCT u.dept, COUNT(o.id) AS cnt, SUM(o.total) AS amt "
      "FROM users u LEFT JOIN orders o ON u.id = o.user_id "
      "GROUP BY u.dept HAVING COUNT(o.id) > 1";
  const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
  assert(res.supported);
  assert(res.diagnostics.empty());
  const auto &q = res.program.at(res.program.roots.front() - 1);
  assert(q.distinct);
  assert(q.tables.size() == 2);
  assert(q.relations.size() == 3);
  assert(q.groupBy.size() == 1);
  assert(q.having != 0);
  assert(q.projections.size() == 3);
  assert(q.projections[1].alias == "cnt");
  assert(q.projections[2].alias == "amt");
}

static void testCteDerivedTableAndSetOp() {
  const auto cat = makeDemoCatalog();
  const std::string sql =
      "WITH top_users(uid, uname) AS (SELECT id, name FROM users WHERE id > 0) "
      "SELECT uid FROM top_users "
      "UNION ALL "
      "SELECT d.id FROM (SELECT id FROM users) d ORDER BY uid LIMIT 10";
  const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
  assert(res.supported);
  assert(res.diagnostics.empty());
  assert(res.program.roots.size() == 1);
  const auto &root = res.program.at(res.program.roots.front() - 1);
  assert(root.setOperation.has_value());
  assert(root.setOperation->kind == sc::SetKind::Union);
  assert(root.setOperation->all);
  assert(root.ctes.size() == 1);
  assert(root.ctes[0].name == "top_users");
  assert(root.orderBy.size() == 1);
  assert(root.limit != 0);
}

static void testRichExpressions() {
  const auto cat = makeDemoCatalog();
  const std::string sql =
      "SELECT "
      "CASE WHEN u.salary > 100 THEN 'high' ELSE 'low' END AS band, "
      "CASE u.dept WHEN 'eng' THEN 1 ELSE 0 END AS is_eng, "
      "CAST(u.id AS BIGINT) AS id64, "
      "u.id::TEXT AS id_txt, "
      "ROW_NUMBER() OVER (PARTITION BY u.dept ORDER BY u.salary DESC) AS rn, "
      "(SELECT MAX(o.total) FROM orders o WHERE o.user_id = u.id) AS max_tot "
      "FROM users u "
      "WHERE u.id IN (1, 2, 3) AND u.salary BETWEEN 10 AND 500 AND u.dept IS NOT NULL "
      "AND EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)";
  const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
  assert(res.supported);
  assert(res.diagnostics.empty());
  const auto &q = res.program.at(res.program.roots.front() - 1);
  assert(hasExprKind(q, sc::ExprKind::Case));
  assert(hasExprKind(q, sc::ExprKind::Cast));
  assert(hasExprKind(q, sc::ExprKind::Window));
  assert(hasExprKind(q, sc::ExprKind::Subquery));
  assert(hasExprKind(q, sc::ExprKind::In));
  assert(hasExprKind(q, sc::ExprKind::Between));
  assert(hasExprKind(q, sc::ExprKind::IsNull));
  assert(hasExprKind(q, sc::ExprKind::Exists));
}

static void testDmlDdlAndTransactions() {
  const auto cat = makeDemoCatalog();

  // INSERT VALUES
  {
    const std::string sql =
        "INSERT INTO users (id, name) VALUES (1, 'alice'), (2, 'bob') RETURNING id";
    const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
    assert(res.supported);
    const auto &q = res.program.at(res.program.roots.front() - 1);
    assert(q.kind == sc::StatementKind::Insert);
    assert(q.insertSource == sc::InsertSource::Values);
    assert(q.columns.size() == 2);
    assert(q.rows.size() == 2);
    assert(q.returning.size() == 1);
  }

  // INSERT SELECT
  {
    const std::string sql = "INSERT INTO users (id, name) SELECT id, name FROM users";
    const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
    assert(res.supported);
    const auto &q = res.program.at(res.program.roots.front() - 1);
    assert(q.kind == sc::StatementKind::Insert);
    assert(q.insertSource == sc::InsertSource::Query);
    assert(q.source != 0);
  }

  // UPDATE
  {
    const std::string sql = "UPDATE users SET name = 'charlie' WHERE id = 1 RETURNING id";
    const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
    assert(res.supported);
    const auto &q = res.program.at(res.program.roots.front() - 1);
    assert(q.kind == sc::StatementKind::Update);
    assert(q.assignments.size() == 1);
    assert(q.where != 0);
    assert(q.returning.size() == 1);
  }

  // DELETE
  {
    const std::string sql = "DELETE FROM users WHERE id = 1 RETURNING id";
    const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
    assert(res.supported);
    const auto &q = res.program.at(res.program.roots.front() - 1);
    assert(q.kind == sc::StatementKind::Delete);
    assert(q.where != 0);
    assert(q.returning.size() == 1);
  }

  // CREATE TABLE
  {
    const std::string sql =
        "CREATE TABLE IF NOT EXISTS items (id BIGINT NOT NULL PRIMARY KEY, title VARCHAR(128), PRIMARY KEY (id))";
    const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
    assert(res.supported);
    const auto &q = res.program.at(res.program.roots.front() - 1);
    assert(q.kind == sc::StatementKind::Create);
    assert(q.ddl.has_value());
    assert(q.ddl->object == sc::ObjectKind::Table);
    assert(q.ddl->ifNotExists);
    assert(q.ddl->name.size() == 1 && q.ddl->name[0] == "items");
    assert(q.ddl->definitions.size() == 2);
    assert(q.ddl->definitions[0].nullable == false);
    assert(q.ddl->constraints.size() == 1);
  }

  // Multi-statement Transaction script
  {
    const std::string sql = "BEGIN; SAVEPOINT s1; ROLLBACK TO SAVEPOINT s1; COMMIT;";
    const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql, &cat);
    assert(res.supported);
    assert(res.program.roots.size() == 4);
    assert(res.program.at(res.program.roots[0] - 1).transaction->action == sc::TransactionAction::Begin);
    assert(res.program.at(res.program.roots[1] - 1).transaction->action == sc::TransactionAction::Savepoint);
    assert(res.program.at(res.program.roots[2] - 1).transaction->action == sc::TransactionAction::RollbackTo);
    assert(res.program.at(res.program.roots[3] - 1).transaction->action == sc::TransactionAction::Commit);
  }
}

static void testEndToEndAstContextFreePipeline() {
  const auto cat = makeDemoCatalog();
  const std::string sql =
      "SELECT u.id, CASE WHEN o.total > 50 THEN CAST(o.total AS BIGINT) ELSE 0 END AS big_total "
      "FROM users u INNER JOIN orders o ON u.id = o.user_id "
      "WHERE u.id > 1";
  const auto comp = sc::compileCstDirectToAnalyzedModel(
      sc::Dialect::PostgreSQL, sql, {}, &cat);
  assert(comp != nullptr);
  assert(comp->ast.queryCount() == 0);
  assert(comp->statements.size() == 1);
  assert(comp->syntaxValid);
  assert(comp->diagnostics.empty());
  assert(comp->model.roots.size() == 1);

  const auto &q = comp->model.at(comp->model.roots.front() - 1);
  assert(q.projections.size() == 2);
  const auto &idExpr = q.expressions[q.projections[0].expression];
  assert(idExpr.sqlType != 0);
  const auto &idType = comp->model.types.get(idExpr.sqlType);
  assert(idType.family == sc::TypeFamily::Integer);

  const auto plan = opt::buildLogicalPlan(comp->model);
  assert(plan.root != 0);
  assert(plan.nodes.size() >= 3);
}

static void testResilientIncompleteSql() {
  const std::string sql = "SELECT a, FROM users WHERE";
  const auto res = sc::lowerSqlCstToModel(sc::Dialect::PostgreSQL, sql);
  assert(!res.program.empty() || !res.diagnostics.empty());
}

static void testCompileDriverCstDirectFastPath() {
  const auto cat = makeDemoCatalog();
  sc::LanguageOptions opts;
  opts.cstDirectModelLowering = true;

  const char *directSqls[] = {
      "SELECT u.id, u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.total > 10 ORDER BY u.id LIMIT 5",
      "INSERT INTO users (id, name) VALUES (10, 'zoe')",
      "UPDATE users SET name = 'amy' WHERE id = 1",
      "DELETE FROM users WHERE id = 1",
      "CREATE TABLE t1 (id INT NOT NULL, label TEXT)",
      "BEGIN; COMMIT;",
  };
  for (const char *sql : directSqls) {
    const auto comp = sc::compile(sc::Dialect::PostgreSQL, sql, opts, &cat);
    assert(comp && comp->ok());
    assert(!comp->statements.empty());
    assert(comp->ast.queryCount() == 0);
    assert(comp->ast.size() == 0);
    assert(!comp->model.roots.empty());
  }

  // Verify SELECT fast-path produces inferred types and a valid LogicalPlan.
  {
    const auto comp = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT u.id, u.name FROM users u WHERE u.id > 1",
        opts, &cat);
    assert(comp && comp->ok() && comp->ast.queryCount() == 0 && comp->statements.size() == 1);
    const auto &q = comp->model.at(comp->model.roots.front() - 1);
    assert(comp->model.types.get(q.expressions[q.projections[0].expression].sqlType).family ==
           sc::TypeFamily::Integer);
    assert(opt::buildLogicalPlan(comp->model).root != 0);
  }

  // Unsupported DDL falls back transparently to the full Parser path.
  {
    const auto comp = sc::compile(
        sc::Dialect::PostgreSQL,
        "ALTER TABLE users ADD COLUMN age INT",
        opts, &cat);
    assert(comp && comp->ok());
    assert(!comp->statements.empty());
  }
}

int main() {
  testBasicSelectParityWithLegacy();
  testJoinGroupHavingDistinct();
  testCteDerivedTableAndSetOp();
  testRichExpressions();
  testDmlDdlAndTransactions();
  testEndToEndAstContextFreePipeline();
  testResilientIncompleteSql();
  testCompileDriverCstDirectFastPath();
  std::cout << "quesail-sql-cst-model-lowering passed\n";
  return 0;
}
