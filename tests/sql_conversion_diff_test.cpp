#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/conversion_matrix.hpp"
#include <iostream>
#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <vector>

using namespace quesail::sql::compiler;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

struct SqliteDb {
  sqlite3 *db = nullptr;
  SqliteDb() {
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
      std::string err = db ? sqlite3_errmsg(db) : "unknown error";
      if (db)
        sqlite3_close(db);
      throw std::runtime_error("sqlite3_open failed: " + err);
    }
  }
  ~SqliteDb() {
    if (db)
      sqlite3_close(db);
  }
  SqliteDb(const SqliteDb &) = delete;
  SqliteDb &operator=(const SqliteDb &) = delete;
};

void execSql(sqlite3 *db, const std::string &sql) {
  char *errMsg = nullptr;
  const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &errMsg);
  if (rc != SQLITE_OK) {
    std::string err = errMsg ? errMsg : sqlite3_errmsg(db);
    if (errMsg)
      sqlite3_free(errMsg);
    throw std::runtime_error("sqlite3_exec failed: " + err + "\nSQL: " + sql);
  }
}

using Row = std::vector<std::string>;

std::vector<Row> queryRows(sqlite3 *db, const std::string &sql) {
  sqlite3_stmt *stmt = nullptr;
  const int rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
  if (rc != SQLITE_OK) {
    throw std::runtime_error(std::string("sqlite3_prepare_v2 failed: ") +
                             sqlite3_errmsg(db) + "\nSQL: " + sql);
  }
  std::vector<Row> rows;
  const int colCount = sqlite3_column_count(stmt);
  while (true) {
    const int stepRc = sqlite3_step(stmt);
    if (stepRc == SQLITE_ROW) {
      Row r;
      r.reserve(static_cast<std::size_t>(colCount));
      for (int c = 0; c < colCount; ++c) {
        const unsigned char *txt = sqlite3_column_text(stmt, c);
        r.emplace_back(txt ? reinterpret_cast<const char *>(txt) : "<NULL>");
      }
      rows.push_back(std::move(r));
    } else if (stepRc == SQLITE_DONE) {
      break;
    } else {
      std::string err = sqlite3_errmsg(db);
      sqlite3_finalize(stmt);
      throw std::runtime_error("sqlite3_step failed: " + err + "\nSQL: " + sql);
    }
  }
  sqlite3_finalize(stmt);
  return rows;
}

std::string convertChecked(Dialect source, const std::string &sql,
                           const ConversionOptions &opts) {
  const auto res = convertSql(source, Dialect::SQLite, sql, opts);
  if (!res.ok() || res.sql.empty()) {
    std::string msg = res.diagnostics.empty() ? "conversion failed"
                                              : res.diagnostics.front().message;
    throw std::runtime_error("convertSql(" + std::string(dialectName(source)) +
                             " -> SQLite) failed: " + msg + "\nInput: " + sql);
  }
  return res.sql;
}

} // namespace

int main() {
  try {
    SqliteDb sqlite;
    ConversionOptions opts;
    opts.enableCanonicalFunctionMatrix = true;

    // 1. Convert DDL across PostgreSQL, MySQL, and SQL Server -> SQLite and execute.
    const std::string pgDdl = convertChecked(
        Dialect::PostgreSQL,
        "CREATE TABLE pg_users ("
        "id SERIAL PRIMARY KEY, "
        "name VARCHAR(64) NOT NULL, "
        "score NUMERIC(10, 2), "
        "active BOOLEAN, "
        "meta JSONB, "
        "bio TEXT);",
        opts);
    execSql(sqlite.db, pgDdl);

    const std::string myDdl = convertChecked(
        Dialect::MySQL,
        "CREATE TABLE my_items ("
        "id INT AUTO_INCREMENT PRIMARY KEY, "
        "sku VARCHAR(32), "
        "qty INT, "
        "note LONGTEXT) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
        opts);
    execSql(sqlite.db, myDdl);

    const std::string msDdl = convertChecked(
        Dialect::SQLServer,
        "CREATE TABLE ms_orders ("
        "id INT IDENTITY PRIMARY KEY, "
        "customer NVARCHAR(64), "
        "paid BIT, "
        "amount DECIMAL(10, 2));",
        opts);
    execSql(sqlite.db, msDdl);

    // 2. Seed rows in converted tables.
    execSql(sqlite.db,
            "INSERT INTO pg_users (name, score, active, meta, bio) VALUES "
            "('Alice', 92.46, 1, '{\"tier\":1}', NULL), "
            "('Bob', 75.00, 0, '{\"tier\":2}', 'engineer');");
    execSql(sqlite.db,
            "INSERT INTO my_items (sku, qty, note) VALUES ('SKU-10', 5, 'fragile');");
    execSql(sqlite.db,
            "INSERT INTO ms_orders (customer, paid, amount) VALUES ('Alice', 1, 149.50);");

    // 3. Differential execution of converted MySQL queries.
    {
      const std::string sql = convertChecked(
          Dialect::MySQL,
          "SELECT id, IFNULL(bio, 'none'), IF(score > 80, 'high', 'low'), "
          "LOCATE('li', name), CHAR_LENGTH(name), UCASE(name), LCASE(name), "
          "SUBSTRING(name, 2, 3), IF(id - 1, 'nonzero', 'zero') "
          "FROM pg_users ORDER BY id;",
          opts);
      const auto rows = queryRows(sqlite.db, sql);
      require(rows.size() == 2, "MySQL query expected 2 rows");
      require(rows[0] == Row({"1", "none", "high", "2", "5", "ALICE", "alice", "lic", "zero"}),
              "MySQL row 0 mismatch");
      require(rows[1] == Row({"2", "engineer", "low", "0", "3", "BOB", "bob", "ob", "nonzero"}),
              "MySQL row 1 mismatch");
    }

    // 4. Differential execution of converted SQL Server queries.
    {
      const std::string sql = convertChecked(
          Dialect::SQLServer,
          "SELECT id, ISNULL(bio, 'empty'), IIF(score >= 90, 'A', 'B'), "
          "LEN(name), CHARINDEX('ob', name), SUBSTRING(name, 1, 3) "
          "FROM pg_users ORDER BY id;",
          opts);
      const auto rows = queryRows(sqlite.db, sql);
      require(rows.size() == 2, "SQL Server query expected 2 rows");
      require(rows[0] == Row({"1", "empty", "A", "5", "0", "Ali"}),
              "SQL Server row 0 mismatch");
      require(rows[1] == Row({"2", "engineer", "B", "3", "2", "Bob"}),
              "SQL Server row 1 mismatch");
    }

    // 5. Differential execution of converted Oracle queries.
    {
      const std::string sql = convertChecked(
          Dialect::Oracle,
          "SELECT id, NVL(bio, 'missing'), SUBSTR(name, 1, 2), INSTR(name, 'o') "
          "FROM pg_users ORDER BY id;",
          opts);
      const auto rows = queryRows(sqlite.db, sql);
      require(rows.size() == 2, "Oracle query expected 2 rows");
      require(rows[0] == Row({"1", "missing", "Al", "0"}),
              "Oracle row 0 mismatch");
      require(rows[1] == Row({"2", "engineer", "Bo", "2"}),
              "Oracle row 1 mismatch");
    }

    // 6. Differential execution of converted PostgreSQL queries.
    {
      const std::string sql = convertChecked(
          Dialect::PostgreSQL,
          "SELECT id, COALESCE(bio, 'n/a'), STRPOS(name, 'l'), CHAR_LENGTH(name), "
          "BTRIM('  hi  '), REPLACE(name, 'a', 'A'), ABS(-42), ROUND(score, 1) "
          "FROM pg_users ORDER BY id;",
          opts);
      const auto rows = queryRows(sqlite.db, sql);
      require(rows.size() == 2, "PostgreSQL query expected 2 rows");
      require(rows[0] == Row({"1", "n/a", "2", "5", "hi", "Alice", "42", "92.5"}),
              "PostgreSQL row 0 mismatch");
      require(rows[1] == Row({"2", "engineer", "0", "3", "hi", "Bob", "42", "75.0"}),
              "PostgreSQL row 1 mismatch");
    }

    // 7. Temporal keyword & multi-table cross-dialect join query.
    {
      const std::string dateSql =
          convertChecked(Dialect::MySQL, "SELECT CURDATE(), NOW();", opts);
      const auto dateRows = queryRows(sqlite.db, dateSql);
      require(dateRows.size() == 1 && dateRows[0].size() == 2 &&
                  !dateRows[0][0].empty() && !dateRows[0][1].empty(),
              "MySQL CURDATE()/NOW() execution failed in SQLite");

      const std::string joinSql = convertChecked(
          Dialect::MySQL,
          "SELECT u.name, i.sku, o.amount "
          "FROM pg_users u "
          "INNER JOIN ms_orders o ON o.customer = u.name "
          "INNER JOIN my_items i ON i.id = o.id;",
          opts);
      const auto joinRows = queryRows(sqlite.db, joinSql);
      require(joinRows.size() == 1 &&
                  joinRows[0][0] == "Alice" &&
                  joinRows[0][1] == "SKU-10",
              "Cross-dialect converted tables join query mismatch");
    }

    // 8. Phase 16B: Date/time, string, math/null, JSON path, pagination, and UPSERT differential tests
    {
      const std::string dtSql = convertChecked(
          Dialect::MySQL,
          "SELECT YEAR('2026-05-12'), MONTH('2026-05-12'), DAY('2026-05-12'), "
          "DATEDIFF('2026-05-20', '2026-05-12'), DATE_FORMAT('2026-05-12', '%Y/%m/%d');",
          opts);
      const auto dtRows = queryRows(sqlite.db, dtSql);
      require(dtRows.size() == 1 &&
                  dtRows[0] == Row({"2026", "5", "12", "8", "2026/05/12"}),
              "Date/time differential conversion mismatch");

      const std::string strSql = convertChecked(
          Dialect::MySQL,
          "SELECT LEFT(u.name, 3), RIGHT(u.name, 2), CONCAT(u.name, '-', i.sku), "
          "GREATEST(10, 25, 5), LEAST(10, 25, 5), NULLIF(i.qty, 5) "
          "FROM pg_users u INNER JOIN my_items i ON i.id = u.id ORDER BY u.id;",
          opts);
      const auto strRows = queryRows(sqlite.db, strSql);
      require(strRows.size() == 1 &&
                  strRows[0] == Row({"Ali", "ce", "Alice-SKU-10", "25", "5", "<NULL>"}),
              "String/comparison differential conversion mismatch");

      const std::string jsonSqlMy = convertChecked(
          Dialect::MySQL,
          "SELECT JSON_EXTRACT(meta, '$.tier') FROM pg_users ORDER BY id;",
          opts);
      const auto jsonRowsMy = queryRows(sqlite.db, jsonSqlMy);
      require(jsonRowsMy.size() == 2 &&
                  jsonRowsMy[0][0] == "1" && jsonRowsMy[1][0] == "2",
              "MySQL JSON_EXTRACT differential execution mismatch");

      const std::string jsonSqlMs = convertChecked(
          Dialect::SQLServer,
          "SELECT JSON_VALUE(meta, '$.tier') FROM pg_users ORDER BY id;",
          opts);
      const auto jsonRowsMs = queryRows(sqlite.db, jsonSqlMs);
      require(jsonRowsMs.size() == 2 &&
                  jsonRowsMs[0][0] == "1" && jsonRowsMs[1][0] == "2",
              "SQL Server JSON_VALUE differential execution mismatch");

      const std::string pageMs = convertChecked(
          Dialect::SQLServer,
          "SELECT TOP 1 name FROM pg_users ORDER BY id;",
          opts);
      const std::string pageMy = convertChecked(
          Dialect::MySQL,
          "SELECT name FROM pg_users ORDER BY id LIMIT 1, 1;",
          opts);
      const std::string pagePg = convertChecked(
          Dialect::PostgreSQL,
          "SELECT name FROM pg_users ORDER BY id OFFSET 1 ROWS FETCH NEXT 1 ROWS ONLY;",
          opts);
      require(queryRows(sqlite.db, pageMs) == std::vector<Row>{{"Alice"}} &&
                  queryRows(sqlite.db, pageMy) == std::vector<Row>{{"Bob"}} &&
                  queryRows(sqlite.db, pagePg) == std::vector<Row>{{"Bob"}},
              "Cross-dialect pagination differential execution mismatch");

      const std::string upsertPg = convertChecked(
          Dialect::PostgreSQL,
          "INSERT INTO pg_users (id, name, score, active, meta, bio) "
          "VALUES (1, 'Alice2', 99.0, 1, '{}', 'updated') "
          "ON CONFLICT (id) DO UPDATE SET name = EXCLUDED.name;",
          opts);
      execSql(sqlite.db, upsertPg);
      require(queryRows(sqlite.db, "SELECT name FROM pg_users WHERE id = 1;") ==
                  std::vector<Row>{{"Alice2"}},
              "PG -> SQLite ON CONFLICT DO UPDATE execution mismatch");

      const std::string insertIgnoreMy = convertChecked(
          Dialect::MySQL,
          "INSERT IGNORE INTO pg_users (id, name, score, active, meta, bio) "
          "VALUES (1, 'Ignored', 0, 0, '{}', NULL);",
          opts);
      execSql(sqlite.db, insertIgnoreMy);
      require(queryRows(sqlite.db, "SELECT name FROM pg_users WHERE id = 1;") ==
                  std::vector<Row>{{"Alice2"}},
              "MySQL INSERT IGNORE -> SQLite ON CONFLICT DO NOTHING execution mismatch");
    }

    // 9. Phase D-1b: CST-aware lossless conversion patch mode preserves comments & layout.
    {
      ConversionOptions patchOpts;
      patchOpts.enableCanonicalFunctionMatrix = true;
      patchOpts.preserveCommentsAndLayout = true;

      // Oracle -> PostgreSQL: NVL -> COALESCE, preserves line comment & indentation.
      const std::string oraSql =
          "-- keep user header\n"
          "SELECT id,\n"
          "       NVL(bio, 'missing') AS bio /* keep inline */\n"
          "  FROM pg_users\n"
          " FETCH FIRST 1 ROWS ONLY;";
      const auto oraRes = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraSql, patchOpts);
      require(oraRes.ok(), "Oracle->PG patch mode failed: " +
              (oraRes.diagnostics.empty() ? std::string{} : oraRes.diagnostics.front().message));
      require(oraRes.sql.find("COALESCE") != std::string::npos, "expected COALESCE in patched SQL: " + oraRes.sql);
      require(oraRes.sql.find("-- keep user header") != std::string::npos,
              "expected leading comment preserved in patched SQL");
      require(oraRes.sql.find("/* keep inline */") != std::string::npos,
              "expected inline block comment preserved in patched SQL");

      // MySQL -> PostgreSQL: backtick identifier re-quoting + IFNULL -> COALESCE.
      const std::string mySql =
          "SELECT `id`, /* note */ IFNULL(`bio`, 'none') FROM `pg_users` LIMIT 2;";
      const auto myRes = convertSql(Dialect::MySQL, Dialect::PostgreSQL, mySql, patchOpts);
      require(myRes.ok() && myRes.losslessPatched, "MySQL->PG lossless patch expected true");
      require(myRes.sql.find("\"id\"") != std::string::npos &&
                  myRes.sql.find("\"pg_users\"") != std::string::npos &&
                  myRes.sql.find("COALESCE") != std::string::npos &&
                  myRes.sql.find("/* note */") != std::string::npos,
              "MySQL->PG surgical patch mismatch: " + myRes.sql);

      // SQLite -> MySQL: double-quote re-quoting + comment preservation.
      const std::string sqSql =
          "-- sqlite header\nSELECT \"id\", \"name\" FROM \"pg_users\" LIMIT 1;";
      const auto sqRes = convertSql(Dialect::SQLite, Dialect::MySQL, sqSql, patchOpts);
      require(sqRes.ok() && sqRes.losslessPatched, "SQLite->MySQL lossless patch expected true");
      require(sqRes.sql.find("`id`") != std::string::npos &&
                  sqRes.sql.find("-- sqlite header") != std::string::npos,
              "SQLite->MySQL surgical patch mismatch: " + sqRes.sql);

      // Fallback preserves leading comment even when full canonical rewrite runs.
      ConversionOptions fallbackOpts = opts;
      fallbackOpts.preserveCommentsAndLayout = true;
      const std::string myIfSql =
          "-- fallback header\nSELECT IF(id > 0, 'y', 'n') FROM pg_users;";
      const auto fbRes = convertSql(Dialect::MySQL, Dialect::SQLite, myIfSql, fallbackOpts);
      require(fbRes.ok(), "MySQL->SQLite fallback with comments failed");
      require(fbRes.sql.find("-- fallback header") != std::string::npos,
              "expected leading comment preserved on fallback path: " + fbRes.sql);
    }

    std::cout << "PASS conversion_diff: executed PG/MySQL/SQLServer DDL and 10+ cross-dialect queries in SQLite\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL conversion_diff: " << e.what() << '\n';
    return 1;
  }
}
