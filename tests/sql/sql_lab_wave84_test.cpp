// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include <iostream>
#include <string>
#include <string_view>

namespace {
namespace sc = quesail::sql::compiler;

int gFailures = 0;

void checkValid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (!c || !c->ok()) {
    std::cerr << "FAIL [" << name << "]: "
              << (c && !c->diagnostics.empty() ? c->diagnostics.front().message : "not ok")
              << "\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

void checkInvalid(std::string_view name, sc::Dialect d, sc::SqlExtension ext, const std::string &sql) {
  sc::LanguageOptions opts;
  opts.extension = ext;
  const auto c = sc::compile(d, sql, opts);
  if (c && c->ok()) {
    std::cerr << "FAIL [" << name << "]: expected error but compiled ok\n  SQL: " << sql << '\n';
    ++gFailures;
  }
}

} // namespace

int main() {
  // 1. SQL Server contextual identifiers & long-tail T-SQL
  checkValid("tsql-ctx-partition", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT PARTITION FROM (SELECT 1 AS PARTITION) t");
  checkValid("tsql-ctx-skip", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT SKIP FROM (SELECT 1 AS SKIP) t");
  checkValid("tsql-ctx-persisted", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT PERSISTED FROM (SELECT 1 AS PERSISTED) t");
  checkValid("tsql-ctx-cache", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT CACHE FROM (SELECT 1 AS CACHE) t");
  checkValid("tsql-ctx-sequence", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT SEQUENCE FROM (SELECT 1 AS SEQUENCE) t");
  checkValid("tsql-begin-dialog", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "BEGIN DIALOG CONVERSATION @h FROM SERVICE [//svc/a] TO SERVICE '//svc/b' ON CONTRACT [//c]");
  checkValid("tsql-alter-table-rebuild", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "ALTER TABLE t1 REBUILD PARTITION = ALL WITH (DATA_COMPRESSION = COLUMNSTORE)");
  checkValid("tsql-alter-drop-constraint-with", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "ALTER TABLE t1 DROP CONSTRAINT cs1 WITH (ONLINE = OFF, MOVE TO myFilegroup)");
  checkValid("tsql-update-method-call", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "UPDATE dbo.Cities SET Location.SetXY(23.5, 23.5) WHERE Name = 'Anchorage'");
  checkValid("tsql-update-write-method", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "UPDATE Production.Document SET DocumentSummary.WRITE(N'features', 28, 10) WHERE Title = N'Front'");
  checkValid("tsql-select-openxml", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT * FROM OPENXML (@idoc, '/ROOT/Customer', 2) WITH (CustomerID varchar(10))");
  checkValid("tsql-select-identity-into", sc::Dialect::SQLServer, sc::SqlExtension::None,
             "SELECT IDENTITY(int, 1, 1) AS ID_Num INTO NewTable FROM OldTable");

  // 2. PostgreSQL long-tail queries & DDL
  checkValid("pg-xmlserialize", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT XMLSERIALIZE(CONTENT '<foo/>' AS text NO INDENT)");
  checkValid("pg-json-serialize", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT JSON_SERIALIZE($1 FORMAT JSON RETURNING text FORMAT JSON ENCODING UTF8)");
  checkValid("pg-ilike-any", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT $1 ILIKE ANY(ARRAY['foo', 'bar'])");
  checkValid("pg-ilike-all", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "SELECT $1 NOT ILIKE ALL(ARRAY['foo', 'bar'])");
  checkValid("pg-truncate-only-star", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "TRUNCATE ONLY (t), u *");
  checkValid("pg-alter-mv-all-in-tablespace", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "ALTER MATERIALIZED VIEW ALL IN TABLESPACE foo_space SET TABLESPACE bar_space");
  checkValid("pg-create-table-as-execute", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE foo (id, name) AS EXECUTE foo_query WITH DATA");
  checkValid("pg-create-table-on-delete-set-null-cols", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE foo (id int REFERENCES bar (id) ON DELETE SET NULL (id))");
  checkValid("pg-create-table-storage-compression", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE TABLE foo (id int STORAGE PLAIN, name text COMPRESSION pglz)");
  checkValid("pg-drop-procedural-language", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "DROP PROCEDURAL LANGUAGE IF EXISTS alt_lang2 CASCADE");
  checkValid("pg-create-function-transform", sc::Dialect::PostgreSQL, sc::SqlExtension::None,
             "CREATE FUNCTION foo_func() RETURNS int LANGUAGE SQL TRANSFORM FOR TYPE int AS 'SELECT 1'");

  // 3. Oracle & TiDB tail items
  checkValid("oracle-org-external", sc::Dialect::Oracle, sc::SqlExtension::None,
             "CREATE TABLE t1_ext (id NUMBER(10), name VARCHAR2(50)) ORGANIZATION EXTERNAL (TYPE ORACLE_LOADER DEFAULT DIRECTORY ext_dir)");
  checkValid("oracle-partitionset", sc::Dialect::Oracle, sc::SqlExtension::None,
             "CREATE TABLE list_ps (a NUMBER, b NUMBER) PARTITION BY PARTITIONSET LIST (a) (PARTITIONSET ps1 VALUES (1, 2) (PARTITION p1 VALUES (1)))");
  checkValid("oracle-drop-library", sc::Dialect::Oracle, sc::SqlExtension::None,
             "DROP LIBRARY ext_lib");
  checkValid("tidb-nchar-varying", sc::Dialect::TiDB, sc::SqlExtension::None,
             "CREATE TABLE t (a NCHAR VARYING(50))");
  checkValid("tidb-alter-rename-eq", sc::Dialect::TiDB, sc::SqlExtension::None,
             "ALTER TABLE t RENAME = t1");
  checkValid("tidb-alter-drop-partition-if-exists", sc::Dialect::TiDB, sc::SqlExtension::None,
             "ALTER TABLE t DROP PARTITION IF EXISTS p1, p2");
  checkInvalid("tidb-spatial-still-rejected", sc::Dialect::TiDB, sc::SqlExtension::None,
               "CREATE SPATIAL INDEX si ON t (g)");

  if (gFailures > 0) {
    std::cerr << gFailures << " Wave 84 check(s) failed\n";
    return 1;
  }
  std::cout << "sql_lab_wave84_test: all checks passed\n";
  return 0;
}
