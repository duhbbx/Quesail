// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <cassert>
#include <cctype>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

// Defined in ir_header_isolation_check.cpp (compile-time isolation proof).
bool verifyIrHeadersExcludeLegacyAst();

namespace {

std::shared_ptr<const sc::SqlType> mkType(sc::TypeFamily fam,
                                          sc::Nullability nul,
                                          std::optional<int> bits = std::nullopt) {
  auto t = std::make_shared<sc::SqlType>();
  t->family = fam;
  t->nullability = nul;
  t->bits = bits;
  return t;
}

sc::MemoryCatalog makeCatalog() {
  sc::MemoryCatalog cat;
  sc::TableDefinition users;
  users.name = "users";
  users.columns = {
      {"id", sc::ValueType::Integer, mkType(sc::TypeFamily::Integer, sc::Nullability::NotNull, 64), true},
      {"name", sc::ValueType::String, mkType(sc::TypeFamily::VarCharacter, sc::Nullability::NotNull), true},
      {"dept", sc::ValueType::String, mkType(sc::TypeFamily::VarCharacter, sc::Nullability::Nullable), false},
      {"salary", sc::ValueType::Decimal, mkType(sc::TypeFamily::Decimal, sc::Nullability::Nullable), false},
      {"active", sc::ValueType::Boolean, mkType(sc::TypeFamily::Boolean, sc::Nullability::Nullable), false},
  };
  cat.tables.push_back(std::move(users));

  sc::TableDefinition orders;
  orders.name = "orders";
  orders.columns = {
      {"id", sc::ValueType::Integer, mkType(sc::TypeFamily::Integer, sc::Nullability::NotNull, 64), true},
      {"user_id", sc::ValueType::Integer, mkType(sc::TypeFamily::Integer, sc::Nullability::NotNull, 64), true},
      {"total", sc::ValueType::Decimal, mkType(sc::TypeFamily::Decimal, sc::Nullability::Nullable), false},
      {"status", sc::ValueType::String, mkType(sc::TypeFamily::VarCharacter, sc::Nullability::Nullable), false},
  };
  cat.tables.push_back(std::move(orders));
  return cat;
}

sc::MemoryCatalog makeOracleCatalog() {
  sc::MemoryCatalog cat = makeCatalog();
  auto toUpper = [](std::string s) {
    for (char &ch : s) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return s;
  };
  for (auto &t : cat.tables) {
    t.name = toUpper(t.name);
    for (auto &c : t.columns) c.name = toUpper(c.name);
  }
  return cat;
}

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

struct ParityCase {
  sc::Dialect dialect;
  const char *sql;
};

void testMultiDialectParityMatrix() {
  const auto cat = makeCatalog();
  const auto oraCat = makeOracleCatalog();
  const std::vector<ParityCase> cases = {
      // PostgreSQL core SELECT & expressions
      {sc::Dialect::PostgreSQL, "SELECT id, name FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT u.id AS uid, u.name uname FROM users u"},
      {sc::Dialect::PostgreSQL, "SELECT * FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT u.* FROM users u"},
      {sc::Dialect::PostgreSQL, "SELECT DISTINCT dept FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, salary + 100 AS boosted FROM users WHERE salary >= 50"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE id = 1 OR id = 2 AND active = TRUE"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE NOT active"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE dept IS NULL"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE dept IS NOT NULL"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE dept IS DISTINCT FROM 'eng'"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE dept IS NOT DISTINCT FROM 'eng'"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE id IN (1, 2, 3)"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE id NOT IN (4, 5)"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE id IN (SELECT user_id FROM orders)"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE salary BETWEEN 10 AND 100"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name LIKE 'a%'"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name ILIKE 'a%'"},
      {sc::Dialect::PostgreSQL, "SELECT CASE WHEN salary > 100 THEN 'high' ELSE 'low' END AS band FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT CASE WHEN salary > 100 THEN 'high' END AS band FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT CASE dept WHEN 'eng' THEN 1 ELSE 0 END AS flag FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT CAST(id AS BIGINT) AS id64 FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id::TEXT AS id_txt FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT COALESCE(dept, 'none') AS d FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT LOWER(name), UPPER(name) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT COUNT(id), SUM(salary), AVG(salary), MIN(salary), MAX(salary) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT dept, COUNT(id) AS cnt FROM users GROUP BY dept HAVING COUNT(id) > 1"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, o.total FROM users u LEFT JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, o.total FROM users u RIGHT JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, o.total FROM users u FULL JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, o.id AS oid FROM users u CROSS JOIN orders o"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, o.id AS oid FROM users u, orders o WHERE u.id = o.user_id"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY salary DESC NULLS LAST, id ASC NULLS FIRST LIMIT 10 OFFSET 5"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users FETCH FIRST 5 ROWS ONLY"},
      {sc::Dialect::PostgreSQL, "WITH active_u(uid, uname) AS (SELECT id, name FROM users WHERE active = TRUE) SELECT uid, uname FROM active_u"},
      {sc::Dialect::PostgreSQL, "SELECT d.id FROM (SELECT id FROM users WHERE id > 0) d"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users UNION SELECT user_id FROM orders"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users UNION ALL SELECT user_id FROM orders"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users INTERSECT SELECT user_id FROM orders"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users EXCEPT SELECT user_id FROM orders"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users u WHERE NOT EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, (SELECT MAX(o.total) FROM orders o WHERE o.user_id = u.id) AS mx FROM users u"},
      {sc::Dialect::PostgreSQL, "SELECT id, ROW_NUMBER() OVER (PARTITION BY dept ORDER BY salary DESC) AS rn FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, SUM(salary) OVER (PARTITION BY dept ORDER BY id ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, AVG(salary) OVER (ORDER BY id ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING) FROM users"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON CONFLICT DO NOTHING"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON CONFLICT (id) DO UPDATE SET name = EXCLUDED.name"},
      {sc::Dialect::MySQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = 'b'"},
      {sc::Dialect::PostgreSQL, "SELECT id, COUNT(id) FILTER (WHERE active = TRUE) FROM users GROUP BY id"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users DEFAULT VALUES"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users FOR UPDATE"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE salary > 0 FOR SHARE"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE NOT id = 1 AND active = TRUE"},
      {sc::Dialect::PostgreSQL, "SELECT id::VARCHAR(20) AS id_s FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, total FROM users INNER JOIN orders USING (id)"},
      {sc::Dialect::PostgreSQL, "SELECT DISTINCT ON (dept) id, dept FROM users ORDER BY dept, id"},
      {sc::Dialect::SQLServer, "SELECT TOP 5 id FROM users ORDER BY id"},
      {sc::Dialect::PostgreSQL, "CREATE TABLE t_as AS SELECT id FROM users"},
      {sc::Dialect::PostgreSQL, "UPDATE users SET name = 'x' FROM orders o WHERE users.id = o.user_id"},
      {sc::Dialect::PostgreSQL, "DELETE FROM users USING orders o WHERE users.id = o.user_id"},
      // MySQL / SQLite / Oracle / SQL Server core SQL parity
      {sc::Dialect::MySQL, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > 10 LIMIT 5 OFFSET 2"},
      {sc::Dialect::SQLite, "SELECT id, name FROM users WHERE id BETWEEN 1 AND 10 ORDER BY id DESC LIMIT 5"},
      {sc::Dialect::Oracle, "SELECT \"id\", \"name\" FROM \"users\" WHERE \"dept\" IS NOT NULL ORDER BY \"id\""},
      {sc::Dialect::SQLServer, "SELECT id, name FROM users WHERE salary > 0 ORDER BY id"},
      // DML / DDL / Transactions
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1, 'alice'), (2, 'bob')"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (DEFAULT, 'carol')"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) SELECT id, name FROM users"},
      {sc::Dialect::PostgreSQL, "UPDATE users SET name = 'dave', dept = 'ops' WHERE id = 1"},
      {sc::Dialect::PostgreSQL, "UPDATE users SET name = DEFAULT WHERE id = 1"},
      {sc::Dialect::PostgreSQL, "DELETE FROM users WHERE id = 1"},
      {sc::Dialect::PostgreSQL, "DELETE FROM users WHERE id = 1 RETURNING id"},
      {sc::Dialect::PostgreSQL, "CREATE TABLE IF NOT EXISTS widgets (id BIGINT NOT NULL PRIMARY KEY, title VARCHAR(64))"},
      {sc::Dialect::PostgreSQL, "CREATE OR REPLACE VIEW active_users_v (uid, uname) AS SELECT id, name FROM users WHERE active = TRUE"},
      {sc::Dialect::PostgreSQL, "CREATE UNIQUE INDEX IF NOT EXISTS idx_users_name ON users (name DESC)"},
      {sc::Dialect::PostgreSQL, "CREATE INDEX idx_users_dept ON users (dept)"},
      {sc::Dialect::PostgreSQL, "CREATE SCHEMA IF NOT EXISTS analytics"},
      {sc::Dialect::PostgreSQL, "DROP TABLE users"},
      {sc::Dialect::PostgreSQL, "DROP TABLE IF EXISTS users CASCADE"},
      {sc::Dialect::PostgreSQL, "DROP VIEW IF EXISTS active_users_v"},
      {sc::Dialect::PostgreSQL, "DROP INDEX IF EXISTS idx_users_dept"},
      {sc::Dialect::PostgreSQL, "TRUNCATE TABLE users"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE users ADD COLUMN age INT"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE users DROP COLUMN IF EXISTS dept"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE users RENAME TO app_users"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE users RENAME COLUMN dept TO department"},
      {sc::Dialect::PostgreSQL, "BEGIN; SAVEPOINT sp1; ROLLBACK TO SAVEPOINT sp1; COMMIT;"},
      // Phase G3: EXTRACT / SUBSTRING / TRIM / INTERVAL
      {sc::Dialect::PostgreSQL, "SELECT id, EXTRACT(YEAR FROM CURRENT_TIMESTAMP) FROM users"},
      {sc::Dialect::MySQL, "SELECT id, EXTRACT(MONTH FROM '2025-01-15') FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, SUBSTRING(name FROM 1 FOR 3) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, SUBSTRING(name FROM 2) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, TRIM(BOTH ' ' FROM name) FROM users"},
      {sc::Dialect::MySQL, "SELECT id, TRIM(LEADING 'a' FROM name) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, INTERVAL '1 day' FROM users"},
      {sc::Dialect::MySQL, "SELECT id, DATE_ADD('2025-01-01', INTERVAL 7 DAY) FROM users"},
      // Phase G3: LATERAL / CROSS APPLY / OUTER APPLY
      {sc::Dialect::PostgreSQL, "SELECT u.id FROM users u, LATERAL (SELECT o.id FROM orders o WHERE o.user_id = u.id) s"},
      {sc::Dialect::PostgreSQL, "SELECT u.id, s.total FROM users u CROSS JOIN LATERAL (SELECT o.total FROM orders o WHERE o.user_id = u.id) s"},
      {sc::Dialect::SQLServer, "SELECT u.id, s.total FROM users u CROSS APPLY (SELECT o.total FROM orders o WHERE o.user_id = u.id) s"},
      {sc::Dialect::SQLServer, "SELECT u.id, s.total FROM users u OUTER APPLY (SELECT o.total FROM orders o WHERE o.user_id = u.id) s"},
      // Phase G3: GROUP BY ROLLUP / CUBE / GROUPING SETS & Named WINDOW
      {sc::Dialect::PostgreSQL, "SELECT dept, COUNT(id) FROM users GROUP BY ROLLUP(dept)"},
      {sc::Dialect::PostgreSQL, "SELECT dept, active, COUNT(id) FROM users GROUP BY CUBE(dept, active)"},
      {sc::Dialect::PostgreSQL, "SELECT dept, active, COUNT(id) FROM users GROUP BY GROUPING SETS ((dept, active), (dept), ())"},
      {sc::Dialect::PostgreSQL, "SELECT id, SUM(salary) OVER w FROM users WINDOW w AS (PARTITION BY dept ORDER BY id)"},
      // Phase G3: MERGE INTO
      {sc::Dialect::PostgreSQL, "MERGE INTO users u USING orders o ON u.id = o.user_id WHEN MATCHED THEN UPDATE SET name = o.status WHEN NOT MATCHED THEN INSERT (id, name) VALUES (o.user_id, o.status)"},
      {sc::Dialect::PostgreSQL, "MERGE INTO users u USING orders o ON u.id = o.user_id WHEN MATCHED AND o.total > 100 THEN DELETE"},
      // Phase H2: QUALIFY / AT TIME ZONE / POSITION / OVERLAY / VALUES / CREATE TABLE constraints
      {sc::Dialect::Snowflake, "SELECT \"id\" FROM \"users\" QUALIFY ROW_NUMBER() OVER (ORDER BY \"id\") = 1"},
      {sc::Dialect::PostgreSQL, "SELECT CURRENT_TIMESTAMP AT TIME ZONE 'UTC' FROM users"},
      {sc::Dialect::SQLServer, "SELECT CURRENT_TIMESTAMP AT TIME ZONE 'UTC' FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, POSITION('a' IN name) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, OVERLAY(name PLACING 'x' FROM 1 FOR 1) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, OVERLAY(name PLACING 'xy' FROM 2) FROM users"},
      {sc::Dialect::PostgreSQL, "VALUES (1, 'a'), (2, 'b')"},
      {sc::Dialect::PostgreSQL, "VALUES (1, 'a'), (2, 'b') ORDER BY column1 DESC LIMIT 1"},
      {sc::Dialect::SQLite, "VALUES (10, 'x')"},
      {sc::Dialect::PostgreSQL, "CREATE TABLE orders_v2 (id BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY, user_id BIGINT NOT NULL REFERENCES users(id), amount NUMERIC DEFAULT 0 CHECK (amount >= 0), double_amt NUMERIC GENERATED ALWAYS AS (amount * 2) STORED, CONSTRAINT fk_u FOREIGN KEY (user_id) REFERENCES users (id) ON DELETE CASCADE, CONSTRAINT chk_id CHECK (id > 0))"},
      {sc::Dialect::PostgreSQL, "CREATE TABLE t_by_def (id INT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY, name TEXT DEFAULT 'anon')"},
      {sc::Dialect::MySQL, "CREATE TABLE t_ai (id BIGINT AUTO_INCREMENT PRIMARY KEY, price DECIMAL(10,2) DEFAULT 0, doubled DECIMAL(10,2) GENERATED ALWAYS AS (price * 2) VIRTUAL)"},
      {sc::Dialect::PostgreSQL, "SELECT id, CURRENT_TIMESTAMP AT LOCAL FROM users"},
      {sc::Dialect::PostgreSQL, "CREATE TABLE t_fk (id INT PRIMARY KEY, uid INT, FOREIGN KEY (uid) REFERENCES users (id) ON UPDATE RESTRICT)"},
      {sc::Dialect::PostgreSQL, "VALUES (1, 'alpha'), (2, 'beta'), (3, 'gamma') LIMIT 2"},
      // Phase I2: row locks OF, FETCH WITH TIES, COLLATE, SIMILAR TO / ESCAPE, window EXCLUDE,
      // WITHIN GROUP, ON CONFLICT ON CONSTRAINT, CREATE INDEX CONCURRENTLY, ALTER ADD CONSTRAINT.
      {sc::Dialect::PostgreSQL, "SELECT id FROM users FOR UPDATE OF users"},
      {sc::Dialect::PostgreSQL, "SELECT id, name FROM users WHERE id = 1 FOR NO KEY UPDATE OF users"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users FOR UPDATE OF users SKIP LOCKED"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY id FETCH FIRST 5 ROWS WITH TIES"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users ORDER BY id FETCH NEXT 3 ROWS ONLY"},
      {sc::Dialect::PostgreSQL, "SELECT name COLLATE \"C\" FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name SIMILAR TO 'a%'"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name NOT SIMILAR TO 'z%' ESCAPE '\\'"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users WHERE name LIKE 'a_%' ESCAPE '\\'"},
      {sc::Dialect::PostgreSQL, "SELECT id, SUM(salary) OVER (ORDER BY id ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW EXCLUDE CURRENT ROW) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, SUM(salary) OVER (ORDER BY id ROWS BETWEEN 1 PRECEDING AND 1 FOLLOWING EXCLUDE TIES) FROM users"},
      {sc::Dialect::PostgreSQL, "SELECT id, PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY salary) FROM users GROUP BY id"},
      {sc::Dialect::PostgreSQL, "SELECT MODE() WITHIN GROUP (ORDER BY salary DESC) FROM users"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON CONFLICT ON CONSTRAINT pk_users DO NOTHING"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON CONFLICT ON CONSTRAINT pk_users DO UPDATE SET name = EXCLUDED.name"},
      {sc::Dialect::PostgreSQL, "CREATE INDEX CONCURRENTLY idx_c ON users (dept)"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE users ADD CONSTRAINT chk_sal CHECK (salary > 0)"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE users ADD CONSTRAINT uq_name UNIQUE (name)"},
      {sc::Dialect::PostgreSQL, "ALTER TABLE orders ADD CONSTRAINT fk_orders_u FOREIGN KEY (user_id) REFERENCES users (id) ON DELETE CASCADE"},
      // MySQL strict-CST graduated parity cases
      {sc::Dialect::MySQL, "SELECT id, name FROM users"},
      {sc::Dialect::MySQL, "SELECT id, name FROM users WHERE active = TRUE ORDER BY id DESC LIMIT 10"},
      {sc::Dialect::MySQL, "SELECT u.id, o.total FROM users u LEFT JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::MySQL, "SELECT id FROM users WHERE dept IS NULL"},
      {sc::Dialect::MySQL, "SELECT id FROM users WHERE id IN (1, 2, 3)"},
      {sc::Dialect::MySQL, "SELECT id FROM users WHERE salary BETWEEN 10 AND 100"},
      {sc::Dialect::MySQL, "SELECT CASE WHEN salary > 100 THEN 'high' ELSE 'low' END AS band FROM users"},
      {sc::Dialect::MySQL, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > 5"},
      {sc::Dialect::MySQL, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::MySQL, "DELETE FROM users WHERE id = 1"},
      // SQL Server & MariaDB strict-CST graduated parity cases
      {sc::Dialect::SQLServer, "SELECT id, name FROM users"},
      {sc::Dialect::SQLServer, "SELECT id, name FROM users WHERE active = 1 ORDER BY id DESC"},
      {sc::Dialect::SQLServer, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::SQLServer, "SELECT u.id, o.total FROM users u LEFT JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::SQLServer, "SELECT id FROM users WHERE dept IS NULL"},
      {sc::Dialect::SQLServer, "SELECT id FROM users WHERE id IN (1, 2, 3)"},
      {sc::Dialect::SQLServer, "SELECT id FROM users WHERE salary BETWEEN 10 AND 100"},
      {sc::Dialect::SQLServer, "SELECT CASE WHEN salary > 100 THEN 'high' ELSE 'low' END AS band FROM users"},
      {sc::Dialect::SQLServer, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::SQLServer, "DELETE FROM users WHERE id = 1"},
      {sc::Dialect::MariaDB, "SELECT id, name FROM users"},
      {sc::Dialect::MariaDB, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > 5 ORDER BY u.id LIMIT 5"},
      {sc::Dialect::MariaDB, "SELECT id FROM users WHERE dept IS NOT NULL"},
      {sc::Dialect::MariaDB, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::MariaDB, "DELETE FROM users WHERE id = 1"},
      // Oracle strict-CST graduated parity cases
      {sc::Dialect::Oracle, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Oracle, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > 10"},
      {sc::Dialect::Oracle, "SELECT u.id, o.total FROM users u LEFT JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::Oracle, "SELECT u.id AS uid, u.name AS uname FROM users u ORDER BY uid"},
      {sc::Dialect::Oracle, "SELECT o.user_id, SUM(o.total) AS total_sum FROM orders o GROUP BY o.user_id HAVING SUM(o.total) > 100"},
      {sc::Dialect::Oracle, "SELECT DISTINCT u.name FROM users u ORDER BY u.name"},
      {sc::Dialect::Oracle, "SELECT u.id, CASE WHEN o.total > 50 THEN 'high' ELSE 'low' END AS tier FROM users u INNER JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::Oracle, "WITH active AS (SELECT u.id, u.name FROM users u WHERE u.id > 0) SELECT a.id, a.name FROM active a"},
      {sc::Dialect::Oracle, "SELECT id FROM users UNION ALL SELECT user_id FROM orders"},
      {sc::Dialect::Oracle, "UPDATE users SET name = 'bob' WHERE id = 1"},
      // TiDB & OceanBase strict-CST graduated parity cases
      {sc::Dialect::TiDB, "SELECT id, name FROM users"},
      {sc::Dialect::TiDB, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > 5 ORDER BY u.id LIMIT 5"},
      {sc::Dialect::TiDB, "SELECT id FROM users WHERE dept IS NOT NULL"},
      {sc::Dialect::TiDB, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::TiDB, "DELETE FROM users WHERE id = 1"},
      {sc::Dialect::OceanBase, "SELECT id, name FROM users"},
      {sc::Dialect::OceanBase, "SELECT u.id, o.total FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.total > 5"},
      {sc::Dialect::OceanBase, "SELECT id FROM users WHERE id IN (1, 2, 3)"},
      {sc::Dialect::OceanBase, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::OceanBase, "DELETE FROM users WHERE id = 1"},
      // Snowflake & H2 strict-CST graduated parity cases (10 engines total!)
      {sc::Dialect::Snowflake, "SELECT id, name FROM users"},
      {sc::Dialect::Snowflake, "SELECT u.id, o.total FROM users u INNER JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::Snowflake, "SELECT id FROM users WHERE dept IS NOT NULL"},
      {sc::Dialect::Snowflake, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::Snowflake, "DELETE FROM users WHERE id = 1"},
      {sc::Dialect::H2, "SELECT id, name FROM users"},
      {sc::Dialect::H2, "SELECT u.id, o.total FROM users u LEFT JOIN orders o ON u.id = o.user_id"},
      {sc::Dialect::H2, "SELECT id FROM users WHERE id IN (1, 2, 3)"},
      {sc::Dialect::H2, "UPDATE users SET name = 'bob' WHERE id = 1"},
      {sc::Dialect::H2, "DELETE FROM users WHERE id = 1"},
  };

  sc::LanguageOptions directOpts;
  directOpts.cstDirectModelLowering = true;
  sc::LanguageOptions legacyOpts;
  legacyOpts.cstDirectModelLowering = false;
  legacyOpts.forceLegacyParser = true;

  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto &tc = cases[i];
    const auto &tcCat = ((tc.dialect == sc::Dialect::Oracle ||
                          tc.dialect == sc::Dialect::Snowflake ||
                          tc.dialect == sc::Dialect::H2) &&
                         tc.sql[0] != '\0' &&
                         std::string_view(tc.sql).find('"') == std::string_view::npos)
                            ? oraCat
                            : cat;
    const auto direct = sc::compile(tc.dialect, tc.sql, directOpts, &tcCat);
    const auto legacy = sc::compile(tc.dialect, tc.sql, legacyOpts, &tcCat);
    const std::string tag = "case#" + std::to_string(i) + " [" + tc.sql + "]";
    check(direct && direct->ok(), "direct failed: " + tag);
    check(legacy && legacy->ok(), "legacy failed: " + tag);
    check(direct->usedStrictCstFastPath, "direct should run strict-CST fast path: " + tag);
    check(!direct->tokens.empty() && direct->tokens.back().kind == sc::TokenKind::End,
          "direct tokens missing trailing End: " + tag);
    check(!direct->parseArena_,
          "direct must not allocate/retain ParseArena: " + tag);
    check(direct->model.roots.size() == legacy->model.roots.size(),
          "roots.size mismatch: " + tag);

    const auto &dq = direct->model.at(direct->model.roots.front() - 1);
    const auto &lq = legacy->model.at(legacy->model.roots.front() - 1);
    check(dq.kind == lq.kind, "StatementKind mismatch: " + tag);
    check(dq.setOperation.has_value() == lq.setOperation.has_value(), "setOperation mismatch: " + tag);
    if (!dq.setOperation.has_value()) {
      auto nonPseudoTables = [](const sc::ModelStatement &q) {
        std::size_t n = 0;
        for (const auto &t : q.tables) if (!t.pseudo) ++n;
        return n;
      };
      check(nonPseudoTables(dq) == nonPseudoTables(lq), "tables.size mismatch: " + tag);
      check(dq.projections.size() == lq.projections.size(), "projections.size mismatch: " + tag);
      check(dq.returning.size() == lq.returning.size(), "returning.size mismatch: " + tag);
      check((dq.where != 0) == (lq.where != 0), "where presence mismatch: " + tag);
      check(dq.groupBy.size() == lq.groupBy.size(), "groupBy.size mismatch: " + tag);
      check((dq.having != 0) == (lq.having != 0), "having presence mismatch: " + tag);
    } else {
      check(dq.setOperation->kind == lq.setOperation->kind, "setOp kind mismatch: " + tag);
      check(dq.setOperation->all == lq.setOperation->all, "setOp all mismatch: " + tag);
    }
    check(dq.orderBy.size() == lq.orderBy.size(), "orderBy.size mismatch: " + tag);
    check((dq.limit != 0) == (lq.limit != 0), "limit presence mismatch: " + tag);
    check(dq.ctes.size() == lq.ctes.size(), "ctes.size mismatch: " + tag);
    check(dq.valuesQuery == lq.valuesQuery, "valuesQuery mismatch: " + tag);
    check((dq.qualify != 0) == (lq.qualify != 0), "qualify presence mismatch: " + tag);
    check(dq.groupingSets.size() == lq.groupingSets.size(), "groupingSets.size mismatch: " + tag);
    check(dq.namedWindows.size() == lq.namedWindows.size(), "namedWindows.size mismatch: " + tag);
    check(dq.mergeClauses.size() == lq.mergeClauses.size(), "mergeClauses.size mismatch: " + tag);
    check(dq.assignments.size() == lq.assignments.size(), "assignments.size mismatch: " + tag);
    check(dq.rows.size() == lq.rows.size(), "rows.size mismatch: " + tag);
    check(dq.ddl.has_value() == lq.ddl.has_value(), "ddl presence mismatch: " + tag);
    if (dq.ddl.has_value() && lq.ddl.has_value()) {
      check(dq.ddl->object == lq.ddl->object, "ddl object mismatch: " + tag);
      check(dq.ddl->name == lq.ddl->name, "ddl name mismatch: " + tag);
      check(dq.ddl->ifExists == lq.ddl->ifExists, "ddl ifExists mismatch: " + tag);
      check(dq.ddl->ifNotExists == lq.ddl->ifNotExists, "ddl ifNotExists mismatch: " + tag);
      check(dq.ddl->orReplace == lq.ddl->orReplace, "ddl orReplace mismatch: " + tag);
      check(dq.ddl->unique == lq.ddl->unique, "ddl unique mismatch: " + tag);
      check(dq.ddl->indexedTable == lq.ddl->indexedTable, "ddl indexedTable mismatch: " + tag);
      check(dq.ddl->columns.size() == lq.ddl->columns.size(), "ddl columns mismatch: " + tag);
      check(dq.ddl->keys.size() == lq.ddl->keys.size(), "ddl keys mismatch: " + tag);
      check(dq.ddl->actions.size() == lq.ddl->actions.size(), "ddl actions mismatch: " + tag);
      check(dq.ddl->definitions.size() == lq.ddl->definitions.size(), "ddl definitions mismatch: " + tag);
      check(dq.ddl->constraints.size() == lq.ddl->constraints.size(), "ddl constraints mismatch: " + tag);
      check((dq.source != 0) == (lq.source != 0), "ddl source query mismatch: " + tag);
    }
    check(dq.transaction.has_value() == lq.transaction.has_value(), "transaction presence mismatch: " + tag);

    if (dq.kind == sc::StatementKind::Select) {
      for (std::size_t p = 0; p < dq.projections.size(); ++p) {
        const auto dt = direct->model.types.get(dq.expressions[dq.projections[p].expression].sqlType).family;
        const auto lt = legacy->model.types.get(lq.expressions[lq.projections[p].expression].sqlType).family;
        if (dt != sc::TypeFamily::Unknown && lt != sc::TypeFamily::Unknown) {
          check(dt == lt, "projection type mismatch at " + std::to_string(p) + ": " + tag);
        }
      }
      const auto plan = opt::buildLogicalPlan(direct->model);
      const auto legacyPlan = opt::buildLogicalPlan(legacy->model);
      check((plan.root != 0) == (legacyPlan.root != 0),
            "LogicalPlan root presence mismatch: " + tag);
    }
  }
  std::cout << "Parity matrix: " << cases.size() << "/" << cases.size() << " queries matched 100%\n";
}

void testConservativeFallbackMatrix() {
  const auto cat = makeCatalog();
  const std::vector<ParityCase> fallbacks = {
      {sc::Dialect::Oracle, "SELECT \"id\" FROM \"users\" START WITH \"id\" = 1 CONNECT BY PRIOR \"id\" = \"id\""},
      {sc::Dialect::MySQL, "CREATE TABLE t_like LIKE users"},
      {sc::Dialect::PostgreSQL, "SELECT * FROM UNNEST(ARRAY[1, 2])"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users TABLESAMPLE BERNOULLI(10)"},
      {sc::Dialect::PostgreSQL, "SELECT id FROM users TABLESAMPLE SYSTEM(5)"},
      {sc::Dialect::PostgreSQL, "EXPLAIN SELECT id FROM users"},
      {sc::Dialect::PostgreSQL, "CREATE INDEX idx_part ON users (dept) WHERE dept IS NOT NULL"},
      {sc::Dialect::PostgreSQL, "DROP INDEX CONCURRENTLY idx_c"},
      {sc::Dialect::MySQL, "SELECT id FROM users WHERE name REGEXP '^a'"},
      {sc::Dialect::PostgreSQL, "CREATE TABLE t_as AS SELECT id FROM users WITH NO DATA"},
  };

  sc::LanguageOptions opts;
  opts.cstDirectModelLowering = true;
  for (std::size_t i = 0; i < fallbacks.size(); ++i) {
    const auto &tc = fallbacks[i];
    const auto comp = sc::compile(tc.dialect, tc.sql, opts, &cat);
    const std::string tag = "fallback#" + std::to_string(i) + " [" + tc.sql + "]";
    check(comp && comp->ok(), "fallback failed: " + tag);
    check(!comp->usedStrictCstFastPath && !comp->parseArena_,
          "expected parser fallback (and released ParseArena): " + tag);
  }
  std::cout << "Fallback matrix: " << fallbacks.size() << "/" << fallbacks.size() << " fell back cleanly\n";
}

void testThroughputBenchmark() {
  const auto cat = makeCatalog();
  std::string script;
  script.reserve(24 * 1024);
  for (int i = 0; i < 200; ++i) {
    script += "SELECT u.id, u.name FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > ";
    script += std::to_string(i);
    script += " ORDER BY u.id LIMIT 10;\n";
  }

  sc::LanguageOptions directOpts;
  directOpts.cstDirectModelLowering = true;
  directOpts.limits.statements = 512;
  sc::LanguageOptions legacyOpts;
  legacyOpts.cstDirectModelLowering = false;
  legacyOpts.forceLegacyParser = true;
  legacyOpts.limits.statements = 512;

  const auto t0 = std::chrono::steady_clock::now();
  const auto directComp = sc::compile(sc::Dialect::PostgreSQL, script, directOpts, &cat);
  const auto directMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();

  const auto t1 = std::chrono::steady_clock::now();
  const auto legacyComp = sc::compile(sc::Dialect::PostgreSQL, script, legacyOpts, &cat);
  const auto legacyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t1)
                            .count();

  check(directComp && directComp->ok() && directComp->usedStrictCstFastPath &&
            !directComp->parseArena_ && directComp->model.roots.size() == 200,
        "200-stmt direct compile failed");
  check(legacyComp && legacyComp->ok() && !legacyComp->usedStrictCstFastPath &&
            !legacyComp->parseArena_ && legacyComp->model.roots.size() == 200,
        "200-stmt legacy compile failed");
  check(directComp->model.roots.size() == 200, "expected 200 direct roots");
  check(directMs < 2000, "200-stmt direct compile exceeded 2000 ms budget");

  std::cout << "Benchmark 200-stmt script: direct=" << directMs << " ms, legacy=" << legacyMs
            << " ms\n";

  // SqlQueryGraph direct + early-cutoff benchmark on 100-statement script
  std::string qgScript;
  for (int i = 0; i < 100; ++i) {
    qgScript += "SELECT id, name FROM users WHERE id > " + std::to_string(i) + ";\n";
  }
  opt::SqlQueryGraph graph;
  graph.setPreferCstDirectModelLowering(true);
  opt::LintOptions lintOpts;
  lintOpts.enabled = true;
  const std::string uri = "file:///bench_100_direct.sql";
  const auto r1 = graph.analyzeScriptContext(
      uri, qgScript, sc::Dialect::PostgreSQL, directOpts, &cat, 1, {}, lintOpts,
      false, false, false);
  check(r1.compilation && r1.compilation->ok() && r1.compilation->usedStrictCstFastPath &&
            !r1.compilation->parseArena_ && r1.compilation->model.roots.size() == 100,
        "QueryGraph 100-stmt direct run failed");
  const auto r2 = graph.analyzeScriptContext(
      uri, qgScript + "   \n", sc::Dialect::PostgreSQL, directOpts, &cat, 1, {}, lintOpts,
      false, false, false);
  check(r2.usedEarlyCutoff, "QueryGraph whitespace edit should hit early cutoff");
  const auto st = graph.stats();
  check(st.cstDirectModelHits >= 1 && st.cstEarlyCutoffs >= 1,
        "QueryGraph direct hit + early cutoff stats missing");
}

void testSingleStatementGreenTokensAndToolingParity() {
  const auto cat = makeCatalog();
  const std::string sql =
      "/* lead */ SELECT * FROM users u -- inline\n"
      "WHERE u.id = 1;";
  const auto cst = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, sql, {});
  check(cst.green != nullptr, "expected Green CST");
  const quesail::sql::cst::GreenNode *stmtNode = nullptr;
  for (const auto &ch : cst.green->children) {
    if (std::holds_alternative<std::shared_ptr<const quesail::sql::cst::GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const quesail::sql::cst::GreenNode>>(ch);
      if (sub && sub->kind == quesail::sql::cst::SyntaxKind::Statement) {
        stmtNode = sub.get();
        break;
      }
    }
  }
  check(stmtNode != nullptr, "expected Statement green node");

  sc::LanguageOptions legacyOpts;
  legacyOpts.cstDirectModelLowering = false;
  legacyOpts.forceLegacyParser = true;
  const auto direct = sc::compileCstDirectFromGreen(
      sc::Dialect::PostgreSQL, sql, *stmtNode, {}, &cat);
  const auto legacy = sc::compile(sc::Dialect::PostgreSQL, sql, legacyOpts, &cat);
  check(direct && direct->ok() && direct->usedStrictCstFastPath && !direct->parseArena_,
        "single-statement Green direct compile failed");
  check(legacy && legacy->ok(), "legacy compile failed");
  check(direct->model.roots.size() == 1 &&
            direct->model.front().kind == sc::StatementKind::Select,
        "expected 1 model Select root without legacy statements");
  check(direct->tokens.size() == legacy->tokens.size(),
        "token count mismatch (direct=" + std::to_string(direct->tokens.size()) +
            ", legacy=" + std::to_string(legacy->tokens.size()) + ")");
  for (std::size_t i = 0; i < direct->tokens.size(); ++i) {
    check(direct->tokens[i].kind == legacy->tokens[i].kind,
          "token kind mismatch at " + std::to_string(i));
    check(direct->tokens[i].range.begin == legacy->tokens[i].range.begin &&
              direct->tokens[i].range.end == legacy->tokens[i].range.end,
          "token range mismatch at " + std::to_string(i));
  }

  opt::LintOptions lintOpts;
  lintOpts.enabled = true;
  const auto directLint = opt::lintSql(sc::Dialect::PostgreSQL, sql, *direct, &cat, {}, lintOpts);
  const auto legacyLint = opt::lintSql(sc::Dialect::PostgreSQL, sql, *legacy, &cat, {}, lintOpts);
  check(directLint.size() == legacyLint.size(), "lint diagnostic count mismatch");

  const auto directFixes = sc::computeSqlQuickFixes(
      sc::Dialect::PostgreSQL, sql, *direct, &cat, {}, std::string::npos);
  const auto legacyFixes = sc::computeSqlQuickFixes(
      sc::Dialect::PostgreSQL, sql, *legacy, &cat, {}, std::string::npos);
  check(directFixes.size() == legacyFixes.size(), "quick fix count mismatch");

  const auto directHints = sc::computeSqlInlayHints(sc::Dialect::PostgreSQL, sql, *direct, &cat);
  const auto legacyHints = sc::computeSqlInlayHints(sc::Dialect::PostgreSQL, sql, *legacy, &cat);
  check(directHints.size() == legacyHints.size(), "inlay hint count mismatch");

  // 200-statement incremental single-statement edit benchmark via analyzeWithExternalCst.
  std::string big;
  big.reserve(24 * 1024);
  for (int i = 0; i < 200; ++i) {
    big += "SELECT u.id, u.name FROM users u INNER JOIN orders o ON u.id = o.user_id WHERE o.total > ";
    big += std::to_string(i) + ";\n";
  }
  const std::string editTarget = "o.total > 199;";
  const auto pos = big.find(editTarget);
  check(pos != std::string::npos, "edit target missing");
  std::string edited = big;
  edited.replace(pos, editTarget.size(), "o.total > 999;");

  auto runExternalBench = [&](bool directMode, bool fineExternal) {
    opt::SqlQueryGraph g;
    g.setPreferCstDirectModelLowering(directMode);
    const std::string u = directMode ? (fineExternal ? "file:///ext_direct_fine.sql" : "file:///ext_direct.sql")
                                     : "file:///ext_legacy.sql";
    auto cst1 = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, big, {}, nullptr, !fineExternal);
    (void)g.analyzeWithExternalCst(u, cst1.green, big, sc::Dialect::PostgreSQL, {}, &cat, 1, {}, lintOpts);
    auto cst2 = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, edited, {}, nullptr, !fineExternal);
    const auto ts = std::chrono::steady_clock::now();
    auto res = g.analyzeWithExternalCst(u, cst2.green, edited, sc::Dialect::PostgreSQL, {}, &cat, 1, {}, lintOpts);
    const auto ms = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - ts)
                        .count();
    check(res.cacheHits >= 199, "expected >= 199 statement cache hits after 1-stmt edit");
    return ms;
  };
  const auto extDirectUs = runExternalBench(true, false);
  const auto extDirectFineUs = runExternalBench(true, true);
  const auto extLegacyUs = runExternalBench(false, false);
  std::cout << "Incremental 200-stmt analyzeWithExternalCst (1 edited): direct(coarse-ext)=" << extDirectUs
            << " us, direct(fine-cst)=" << extDirectFineUs << " us, legacy=" << extLegacyUs << " us\n";
}

void testDirectCstDefaultAndHardeningGuards() {
  const auto cat = makeCatalog();
  opt::SqlQueryGraph defaultGraph;
  check(defaultGraph.preferCstDirectModelLowering(),
        "SqlQueryGraph must default to direct CST model lowering");

  sc::LanguageOptions directOpts;
  directOpts.cstDirectModelLowering = true;

  // (a) ORDER BY positional ordinal populates outputColumn and produces inlay hint.
  const std::string ordSql = "SELECT name AS n FROM users ORDER BY 1";
  const auto ordComp = sc::compile(sc::Dialect::PostgreSQL, ordSql, directOpts, &cat);
  check(ordComp && ordComp->ok() && ordComp->usedStrictCstFastPath && !ordComp->parseArena_ && !ordComp->model.roots.empty(),
        "ORDER BY ordinal direct compile failed");
  const auto &ordStmt = ordComp->model.at(ordComp->model.roots.front() - 1);
  check(!ordStmt.orderBy.empty() &&
            ordStmt.expressions[ordStmt.orderBy[0].expression].outputColumn == std::size_t(0),
        "ORDER BY 1 must set outputColumn = 0 on direct CST");
  const auto hints = sc::computeSqlInlayHints(sc::Dialect::PostgreSQL, ordSql, *ordComp, &cat);
  check(hints.size() == 1 && hints[0].label == "/* n */",
        "ORDER BY 1 direct CST must emit inlay hint /* n */");

  // (b) CTE query preserves catalogChecked and column lineage traces to base table.
  const std::string cteSql = "WITH active AS (SELECT u.id, u.name FROM users u) SELECT a.name FROM active a";
  const auto cteComp = sc::compile(sc::Dialect::PostgreSQL, cteSql, directOpts, &cat);
  check(cteComp && cteComp->ok() && cteComp->usedStrictCstFastPath && !cteComp->parseArena_ && !cteComp->model.roots.empty(),
        "CTE direct compile failed");
  const auto &cteRoot = cteComp->model.at(cteComp->model.roots.front() - 1);
  check(cteRoot.catalogChecked, "CTE direct CST query must preserve catalogChecked");
  const auto lineage = opt::formatColumnLineage(cteRoot, 0, cteComp->model);
  check(lineage && lineage->find("users.name") != std::string::npos,
        "formatColumnLineage must trace direct CST CTE back to users.name");

  // (c) Optimizer hint comments fall back cleanly to legacy parser.
  sc::LanguageOptions polarOpts = directOpts;
  polarOpts.extension = sc::SqlExtension::PolarDbPostgres;
  const auto hintComp = sc::compile(
      sc::Dialect::PostgreSQL, "SELECT /*+ SET(polar_csi.enable_query on) */ 1", polarOpts, &cat);
  check(hintComp && hintComp->ok() && !hintComp->model.polarDbHints.empty() &&
            hintComp->model.polarDbHints.front().begin == 7,
        "optimizer hint comment must fall back to legacy parser and populate polarDbHints");

  // (d) Oracle strict-CST default graduation + uppercase folding + Oracle FROM/AS guards.
  const auto oraCat = makeOracleCatalog();
  const std::string oraSql = "SELECT u.id, u.name FROM users u WHERE u.id > 1 ORDER BY u.id";
  const auto oraDefault = sc::compile(sc::Dialect::Oracle, oraSql, {}, &oraCat);
  check(oraDefault && oraDefault->ok() && oraDefault->usedStrictCstFastPath &&
            !oraDefault->parseArena_ && !oraDefault->model.roots.empty(),
        "Oracle default compile must graduate onto strict-CST");
  const auto &oraRoot = oraDefault->model.at(oraDefault->model.roots.front() - 1);
  check(!oraRoot.tables.empty() && oraRoot.tables[0].name.back() == "USERS" &&
            oraRoot.tables[0].alias == "U",
        "Oracle strict-CST must uppercase unquoted table name and alias");
  check(!oraRoot.projections.empty() &&
            oraRoot.expressions[oraRoot.projections[0].expression].value == "ID",
        "Oracle strict-CST must uppercase unquoted column identifier");
  const auto oraNoFrom = sc::compile(sc::Dialect::Oracle, "SELECT 1", {}, &oraCat);
  check(oraNoFrom && !oraNoFrom->ok(), "Oracle SELECT 1 without FROM must still fail");
  const auto oraAsAlias = sc::compile(sc::Dialect::Oracle, "SELECT u.id FROM users AS u", {}, &oraCat);
  check(oraAsAlias && !oraAsAlias->ok(), "Oracle FROM users AS u must still fail");

  // (e) High-frequency lifted clauses run on default strict-CST across all graduated engines.
  const std::string liftedSql =
      "SELECT DISTINCT u.name FROM users u WHERE u.dept IS NOT NULL AND "
      "u.id IN (1, 2, 3) AND u.salary BETWEEN 10 AND 100 AND u.name LIKE 'a%'";
  for (const auto d : {sc::Dialect::PostgreSQL, sc::Dialect::MySQL, sc::Dialect::MariaDB,
                       sc::Dialect::SQLServer, sc::Dialect::Oracle, sc::Dialect::TiDB,
                       sc::Dialect::OceanBase, sc::Dialect::Snowflake, sc::Dialect::H2}) {
    const auto &dCat = (d == sc::Dialect::Oracle || d == sc::Dialect::Snowflake || d == sc::Dialect::H2)
                           ? oraCat : cat;
    const auto comp = sc::compile(d, liftedSql, {}, &dCat);
    check(comp && comp->ok() && comp->usedStrictCstFastPath && !comp->parseArena_ &&
              !comp->model.roots.empty(),
          "lifted clauses must compile on default strict-CST for " +
              std::string(sc::dialectSpecFor(d).canonicalName));
  }
  for (const char *fallbackSql : {
           "SELECT id FROM users WHERE active IS TRUE",
           "SELECT DISTINCT ON (dept) id, dept FROM users ORDER BY dept, id",
           "SELECT id FROM users WHERE id IN (SELECT user_id FROM orders)"}) {
    const auto comp = sc::compile(sc::Dialect::PostgreSQL, fallbackSql, {}, &cat);
    check(comp && comp->ok() && !comp->usedStrictCstFastPath && !comp->parseArena_,
          std::string("non-lifted form must fall back cleanly: ") + fallbackSql);
  }

  // (f) Second batch lifted clauses: GROUP BY / HAVING + core aggregates + UNION ALL.
  const std::string groupSql =
      "SELECT o.user_id, SUM(o.total) AS total_sum, COUNT(o.id) AS cnt FROM orders o "
      "GROUP BY o.user_id HAVING SUM(o.total) > 100";
  const std::string unionSql = "SELECT id FROM users UNION ALL SELECT user_id FROM orders";
  for (const auto d : {sc::Dialect::PostgreSQL, sc::Dialect::MySQL, sc::Dialect::MariaDB,
                       sc::Dialect::SQLServer, sc::Dialect::Oracle, sc::Dialect::TiDB,
                       sc::Dialect::OceanBase, sc::Dialect::Snowflake, sc::Dialect::H2}) {
    const auto &dCat = (d == sc::Dialect::Oracle || d == sc::Dialect::Snowflake || d == sc::Dialect::H2)
                           ? oraCat : cat;
    const auto gComp = sc::compile(d, groupSql, {}, &dCat);
    check(gComp && gComp->ok() && gComp->usedStrictCstFastPath && !gComp->parseArena_ &&
              !gComp->model.roots.empty(),
          "GROUP BY/HAVING/SUM/COUNT must compile on default strict-CST for " +
              std::string(sc::dialectSpecFor(d).canonicalName));
    const auto uComp = sc::compile(d, unionSql, {}, &dCat);
    check(uComp && uComp->ok() && !uComp->usedStrictCstFastPath && !uComp->parseArena_,
          "UNION ALL must conservatively fall back until set-op typing lands for " +
              std::string(sc::dialectSpecFor(d).canonicalName));
  }
}

void testMainParserGreenToModelLowering() {
  const auto cat = makeCatalog();
  const auto oraCat = makeOracleCatalog();
  const std::vector<const char *> shapes = {
      "SELECT u.id, u.name FROM users u INNER JOIN orders o ON u.id = o.user_id "
      "WHERE o.total > 10 ORDER BY u.id",
      "SELECT o.user_id, SUM(o.total) AS total_sum FROM orders o "
      "GROUP BY o.user_id HAVING SUM(o.total) > 100 ORDER BY o.user_id",
      "SELECT DISTINCT u.name, CASE WHEN u.id > 0 THEN 'yes' ELSE 'no' END AS flag FROM users u",
      "WITH active AS (SELECT u.id, u.name FROM users u WHERE u.id > 0) "
      "SELECT a.id, a.name FROM active a",
      "SELECT id FROM users UNION ALL SELECT user_id FROM orders",
      "INSERT INTO users (id, name) VALUES (1, 'alice')",
      "UPDATE users SET name = 'bob' WHERE id = 1",
      "DELETE FROM users WHERE id = 1",
  };
  sc::LanguageOptions legacyOpts;
  legacyOpts.cstDirectModelLowering = false;
  legacyOpts.forceLegacyParser = true;
  std::size_t verified = 0;
  for (const auto d : {sc::Dialect::PostgreSQL, sc::Dialect::MySQL, sc::Dialect::MariaDB,
                       sc::Dialect::SQLServer, sc::Dialect::SQLite, sc::Dialect::Oracle,
                       sc::Dialect::TiDB, sc::Dialect::OceanBase, sc::Dialect::Snowflake,
                       sc::Dialect::H2}) {
    const auto &dCat = (d == sc::Dialect::Oracle || d == sc::Dialect::Snowflake || d == sc::Dialect::H2)
                           ? oraCat : cat;
    for (const char *sql : shapes) {
      const auto mainCst = quesail::sql::cst::parseSqlCstWithMainParser(d, sql, {}, &dCat);
      check(mainCst.cst.green != nullptr && mainCst.cst.green->toText() == sql,
            "main-parser CST must be lossless");
      const auto lowered = sc::lowerCstToModel(*mainCst.cst.green, sql, d, &dCat, {}, {});
      const auto legacy = sc::compile(d, sql, legacyOpts, &dCat);
      const std::string tag = std::string(sc::dialectSpecFor(d).canonicalName) + " [" + sql + "]";
      if (d == sc::Dialect::SQLite &&
          (std::string_view(sql).find("WITH ") == 0 ||
           std::string_view(sql).find("GROUP BY") != std::string_view::npos ||
           std::string_view(sql).find("UNION") != std::string_view::npos)) {
        check(!lowered.supported,
              "SQLite WITH/GROUP BY/UNION must conservatively fall back: " + tag);
        ++verified;
        continue;
      }
      check(lowered.supported && lowered.diagnostics.empty() && !lowered.program.roots.empty(),
            "lowerCstToModel on main-parser GreenNode must succeed: " + tag +
                " (supported=" + std::to_string(lowered.supported) +
                ", diags=" + std::to_string(lowered.diagnostics.size()) +
                ", firstDiag=" +
                (lowered.diagnostics.empty() ? std::string{} : lowered.diagnostics.front().message) +
                ")");
      check(legacy && legacy->ok() && !legacy->model.roots.empty(),
            "legacy baseline compile must succeed: " + tag);
      const auto &dq = lowered.program.at(lowered.program.roots.front() - 1);
      const auto &lq = legacy->model.at(legacy->model.roots.front() - 1);
      const bool setOpMatch =
          dq.setOperation.has_value() == lq.setOperation.has_value() &&
          (!dq.setOperation.has_value() ||
           (dq.setOperation->kind == lq.setOperation->kind &&
            dq.setOperation->all == lq.setOperation->all));
      const bool branchMatch =
          dq.setOperation.has_value() ||
          (dq.tables.size() == lq.tables.size() &&
           dq.projections.size() == lq.projections.size() &&
           (dq.where != 0) == (lq.where != 0) &&
           dq.groupBy.size() == lq.groupBy.size() &&
           (dq.having != 0) == (lq.having != 0));
      check(dq.kind == lq.kind && setOpMatch && branchMatch &&
                dq.orderBy.size() == lq.orderBy.size() &&
                dq.ctes.size() == lq.ctes.size() &&
                dq.target.has_value() == lq.target.has_value() &&
                dq.assignments.size() == lq.assignments.size() &&
                dq.rows.size() == lq.rows.size(),
            "main-parser GreenNode lowering must match legacy model: " + tag);
      ++verified;
    }
  }
  std::cout << "Main-Parser GreenNode lowering: " << verified << "/" << verified
            << " assertions passed\n";

  // Extended shapes: window functions, derived tables, correlated EXISTS, and core DDL.
  const std::vector<const char *> extShapes = {
      "SELECT u.id, ROW_NUMBER() OVER (PARTITION BY u.dept ORDER BY u.id) AS rn FROM users u",
      "SELECT d.id FROM (SELECT u.id FROM users u WHERE u.id > 0) d",
      "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE o.user_id = u.id)",
      "CREATE TABLE widgets (id INT NOT NULL PRIMARY KEY, title VARCHAR(64))",
      "DROP TABLE users",
  };
  std::size_t extVerified = 0;
  for (const auto d : {sc::Dialect::PostgreSQL, sc::Dialect::MySQL, sc::Dialect::MariaDB,
                       sc::Dialect::SQLServer, sc::Dialect::Oracle}) {
    const auto &dCat = (d == sc::Dialect::Oracle) ? oraCat : cat;
    for (const char *sql : extShapes) {
      const auto mainCst = quesail::sql::cst::parseSqlCstWithMainParser(d, sql, {}, &dCat);
      check(mainCst.cst.green != nullptr && mainCst.cst.green->toText() == sql,
            "main-parser CST (ext) must be lossless");
      const auto lowered = sc::lowerCstToModel(*mainCst.cst.green, sql, d, &dCat, {}, {});
      const auto legacy = sc::compile(d, sql, legacyOpts, &dCat);
      const std::string tag = std::string(sc::dialectSpecFor(d).canonicalName) + " [" + sql + "]";
      check(lowered.supported && lowered.diagnostics.empty() && !lowered.program.roots.empty(),
            "lowerCstToModel on main-parser GreenNode (ext) must succeed: " + tag +
                " (supported=" + std::to_string(lowered.supported) +
                ", diags=" + std::to_string(lowered.diagnostics.size()) +
                ", firstDiag=" +
                (lowered.diagnostics.empty() ? std::string{} : lowered.diagnostics.front().message) +
                ")");
      check(legacy && legacy->ok() && !legacy->model.roots.empty(),
            "legacy baseline compile (ext) must succeed: " + tag);
      const auto &dq = lowered.program.at(lowered.program.roots.front() - 1);
      const auto &lq = legacy->model.at(legacy->model.roots.front() - 1);
      check(dq.kind == lq.kind &&
                dq.projections.size() == lq.projections.size() &&
                (dq.where != 0) == (lq.where != 0) &&
                dq.ddl.has_value() == lq.ddl.has_value() &&
                (!dq.ddl.has_value() ? dq.tables.size() == lq.tables.size()
                                     : (dq.ddl->object == lq.ddl->object &&
                                        dq.ddl->name == lq.ddl->name &&
                                        dq.ddl->definitions.size() == lq.ddl->definitions.size() &&
                                        dq.ddl->columns.size() == lq.ddl->columns.size())),
            "main-parser GreenNode lowering (ext) must match legacy model: " + tag);
      ++extVerified;
    }
  }
  std::cout << "Main-Parser GreenNode lowering (ext): " << extVerified << "/" << extVerified
            << " assertions passed\n";

  // Additional DDL, VALUES, MERGE, and UPSERT convergence shapes.
  const std::vector<ParityCase> extraMainShapes = {
      {sc::Dialect::PostgreSQL, "ALTER TABLE users ADD COLUMN age INT"},
      {sc::Dialect::MySQL, "ALTER TABLE users ADD COLUMN age INT"},
      {sc::Dialect::MariaDB, "ALTER TABLE users ADD COLUMN age INT"},
      {sc::Dialect::PostgreSQL, "CREATE VIEW active_users_v AS SELECT id, name FROM users WHERE id > 0"},
      {sc::Dialect::MySQL, "CREATE VIEW active_users_v AS SELECT id, name FROM users WHERE id > 0"},
      {sc::Dialect::MariaDB, "CREATE VIEW active_users_v AS SELECT id, name FROM users WHERE id > 0"},
      {sc::Dialect::SQLServer, "CREATE VIEW active_users_v AS SELECT id, name FROM users WHERE id > 0"},
      {sc::Dialect::Oracle, "CREATE VIEW active_users_v AS SELECT id, name FROM users WHERE id > 0"},
      {sc::Dialect::PostgreSQL, "CREATE INDEX idx_users_dept ON users (dept)"},
      {sc::Dialect::MySQL, "CREATE INDEX idx_users_dept ON users (dept)"},
      {sc::Dialect::MariaDB, "CREATE INDEX idx_users_dept ON users (dept)"},
      {sc::Dialect::SQLServer, "CREATE INDEX idx_users_dept ON users (dept)"},
      {sc::Dialect::Oracle, "CREATE INDEX idx_users_dept ON users (dept)"},
      {sc::Dialect::PostgreSQL, "VALUES (1, 'a'), (2, 'b')"},
      {sc::Dialect::SQLite, "VALUES (1, 'a'), (2, 'b')"},
      {sc::Dialect::PostgreSQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON CONFLICT DO NOTHING"},
      {sc::Dialect::MySQL, "INSERT INTO users (id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = 'b'"},
      {sc::Dialect::MariaDB, "INSERT INTO users (id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = 'b'"},
      {sc::Dialect::TiDB, "INSERT INTO users (id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = 'b'"},
      {sc::Dialect::OceanBase, "INSERT INTO users (id, name) VALUES (1, 'a') ON DUPLICATE KEY UPDATE name = 'b'"},
  };
  std::size_t extraVerified = 0;
  for (const auto &tc : extraMainShapes) {
    const auto &dCat = (tc.dialect == sc::Dialect::Oracle) ? oraCat : cat;
    const auto mainCst = quesail::sql::cst::parseSqlCstWithMainParser(tc.dialect, tc.sql, {}, &dCat);
    check(mainCst.cst.green != nullptr && mainCst.cst.green->toText() == tc.sql,
          "main-parser CST (extra) must be lossless");
    const auto lowered = sc::lowerCstToModel(*mainCst.cst.green, tc.sql, tc.dialect, &dCat, {}, {});
    const auto legacy = sc::compile(tc.dialect, tc.sql, legacyOpts, &dCat);
    const std::string tag = std::string(sc::dialectSpecFor(tc.dialect).canonicalName) + " [" + tc.sql + "]";
    check(lowered.supported && lowered.diagnostics.empty() && !lowered.program.roots.empty(),
          "lowerCstToModel on main-parser GreenNode (extra) must succeed: " + tag);
    check(legacy && legacy->ok() && !legacy->model.roots.empty(),
          "legacy baseline compile (extra) must succeed: " + tag);
    const auto &dq = lowered.program.at(lowered.program.roots.front() - 1);
    const auto &lq = legacy->model.at(legacy->model.roots.front() - 1);
    check(dq.kind == lq.kind && dq.valuesQuery == lq.valuesQuery &&
              dq.ddl.has_value() == lq.ddl.has_value(),
          "main-parser GreenNode lowering (extra) must match legacy model: " + tag);
    ++extraVerified;
  }
  std::cout << "Main-Parser GreenNode lowering (extra): " << extraVerified << "/" << extraVerified
            << " assertions passed (total " << (verified + extVerified + extraVerified) << ")\n";

  // Wave 4: CastExpression + 14 newly graduated engines (total 24 graduated engines).
  const std::vector<std::tuple<sc::Dialect, sc::SqlExtension, const char *>> wave4Cases = {
      {sc::Dialect::Db2, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Trino, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::SparkSql, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::GoogleSql, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Firebird, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Databend, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::MySQL, sc::SqlExtension::ClickHouse, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::CockroachDb, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::MySQL, sc::SqlExtension::Doris, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::MySQL, sc::SqlExtension::StarRocks, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Oracle, sc::SqlExtension::Dameng, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::Greenplum, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None, "SELECT CAST(u.id AS VARCHAR) FROM users u WHERE u.id > 0"},
      {sc::Dialect::MySQL, sc::SqlExtension::None, "SELECT CAST(u.id AS CHAR) FROM users u WHERE u.id > 0"},
      {sc::Dialect::SQLite, sc::SqlExtension::None, "SELECT CAST(u.id AS TEXT) FROM users u WHERE u.id > 0"},
  };
  std::size_t w4Verified = 0;
  for (const auto &[d, ext, sql] : wave4Cases) {
    const bool foldsUpper =
        (d == sc::Dialect::Db2 || d == sc::Dialect::Firebird || d == sc::Dialect::Oracle);
    const auto &dCat = foldsUpper ? oraCat : cat;
    sc::LanguageOptions opts;
    opts.extension = ext;
    sc::LanguageOptions leg = legacyOpts;
    leg.extension = ext;
    const auto defComp = sc::compile(d, sql, opts, &dCat);
    const auto legComp = sc::compile(d, sql, leg, &dCat);
    const std::string tag = std::string(sc::dialectSpecFor(d).canonicalName) +
                            " ext=" + std::to_string(static_cast<int>(ext)) + " [" + sql + "]";
    check(defComp && defComp->ok() && !defComp->model.roots.empty(),
          "Wave 4 graduated default compile must succeed: " + tag +
              (defComp && !defComp->diagnostics.empty() ? " (" + defComp->diagnostics.front().message + ")" : ""));
    check(legComp && legComp->ok() && !legComp->model.roots.empty(),
          "Wave 4 legacy compile must succeed: " + tag);
    // CastExpression may still fall back if un-graduated; all 14 engines must run strict-CST!
    if (std::string_view(sql).find("CAST(") == std::string_view::npos) {
      check(defComp->usedStrictCstFastPath && !defComp->parseArena_,
            "Wave 4 graduated engine must run strict-CST: " + tag);
    }
    const auto mainCst = quesail::sql::cst::parseSqlCstWithMainParser(d, sql, opts, &dCat);
    const auto lowered = sc::lowerCstToModel(*mainCst.cst.green, sql, d, &dCat, {}, opts);
    check(lowered.supported && lowered.diagnostics.empty() && !lowered.program.roots.empty(),
          "Wave 4 main-parser GreenNode lowering must succeed: " + tag);
    ++w4Verified;
  }
  std::cout << "Wave 4 graduated engines & CastExpression: " << w4Verified << "/" << w4Verified
            << " assertions passed\n";

  // Wave 5: broad dialect graduation (~60+ SQL engines running zero-ASTContext strict-CST).
  const std::vector<std::tuple<sc::Dialect, sc::SqlExtension, const char *>> wave5Cases = {
      {sc::Dialect::Vertica, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Teradata, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Impala, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Dremio, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::HsqlDb, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::MonetDb, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Flink, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Drill, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Druid, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Kylin, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::Phoenix, sc::SqlExtension::None, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::Redshift, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::YugabyteDb, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::TimescaleDb, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::Vastbase, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::IvorySql, "SELECT u.id, u.name FROM users u WHERE u.id > 0 ORDER BY u.id"},
  };
  std::size_t w5Verified = 0;
  for (const auto &[d, ext, sql] : wave5Cases) {
    const bool foldsUpper =
        (d == sc::Dialect::HsqlDb || d == sc::Dialect::Phoenix);
    const auto &dCat = foldsUpper ? oraCat : cat;
    sc::LanguageOptions opts;
    opts.extension = ext;
    const auto defComp = sc::compile(d, sql, opts, &dCat);
    const std::string tag = std::string(sc::dialectSpecFor(d).canonicalName) +
                            " ext=" + std::to_string(static_cast<int>(ext));
    check(defComp && defComp->ok() && !defComp->model.roots.empty() &&
              defComp->usedStrictCstFastPath && !defComp->parseArena_,
          "Wave 5 graduated engine must run strict-CST cleanly: " + tag);
    ++w5Verified;
  }
  std::cout << "Wave 5 broad dialect graduation: " << w5Verified << "/" << w5Verified
            << " assertions passed\n";
}

} // namespace

int main() {
  check(verifyIrHeadersExcludeLegacyAst(), "IR header isolation runtime check failed");
  testMultiDialectParityMatrix();
  testConservativeFallbackMatrix();
  testThroughputBenchmark();
  testSingleStatementGreenTokensAndToolingParity();
  testDirectCstDefaultAndHardeningGuards();
  testMainParserGreenToModelLowering();
  std::cout << "quesail-sql-cst-direct-parity-bench passed\n";
  return 0;
}
