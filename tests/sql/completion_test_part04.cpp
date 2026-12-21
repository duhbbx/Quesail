#include "completion_test_common.hpp"

void runCompletionSuitePart04() {
    {
      auto catalog = fixture();
      catalog.tables.push_back({"app", "app", "documents", {{"body", ValueType::String}, {"id", ValueType::Integer}}});
      const auto suggest = [&](std::string sql, Dialect dialect = Dialect::MySQL) {
        return complete(dialect, std::move(sql), &catalog, "app");
      };
      expect(suggest("CREATE FULL|"), "FULLTEXT INDEX", CompletionKind::Keyword);
      expect(suggest("CREATE SPATIAL I|"), "INDEX", CompletionKind::Keyword);
      expect(suggest("CREATE FULLTEXT INDEX idx ON documents (bo|)"), "body", CompletionKind::Column);
      expect(suggest("CREATE FULLTEXT INDEX idx ON documents (body) WI|"), "WITH PARSER", CompletionKind::Keyword);
      expect(suggest("CREATE TABLE locations (shape POINT NOT NULL, SPATIAL KEY i(sh|))"), "shape", CompletionKind::Column);

      expect(suggest("ALTER TABLE documents ADD FU|"), "FULLTEXT", CompletionKind::Keyword);
      expect(suggest("ALTER TABLE documents ADD FULLTEXT I|"), "INDEX", CompletionKind::Keyword);
      expect(suggest("ALTER TABLE documents ADD FULLTEXT INDEX idx (bo|)"), "body", CompletionKind::Column);
      expect(suggest("ALTER TABLE documents ADD FULLTEXT INDEX idx (body) WI|"), "WITH PARSER", CompletionKind::Keyword);
      expect(suggest("ALTER TABLE documents ADD COLUMN notes TEXT, ADD FULLTEXT INDEX f (no|"),
             "notes", CompletionKind::Column);
      expect(suggest("ALTER TABLE documents ADD SPATIAL INDEX f (lo|), ADD COLUMN location POINT NOT NULL;"),
             "location", CompletionKind::Column);
      check(!find(suggest("ALTER TABLE documents DROP COLUMN body, ADD FULLTEXT INDEX f (bo|)"),
                  "body", CompletionKind::Column), "removed column was offered in an index key");
      check(!find(suggest("ALTER TABLE documents ADD FU|", Dialect::TiDB), "FULLTEXT", CompletionKind::Keyword),
            "TiDB inherited unverified ALTER TABLE index options");
      check(!find(suggest("CREATE FULL|", Dialect::TiDB), "FULLTEXT INDEX", CompletionKind::Keyword),
            "TiDB inherited unverified full-text DDL");
    }
    {
      auto catalog = fixture();
      catalog.tables.push_back({"app", "app", "documents",
          {{"body", ValueType::String}, {"title", ValueType::String}, {"id", ValueType::Integer}}});
      catalog.tables.push_back({"app", "app", "notes", {{"caption", ValueType::String}}});
      const auto suggest = [&](std::string sql, Dialect dialect = Dialect::MySQL) {
        return complete(dialect, std::move(sql), &catalog, "app");
      };
      expect(suggest("SELECT MAT| FROM documents"), "MATCH", CompletionKind::Function);
      expect(suggest("SELECT MATCH(bo|) AGAINST ('word') FROM documents"), "body", CompletionKind::Column);
      check(!find(suggest("SELECT MATCH(i|) AGAINST ('word') FROM documents"), "id", CompletionKind::Column),
            "MATCH offered a numeric column");
      expect(suggest("SELECT MATCH(d.title, bo|) AGAINST ('word') FROM documents d CROSS JOIN notes n"),
             "body", CompletionKind::Column);
      check(!find(suggest("SELECT MATCH(d.title, cap|) AGAINST ('word') FROM documents d CROSS JOIN notes n"),
                  "caption", CompletionKind::Column), "MATCH offered a column from a different table");
      expect(suggest("SELECT MATCH(body) AGA| FROM documents"), "AGAINST", CompletionKind::Keyword);
      expect(suggest("SELECT MATCH(body) AGAINST (|) FROM documents"), "''", CompletionKind::Keyword);
      expect(suggest("SELECT MATCH(body) AGAINST ('forest' IN BO|) FROM documents"), "BOOLEAN MODE", CompletionKind::Keyword);
      expect(suggest("SELECT MATCH(body) AGAINST ('forest' WITH QU|) FROM documents"), "QUERY EXPANSION", CompletionKind::Keyword);
      expect(suggest("SELECT MATCH(body) AGAINST ('forest' IN NATURAL LANGUAGE MODE WI|) FROM documents"),
             "WITH QUERY EXPANSION", CompletionKind::Keyword);
      check(!find(suggest("SELECT MAT| FROM documents", Dialect::TiDB), "MATCH", CompletionKind::Function),
            "TiDB inherited unverified full-text search");
    }
    {
      const auto suggest = [](std::string sql, unsigned major = 19) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.postgresMajor = major;
        return completeSql(Dialect::PostgreSQL, sql, cursor, nullptr, {}, options);
      };
      expect(suggest("SELECT LAG(v) IGN| FROM t"), "IGNORE NULLS", CompletionKind::Keyword);
      expect(suggest("SELECT pg_catalog.lead(v) RES| OVER (ORDER BY id) FROM t"),
             "RESPECT NULLS", CompletionKind::Keyword);
      expect(suggest("SELECT FIRST_VALUE(v) IGNORE NU| FROM t"), "NULLS", CompletionKind::Keyword);
      expect(suggest("SELECT LAST_VALUE(v) RESPECT NULLS OV|"), "OVER", CompletionKind::Keyword);
      check(!find(suggest("SELECT LAG(v) IG| FROM t", 18), "IGNORE NULLS", CompletionKind::Keyword),
            "PostgreSQL 18 inherited newer window NULL treatment");
      check(!find(suggest("SELECT SUM(v) IG| FROM t"), "IGNORE NULLS", CompletionKind::Keyword),
            "null treatment offered on a normal aggregate");
    }
    {
      const auto suggest = [](Dialect dialect, std::string sql, int major = 16) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.sqlServerMajor = major;
        return completeSql(dialect, sql, cursor, nullptr, {}, options);
      };
      check(!find(suggest(Dialect::Oracle, "SELECT CURTI| FROM SYS.DUAL"), "CURTIME", CompletionKind::Function),
            "DM CURTIME leaked into Oracle suggestions");
      expect(suggest(Dialect::Oracle, "SELECT GREA| FROM SYS.DUAL"), "GREATEST", CompletionKind::Function);
      check(!find(suggest(Dialect::Oracle, "SELECT GREA| FROM SYS.DUAL"), "GREAT", CompletionKind::Function),
            "DM GREAT leaked into Oracle suggestions");
      expect(suggest(Dialect::Oracle, "SELECT DECOD| FROM SYS.DUAL"), "DECODE", CompletionKind::Function);
      expect(suggest(Dialect::Oracle, "SELECT 1 FROM SYS.DUAL WHERE LNN|"), "LNNVL", CompletionKind::Function);
      expect(suggest(Dialect::Oracle, "SELECT FIRST_VALUE(v IG|) OVER (ORDER BY id) FROM t"),
             "IGNORE NULLS", CompletionKind::Keyword);
      expect(suggest(Dialect::Oracle, "SELECT LAST_VALUE(v) RES| OVER (ORDER BY id) FROM t"),
             "RESPECT NULLS", CompletionKind::Keyword);
      expect(suggest(Dialect::Oracle, "SELECT NTH_VALUE(v,2) FROM LA| OVER (ORDER BY id) FROM t"),
             "LAST", CompletionKind::Keyword);
      expect(suggest(Dialect::Oracle, "SELECT NTH_VALUE(v,2) FROM LAST IG| OVER (ORDER BY id) FROM t"),
             "IGNORE NULLS", CompletionKind::Keyword);
      expect(suggest(Dialect::MySQL, "SELECT LAG(v) RES| OVER (ORDER BY id) FROM t"),
             "RESPECT NULLS", CompletionKind::Keyword);
      check(!find(suggest(Dialect::MySQL, "SELECT LAG(v) IG| OVER (ORDER BY id) FROM t"),
                  "IGNORE NULLS", CompletionKind::Keyword), "MySQL offered unsupported IGNORE NULLS");
      expect(suggest(Dialect::SQLServer, "SELECT LAG(v) IG| OVER (ORDER BY id) FROM t"),
             "IGNORE NULLS", CompletionKind::Keyword);
      check(!find(suggest(Dialect::SQLServer, "SELECT LAG(v) IG| OVER (ORDER BY id) FROM t", 15),
                  "IGNORE NULLS", CompletionKind::Keyword), "SQL Server 2019 inherited IGNORE NULLS");
    }
    {
      const auto suggest = [](std::string sql, int level = 160) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.sqlServerMajor = 16;
        options.language.sqlServerCompatibilityLevel = level;
        return completeSql(Dialect::SQLServer, sql, cursor, nullptr, {}, options);
      };
      expect(suggest("SELECT SUM(v) OVER ba| FROM t WINDOW base AS (PARTITION BY bucket)"),
             "base", CompletionKind::Alias);
      expect(suggest("SELECT FIRST_VALUE(v) IGNORE NULLS OVER ba| FROM t WINDOW base AS (ORDER BY id)"),
             "base", CompletionKind::Alias);
      expect(suggest("SELECT SUM(v) OVER (ba| PARTITION BY bucket) FROM t "
                     "WINDOW base AS (ORDER BY id ROWS CURRENT ROW)"), "base", CompletionKind::Alias);
      check(!find(suggest("SELECT SUM(v) OVER (ba| PARTITION BY bucket) FROM t "
                          "WINDOW base AS (PARTITION BY other_key)"), "base", CompletionKind::Alias),
            "SQL Server suggested redefining an inherited PARTITION BY");
      expect(suggest("SELECT SUM(v) OVER child FROM t WINDOW child AS (ba|), base AS (ORDER BY id)"),
             "base", CompletionKind::Alias);
      check(!find(suggest("SELECT SUM(v) OVER child FROM t WINDOW child AS (ch|), base AS (ORDER BY id)"),
                  "child", CompletionKind::Alias), "SQL Server suggested a self-reference");
      check(!find(suggest("SELECT SUM(v) OVER ba| FROM t WINDOW base AS (PARTITION BY bucket)", 150),
                  "base", CompletionKind::Alias), "compatibility level 150 inherited named windows");
      expect(suggest("SELECT SUM(v) OVER (PARTITION BY bucket) FROM t WI|"), "WINDOW", CompletionKind::Keyword);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const auto suggest = [&](std::string sql, int update = 28,
                               SqlExtension extension = SqlExtension::None) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.oracleMajor = 19;
        options.language.oracleReleaseUpdate = update;
        options.language.extension = extension;
        return completeSql(oracle, std::move(sql), cursor, nullptr, {}, options);
      };
      expect(suggest("CREATE TABLE I|"), "IF NOT EXISTS", CompletionKind::Keyword);
      expect(suggest("CREATE TABLE IF N|"), "NOT EXISTS", CompletionKind::Keyword);
      expect(suggest("CREATE FUNCTION IF N|"), "NOT EXISTS", CompletionKind::Keyword);
      expect(suggest("CREATE PROCEDURE IF NOT E|"), "EXISTS", CompletionKind::Keyword);
      check(!find(suggest("CREATE FUNCTION IF N|", 27), "NOT EXISTS", CompletionKind::Keyword),
            "Oracle 19.27 inherited guarded routine completion");

      expect(suggest("ALTER TABLE IF E|"), "EXISTS", CompletionKind::Keyword);
      expect(suggest("DROP VIEW I|"), "IF EXISTS", CompletionKind::Keyword);
      check(!find(suggest("CREATE TABLE I|", 27), "IF NOT EXISTS", CompletionKind::Keyword),
            "Oracle 19.27 offered an existence guard");
      check(!find(suggest("CREATE TABLE I|", 28, SqlExtension::OceanBaseOracle), "IF NOT EXISTS", CompletionKind::Keyword),
            "OceanBase Oracle mode inherited unverified Oracle release syntax");
    }
    {
      constexpr auto dialect = Dialect::SQLServer;
      auto catalog = fixture();
      catalog.tables.push_back({"app","dbo","docs",
          {{"id",ValueType::Integer},{"title",ValueType::String},{"body",ValueType::String}}});
      catalog.tables.push_back({"app","dbo","notes",
          {{"other_text",ValueType::String}}});
      const auto suggest = [&](std::string sql) { return complete(dialect, std::move(sql), &catalog, "dbo"); };
      expect(suggest("SELECT * FROM CONTAINST|"), "CONTAINSTABLE", CompletionKind::Function);
      expect(suggest("SELECT * FROM FREETEXTTABLE(dbo.doc|, *, N'x')"), "docs", CompletionKind::Table);
      expect(suggest("SELECT * FROM FREETEXTTABLE(dbo.docs, b|, N'x')"), "body", CompletionKind::Column);
      expect(suggest("SELECT * FROM CONTAINSTABLE(dbo.docs, (title, b|), N'x')"), "body", CompletionKind::Column);
      expect(suggest("SELECT * FROM CONTAINSTABLE(app..docs, PROPERTY(ti|, N'Caption'), N'x')"),
             "title", CompletionKind::Column);
      check(!find(suggest("SELECT * FROM dbo.notes n CROSS APPLY FREETEXTTABLE(dbo.docs, other_|, N'x')"),
                  "other_text", CompletionKind::Column), "ranked search offered a different source column");
      check(!find(suggest("SELECT * FROM CONTAINSTABLE(dbo.docs, i|, N'x')"),
                  "id", CompletionKind::Column), "ranked search offered an integer target column");
      expect(suggest("SELECT * FROM CONTAINSTABLE(dbo.docs, *, N'x', L|)"), "LANGUAGE", CompletionKind::Keyword);
      expect(suggest("SELECT r.RA| FROM CONTAINSTABLE(dbo.docs, title, N'x') r"),
             "RANK", CompletionKind::Column);
      const auto keyCompletion = suggest("SELECT r.K| FROM FREETEXTTABLE(dbo.docs, *, N'x') r");
      expect(keyCompletion, "KEY", CompletionKind::Column);
      check(find(keyCompletion, "KEY", CompletionKind::Column)->insertText == "[KEY]",
            "ranked search KEY insertion failed to quote the reserved name");
    }
    {
      constexpr auto server = Dialect::SQLServer;
      auto catalog = fixture();
      catalog.tables.push_back({"app", "dbo", "json_events", {{"payload", ValueType::String}, {"rank_no", ValueType::Integer}}});
      const auto suggest = [&](std::string sql, int version = 17) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.sqlServerMajor = version;
        return completeSql(server, std::move(sql), cursor, &catalog, {"app", "dbo", server}, options);
      };
      expect(suggest("SELECT JSON_ARRAYA|"), "JSON_ARRAYAGG", CompletionKind::Function);
      expect(suggest("SELECT JSON_OBJECTA|"), "JSON_OBJECTAGG", CompletionKind::Function);
      check(!find(suggest("SELECT JSON_ARRAYA|", 16), "JSON_ARRAYAGG", CompletionKind::Function),
            "SQL Server 2022 offered JSON_ARRAYAGG");
      expect(suggest("SELECT JSON_ARRAYAGG(v OR|) FROM dbo.events"), "ORDER BY", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_ARRAYAGG(v ORDER B|) FROM dbo.events"), "BY", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_ARRAYAGG(j.payload ORDER BY j.ra|) FROM dbo.json_events j"),
             "rank_no", CompletionKind::Column);
      expect(suggest("SELECT JSON_OBJECTAGG(k:v ABS|) FROM dbo.events"), "ABSENT ON NULL", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_ARRAYAGG(v ORDER BY id DE|) FROM dbo.events"), "DESC", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_ARRAYAGG(v ORDER BY id DESC NULL O|) FROM dbo.events"), "ON NULL", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_OBJECTAGG(k:v RETURNING J|) FROM dbo.events"), "JSON", CompletionKind::Keyword);
      check(!find(suggest("SELECT JSON_OBJECTAGG(k:v OR|) FROM dbo.events"), "ORDER BY", CompletionKind::Keyword),
            "JSON_OBJECTAGG offered an array-only clause");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const auto suggest = [&](std::string sql, int major = 17) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.postgresMajor = major;
        return completeSql(pg, sql, cursor, &catalog, {"app", "public", pg}, options);
      };
      expect(suggest("SELECT * FROM JSON_TAB|"), "JSON_TABLE", CompletionKind::Function);
      check(!find(suggest("SELECT * FROM JSON_TAB|", 16), "JSON_TABLE", CompletionKind::Function),
            "JSON_TABLE offered in PostgreSQL 16");
      expect(suggest("SELECT * FROM JSON_TABLE('{}', | COLUMNS(n FOR ORDINALITY))"),
             "'$'", CompletionKind::Keyword);
      expect(suggest("SELECT * FROM JSON_TABLE('{}', '$' COL|)"),
             "COLUMNS", CompletionKind::Keyword);
      expect(suggest("SELECT * FROM JSON_TABLE('{}', '$' COLUMNS(NES|))"),
             "NESTED PATH", CompletionKind::Keyword);
      expect(suggest("SELECT * FROM JSON_TABLE('{}', '$' COLUMNS(n FO|))"),
             "FOR ORDINALITY", CompletionKind::Keyword);
      expect(suggest("SELECT * FROM JSON_TABLE('{}', '$' COLUMNS(n INT|))"),
             "INTEGER", CompletionKind::Type);
      expect(suggest("SELECT j.child_| FROM JSON_TABLE('{}','$' COLUMNS(NESTED '$.items[*]' "
                     "COLUMNS(child_id INT PATH '$.id'))) j"), "child_id", CompletionKind::Column);
      expect(suggest("SELECT j.x FROM (VALUES ('{}',1)) v(payload, id), "
                     "JSON_TABLE(v.pay|, '$' COLUMNS(x INT)) j"), "payload", CompletionKind::Column);
      expect(suggest("SELECT * FROM orders o, JSON_TABLE('{}', '$' PASSING o.user_| AS m COLUMNS(x INT)) j"),
             "user_id", CompletionKind::Column);
    }
    {
      constexpr auto ora = Dialect::Oracle;
      auto catalog = fixture();
      expect(complete(ora, "SELECT * FROM orders AS OF S|", &catalog), "SCN", CompletionKind::Keyword);
      expect(complete(ora, "SELECT * FROM orders AS OF T|", &catalog), "TIMESTAMP", CompletionKind::Keyword);
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", {}, "REPORTING", {}, {}});
      catalog.tables.push_back({"app", "REPORTING", "AUDIT_TARGET", {{"AUDIT_ID", ValueType::Integer}}});
      expect(complete(ora, "ALTER SES|", &catalog), "SESSION SET", CompletionKind::Keyword);
      expect(complete(ora, "ALTER PAC|", &catalog), "PACKAGE", CompletionKind::Keyword);
      expect(complete(ora, "ALTER FUNCTION F_SCORE COM|", &catalog), "COMPILE", CompletionKind::Keyword);
      expect(complete(ora, "ALTER PACKAGE PK COMPILE BO|", &catalog), "BODY", CompletionKind::Keyword);
      expect(complete(ora, "ALTER PACKAGE PK COMPILE BODY RE|", &catalog), "REUSE SETTINGS", CompletionKind::Keyword);
      expect(complete(ora, "ALTER FUNCTION F_SCORE COMPILE PLSQL_CODE_TYPE=INT|", &catalog),
             "INTERPRETED", CompletionKind::Keyword);
      expect(complete(ora, "ALTER SESSION SET CUR|", &catalog), "CURRENT_SCHEMA", CompletionKind::Keyword);
      expect(complete(ora, "ALTER SESSION SET CURRENT_SCHEMA = REP|", &catalog), "REPORTING", CompletionKind::Schema);
      expect(complete(ora, "ALTER SESSION SET TIME_ZONE = LO|", &catalog), "LOCAL", CompletionKind::Keyword);
      expect(complete(ora, "SELECT SESSIONTIMEZ| FROM DUAL", &catalog), "SESSIONTIMEZONE", CompletionKind::Function);
      expect(complete(ora, "ALTER SESSION SET ISOLATION_LEVEL = READ CO|", &catalog), "COMMITTED", CompletionKind::Keyword);
      expect(complete(ora, "ALTER SESSION SET CURRENT_SCHEMA=REPORTING; SELECT audit_| FROM audit_target", &catalog),
             "AUDIT_ID", CompletionKind::Column);
      expect(complete(ora, "SET TRA|", &catalog), "TRANSACTION", CompletionKind::Keyword);
      expect(complete(ora, "SET TRANSACTION R|", &catalog), "READ ONLY", CompletionKind::Keyword);
      expect(complete(ora, "SET TRANSACTION READ W|", &catalog), "WRITE", CompletionKind::Keyword);
      expect(complete(ora, "SET TRANSACTION ISOLATION LEVEL S|", &catalog), "SERIALIZABLE", CompletionKind::Keyword);
      expect(complete(ora, "SET TRANSACTION USE ROLLBACK S|", &catalog), "SEGMENT", CompletionKind::Keyword);
      expect(complete(ora, "SET TRANSACTION READ ONLY N|", &catalog), "NAME", CompletionKind::Keyword);
      expect(complete(ora, "SET TRANSACTION READ ONLY NAME |", &catalog), "''", CompletionKind::Keyword);
      catalog.tables.push_back({"app", "public", "ORA_ORDERS", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Decimal}}});
      expect(complete(ora, "UPDATE ora_orders o SET o.am| = 1 WHERE o.id=1", &catalog), "AMOUNT", CompletionKind::Column);
      check(!find(complete(ora, "UPDATE ora_orders o SET other.am| = 1 WHERE o.id=1", &catalog),
                  "AMOUNT", CompletionKind::Column), "Oracle UPDATE offered a field on an unrelated alias");
      expect(complete(ora, "SELECT * FROM orders VERSIONS B|", &catalog), "BETWEEN SCN", CompletionKind::Keyword);
      expect(complete(ora, "SELECT * FROM orders VERSIONS BETWEEN SCN M| AND MAXVALUE", &catalog),
             "MINVALUE", CompletionKind::Keyword);
      expect(complete(ora, "SELECT * FROM orders VERSIONS BETWEEN SCN MINVALUE AND M|", &catalog),
             "MAXVALUE", CompletionKind::Keyword);
      expect(complete(ora, "SELECT * FROM orders AS OF TIMESTAMP SYS|", &catalog),
             "SYSTIMESTAMP", CompletionKind::Keyword);
      expect(complete(ora, "SELECT * FROM orders AS OF SCN DBMS_FLASHBACK.GET_SYS|", &catalog),
             "GET_SYSTEM_CHANGE_NUMBER", CompletionKind::Function);
      check(!find(complete(ora, "SELECT * FROM orders AS OF SCN ID|", &catalog), "id", CompletionKind::Column),
            "Oracle flashback snapshot offered a row column");
      expect(complete(ora, "SELECT r.VERSIONS_ST| FROM orders VERSIONS BETWEEN SCN MINVALUE AND MAXVALUE r", &catalog),
             "VERSIONS_STARTSCN", CompletionKind::Column);
      check(!find(complete(ora, "SELECT r.VERSIONS_ST| FROM orders AS OF SCN :n r", &catalog),
                  "VERSIONS_STARTSCN", CompletionKind::Column), "point-in-time flashback offered a version column");
      expect(complete(ora, "SELECT * FROM orders AS OF SCN :snap| WHERE id = :snapshot_scn", &catalog),
             ":snapshot_scn", CompletionKind::Variable);
    }
    {
      constexpr auto h2 = Dialect::H2;
      auto catalog = fixture();
      catalog.tables.push_back({"app", "PUBLIC", "DEMO", {{"ID", ValueType::Integer}}});
      const auto suggest = [&](std::string sql) { return complete(h2, std::move(sql), &catalog, "PUBLIC"); };
      expect(suggest("SELECT * FROM TABLE_D|"), "TABLE_DISTINCT", CompletionKind::Function);
      expect(suggest("CALL TAB|"), "TABLE", CompletionKind::Function);
      expect(suggest("SELECT * FROM TABLE(|)"), "Typed column", CompletionKind::Snippet);
      expect(suggest("SELECT * FROM TABLE(V SM|=ARRAY[1])"), "SMALLINT", CompletionKind::Type);
      expect(suggest("SELECT * FROM TABLE(V INT A|)"), "ARRAY", CompletionKind::Keyword);
      expect(suggest("SELECT * FROM TABLE(V INT=AR|"), "ARRAY", CompletionKind::Keyword);
      expect(suggest("SELECT t.la| FROM TABLE(V INT=ARRAY[1], LABEL VARCHAR=ARRAY['one']) t"),
             "LABEL", CompletionKind::Column);
      check(!find(suggest("SELECT * FROM DEMO d, TABLE(V INT=d.I|) t"),
                  "ID", CompletionKind::Column), "H2 typed table argument saw a sibling table");
      check(!find(suggest("SELECT * FROM PUBLIC.TABLE_D|"), "TABLE_DISTINCT", CompletionKind::Function),
            "H2 typed table was offered as a schema-qualified function");
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const auto nested = complete(mysql, "WITH scope_old AS (SELECT 1) "
          "(WITH scope_new AS (SELECT 2) SELECT * FROM scope_|);");
      expect(nested, "scope_new", CompletionKind::Table);
      check(!find(nested, "scope_old", CompletionKind::Table),
            "MySQL completion offered a WITH clause replaced in the same query expression");
      const auto set = complete(mysql, "WITH scope_old AS (SELECT 1) SELECT * FROM scope_old "
          "UNION ALL (WITH scope_new AS (SELECT 2) SELECT * FROM scope_new) "
          "UNION ALL SELECT * FROM scope_|;");
      expect(set, "scope_new", CompletionKind::Table);
      check(!find(set, "scope_old", CompletionKind::Table),
            "MySQL completion offered the CTE list from a previous set operand");
      const auto scoped = complete(mysql, "WITH scope_global AS (SELECT 1) SELECT * FROM "
          "(WITH scope_old AS (SELECT 2) (WITH scope_new AS (SELECT 3) SELECT * FROM scope_|)) AS d;");
      expect(scoped, "scope_global", CompletionKind::Table);
      expect(scoped, "scope_new", CompletionKind::Table);
      check(!find(scoped, "scope_old", CompletionKind::Table),
            "MySQL completion kept a replaced name while leaving a real outer scope");
      expect(complete(mysql, "WITH scope_rows AS (SELECT 1 AS old_id) "
          "(WITH scope_rows AS (SELECT 2 AS new_id) SELECT r.new_| FROM scope_rows r);"),
          "new_id", CompletionKind::Column);
    }
    {
      const auto json = [&](std::string sql, const std::string &version = "8.4.11") {
        lastCompletionInput = sql;
        const auto at = sql.find('|');
        sql.erase(at, 1);
        CompletionOptions options;
        options.language.mySqlVersion = parseMySqlVersion(version);
        return completeSql(Dialect::MySQL, sql, at, nullptr, {}, options);
      };
      expect(json("SELECT JSON_VAL|"), "JSON_VALUE", CompletionKind::Function);
      check(!find(json("SELECT JSON_VAL|", "8.0.20"), "JSON_VALUE", CompletionKind::Function),
            "old MySQL offered JSON_VALUE");
      expect(json("SELECT JSON_VALUE('{}',|)"), "'$'", CompletionKind::Keyword);
      expect(json("SELECT JSON_VALUE('{}','$.x' RET|)"), "RETURNING", CompletionKind::Keyword);
      expect(json("SELECT JSON_VALUE('{}','$.x' RETURNING DEC|)"), "DECIMAL", CompletionKind::Type);
      check(!find(json("SELECT JSON_VALUE('{}','$.x' RETURNING YE|)", "8.0.21"),
                  "YEAR", CompletionKind::Type), "MySQL 8.0.21 offered YEAR");
      expect(json("SELECT JSON_VALUE('{}','$.x' RETURNING CHAR(8) CHARACTER SET ut|)"), "utf8mb4", CompletionKind::Keyword);
      expect(json("SELECT JSON_VALUE('{}','$.x' DEFAULT 1 ON EM|)"), "EMPTY", CompletionKind::Keyword);
      expect(json("SELECT JSON_VALUE('{}','$.x' NULL ON EMPTY ERROR ON |)"), "ERROR", CompletionKind::Keyword);
      check(!find(json("SELECT JSON_VALUE('{}','$.x' NULL ON EMPTY ERROR ON |)"), "EMPTY",
                  CompletionKind::Keyword), "duplicate ON EMPTY was offered");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const auto suggest = [&](std::string sql, int major = 17) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.postgresMajor = major;
        return completeSql(pg, sql, cursor, &catalog, {"app", "public", pg}, options);
      };
      expect(suggest("SELECT '{}' IS J|"), "JSON", CompletionKind::Keyword);
      const std::string upsert = "INSERT INTO orders AS o (id) VALUES (1) ON CONFLICT (id) DO ";
      expect(suggest(upsert + "SE|", 19), "SELECT", CompletionKind::Keyword);
      check(!find(suggest(upsert + "SE|", 18), "SELECT", CompletionKind::Keyword), "PostgreSQL 18 offered DO SELECT");
      expect(suggest(upsert + "SELECT |", 19), "RETURNING", CompletionKind::Keyword);
      expect(suggest(upsert + "SELECT FOR N|", 19), "NO KEY UPDATE", CompletionKind::Keyword);
      expect(suggest(upsert + "SELECT FOR KEY SHARE W|", 19), "WHERE", CompletionKind::Keyword);
      expect(suggest(upsert + "SELECT WHERE excluded.us| > 0 RETURNING o.id", 19), "user_id", CompletionKind::Column);
      check(!find(suggest(upsert + "SELECT RETURNING excluded.us|", 19), "user_id", CompletionKind::Column),
            "EXCLUDED appeared in the RETURNING scope");
      expect(suggest("SELECT amount FROM orders GROUP BY D|"), "DISTINCT", CompletionKind::Keyword);
      expect(suggest("SELECT amount FROM orders GROUP BY A|"), "ALL", CompletionKind::Keyword);
      expect(suggest("SELECT amount FROM orders GROUP BY DISTINCT am|"), "amount", CompletionKind::Column);
      check(!find(suggest("SELECT amount FROM orders GROUP BY D|", 13), "DISTINCT", CompletionKind::Keyword),
            "PostgreSQL 13 offered the grouping-set DISTINCT quantifier");
      expect(suggest("SELECT '{}' IS NOT J|"), "JSON", CompletionKind::Keyword);
      expect(suggest("SELECT '{}' IS JSON A|"), "ARRAY", CompletionKind::Keyword);
      expect(suggest("SELECT '{}' IS JSON OBJECT WI|"), "WITH UNIQUE KEYS", CompletionKind::Keyword);
      expect(suggest("SELECT '{}' IS JSON ARRAY WITH U|"), "UNIQUE KEYS", CompletionKind::Keyword);
      expect(suggest("SELECT '{}' IS JSON ARRAY WITHOUT UNIQUE K|"), "KEYS", CompletionKind::Keyword);
      expect(suggest("SELECT '{}' IS JSON ARRAY WITH U| KEYS"), "UNIQUE", CompletionKind::Keyword);
      check(!find(suggest("SELECT '{}' IS J|", 15), "JSON", CompletionKind::Keyword),
            "PostgreSQL 15 offered the IS JSON predicate");
      expect(suggest("SELECT JSON_Q|"), "JSON_QUERY", CompletionKind::Function);
      check(!find(suggest("SELECT JSON_Q|", 16), "JSON_QUERY", CompletionKind::Function),
            "PostgreSQL 16 offered a PostgreSQL 17 SQL/JSON function");
      check(!find(suggest("SELECT pg_catalog.JSON_Q|"), "JSON_QUERY", CompletionKind::Function),
            "SQL/JSON special syntax was offered as a pg_catalog routine");
      expect(suggest("SELECT JSON_VALUE('{}', |)"), "'$'", CompletionKind::Keyword);
      expect(suggest("SELECT '{}'::jsonb -> |"), "JSON key", CompletionKind::Snippet);
      expect(suggest("SELECT '{}'::jsonb ?|"), "JSON key", CompletionKind::Snippet);
      expect(suggest("SELECT '{}'::jsonb ?& |"), "ARRAY of keys", CompletionKind::Snippet);
      expect(suggest("SELECT '{}'::jsonb #> |"), "ARRAY of keys", CompletionKind::Snippet);
      expect(suggest("SELECT '{}'::jsonb @? |"), "JSON path", CompletionKind::Snippet);
      check(!find(suggest("SELECT '{}'::jsonb @? |", 11), "JSON path", CompletionKind::Snippet),
            "PostgreSQL 11 offered a JSON path operator argument");
      check(!find(suggest("SELECT to_tsvector('a') @@ |"), "JSON path", CompletionKind::Snippet),
            "full-text matching offered a JSON path argument");
      expect(suggest("SELECT JSON_VALUE('{}' F|, '$')"), "FORMAT JSON", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_VALUE('{}' FORMAT J|, '$')"), "JSON", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_QUERY('{}', '$' R|)"), "RETURNING", CompletionKind::Keyword);
      check(!find(suggest("SELECT JSON_EXISTS('{}', '$' R|)"), "RETURNING", CompletionKind::Keyword),
            "JSON_EXISTS offered RETURNING");
      expect(suggest("SELECT JSON_VALUE('{}', '$' RETURNING INT|)"), "INTEGER", CompletionKind::Type);
      expect(suggest("SELECT JSON_QUERY('{}', '$' WITH C|)"), "CONDITIONAL WRAPPER", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_EXISTS('{}', '$' FALSE ON E|)"), "ERROR", CompletionKind::Keyword);
      expect(suggest("SELECT JSON_EXISTS('{}', '$' PASSING o.us| AS n) FROM orders o"),
             "user_id", CompletionKind::Column);
      expect(suggest("SELECT JSON_EXISTS('{}', '$' PASSING o.id A| n) FROM orders o"),
             "AS", CompletionKind::Keyword);
      check(!find(suggest("SELECT JSON_VALUE('{}', '$' DEFAULT am| ON EMPTY) FROM orders"),
                  "amount", CompletionKind::Column), "SQL/JSON DEFAULT offered a row column");
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "app", "events",
          {{"id", ValueType::Integer}, {"payload", ValueType::String}}});
      const auto member = [&](std::string input, Dialect dialect, const std::string &version) {
        lastCompletionInput = input;
        const auto at = input.find('|');
        input.erase(at, 1);
        CompletionOptions options;
        options.language.mySqlVersion = parseMySqlVersion(version);
        return completeSql(dialect, input, at, &catalog, {"app", "app", dialect}, options);
      };
      expect(member("SELECT payload -> | FROM events", Dialect::MySQL, "8.4"), "'$'", CompletionKind::Keyword);
      expect(member("SELECT e.payload ->> | FROM events e", Dialect::TiDB, "8.0.11"), "'$'", CompletionKind::Keyword);
      check(!find(member("SELECT payload ->> | FROM events", Dialect::MySQL, "5.7.12"),
                  "'$'", CompletionKind::Keyword), "MySQL 5.7.12 offered the unquote arrow path");
      expect(member("SELECT _utf8m|", Dialect::MySQL, "8.4"), "_utf8mb4", CompletionKind::Keyword);
      expect(member("SELECT id MEM| FROM events", Dialect::MySQL, "8.0.17"),
             "MEMBER OF", CompletionKind::Keyword);
      check(!find(member("SELECT id MEM| FROM events", Dialect::MySQL, "8.0.16"),
                  "MEMBER OF", CompletionKind::Keyword), "MySQL 8.0.16 offered MEMBER OF");
      expect(member("SELECT id MEMBER O| FROM events", Dialect::TiDB, "8.0.11"),
             "OF", CompletionKind::Keyword);
      expect(member("SELECT id MEMBER OF (e.pay|) FROM events e", Dialect::MySQL, "8.4"),
             "payload", CompletionKind::Column);
      check(!find(member("SELECT id MEMBER OF (e.i|) FROM events e", Dialect::MySQL, "8.4"),
                  "id", CompletionKind::Column), "numeric field offered as a JSON document");
      expect(member("SELECT id MEMBER OF (JSON_A|) FROM events", Dialect::TiDB, "8.0.11"),
             "JSON_ARRAY", CompletionKind::Function);
    }
    {
      constexpr auto maria = Dialect::MariaDB;
      auto catalog = fixture();
      for (auto &table : catalog.tables) table.schema.clear();
      const auto suggest = [&](std::string sql, int major = 13, int minor = 0) {
        lastCompletionInput = sql;
        const auto at = sql.find('|');
        sql.erase(at, 1);
        CompletionOptions options;
        options.language.mariaDbVersion = {{major, minor}};
        return completeSql(maria, sql, at, &catalog, {"app", "", maria}, options);
      };
      expect(suggest("INSERT INTO users VALUES(1,'new','New') RET|"), "RETURNING", CompletionKind::Keyword);
      expect(suggest("REPLACE INTO users VALUES(1,'new','New') |"), "RETURNING", CompletionKind::Keyword);
      expect(suggest("DELETE FROM users WHERE id=1 RET|"), "RETURNING", CompletionKind::Keyword);
      expect(suggest("DELETE FROM users RET|"), "RETURNING", CompletionKind::Keyword);
      expect(suggest("INSERT INTO users SELECT id,'a','b' FROM orders RET|"), "RETURNING", CompletionKind::Keyword);
      expect(suggest("UPDATE users SET name='new' RE|"), "RETURNING", CompletionKind::Keyword);
      check(!find(suggest("UPDATE users SET name='new' RE|", 11, 4), "RETURNING", CompletionKind::Keyword),
            "MariaDB 11.4 offered UPDATE RETURNING");
      check(!find(suggest("INSERT INTO users VALUES(1,'new','New') RE|", 10, 4),
                  "RETURNING", CompletionKind::Keyword), "MariaDB 10.4 offered INSERT RETURNING");
      check(!find(suggest("UPDATE users u JOIN orders o ON u.id=o.user_id SET u.name='new' RET|"),
                  "RETURNING", CompletionKind::Keyword), "multi-table UPDATE offered RETURNING");
      expect(suggest("DELETE FROM users AS u WHERE id=1 RETURNING u.na|;"), "name", CompletionKind::Column);
      expect(suggest("UPDATE users AS u SET name='new' RETURNING u.na|;"), "name", CompletionKind::Column);
      expect(suggest("INSERT INTO users SELECT id,'a','b' FROM orders RETURNING na|;"), "name", CompletionKind::Column);
      check(!find(suggest("INSERT INTO users SELECT id,'a','b' FROM orders RETURNING user_|;"),
                  "user_id", CompletionKind::Column), "INSERT query source leaked into RETURNING");
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "PUBLIC", "READINGS",
                               {{"ID", ValueType::Integer}, {"TOTAL_AMOUNT", ValueType::Decimal}}});
      const auto h2 = [&](std::string sql) { return complete(Dialect::H2, std::move(sql), &catalog, "PUBLIC"); };
      expect(h2("SELECT * FROM SYSTEM_R|"), "SYSTEM_RANGE", CompletionKind::Function);
      expect(h2("SELECT * FROM PUBLIC.GEN|"), "GENERATE_SERIES", CompletionKind::Function);
      expect(h2("SELECT * FROM UNN|"), "UNNEST", CompletionKind::Function);
      expect(h2("SELECT * FROM UNNEST(ARRAY[1,2]) WI|"), "WITH ORDINALITY", CompletionKind::Keyword);
      expect(h2("SELECT * FROM UNNEST(ARRAY[1,2]) WITH O|"), "ORDINALITY", CompletionKind::Keyword);
      expect(h2("SELECT s.x| FROM SYSTEM_RANGE(1,2) s"), "X", CompletionKind::Column);
      expect(h2("SELECT src.n| FROM UNNEST(ARRAY[1,2]) WITH ORDINALITY src"), "NORD", CompletionKind::Column);
      expect(h2("SELECT src.c| FROM UNNEST(ARRAY[1,2], ARRAY['text']) src"), "C2", CompletionKind::Column);
      expect(h2("SELECT r.total| FROM SYSTEM_RANGE(1,3) r(total_amount)"), "TOTAL_AMOUNT", CompletionKind::Column);
      check(!find(h2("SELECT * FROM readings a CROSS JOIN SYSTEM_RANGE(1,a.to|)"),
                  "TOTAL_AMOUNT", CompletionKind::Column), "H2 row-function arguments exposed outer aliases");
      check(!find(h2("SELECT UNN|"), "UNNEST", CompletionKind::Function),
            "H2 row function suggested in a scalar expression");
      expect(h2("EXP|"), "EXPLAIN", CompletionKind::Keyword);
      expect(h2("EXPLAIN |"), "ANALYZE", CompletionKind::Keyword);
      expect(h2("EXPLAIN P|"), "PLAN FOR", CompletionKind::Keyword);
      expect(h2("EXPLAIN PLAN |"), "FOR", CompletionKind::Keyword);
      expect(h2("EXPLAIN PLAN FOR V|"), "VALUES", CompletionKind::Keyword);
      expect(h2("EXPLAIN ANALYZE TABLE REA|"), "READINGS", CompletionKind::Table);
      expect(h2("EXPLAIN PLAN FOR SELECT r.total| FROM READINGS r"), "TOTAL_AMOUNT", CompletionKind::Column);
      expect(h2("EXPLAIN ANALYZE UPDATE READINGS SET total| = 2"), "TOTAL_AMOUNT", CompletionKind::Column);
      check(!find(h2("EXPLAIN ANALYZE P|"), "PLAN FOR", CompletionKind::Keyword),
            "H2 offered incompatible EXPLAIN modes");
      expect(h2("MER|"), "MERGE INTO", CompletionKind::Keyword);
      expect(h2("MERGE I|"), "INTO", CompletionKind::Keyword);
      expect(h2("MERGE INTO REA|"), "READINGS", CompletionKind::Table);
      expect(h2("MERGE INTO READINGS (totalam|"), "TOTAL_AMOUNT", CompletionKind::Column);
      expect(h2("MERGE INTO READINGS KE|"), "KEY", CompletionKind::Keyword);
      expect(h2("MERGE INTO READINGS KEY (i|"), "ID", CompletionKind::Column);
      expect(h2("MERGE INTO READINGS KEY (ID) VAL|"), "VALUES", CompletionKind::Keyword);
      expect(h2("SET MODE POSTG|"), "POSTGRESQL", CompletionKind::Keyword);
      expect(h2("SET MODE MY|"), "MYSQL", CompletionKind::Keyword);
      expect(h2("SET MODE MAR|"), "MARIADB", CompletionKind::Keyword);
      expect(h2("SET MODE MySQL; REPLACE INTO REA|"), "READINGS", CompletionKind::Table);
      expect(h2("SET MODE MySQL; INSERT INTO readings VALUES (1,2) ON DUP|"),
             "DUPLICATE KEY UPDATE", CompletionKind::Keyword);
      expect(h2("SET MODE MariaDB; INSERT INTO readings VALUES (1,2) ON DUPLICATE KEY UPDATE tot|"),
             "TOTAL_AMOUNT", CompletionKind::Column);
      expect(h2("SET MODE MySQL; INSERT INTO readings VALUES (1,2) ON DUPLICATE KEY UPDATE total_amount = VALUES(tot|)"),
             "TOTAL_AMOUNT", CompletionKind::Column);
      expect(h2("SET MODE PostgreSQL; INSERT INTO reports VALUES (1) ON CONFLICT DO N|"),
             "NOTHING", CompletionKind::Keyword);
      check(!find(h2("SET MODE PostgreSQL; INSERT INTO reports VALUES (1) ON CONFLICT DO U|"),
                  "UPDATE SET", CompletionKind::Keyword), "H2 suggested unsupported conflict updates");
      expect(h2("SELECT H2VER|"), "H2VERSION", CompletionKind::Function);
      expect(h2("SELECT id FROM readings FOR UPDATE W|"), "WAIT", CompletionKind::Keyword);
      MemoryCatalog derbyCatalog;
      derbyCatalog.tables.push_back({"app", "APP", "ACCOUNTS", {{"BALANCE", ValueType::Integer}}, true, true});
      expect(complete(Dialect::Derby, "SELECT * FROM accounts FOR FE|", &derbyCatalog, "APP"),
             "FETCH ONLY", CompletionKind::Keyword);
      expect(complete(Dialect::Derby, "SELECT * FROM accounts FOR UPDATE OF bal|", &derbyCatalog, "APP"),
             "BALANCE", CompletionKind::Column);
      expect(complete(Dialect::Derby, "SELECT * FROM accounts FOR READ ONLY WITH R|", &derbyCatalog, "APP"),
             "RS", CompletionKind::Keyword);
      const auto derby = [&](std::string sql) {
        return complete(Dialect::Derby, std::move(sql), &derbyCatalog, "APP");
      };
      expect(derby("CREATE TRIGGER audit NO CAS|"), "CASCADE BEFORE", CompletionKind::Keyword);
      expect(derby("CREATE TRIGGER audit AFTER UPDATE ON acc|"), "ACCOUNTS", CompletionKind::Table);
      expect(derby("CREATE TRIGGER audit AFTER UPDATE OF bal| ON accounts VALUES 1"),
             "BALANCE", CompletionKind::Column);
      expect(derby("CREATE TRIGGER audit AFTER UPDATE ON accounts REFERENCING NEW AS n FOR EACH ROW "
                   "WHEN (n.bal| > 0) VALUES n.balance"), "BALANCE", CompletionKind::Column);
      expect(derby("CREATE TRIGGER audit AFTER UPDATE ON accounts REFERENCING NEW_TABLE AS n "
                   "SELECT n.bal| FROM n"), "BALANCE", CompletionKind::Column);
      expect(h2("SELECT id FROM readings QUA|"), "QUALIFY", CompletionKind::Keyword);
      expect(h2("SELECT ROW_NUMBER() OVER (ORDER BY id) AS rank_n FROM readings QUALIFY rank|"),
             "RANK_N", CompletionKind::Column);
      expect(h2("MERGE INTO readings t USING readings s ON t.id = s.id WHEN MA|"),
             "MATCHED", CompletionKind::Keyword);
      expect(h2("MERGE INTO readings t USING readings s ON t.id = s.id WHEN MATCHED THEN UP|"),
             "UPDATE SET", CompletionKind::Keyword);
      expect(h2("MERGE INTO readings t USING readings s ON t.id = s.tot| WHEN MATCHED THEN DELETE"),
             "TOTAL_AMOUNT", CompletionKind::Column);
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "SALES", "FUNDS", {{"SCORE", ValueType::Decimal},
          {"FEE", ValueType::Decimal}, {"SEGMENT", ValueType::String}, {"ACTIVE", ValueType::Boolean}}, true, true});
      const auto exasol = [&](std::string sql) {
        return complete(Dialect::Exasol, std::move(sql), &catalog, "SALES");
      };
      expect(exasol("SELECT * FROM funds PREF|"), "PREFERRING", CompletionKind::Keyword);
      expect(exasol("SELECT score + fee AS total FROM funds WHERE LOCAL.to| > 10"), "TOTAL", CompletionKind::Alias);
      expect(exasol("SELECT LOCAL.to| + 1 AS incremented, score + fee AS total FROM funds"),
             "TOTAL", CompletionKind::Alias);
      check(!find(exasol("SELECT score AS total FROM funds WHERE EXISTS (SELECT 1 FROM funds WHERE LOCAL.to| > 10)"),
                  "TOTAL", CompletionKind::Alias), "Exasol LOCAL leaked an outer SELECT alias");
      check(!find(exasol("SELECT score AS total FROM funds WHERE LOCAL.sco| > 10"),
                  "SCORE", CompletionKind::Column), "Exasol LOCAL emitted an input-only column");
      expect(exasol("SELECT * FROM funds PREFERRING |"), "HIGH", CompletionKind::Keyword);
      expect(exasol("SELECT * FROM funds PREFERRING |"), "ACTIVE", CompletionKind::Column);
      expect(exasol("SELECT * FROM funds PREFERRING HIGH sco|"), "SCORE", CompletionKind::Column);
      expect(exasol("SELECT * FROM funds PREFERRING HIGH score PLUS LO|"), "LOW", CompletionKind::Keyword);
      expect(exasol("SELECT * FROM funds PREFERRING HIGH score PRI|"), "PRIOR TO", CompletionKind::Keyword);
      expect(exasol("SELECT * FROM funds PREFERRING HIGH score PRIOR T|"), "TO", CompletionKind::Keyword);
      expect(exasol("SELECT * FROM funds PREFERRING HIGH score PARTITION BY seg|"), "SEGMENT", CompletionKind::Column);
      expect(exasol("DELETE FROM funds PREF|"), "PREFERRING", CompletionKind::Keyword);
      expect(exasol("SELECT score FROM funds CON|"), "CONNECT BY", CompletionKind::Keyword);
      expect(exasol("SELECT score FROM funds START |"), "WITH", CompletionKind::Keyword);
      expect(exasol("SELECT score FROM funds CONNECT BY |"), "NOCYCLE", CompletionKind::Keyword);
      expect(exasol("SELECT f.score FROM funds f CONNECT BY PRIOR f.sco|"), "SCORE", CompletionKind::Column);
      expect(exasol("SELECT LEV| FROM funds CONNECT BY LEVEL <= 5"), "LEVEL", CompletionKind::Keyword);
      expect(exasol("SELECT CONNECT_BY_ISC| FROM funds CONNECT BY NOCYCLE LEVEL <= 5"),
             "CONNECT_BY_ISCYCLE", CompletionKind::Keyword);
      check(!find(exasol("SELECT CONNECT_BY_ISC| FROM funds CONNECT BY LEVEL <= 5"),
                  "CONNECT_BY_ISCYCLE", CompletionKind::Keyword), "Exasol offered a cycle value without NOCYCLE");
      check(!find(exasol("SELECT score FROM funds CONNECT BY LEVEL <= 5 ORDER |"),
                  "SIBLINGS BY", CompletionKind::Keyword), "Exasol offered Oracle sibling ordering");

    }
    {
      constexpr auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "public", "USERS", {{"ID", ValueType::Integer}}});
      catalog.tables.push_back({"app", "public", "ORDERS", {{"AMOUNT", ValueType::Decimal}}});
      const auto page = [&](std::string sql) { return complete(oracle, std::move(sql), &catalog); };
      expect(page("SELECT id FROM users ORDER BY id OFF|"), "OFFSET", CompletionKind::Keyword);
      expect(page("SELECT id FROM users ORDER BY id FETCH N|"), "NEXT", CompletionKind::Keyword);
      expect(page("SELECT id FROM users FETCH FIRST AB|"), "ABS", CompletionKind::Function);
      expect(page("SELECT id FROM users OFFSET ABS(ROU|) ROWS"), "ROUND", CompletionKind::Function);
      expect(page("SELECT id FROM users FETCH FIRST 12.5 PER|"), "PERCENT", CompletionKind::Keyword);
      expect(page("SELECT id FROM users FETCH FIRST 12.5 PERCENT RO|"), "ROWS", CompletionKind::Keyword);
      expect(page("SELECT id FROM users FETCH FIRST 12.5 PERCENT ROWS |"), "WITH TIES", CompletionKind::Keyword);
      expect(page("SELECT id FROM users FETCH FIRST 12.5 PERCENT ROWS WITH TI|"), "TIES", CompletionKind::Keyword);
      expect(page("SELECT id FROM users OFFSET ABS(2) ROWS FET|"), "FETCH NEXT", CompletionKind::Keyword);
      check(!find(page("SELECT id FROM users u FETCH FIRST u.|"), "ID", CompletionKind::Column),
            "Oracle row limiting offered a current row column");
      expect(page("SELECT id FROM users WHERE id = :take FETCH FIRST :ta| ROWS ONLY"),
             ":take", CompletionKind::Variable);
      expect(page("SELECT id FROM users FETCH FIRST (SELECT o.am| FROM orders o) ROWS ONLY"),
             "AMOUNT", CompletionKind::Column);
    }
    {
      constexpr auto dialect = Dialect::SQLServer;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "dbo", "docs", {{"doc_id", ValueType::Integer},
          {"title", ValueType::String}, {"body", ValueType::String}, {"attachment", ValueType::Binary}}});
      catalog.tables.push_back({"app", "dbo", "tags", {{"tag_id", ValueType::Integer}, {"caption", ValueType::String}}});
      const auto tsql = [&](std::string sql) { return complete(dialect, std::move(sql), &catalog, "dbo"); };
      expect(tsql("SELECT * FROM docs d WHERE CONTA|"), "CONTAINS", CompletionKind::Function);
      check(!find(tsql("SELECT CONTA| FROM docs"), "CONTAINS", CompletionKind::Function),
            "full-text predicate offered as a scalar projection");
      expect(tsql("SELECT * FROM docs d WHERE CONTAINS(d.ti|"), "title", CompletionKind::Column);
      expect(tsql("SELECT * FROM docs d WHERE CONTAINS(PROPERTY(at|"), "attachment", CompletionKind::Column);
      expect(tsql("SELECT * FROM docs d WHERE CONTAINS(PR|"), "PROPERTY", CompletionKind::Keyword);
      expect(tsql("SELECT * FROM docs d WHERE FREETEXT(|"), "*", CompletionKind::Keyword);
      check(!find(tsql("SELECT * FROM docs d WHERE CONTAINS(d.doc_|"), "doc_id", CompletionKind::Column),
            "ineligible integer column offered to a full-text predicate");
      const auto list = tsql("SELECT * FROM docs d JOIN tags t ON d.doc_id=t.tag_id WHERE CONTAINS((d.title, |");
      expect(list, "body", CompletionKind::Column);
      check(!find(list, "caption", CompletionKind::Column), "unrelated column offered to a full-text list");
      expect(tsql("SELECT * FROM docs d WHERE CONTAINS(title, N'a', LA|"), "LANGUAGE", CompletionKind::Keyword);
      expect(tsql("SELECT * FROM docs d WHERE FREETEXT(title, |"), "N''", CompletionKind::Keyword);
      expect(tsql("CREATE PROCEDURE probe @query NVARCHAR(200) AS SELECT * FROM docs WHERE CONTAINS(title, @qu|"),
             "query", CompletionKind::Variable);
    }
    {
      constexpr auto dialect = Dialect::SQLServer;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "dbo", "inventory", {{"id", ValueType::Integer}, {"amount", ValueType::Decimal}}});
      catalog.tables.push_back({"app", "dbo", "other", {{"id", ValueType::Integer}}});
      catalog.objects.push_back({CatalogObjectKind::Statistic, "app", "dbo", "inv_active", "inventory"});
      catalog.objects.push_back({CatalogObjectKind::Statistic, "app", "dbo", "other_active", "other"});
      catalog.objects.push_back({CatalogObjectKind::Index, "app", "dbo", "inventory_idx", "inventory"});
      const auto at = [&](std::string sql) { return complete(dialect, std::move(sql), &catalog, "dbo"); };
      expect(at("CREATE STAT|"), "STATISTICS", CompletionKind::Keyword);
      expect(at("CREATE STATISTICS active O|"), "ON", CompletionKind::Keyword);
      expect(at("CREATE STATISTICS active ON dbo.inven|"), "inventory", CompletionKind::Table);
      expect(at("CREATE STATISTICS active ON dbo.inventory (am|)"), "amount", CompletionKind::Column);
      expect(at("CREATE STATISTICS active ON dbo.inventory (id) WHERE am|"), "amount", CompletionKind::Column);
      expect(at("CREATE STATISTICS active ON dbo.inventory (id) WHERE id > 1 AND am|"),
             "amount", CompletionKind::Column);
      expect(at("CREATE STATISTICS active ON dbo.inventory (id) WITH FU|"), "FULLSCAN", CompletionKind::Keyword);
      check(!find(at("CREATE STATISTICS active ON dbo.inventory (id) WITH RE|"), "RESAMPLE", CompletionKind::Keyword),
            "RESAMPLE cannot be suggested in CREATE STATISTICS");
      expect(at("DROP STATISTICS dbo.inventory.inv|"), "inv_active", CompletionKind::Statistic);
      check(!find(at("DROP STATISTICS dbo.inventory.|"), "inventory_idx", CompletionKind::Index),
            "DROP STATISTICS must exclude index-owned statistics");
      check(!find(at("DROP STATISTICS dbo.inventory.|"), "other_active", CompletionKind::Statistic),
            "DROP STATISTICS must use the correct relation");
      expect(at("UPDATE STATISTICS dbo.inventory (inv|)"), "inv_active", CompletionKind::Statistic);
      expect(at("CREATE STATISTICS recent ON dbo.inventory (id); DROP STATISTICS dbo.inventory.rec|"),
             "recent", CompletionKind::Statistic);
      check(!find(at("DROP STATISTICS dbo.inventory.inv_active; DROP STATISTICS dbo.inventory.inv|"),
                  "inv_active", CompletionKind::Statistic), "drop must hide statistics in later statements");
    }
    {
      auto catalog = fixture();
      catalog.tables.push_back({"app", "public", "account_summary", {{"id", ValueType::Integer}},
                               true, true, ObjectKind::View});
      catalog.tables.push_back({"app", "public", "materialized_accounts", {{"id", ValueType::Integer}},
                               true, true, ObjectKind::MaterializedView});
      catalog.objects.push_back({CatalogObjectKind::Sequence, "app", "public", "order_counter"});
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", "public", "public"});
      RoutineDefinition tableFunction{"app", "public", "warehouse_stock", 1, 1};
      tableFunction.kind = RoutineKind::TableFunction;
      catalog.routines.push_back(std::move(tableFunction));
      constexpr auto pg = Dialect::PostgreSQL;
      constexpr auto my = Dialect::MySQL;
      constexpr auto ms = Dialect::SQLServer;
      const auto at = [&](auto dialect, std::string sql) { return complete(dialect, sql, &catalog); };
      expect(at(pg, "GRANT SELECT ON TABLE ord| TO auditor;"), "orders", CompletionKind::Table);
      expect(at(pg, "GRANT SELECT ON TA|BLE orders TO auditor;"), "TABLE", CompletionKind::Keyword);
      expect(at(ms, "GRANT EXECUTE ON OBJ|ECT::public.process_order TO auditor;"), "OBJECT", CompletionKind::Keyword);
      expect(at(pg, "GRANT SELECT ON publi| TO auditor;"), "public", CompletionKind::Schema);
      expect(at(pg, "GRANT SELECT ON public.mat|;"), "materialized_accounts", CompletionKind::MaterializedView);
      expect(at(pg, "GRANT SELECT ON users, public.acc| TO auditor;"), "account_summary", CompletionKind::View);
      expect(at(pg, "GRANT SELECT (user_|) ON public.orders TO auditor;"), "user_id", CompletionKind::Column);
      expect(at(pg, "REVOKE GRANT OPTION FOR UPDATE (id, am|) ON orders FROM auditor;"),
             "amount", CompletionKind::Column);
      const auto common = at(pg, "GRANT SELECT (|) ON orders, users TO auditor;");
      expect(common, "id", CompletionKind::Column);
      check(!find(common, "user_id", CompletionKind::Column) && !find(common, "name", CompletionKind::Column),
            "privilege on multiple tables requires columns present in every table");
      const auto alreadySelected = at(pg, "GRANT UPDATE (id, |) ON orders TO auditor;");
      check(!find(alreadySelected, "id", CompletionKind::Column), "grant column must not be suggested twice");
      check(!find(at(pg, "GRANT SELECT (|) ON unknown TO auditor;"), "id", CompletionKind::Column),
            "unknown privilege relation must not leak unrelated columns");
      expect(at(pg, "GRANT EXECUTE ON FUNCTION public.calc| TO auditor;"), "calculate", CompletionKind::Function);
      expect(at(pg, "REVOKE EXECUTE ON ROUTINE public.process_|(int) FROM auditor;"),
             "process_order", CompletionKind::Procedure);
      expect(at(pg, "GRANT USAGE ON SEQUENCE order_| TO auditor;"), "order_counter", CompletionKind::Sequence);
      expect(at(pg, "GRANT EXECUTE ON ALL ROUTINES IN SCHEMA pub| TO auditor;"), "public", CompletionKind::Schema);
      check(!find(at(pg, "GRANT SELECT ON users TO ord|;"), "orders", CompletionKind::Table),
            "table suggestions must not bleed into the grantee position");
      expect(at(my, "GRANT SEL|"), "SELECT", CompletionKind::Keyword);
      expect(at(my, "GRANT SET_ANY_DEFI| ON *.* TO auditor;"), "SET_ANY_DEFINER", CompletionKind::Keyword);
      expect(at(my, "GRANT SELECT (user_|) ON app.orders TO auditor;"), "user_id", CompletionKind::Column);
      expect(at(my, "GRANT EXECUTE ON PROCEDURE app.process_| TO auditor;"),
             "process_order", CompletionKind::Procedure);
      expect(at(Dialect::MariaDB, "REVOKE UPDATE (am|) ON app.orders FROM auditor;"),
             "amount", CompletionKind::Column);
      expect(at(ms, "GRANT VIEW DEF|"), "DEFINITION", CompletionKind::Keyword);
      expect(at(ms, "GRANT SELECT ON OBJECT::[public].orders TO PUB|"), "PUBLIC", CompletionKind::Keyword);
      expect(at(ms, "REVOKE GRANT OPT|"), "OPTION", CompletionKind::Keyword);
      expect(at(ms, "REVOKE SELECT ON OBJECT::[public].orders TO auditor CA|"), "CASCADE", CompletionKind::Keyword);
      expect(at(ms, "GRANT UNMASK (am|) ON OBJECT::public.orders TO auditor;"), "amount", CompletionKind::Column);
      expect(at(ms, "GRANT SELECT (user_|) ON OBJECT::public.orders TO auditor;"),
             "user_id", CompletionKind::Column);
      expect(at(ms, "DENY UPDATE ON OBJECT::public.orders (user_|) TO auditor;"),
             "user_id", CompletionKind::Column);
      expect(at(ms, "REVOKE SELECT ON OBJECT::public.acc| FROM auditor;"), "account_summary", CompletionKind::View);
      expect(at(ms, "GRANT SELECT ON OBJECT::public.warehouse_| TO auditor;"),
             "warehouse_stock", CompletionKind::Function);
      check(!find(at(ms, "GRANT EXECUTE ON OBJECT::public.warehouse_| TO auditor;"),
                  "warehouse_stock", CompletionKind::Function), "table-valued functions take SELECT privilege");
      expect(at(ms, "GRANT EXECUTE ON OBJECT::public.process_| TO auditor;"),
             "process_order", CompletionKind::Procedure);
      const auto oracle = Dialect::Oracle;
      catalog.tables.push_back({"app", "APP", "ORDERS", {{"USER_ID", ValueType::Integer}}});
      catalog.routines.push_back({"app", "APP", "RAISE_FEE", 1, 1, true});
      expect(complete(oracle, "GRANT UPDATE (USER_|) ON APP.ORDERS TO AUDITOR;", &catalog, "APP"),
             "USER_ID", CompletionKind::Column);
      expect(complete(oracle, "GRANT EXECUTE ON APP.RAISE_| TO AUDITOR;", &catalog, "APP"),
             "RAISE_FEE", CompletionKind::Procedure);
    }
    {
      MemoryCatalog catalog;
      for (const auto &schema : {"dbo", "app"}) {
        catalog.tables.push_back({"app", schema, "inventory", {{"qty_on_hand", ValueType::Integer}}});
        catalog.tables.push_back({"app", schema, "inventory_report", {{"old_count", ValueType::Integer}},
                                 true, true, ObjectKind::View});
        catalog.routines.push_back({"app", schema, "calculate_quantity", 1, 1});
      }
      for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::OceanBase, Dialect::SQLServer}) {
        const bool sqlServer = dialect == Dialect::SQLServer;
        const std::string schema = sqlServer ? "dbo" : "app";
        const auto at = [&](std::string sql) { return complete(dialect, sql, &catalog, schema); };
        const auto viewTarget = at("ALTER VIEW inventory_| AS SELECT 1 AS n;");
        expect(viewTarget, "inventory_report", CompletionKind::View);
        check(!find(viewTarget, "inventory", CompletionKind::Table), "ALTER VIEW requires a view target");
        expect(at("ALTER VIEW inventory_report AS SELECT 1 AS n FROM inv|;"), "inventory", CompletionKind::Table);
        expect(at("ALTER VIEW inventory_report AS SELECT i.qtyonh| FROM inventory AS i;"),
              "qty_on_hand", CompletionKind::Column);
        expect(at("ALTER VIEW inventory_report AS SELECT calculate_q|(i.qty_on_hand) AS n FROM inventory AS i;"),
              sqlServer ? "dbo.calculate_quantity" : "calculate_quantity", CompletionKind::Function);
        if (sqlServer) {
          expect(at("CREATE OR ALTER VIEW inventory_r| AS SELECT 1 AS n;"), "inventory_report", CompletionKind::View);
          expect(at("ALTER VIEW inventory_report WITH SCHEMABINDING, VIEW_MET| AS SELECT 1 AS n;"),
                 "VIEW_METADATA", CompletionKind::Keyword);
          expect(at("ALTER VIEW inventory_report WITH SCHEMABINDING AS SELECT i.qty_on_hand FROM inv| AS i;"),
                 "dbo.inventory", CompletionKind::Table);
          expect(at("ALTER VIEW inventory_report WITH SCHEMABINDING AS SELECT i.qty_on_| FROM dbo.inventory AS i;"),
                 "qty_on_hand", CompletionKind::Column);
        } else if (dialect != Dialect::OceanBase) {
          expect(at("ALTER ALGORITHM = MER| VIEW inventory_report AS SELECT 1 AS n;"), "MERGE", CompletionKind::Keyword);
          expect(at("ALTER ALGORITHM = MERGE SQL SECURITY INV| VIEW inventory_report AS SELECT 1 AS n;"),
                 "INVOKER", CompletionKind::Keyword);
          expect(at("ALTER VIEW inventory_report AS SELECT qty_on_hand FROM inventory WITH LOCAL CH|;"),
                 "CHECK OPTION", CompletionKind::Keyword);
          expect(at("CREATE VIEW scratch_report AS SELECT qty_on_hand AS old_qty FROM inventory; "
                    "ALTER VIEW scratch_report AS SELECT qty_on_hand AS adjusted_qty FROM inventory; "
                    "SELECT adjusted_q| FROM scratch_report;"), "adjusted_qty", CompletionKind::Column);
          check(!find(at("CREATE VIEW scratch_report AS SELECT qty_on_hand AS old_qty FROM inventory; "
                         "ALTER VIEW scratch_report AS SELECT qty_on_hand AS adjusted_qty FROM inventory; "
                         "SELECT old_q| FROM scratch_report;"), "old_qty", CompletionKind::Column),
                "ALTER VIEW must replace earlier output columns");
        }
      }
    }
    {
      constexpr auto dialect = Dialect::SQLServer;
      MemoryCatalog catalog;
      catalog.tables = {
          {"app", "dbo", "inventory", {{"item_count", ValueType::Integer}}},
          {"app", "dbo", "shipments", {{"shipment_id", ValueType::Integer}}},
          {"app", "dbo", "inventory_summary", {{"count_total", ValueType::Integer}},
           true, true, ObjectKind::View}
      };
      catalog.objects = {
          {CatalogObjectKind::Index, "app", "dbo", "ix_items", "inventory"},
          {CatalogObjectKind::Index, "app", "dbo", "ix_shipments", "shipments"},
          {CatalogObjectKind::Index, "other", "dbo", "ix_hidden", "inventory"},
      };
      catalog.routines = {{"app", "dbo", "calculate_partition", 1, 1}};
      const auto at = [&](std::string sql) { return complete(dialect, sql, &catalog, "dbo"); };
      const auto any = at("ALTER INDEX ix_|");
      expect(any, "ix_items", CompletionKind::Index);
      expect(any, "ix_shipments", CompletionKind::Index);
      check(!find(any, "ix_hidden", CompletionKind::Index), "index candidates must use the selected database");
      const auto scoped = at("ALTER INDEX ix_| ON dbo.inventory REBUILD;");
      expect(scoped, "ix_items", CompletionKind::Index);
      check(!find(scoped, "ix_shipments", CompletionKind::Index), "index candidates must match the table");
      expect(at("ALTER INDEX A| ON dbo.inventory REBUILD;"), "ALL", CompletionKind::Keyword);
      expect(at("ALTER INDEX ALL O| dbo.inventory REBUILD;"), "ON", CompletionKind::Keyword);
      expect(at("ALTER INDEX ix_items ON dbo.inv| REBUILD;"), "inventory", CompletionKind::Table);
      expect(at("ALTER INDEX ix_items ON dbo.inventory_s| REBUILD;"), "inventory_summary", CompletionKind::View);
      expect(at("ALTER INDEX ix_items ON dbo.inventory REB|;"), "REBUILD", CompletionKind::Keyword);
      expect(at("ALTER INDEX ix_items ON dbo.inventory REBUILD PART|;"), "PARTITION", CompletionKind::Keyword);
      expect(at("ALTER INDEX ix_items ON dbo.inventory REBUILD PARTITION = calculate_p|;"),
             "dbo.calculate_partition", CompletionKind::Function);
      expect(at("ALTER INDEX ix_items ON dbo.inventory REBUILD PARTITION = (SELECT MAX(shipment_i|) FROM dbo.shipments);"),
             "shipment_id", CompletionKind::Column);
      expect(at("ALTER INDEX ix_items ON dbo.inventory REBUILD PARTITION = (SELECT 1 FROM dbo.ship|);"),
             "shipments", CompletionKind::Table);
      expect(at("ALTER INDEX ix_items ON dbo.inventory REBUILD WITH (FILL| = 80);"),
             "FILLFACTOR", CompletionKind::Keyword);
      const auto rebuildOptions = at("ALTER INDEX ix_items ON dbo.inventory REBUILD WITH (|);");
      expect(rebuildOptions, "DATA_COMPRESSION", CompletionKind::Keyword);
      check(!find(rebuildOptions, "LOB_COMPACTION", CompletionKind::Keyword),
            "REORGANIZE-only options must not appear in REBUILD");
      expect(at("ALTER INDEX ix_items ON dbo.inventory SET (ALLOW_ROW_L| = ON);"),
             "ALLOW_ROW_LOCKS", CompletionKind::Keyword);
      expect(at("ALTER INDEX ix_items ON dbo.inventory RESUME WITH (WAIT_AT_LOW_PRIORITY "
                "(MAX_DURATION = 2, ABORT_AFTER_WAIT = SE|));"), "SELF", CompletionKind::Keyword);
      expect(at("UPDATE STAT|"), "STATISTICS", CompletionKind::Keyword);
      expect(at("UPDATE STATISTICS dbo.inv|"), "inventory", CompletionKind::Table);
      expect(at("UPDATE STATISTICS dbo.inventory WIT|"), "WITH", CompletionKind::Keyword);
      const auto statisticsNames = at("UPDATE STATISTICS dbo.inventory (ix_|)");
      expect(statisticsNames, "ix_items", CompletionKind::Index);
      check(!find(statisticsNames, "ix_shipments", CompletionKind::Index),
            "statistics names must belong to the selected table");
      expect(at("UPDATE STATISTICS dbo.inventory WITH SAM|"), "SAMPLE", CompletionKind::Keyword);
      expect(at("UPDATE STATISTICS dbo.inventory WITH SAMPLE 42 PE|"), "PERCENT", CompletionKind::Keyword);
      expect(at("UPDATE STATISTICS dbo.inventory WITH RESAMPLE ON PAR|"), "PARTITIONS", CompletionKind::Keyword);
      expect(at("UPDATE STATISTICS dbo.inventory WITH INCREMENTAL = O|"), "OFF", CompletionKind::Keyword);
      const auto moreOptions = at("UPDATE STATISTICS dbo.inventory WITH FULLSCAN, |");
      expect(moreOptions, "NORECOMPUTE", CompletionKind::Keyword);
      check(!find(moreOptions, "SAMPLE", CompletionKind::Keyword) &&
            !find(moreOptions, "FULLSCAN", CompletionKind::Keyword),
            "a completed sampling option must suppress competing choices");
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "", "inventory", {{"id", ValueType::Integer}}, true, true});
      catalog.tables.push_back({"app", "", "ledger_view", {{"id", ValueType::Integer}}, true, true, ObjectKind::View});
      constexpr auto my = Dialect::MySQL;
      constexpr auto maria = Dialect::MariaDB;
      expect(complete(my, "LOCK TABLES inv| READ;", &catalog, ""), "inventory", CompletionKind::Table);
      expect(complete(my, "LOCK TABLES inventory WRITE, app.led| READ;", &catalog, ""), "ledger_view", CompletionKind::View);
      expect(complete(my, "LOCK TABLES inventory AS i RE|;", &catalog, ""), "READ", CompletionKind::Keyword);
      expect(complete(my, "LOCK TABLES inventory READ LO|;", &catalog, ""), "LOCAL", CompletionKind::Keyword);
      expect(complete(my, "UNLOCK TA|;", &catalog, ""), "TABLES", CompletionKind::Keyword);
      expect(complete(maria, "LOCK TABLES inventory WRITE CO|;", &catalog, ""), "CONCURRENT", CompletionKind::Keyword);
      expect(complete(maria, "LOCK TABLES inventory AS i LOW_PRIORITY WR|;", &catalog, ""), "WRITE", CompletionKind::Keyword);
      expect(complete(maria, "LOCK TABLES inventory AS i READ NO|;", &catalog, ""), "NOWAIT", CompletionKind::Keyword);
      const auto modern = complete(my, "LOCK TABLES inventory |;", &catalog, "");
      check(!find(modern, "LOW_PRIORITY WRITE", CompletionKind::Keyword), "removed MySQL 8.4 lock mode proposed");
      CompletionOptions options;
      options.language.mysqlLegacyLockPriority = true;
      const std::string source = "LOCK TABLES inventory ";
      expect(completeSql(my, source, source.size(), &catalog, {"app", "", my}, options),
             "LOW_PRIORITY WRITE", CompletionKind::Keyword);
    }
    {
      const auto catalog = fixture();
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string header = "CREATE PROCEDURE report_event(wanted integer) LANGUAGE plpgsql AS $$ "
                                 "DECLARE detail_text text; BEGIN ";
      expect(complete(pg, header + "ASS| END; $$;", &catalog), "ASSERT", CompletionKind::Keyword);
      expect(complete(pg, header + "RAISE NOT| 'sample'; END; $$;", &catalog),
             "NOTICE", CompletionKind::Keyword);
      expect(complete(pg, header + "RAISE NOTICE '%' , (SELECT name FROM us|); END; $$;", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, header + "RAISE WARNING USING DETAIL = (SELECT u.na| FROM users u); END; $$;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, header + "RAISE WARNING USING DETAIL = (SELECT u.na| FROM users u)", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, header + "RAISE WARNING USING HINT := cal|(wanted); END; $$;", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, header + "RAISE WARNING USING DETAIL = detail_|; END; $$;", &catalog),
             "detail_text", CompletionKind::Variable);
      const auto options = complete(pg, header + "RAISE WARNING 'x' USING DETAIL = 'y', |; END; $$;", &catalog);
      expect(options, "HINT", CompletionKind::Keyword);
      check(!find(options, "MESSAGE", CompletionKind::Keyword) && !find(options, "DETAIL", CompletionKind::Keyword),
            "RAISE completion repeated a specified field or format message");
      expect(complete(pg, header + "ASSERT EXISTS (SELECT id FROM orders o WHERE o.user_| = wanted); END; $$;", &catalog),
             "user_id", CompletionKind::Column);
      expect(complete(pg, header + "ASSERT FOUND, (SELECT cal|(o.id) FROM orders o LIMIT 1); END; $$;", &catalog),
             "calculate", CompletionKind::Function);
    }
    {
      const auto catalog = fixture();
      constexpr auto pg = Dialect::PostgreSQL;
      expect(complete(pg, "SELECT array_agg(o.id ORDER BY o.amo|) FROM orders o;", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "SELECT array_agg(o.id ORDER BY cal|(o.amount)) FROM orders o;", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, "SELECT string_agg(u.name, ',' ORDER BY u.na| COLLATE \"C\") FROM users u;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "SELECT array_agg(o.id ORDER BY (SELECT max(u.id) FROM us| u)) FROM orders o;", &catalog),
             "users", CompletionKind::Table);
      const auto keys = complete(pg, "SELECT count(*) AS alias_only, array_agg(o.id ORDER BY |) FROM orders o;", &catalog);
      expect(keys, "amount", CompletionKind::Column);
      check(!find(keys, "alias_only", CompletionKind::Alias), "output alias leaked into aggregate ordering");
      expect(complete(pg, "SELECT (array_agg(o.id ORDER BY o.amount) FILTER (WHERE o.user_| = 2)) FROM orders o;", &catalog),
             "user_id", CompletionKind::Column);
      expect(complete(pg, "DO $$ DECLARE value integer; BEGIN FOREACH value IN ARRAY "
                          "array_agg(o.id ORDER BY o.amo|) FROM orders o LOOP NULL; END LOOP; END; $$;", &catalog),
             "amount", CompletionKind::Column);
    }
    {
      auto catalog = fixture();
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string header = "CREATE PROCEDURE consume(values_input integer[]) LANGUAGE plpgsql AS $$ "
                                 "DECLARE item_number integer; item_row orders%ROWTYPE; BEGIN ";
      const std::string end = " LOOP NULL; END LOOP; END; $$;";
      expect(complete(pg, header + "FOREA| END; $$;", &catalog), "FOREACH", CompletionKind::Keyword);
      expect(complete(pg, header + "FOREACH item_n| IN ARRAY values_input" + end, &catalog),
             "item_number", CompletionKind::Variable);
      expect(complete(pg, header + "FOREACH item_row.amo| IN ARRAY values_input" + end, &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, header + "FOREACH item_number SL| IN ARRAY values_input" + end, &catalog),
             "SLICE", CompletionKind::Keyword);
      expect(complete(pg, header + "FOREACH item_number IN AR| values_input" + end, &catalog),
             "ARRAY", CompletionKind::Keyword);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY val|", &catalog),
             "values_input", CompletionKind::Variable);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY ARRAY(SELECT o.id FROM ord| o)" + end, &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY ARRAY_AGG(o.id) FROM ord| o" + end, &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY ARRAY(SELECT o.amo| FROM orders o)" + end, &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY ARRAY(SELECT o.amo| FROM orders o)", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY ARRAY(SELECT cal|(o.id) FROM orders o)" + end, &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, header + "FOREACH item_number IN ARRAY values_input LOOP CALL process_|(item_number); "
                          "END LOOP; END; $$;", &catalog), "process_order", CompletionKind::Procedure);
      expect(complete(pg, header + "<<consume_loop>> FOREACH item_number IN ARRAY values_input LOOP "
                          "EXIT cons| WHEN item_number = 0; END LOOP consume_loop; END; $$;", &catalog),
             "consume_loop", CompletionKind::Label);
      expect(complete(pg, header + "<<consume_loop>> FOREACH item_number IN ARRAY values_input LOOP "
                          "NULL; END LOOP cons|; END; $$;", &catalog), "consume_loop", CompletionKind::Label);
      expect(complete(pg, "DO $$ DECLARE entry record; BEGIN "
                          "FOREACH entry IN ARRAY ARRAY[ROW(1,2,3)::orders] LOOP "
                          "PERFORM entry.amo|; END LOOP; END; $$;", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "DO $$ DECLARE entry record; BEGIN "
                          "FOREACH entry IN ARRAY ARRAY[ROW(1,2,3)::orders] LOOP PERFORM entry.amo|;", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "DO $$ BEGIN PERFORM lower('x') COLLATE pg_catalog.PO|; END; $$;", &catalog),
             "POSIX", CompletionKind::Keyword);
    }
    {
      auto catalog = fixture();
      catalog.tables.push_back({"app", "public", "active_users", {{"user_name", ValueType::String}},
                                true, true, ObjectKind::MaterializedView});
      catalog.tables.push_back({"app", "public", "unsafe_view", {{"user_name", ValueType::String}},
                                true, true, ObjectKind::View});
      auto immutable = RoutineDefinition{"app", "public", "format_name", 1, 1, false, false};
      immutable.kind = RoutineKind::Scalar;
      immutable.volatility = FunctionVolatility::Immutable;
      catalog.routines.push_back(immutable);
      constexpr auto pg = Dialect::PostgreSQL;
      const auto relations = complete(pg, "CREATE INDEX CONCURRENTLY i ON public.| (id);", &catalog);
      expect(relations, "users", CompletionKind::Table);
      expect(relations, "active_users", CompletionKind::MaterializedView);
      check(!find(relations, "unsafe_view", CompletionKind::View), "ordinary view offered as an index target");
      expect(complete(pg, "CREATE INDEX ix ON ONLY us| (id);", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, "CREATE INDEX ix ON ONLY (public.act|) (user_name);", &catalog),
             "active_users", CompletionKind::MaterializedView);
      expect(complete(pg, "CREATE INDEX ix ON users (na| COLLATE \"C\");", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "CREATE INDEX ix ON users (name COLLATE pg_catalog.C|);", &catalog),
             "C", CompletionKind::Keyword);
      expect(complete(pg, "CREATE INDEX ix ON users (form|);", &catalog),
             "format_name", CompletionKind::Function);
      const auto keys = complete(pg, "CREATE INDEX ix ON users (|);", &catalog);
      expect(keys, "name", CompletionKind::Column);
      check(!find(keys, "NOW", CompletionKind::Function), "non-immutable function offered for index key");
      expect(complete(pg, "CREATE INDEX ix ON users (format_name(na|) COLLATE \"C\");", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "CREATE UNIQUE INDEX ix ON users (name COLLATE \"C\") INCLUDE (i|);", &catalog),
             "id", CompletionKind::Column);
      expect(complete(pg, "CREATE UNIQUE INDEX ix ON users (name COLLATE \"C\") NULLS N|;", &catalog),
             "NOT DISTINCT", CompletionKind::Keyword);
      expect(complete(pg, "CREATE INDEX ix ON users (name COL|);", &catalog),
             "COLLATE", CompletionKind::Keyword);
      expect(complete(pg, "CREATE INDEX ix ON users (name COLLATE \"C\") WHERE id > i|;", &catalog),
             "id", CompletionKind::Column);
    }
    {
      auto catalog = fixture();
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string role = "CREATE ROLE \"Case Worker\"; ";
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", {}, "public", {}, {}});
      catalog.objects.push_back({CatalogObjectKind::Role, {}, {}, "service_reader", {}, {}});
      const auto listed = complete(pg, role + "ALTER ROLE Ca| LOGIN;");
      expect(listed, "Case Worker", CompletionKind::Keyword);
      check(find(listed, "Case Worker", CompletionKind::Keyword)->insertText == "\"Case Worker\"",
            "PostgreSQL role suggestion lost its quoted spelling");
      expect(complete(pg, role + "CREATE ROLE member IN ROLE Ca|;"), "Case Worker", CompletionKind::Keyword);
      expect(complete(pg, "CREATE ROLE app LOG|;"), "LOGIN", CompletionKind::Keyword);
      expect(complete(pg, "ALTER ROLE ALL SET search_p|;"), "search_path", CompletionKind::Keyword);
      expect(complete(pg, "ALTER ROLE ALL SET search_path TO pu|;", &catalog), "public", CompletionKind::Schema);
      expect(complete(pg, "DROP ROLE IF EXISTS service_r|;", &catalog), "service_reader", CompletionKind::Keyword);
      const auto gone = complete(pg, role + "DROP ROLE \"Case Worker\"; ALTER ROLE Ca| LOGIN;");
      check(!find(gone, "Case Worker", CompletionKind::Keyword), "a dropped role leaked into completion");
      catalog.objects.push_back({CatalogObjectKind::Database, {}, {}, "warehouse", {}, {}});
      expect(complete(pg, "ALTER DATABASE ware| RENAME TO analytics;", &catalog), "warehouse", CompletionKind::Database);
      expect(complete(pg, "CREATE DATABASE analytics TEMPLATE ware|;", &catalog), "warehouse", CompletionKind::Database);
      expect(complete(pg, "CREATE DATABASE analytics WITH LOCALE_P|"), "LOCALE_PROVIDER", CompletionKind::Keyword);
      expect(complete(pg, "ALTER DATABASE analytics SET search_p|;", &catalog), "search_path", CompletionKind::Keyword);
      expect(complete(pg, "ALTER DATABASE analytics SET search_path TO pu|;", &catalog), "public", CompletionKind::Schema);
      expect(complete(pg, "ALTER SCHEMA public OWNER TO service_r|;", &catalog), "service_reader", CompletionKind::Keyword);
      expect(complete(pg, "CREATE SCHEMA reporting; ALTER SCHEMA reporting RENAME TO reports; DROP SCHEMA rep|;"),
             "reports", CompletionKind::Schema);
      const auto hidden = complete(pg, "CREATE SCHEMA reporting; ALTER SCHEMA reporting RENAME TO reports; DROP SCHEMA rep|;");
      check(!find(hidden, "reporting", CompletionKind::Schema), "an old PostgreSQL schema leaked into completion after a rename");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      expect(complete(pg, "CREATE TABLE events (id INT, during daterange, PRIMARY KEY (id, during WIT|));"),
             "WITHOUT OVERLAPS", CompletionKind::Keyword);
      expect(complete(pg, "CREATE TABLE events (id INT, during daterange, PRIMARY KEY (id, during WITHOUT OVE|));"),
             "OVERLAPS", CompletionKind::Keyword);
      expect(complete(pg, "CREATE TABLE holds (id INT, during daterange, FOREIGN KEY (id, PER|) REFERENCES events);"),
             "PERIOD", CompletionKind::Keyword);
      const auto local = complete(pg, "CREATE TABLE holds (id INT, due_count INT, during daterange, "
                                      "FOREIGN KEY (id, PERIOD du|) REFERENCES events);");
      expect(local, "during", CompletionKind::Column);
      check(!find(local, "due_count", CompletionKind::Column), "scalar column suggested for a PostgreSQL PERIOD");
      const std::string parent = "CREATE TABLE events (id INT, during daterange, debug_code INT, "
                                 "PRIMARY KEY (id, during WITHOUT OVERLAPS)); ";
      expect(complete(pg, parent + "CREATE TABLE holds (id INT, during daterange, FOREIGN KEY (id, PERIOD during) "
                                   "REFERENCES events (id, PERIOD du|));"), "during", CompletionKind::Column);
      expect(complete(pg, parent + "ALTER TABLE events ADD FOREIGN KEY (id, PERIOD du|) REFERENCES events;"),
             "during", CompletionKind::Column);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "APP", "ORDERS", {{"ID", ValueType::Integer}}});
      catalog.objects.push_back({CatalogObjectKind::Synonym, "app", "APP", "REPORT_ALIAS", {}, {}});
      catalog.objects.push_back({CatalogObjectKind::Synonym, "app", "PUBLIC", "REPORT_SHARED", {}, {}});
      catalog.objects.push_back({CatalogObjectKind::Index, "app", "APP", "ORDER_IDX", "ORDERS", {}});
      expect(complete(oracle, "CREATE BITMAP IND|;", &catalog, "APP"), "INDEX", CompletionKind::Keyword);
      expect(complete(oracle, "ALTER INDEX APP.ORDER_|;", &catalog, "APP"), "ORDER_IDX", CompletionKind::Index);
      expect(complete(oracle, "ALTER INDEX order_idx REB|;", &catalog, "APP"), "REBUILD", CompletionKind::Keyword);
      expect(complete(oracle, "ALTER INDEX order_idx REBUILD COMPRESS ADVANCED L|;", &catalog, "APP"),
             "LOW", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE OR REPLACE FOR|"), "FORCE VIEW", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE FORCE EDITIONING VIE|"), "VIEW", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE VIEW only_id AS SELECT id FROM orders WITH R|;", &catalog, "APP"),
             "READ ONLY", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE MATERIALIZED VIEW report BUILD DE| AS SELECT id FROM orders;", &catalog, "APP"),
             "DEFERRED", CompletionKind::Keyword);
      expect(complete(oracle, "ALTER MATERIALIZED VIEW report REFRESH COMPLETE ON DE|"),
             "DEMAND", CompletionKind::Keyword);
      expect(complete(oracle, "DROP MATERIALIZED VIEW report PRES|"), "PRESERVE TABLE", CompletionKind::Keyword);
      const std::string links = "CREATE DATABASE LINK private_reports.example; "
          "CREATE PUBLIC DATABASE LINK public_reports.example; ";
      expect(complete(oracle, "CREATE SHARED PUBLIC DATA|", &catalog, "APP"),
             "DATABASE LINK", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE DATABASE LINK reporting CONN|", &catalog, "APP"),
             "CONNECT TO", CompletionKind::Keyword);
      const auto publicLinks = complete(oracle, links + "DROP PUBLIC DATABASE LINK P|", &catalog, "APP");
      expect(publicLinks, "PUBLIC_REPORTS.EXAMPLE", CompletionKind::Keyword);
      check(!find(publicLinks, "PRIVATE_REPORTS.EXAMPLE", CompletionKind::Keyword),
            "private link suggested for a public database link command");
      expect(complete(oracle, links + "SELECT * FROM orders@PRIV|;", &catalog, "APP"),
             "PRIVATE_REPORTS.EXAMPLE", CompletionKind::Keyword);
      const auto domainSuffix = complete(oracle, links + "SELECT * FROM orders@private_reports.ex|;", &catalog, "APP");
      const auto *quotedLink = find(domainSuffix, "EXAMPLE", CompletionKind::Keyword);
      check(quotedLink && quotedLink->insertText == "\"PRIVATE_REPORTS.EXAMPLE\"" &&
                quotedLink->replacement.begin == links.size() + std::string("SELECT * FROM orders@").size(),
            "qualified link completion did not replace the suffix with a complete quoted link name");
      expect(complete(oracle, "SELECT o.I| FROM orders o;", &catalog, "APP"), "ID", CompletionKind::Column);
      for (const auto *remote : {"SELECT o.I| FROM orders@private_reports o;",
                                 "SELECT I| FROM orders@private_reports;",
                                 "UPDATE orders@private_reports SET I| = 1;",
                                 "INSERT INTO orders@private_reports(I|) VALUES (1);",
                                 "SELECT I| FROM orders@private_reports WHERE ("}) {
        const auto remoteFields = complete(oracle, remote, &catalog, "APP");
        check(!find(remoteFields, "ID", CompletionKind::Column),
              std::string("completion borrowed a local field for a remote table: ") + remote);
      }
      expect(complete(oracle, "CREATE PUBLIC SYN|;", &catalog, "APP"), "SYNONYM", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE SYNONYM reporting FOR ORD|;", &catalog, "APP"), "ORDERS", CompletionKind::Table);
      expect(complete(oracle, "CREATE TABL|"), "TABLESPACE", CompletionKind::Keyword);
      expect(complete(oracle, "ALTER TABLESPACE app_files RES|"), "RESIZE", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE TABLESPACE app_files DATAFILE SIZE 8M AUTOEXTEND ON NE|"),
             "NEXT", CompletionKind::Keyword);
      expect(complete(oracle, "ALTER SYNONYM REPORT_AL| COMPILE;", &catalog, "APP"),
             "REPORT_ALIAS", CompletionKind::Synonym);
      expect(complete(oracle, "ALTER PUBLIC SYNONYM report_alias COM|;", &catalog, "APP"),
             "COMPILE", CompletionKind::Keyword);
      const auto publicName = complete(oracle, "DROP PUBLIC SYNONYM REPORT_|;", &catalog, "APP");
      expect(publicName, "REPORT_SHARED", CompletionKind::Synonym);
      check(!find(publicName, "REPORT_ALIAS", CompletionKind::Synonym), "private alias suggested for a public synonym command");
      const auto relation = complete(oracle, "SELECT * FROM REPORT_|;", &catalog, "APP");
      expect(relation, "REPORT_SHARED", CompletionKind::Synonym);
      expect(relation, "REPORT_ALIAS", CompletionKind::Synonym);
      const std::string deployment = "CREATE SYNONYM alias_orders FOR orders; ";
      expect(complete(oracle, deployment + "SELECT * FROM ALIAS_|;", &catalog, "APP"), "ALIAS_ORDERS", CompletionKind::Synonym);
      expect(complete(oracle, deployment + "SELECT a.I| FROM alias_orders a;", &catalog, "APP"), "ID", CompletionKind::Column);
    }
    {
      auto catalog = fixture();
      constexpr auto pg = Dialect::PostgreSQL;
      expect(complete(pg, "SELECT u.na| COLLATE \"C\" FROM users u;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "SELECT cal|(u.id) COLLATE \"C\" FROM users u;", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, "SELECT u.name COL| FROM users u;", &catalog),
             "COLLATE", CompletionKind::Keyword);
      expect(complete(pg, "SELECT u.name COLLATE | FROM users u;", &catalog),
             "C", CompletionKind::Keyword);
      const auto qualified = complete(pg, "SELECT u.name COLLATE pg_catalog.PO| FROM users u;", &catalog);
      const auto *posix = find(qualified, "POSIX", CompletionKind::Keyword);
      check(posix && posix->insertText == "\"POSIX\"", "unquoted PG collation completion changed its identifier");
      const auto collation = complete(pg, "SELECT u.name COLLATE | FROM users u;", &catalog);
      check(!find(collation, "name", CompletionKind::Column), "column leaked into collation names");
      expect(complete(pg, "SELECT u.name FROM users u JOIN ord| o ON u.name COLLATE \"C\" = o.user_id;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "SELECT u.name FROM users u WHERE u.name COLLATE \"C\" = cal|();", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, "SELECT t.low| FROM (SELECT lower(name) COLLATE \"C\" FROM users) t;", &catalog),
             "lower", CompletionKind::Column);
      expect(complete(pg, "CREATE FUNCTION fld() RETURNS text LANGUAGE plpgsql AS $$ BEGIN "
                          "RETURN (SELECT u.na| COLLATE \"C\" FROM users u); END; $$;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(Dialect::SQLite, "SELECT lower('A') COLLATE no|;"),
             "NOCASE", CompletionKind::Keyword);
      expect(complete(Dialect::MySQL, "SELECT LOWER('A') COLLATE utf8mb4_b|;"),
             "utf8mb4_bin", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, "SELECT LOWER(N'A') COLLATE database_d|;"),
             "database_default", CompletionKind::Keyword);
    }
    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string prior = "DECLARE @batch_count INT = 12; ";
      for (const auto *use : {"SELECT @bat|;", "SET @bat| = 9;", "SET @batch_count += @bat|;",
                              "DECLARE @other INT = @bat|;", "SELECT @bat| = 5;", "SELECT @batch_count += @bat|;"}) {
        const auto result = complete(mssql, prior + use);
        expect(result, "@batch_count", CompletionKind::Variable);
        check(find(result, "@batch_count", CompletionKind::Variable)->insertText == "@batch_count",
              "batch scalar replacement changed its spelling");
      }
      for (const auto &site : std::vector<std::string>{prior + "\nGO\nSELECT @bat|;",
               prior + "EXEC(N'SELECT @bat|');", "DECLARE @batch_count INT = 12, @other INT = @bat|;"})
        check(!find(complete(mssql, site), "@batch_count", CompletionKind::Variable),
              "batch scalar escaped its declaration scope in " + site);
      expect(complete(mssql, "DECLARE @@custom INT = 6; SELECT @@cus|;"), "@@custom", CompletionKind::Variable);
    }
    {
      constexpr auto mssql = Dialect::SQLServer;
      const std::string header = "DECLARE @inventory TABLE (item_id int PRIMARY KEY, remaining_qty int); ";
      expect(complete(mssql, header + "SELECT * FROM @in|;"), "@inventory", CompletionKind::Table);
      expect(complete(mssql, header + "SELECT * FROM |;"), "@inventory", CompletionKind::Table);
      expect(complete(mssql, header + "INSERT INTO @in| (item_id) VALUES (1);"),
             "@inventory", CompletionKind::Table);
      expect(complete(mssql, header + "DELETE FROM dbo.stock OUTPUT deleted.id INTO @in| (item_id);"),
             "@inventory", CompletionKind::Table);
      expect(complete(mssql, header + "DELETE FROM dbo.stock OUTPUT deleted.id INTO @inventory (item_i|);"),
             "item_id", CompletionKind::Column);
      expect(complete(mssql, header + "INSERT INTO @inventory (remain|) VALUES (1);"),
             "remaining_qty", CompletionKind::Column);
      expect(complete(mssql, header + "SELECT i.remain| FROM @inventory AS i;"),
             "remaining_qty", CompletionKind::Column);
      expect(complete(mssql, header + "UPDATE @inventory SET remain| = 1;"),
             "remaining_qty", CompletionKind::Column);
      expect(complete(mssql, header + "SELECT * FROM @inventory i WHERE i.item_i| = 1;"),
             "item_id", CompletionKind::Column);
      // Interactive completion must work before the rest of the statement exists.
      auto catalog = fixture();
      catalog.tables.push_back({"app", "public", "@inventory", {{"persistent_id", ValueType::Integer}}, true, true});
      for (const auto *site : {"UPDATE @inventory SET |", "INSERT INTO @inventory (|",
                               "DELETE FROM users OUTPUT deleted.id INTO @inventory (|",
                               "WITH s AS (SELECT 1 AS a) UPDATE @inventory SET |"}) {
        const auto result = complete(mssql, header + site, &catalog);
        expect(result, "item_id", CompletionKind::Column);
        expect(result, "remaining_qty", CompletionKind::Column);
        check(result.items.size() == 2, "unrelated candidates in table variable target: " + lastCompletionInput);
      }
      for (const auto *site : {"UPDATE @inventory SET item_id = COALESCE(1, 2), |",
                               "INSERT @inventory (item_id, remain|",
                               "DELETE FROM users OUTPUT deleted.id, deleted.id INTO @inventory (item_id, |"}) {
        const auto result = complete(mssql, header + site, &catalog);
        expect(result, "remaining_qty", CompletionKind::Column);
        check(!find(result, "item_id", CompletionKind::Column), "repeated assigned column in " + lastCompletionInput);
      }
      expect(complete(mssql, header + "UPDATE [@inventory] SET |", &catalog), "persistent_id", CompletionKind::Column);
      for (const auto *separator : {"GO -- new batch", "GO /* next */", "GO/* a /* nested */ */ -- b"}) {
        check(complete(mssql, header + "\n" + separator + "\nUPDATE @inventory SET |", &catalog).items.empty(),
              "table variable resolved across GO or fell through to a catalog table");
        expect(complete(mssql, header + "\n" + separator + "\nSELECT u.| FROM users u", &catalog),
               "name", CompletionKind::Column);
      }
      expect(complete(mssql, header + "UPDATE @inventory SET remaining_qty = item_|"), "item_id", CompletionKind::Column);
      for (const auto *site : {"SELECT @inventory.| FROM @inventory JOIN users u ON u.id = item_id",
                               "SELECT @missing.na| FROM users", "DECLARE @n int; SELECT @n.| FROM users"})
        check(complete(mssql, header + site, &catalog).items.empty(),
              "unrelated completions after a variable dot in " + std::string(site));
      expect(complete(mssql, header + "SELECT i.| FROM @inventory i JOIN users u ON i.item_id=u.id", &catalog),
             "remaining_qty", CompletionKind::Column);
      expect(complete(mssql, "CREATE TABLE #inventory (temp_id int); INSERT INTO #inventory (|"),
             "temp_id", CompletionKind::Column);
      const auto outside = complete(mssql, header + "\nGO\nSELECT * FROM @in|;");
      check(!find(outside, "@inventory", CompletionKind::Table), "local table escaped its batch");
      const auto literal = complete(mssql, header + "EXEC(N'SELECT * FROM @in|');");
      check(!find(literal, "@inventory", CompletionKind::Table), "local table leaked into a dynamic batch");
      const auto body = "CREATE PROCEDURE dbo.snapshot_stock AS BEGIN " + header;
      expect(complete(mssql, body + "UPDATE @inventory SET rema|"), "remaining_qty", CompletionKind::Column);
      expect(complete(mssql, body + "INSERT INTO @inventory (|"), "item_id", CompletionKind::Column);
      expect(complete(mssql, body + "SELECT * FROM @in|; END;"), "@inventory", CompletionKind::Table);
      expect(complete(mssql, body + "SELECT i.remain| FROM @inventory i; END;"),
             "remaining_qty", CompletionKind::Column);
    }
    {
      constexpr auto mssql = Dialect::SQLServer;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "dbo", "orders", {{"id", ValueType::Integer},
          {"pending_count", ValueType::Integer}, {"unit_price", ValueType::Decimal}}, true, true});
      catalog.routines.push_back({"app", "dbo", "normalize_qty", 1, 1, false, false});
      expect(complete(mssql, "DECLARE item_cursor CURSOR LOCAL FOR SELECT id FROM dbo.ord|;", &catalog, "dbo"),
             "orders", CompletionKind::Table);
      expect(complete(mssql, "DECLARE item_cursor CURSOR FOR SELECT ord.pending_c| FROM dbo.orders ord;", &catalog, "dbo"),
             "pending_count", CompletionKind::Column);
      expect(complete(mssql, "DECLARE item_cursor CURSOR FOR SELECT dbo.normalize_q|(id) FROM dbo.orders;", &catalog, "dbo"),
             "normalize_qty", CompletionKind::Function);
      expect(complete(mssql, "DECLARE item_cursor CURSOR LOCAL KEYSET FOR SELECT id FROM dbo.orders "
                       "FOR UPDATE OF unit_pr|;", &catalog, "dbo"), "unit_price", CompletionKind::Column);
      expect(complete(mssql, "DECLARE item_cursor CURSOR LOCAL FOR SELECT id FROM dbo.orders; OPEN item_c|;",
                      &catalog, "dbo"), "item_cursor", CompletionKind::Cursor);
      const auto afterBatch = complete(mssql, "DECLARE report_local CURSOR LOCAL FOR SELECT 1;\n"
          "DECLARE report_global CURSOR GLOBAL FOR SELECT 1;\nGO\nFETCH NEXT FROM report_|;");
      expect(afterBatch, "report_global", CompletionKind::Cursor);
      check(!find(afterBatch, "report_local", CompletionKind::Cursor), "local cursor escaped its SQL Server batch");
      expect(complete(mssql, "CREATE PROCEDURE dbo.p AS BEGIN DECLARE local_items CURSOR LOCAL FOR SELECT 1;"
                      " OPEN local_i|; END;"), "local_items", CompletionKind::Cursor);
      expect(complete(mssql, "CREATE PROCEDURE dbo.p AS BEGIN DECLARE @items CURSOR;"
                      " OPEN @it|; END;"), "items", CompletionKind::Variable);
      expect(complete(mssql, "CREATE PROCEDURE dbo.p AS BEGIN DECLARE @item_id int;"
                      " FETCH NEXT FROM item_cursor INTO @item_i|; END;"), "item_id", CompletionKind::Variable);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "PUBLIC", "INVENTORY",
          {{"ID", ValueType::Integer}, {"AVAILABLE_QTY", ValueType::Integer}}, true, true});
      catalog.routines.push_back({"app", "PUBLIC", "NORMALIZE_QTY", 1, 1, false, false});
      catalog.routines.push_back({"app", "PUBLIC", "LOG_QTY", 1, 1, true, false});
      constexpr auto head = "DECLARE work_cursor SYS_REFCURSOR; cutoff NUMBER; current_qty NUMBER; BEGIN ";
      const auto body = [&](const std::string &sql) { return std::string(head) + sql + "; END;"; };
      const auto need = [&](const std::string &sql, const std::string &name, CompletionKind kind) {
        expect(complete(oracle, body(sql), &catalog, "PUBLIC"), name, kind);
      };
      need("OPEN work_c| FOR SELECT id FROM inventory", "WORK_CURSOR", CompletionKind::Cursor);
      need("OPEN work_cursor FOR SELECT id FROM inv|", "INVENTORY", CompletionKind::Table);
      need("OPEN work_cursor FOR SELECT i.available_q| FROM inventory i", "AVAILABLE_QTY", CompletionKind::Column);
      need("OPEN work_cursor FOR SELECT normalize_q|(i.available_qty) FROM inventory i", "NORMALIZE_QTY", CompletionKind::Function);
      need("OPEN work_cursor FOR 'SELECT i.available_q| FROM inventory i'", "AVAILABLE_QTY", CompletionKind::Column);
      need("OPEN work_cursor FOR 'SELECT id FROM inventory WHERE id >= :p' USING cut|", "CUTOFF", CompletionKind::Variable);
      need("FETCH work_c| INTO current_qty", "WORK_CURSOR", CompletionKind::Cursor);
      need("FETCH work_cursor INTO current_q|", "CURRENT_QTY", CompletionKind::Variable);
      need("IF work_cursor%IS| THEN CLOSE work_cursor; END IF", "ISOPEN", CompletionKind::Keyword);
      need("IF work_cursor%ISOPEN THEN log_q|(current_qty); END IF", "LOG_QTY", CompletionKind::Procedure);
      need("CLOSE work_c|", "WORK_CURSOR", CompletionKind::Cursor);
      const std::string cursorDecl = "TYPE stock_cursor IS REF CURSOR RETURN inventory%ROWTYPE; ";
      const std::string typed = "DECLARE " + cursorDecl + "items stock_cursor; row_data items%ROWTYPE; ";
      const auto oracleAt = [&](const std::string &sql) { return complete(oracle, sql, &catalog, "PUBLIC"); };
      expect(oracleAt("BEGIN SAV|; END;"), "SAVEPOINT", CompletionKind::Keyword);
      expect(oracleAt("BEGIN ROLLBACK T|; END;"), "TO SAVEPOINT", CompletionKind::Keyword);
      expect(oracleAt("BEGIN ROLLBACK TO SAV|; END;"), "SAVEPOINT", CompletionKind::Keyword);
      expect(oracleAt("BEGIN SET TRAN|; END;"), "TRANSACTION", CompletionKind::Keyword);
      expect(oracleAt("BEGIN SET TRANSACTION READ |; END;"), "WRITE", CompletionKind::Keyword);
      expect(oracleAt("BEGIN SET TRANSACTION NAME |; END;"), "''", CompletionKind::Keyword);
      check(!find(oracleAt("BEGIN SET TRANSACTION READ |; END;"), "SAVEPOINT", CompletionKind::Keyword),
            "Oracle transaction options leaked statement keywords");
      expect(oracleAt("DECLARE TYPE stock_cursor IS RE|; BEGIN NULL; END;"),
             "REF CURSOR", CompletionKind::Keyword);
      expect(oracleAt("DECLARE TYPE stock_cursor IS REF CU|; BEGIN NULL; END;"),
             "CURSOR", CompletionKind::Keyword);
      expect(oracleAt("DECLARE TYPE stock_cursor IS REF CURSOR RETURN inv|; BEGIN NULL; END;"),
             "INVENTORY", CompletionKind::Table);
      expect(oracleAt("DECLARE TYPE stock_cursor IS REF CURSOR RETURN PUBLIC.inv|; BEGIN NULL; END;"),
             "INVENTORY", CompletionKind::Table);
      expect(oracleAt("DECLARE TYPE stock_cursor IS REF CURSOR RETURN inventory%ROW|; BEGIN NULL; END;"),
             "ROWTYPE", CompletionKind::Keyword);
      expect(oracleAt("DECLARE existing_row inventory%ROWTYPE; TYPE stock_cursor IS REF CURSOR "
                      "RETURN existing_r|; BEGIN NULL; END;"), "EXISTING_ROW", CompletionKind::Variable);
      expect(oracleAt("DECLARE CURSOR existing_cursor IS SELECT id FROM inventory; TYPE stock_cursor "
                      "IS REF CURSOR RETURN existing_c|; BEGIN NULL; END;"), "EXISTING_CURSOR", CompletionKind::Cursor);
      expect(oracleAt("DECLARE " + cursorDecl + "items stock_c|; BEGIN NULL; END;"),
             "STOCK_CURSOR", CompletionKind::Type);
      expect(oracleAt("<<warehouse>> DECLARE " + cursorDecl + "items warehouse.stock_c|; BEGIN NULL; END;"),
             "STOCK_CURSOR", CompletionKind::Type);
      expect(oracleAt("<<warehouse>> " + typed + "BEGIN OPEN warehouse.it| FOR SELECT * FROM inventory; END;"),
             "ITEMS", CompletionKind::Cursor);
      expect(oracleAt(typed + "BEGIN OPEN it| FOR SELECT * FROM inventory; END;"),
             "ITEMS", CompletionKind::Cursor);
      expect(oracleAt(typed + "BEGIN OPEN items FOR SEL|; END;"), "SELECT", CompletionKind::Keyword);
      expect(oracleAt(typed + "BEGIN OPEN items FOR SELECT normalize_q|(i.available_qty) FROM inventory i; END;"),
             "NORMALIZE_QTY", CompletionKind::Function);
      expect(oracleAt(typed + "BEGIN OPEN items FOR SELECT i.available_q| FROM inventory i; END;"),
             "AVAILABLE_QTY", CompletionKind::Column);
      expect(oracleAt(typed + "BEGIN OPEN items FOR SELECT * FROM inv|; END;"),
             "INVENTORY", CompletionKind::Table);
      expect(oracleAt(typed + "BEGIN FETCH items INTO row_d|; END;"), "ROW_DATA", CompletionKind::Variable);
      expect(oracleAt(typed + "BEGIN IF items%FO| THEN CLOSE items; END IF; END;"),
             "FOUND", CompletionKind::Keyword);
      expect(oracleAt(typed + "BEGIN log_qty(row_data.available_q|); END;"), "AVAILABLE_QTY", CompletionKind::Column);
      expect(oracleAt(typed + "BEGIN log_q|(row_data.available_qty); END;"), "LOG_QTY", CompletionKind::Procedure);
      expect(oracleAt("DECLARE CURSOR source_rows IS SELECT id AS order_key FROM inventory; "
                      "TYPE ref_t IS REF CURSOR RETURN source_rows%ROWTYPE; "
                      "c ref_t; r c%ROWTYPE; BEGIN log_qty(r.order_k|); END;"),
             "ORDER_KEY", CompletionKind::Column);
      const std::string qualifiedCursor = "<<outer_scope>> DECLARE "
          "CURSOR source_rows IS SELECT id AS outer_key FROM inventory; BEGIN DECLARE "
          "CURSOR source_rows IS SELECT id AS shadow_key FROM inventory; ";
      expect(oracleAt(qualifiedCursor + "r outer_scope.source_r|%ROWTYPE; BEGIN NULL; END; END;"),
             "SOURCE_ROWS", CompletionKind::Cursor);
      const auto suffix = oracleAt(qualifiedCursor + "r outer_scope.source_rows%|; BEGIN NULL; END; END;");
      expect(suffix, "ROWTYPE", CompletionKind::Keyword);
      check(!find(suffix, "TYPE", CompletionKind::Keyword), "explicit cursor was offered as a %TYPE anchor");
      const auto fields = oracleAt(qualifiedCursor +
          "r outer_scope.source_rows%ROWTYPE; copy_id r.|%TYPE; BEGIN NULL; END; END;");
      expect(fields, "OUTER_KEY", CompletionKind::Column);
      check(!find(fields, "SHADOW_KEY", CompletionKind::Column),
            "qualified Oracle cursor row completion used the shadowing cursor");
      const std::string cursorRows = "DECLARE CURSOR source_rows IS SELECT id AS item_key FROM inventory; ";
      expect(oracleAt(cursorRows + "TYPE batch_rows IS TABLE OF source_rows%ROWTYPE INDEX BY PLS_INTEGER; "
                      "batch batch_rows; BEGIN log_qty(batch(1).item_k|); END;"),
             "ITEM_KEY", CompletionKind::Column);
      expect(oracleAt(cursorRows + "TYPE stock_snapshot IS RECORD (payload source_rows%ROWTYPE); "
                      "snapshot stock_snapshot; copied snapshot.payload.item_k|%TYPE; BEGIN NULL; END;"),
             "ITEM_KEY", CompletionKind::Column);
      const auto weakReturn = oracleAt("DECLARE TYPE ref_t IS REF CURSOR; weak_c ref_t; "
          "TYPE another_t IS REF CURSOR RETURN weak_|; BEGIN NULL; END;");
      check(!find(weakReturn, "WEAK_C", CompletionKind::Cursor), "weak cursors do not have a return row");
      const std::string record = "TYPE stock_row IS RECORD(part_no inventory.id%TYPE, available NUMBER); ";
      expect(oracleAt("DECLARE TYPE row_t IS RECO|; BEGIN NULL; END;"), "RECORD", CompletionKind::Keyword);
      expect(oracleAt("DECLARE TYPE row_t IS RECORD (item inv|.id%TYPE); BEGIN NULL; END;"),
             "INVENTORY", CompletionKind::Table);
      expect(oracleAt("DECLARE TYPE row_t IS RECORD (item inventory.available_q|%TYPE); BEGIN NULL; END;"),
             "AVAILABLE_QTY", CompletionKind::Column);
      expect(oracleAt("DECLARE TYPE row_t IS RECORD (item NUMBER NOT NU| := 1); BEGIN NULL; END;"),
             "NULL", CompletionKind::Keyword);
      expect(oracleAt("DECLARE quantity NUMBER NO| := 1; BEGIN NULL; END;"), "NOT NULL", CompletionKind::Keyword);
      expect(oracleAt("DECLARE quantity NUMBER NOT NU| := 1; BEGIN NULL; END;"), "NULL", CompletionKind::Keyword);
      expect(oracleAt("DECLARE minimum_qty NUMBER; TYPE row_t IS RECORD (item NUMBER DEFAULT minimum_q|); "
                      "BEGIN NULL; END;"), "MINIMUM_QTY", CompletionKind::Variable);
      expect(oracleAt("DECLARE TYPE row_t IS RECORD (item NUMBER := normalize_q|(1)); BEGIN NULL; END;"),
             "NORMALIZE_QTY", CompletionKind::Function);
      expect(oracleAt("DECLARE " + record + "r stock_r|; BEGIN NULL; END;"),
             "STOCK_ROW", CompletionKind::Type);
      expect(oracleAt("<<warehouse>> DECLARE " + record + "r warehouse.stock_r|; BEGIN NULL; END;"),
             "STOCK_ROW", CompletionKind::Type);
      expect(oracleAt("DECLARE " + record + "r stock_row; q r.avail|%TYPE; BEGIN NULL; END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + record + "r stock_row; BEGIN r.avail| := 2; END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + record + "r stock_row; BEGIN log_qty(r.avail|); END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + record + "TYPE c_t IS REF CURSOR RETURN stock_r|; BEGIN NULL; END;"),
             "STOCK_ROW", CompletionKind::Type);
      expect(oracleAt("DECLARE " + record + "TYPE c_t IS REF CURSOR RETURN stock_row; c c_t; r c%ROWTYPE; "
                      "BEGIN FETCH c INTO r; log_qty(r.avail|); END;"), "AVAILABLE", CompletionKind::Column);
      const std::string nested = "TYPE stock_row IS RECORD(available NUMBER, stock_id NUMBER); "
          "TYPE box_row IS RECORD(stock stock_row); packet box_row; ";
      expect(oracleAt("DECLARE " + nested + "BEGIN packet.stock.avail| := 12; END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("<<warehouse>> DECLARE " + nested + "BEGIN warehouse.packet.stock.stoc| := 12; END;"),
             "STOCK_ID", CompletionKind::Column);
      expect(oracleAt("DECLARE " + nested + "BEGIN log_qty(packet.stock.avail|); END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + nested + "q packet.stock.avail|%TYPE; BEGIN NULL; END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + nested + "q packet.stock%TYPE; BEGIN log_qty(q.avail|); END;"),
             "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + nested + "BEGIN SELECT i.available_qty INTO packet.stock.avail| "
                      "FROM inventory i; END;"), "AVAILABLE", CompletionKind::Column);
      expect(oracleAt("DECLARE " + nested + "BEGIN SELECT i.available_q| INTO packet.stock.available "
                      "FROM inventory i; END;"), "AVAILABLE_QTY", CompletionKind::Column);
      expect(oracleAt("DECLARE " + nested + "BEGIN SELECT 1 INTO packet.stock.available FROM inv|; END;"),
             "INVENTORY", CompletionKind::Table);
      expect(oracleAt("DECLARE " + nested + "cursor_value SYS_REFCURSOR; "
                      "BEGIN FETCH cursor_value INTO packet.stock.stoc|; END;"),
             "STOCK_ID", CompletionKind::Column);
      expect(oracleAt("DECLARE TYPE box_row IS RECORD(stock inventory%ROWTYPE); packet box_row; "
                      "BEGIN log_qty(packet.stock.available_q|); END;"),
             "AVAILABLE_QTY", CompletionKind::Column);
      const auto invalid = oracleAt("DECLARE " + nested + "BEGIN log_qty(packet.stock.available.stoc|); END;");
      check(!find(invalid, "STOCK_ID", CompletionKind::Column), "scalar payload must not expose sibling fields");
      const std::string local = "result_qty NUMBER; "
          "FUNCTION get_stock(wanted_id NUMBER) RETURN NUMBER IS "
          "q NUMBER; BEGIN SELECT available_qty INTO q FROM inventory WHERE id = wanted_id; RETURN q; END; "
          "PROCEDURE save_stock(input_qty NUMBER) IS BEGIN log_qty(input_qty); END; ";
      expect(oracleAt("DECLARE " + local + "BEGIN result_qty := get_st|(1); END;"),
             "GET_STOCK", CompletionKind::Function);
      expect(oracleAt("DECLARE " + local + "BEGIN save_st|(1); END;"),
             "SAVE_STOCK", CompletionKind::Procedure);
      expect(oracleAt("DECLARE " + local + "BEGIN result_qty := get_stock(wanted_i| => 1); END;"),
             "WANTED_ID", CompletionKind::RoutineParameter);
      expect(oracleAt("DECLARE " + local + "BEGIN save_stock(input_q| => 1); END;"),
             "INPUT_QTY", CompletionKind::RoutineParameter);
      expect(oracleAt("<<warehouse>> DECLARE " + local + "BEGIN result_qty := warehouse.get_st|(1); END;"),
             "GET_STOCK", CompletionKind::Function);
      expect(oracleAt("<<warehouse>> DECLARE " + local + "BEGIN warehouse.save_st|(1); END;"),
             "SAVE_STOCK", CompletionKind::Procedure);
      expect(oracleAt("DECLARE q NUMBER; FUNCTION get_stock(wanted NUMBER) RETURN NUMBER IS "
                      "BEGIN RETURN get_st|(wanted); END; BEGIN q := get_stock(1); END;"),
             "GET_STOCK", CompletionKind::Function);
      expect(oracleAt("DECLARE PROCEDURE write_stock(want NUMBER); PROCEDURE core IS "
                      "BEGIN write_st|(1); END; PROCEDURE write_stock(want NUMBER) IS BEGIN NULL; END; "
                      "BEGIN core; END;"), "WRITE_STOCK", CompletionKind::Procedure);
      const auto sqlOnly = oracleAt("DECLARE " + local + "BEGIN SELECT get_st|(1) INTO result_qty FROM DUAL; END;");
      check(!find(sqlOnly, "GET_STOCK", CompletionKind::Function), "block-local routine cannot be suggested in SQL");
      const auto hidden = oracleAt("DECLARE q NUMBER; BEGIN DECLARE FUNCTION inner_amt RETURN NUMBER IS "
          "BEGIN RETURN 1; END; BEGIN NULL; END; q := inner_a|; END;");
      check(!find(hidden, "INNER_AMT", CompletionKind::Function), "inner subprogram escaped its declaration scope");
      expect(oracleAt("DECLARE FUNCTION get_stock(wanted NUMBER) RETURN NUMBER IS q NUMBER; "
                      "BEGIN SELECT i.available_q| INTO q FROM inventory i WHERE i.id = wanted; RETURN q; END; "
                      "BEGIN NULL; END;"), "AVAILABLE_QTY", CompletionKind::Column);
      expect(oracleAt("DECLARE FUNCTION get_stock(wanted NUMBER) RETURN NUMBER IS q NUMBER; "
                      "BEGIN SELECT ABS(i.available_qty) INTO q FROM inv| i WHERE i.id = wanted; RETURN q; END; "
                      "BEGIN NULL; END;"), "INVENTORY", CompletionKind::Table);
      const std::string constructors = "TYPE stock_t IS RECORD(stock_id NUMBER, item_qty NUMBER DEFAULT 2); "
          "r stock_t; ";
      expect(oracleAt("DECLARE " + constructors + "BEGIN r := stock_|(); END;"),
             "STOCK_T", CompletionKind::Function);
      expect(oracleAt("DECLARE " + constructors + "BEGIN r := stock_t(item_q| => 4); END;"),
             "ITEM_QTY", CompletionKind::Column);
      expect(oracleAt("<<warehouse>> DECLARE " + constructors +
                      "BEGIN r := warehouse.stock_t(item_q| => 4); END;"),
             "ITEM_QTY", CompletionKind::Column);
      expect(oracleAt("DECLARE " + constructors + "BEGIN r := stock_t(stock_id => 4, OTH| => 5); END;"),
             "OTHERS", CompletionKind::Keyword);
      check(!find(oracleAt("DECLARE " + constructors + "BEGIN SELECT stock_|() INTO r FROM DUAL; END;"),
                  "STOCK_T", CompletionKind::Function), "record constructor cannot be suggested in SQL");
      check(!find(oracleAt("DECLARE " + constructors + "BEGIN r := stock_t(1, 2, OTH| => 3); END;"),
                  "OTHERS", CompletionKind::Keyword), "there are no remaining fields to initialize");
      const auto olderOracleAt = [&](std::string sql, int major) {
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.oracleMajor = major;
        return completeSql(oracle, sql, cursor, &catalog, {"app", "PUBLIC", oracle}, options);
      };
      check(!find(olderOracleAt("DECLARE " + constructors + "BEGIN r := stock_|(); END;", 12),
                  "STOCK_T", CompletionKind::Function), "record constructors require Oracle 18");
      check(!find(olderOracleAt("DECLARE " + constructors + "BEGIN r := stock_t(1, OTH| => 2); END;", 19),
                  "OTHERS", CompletionKind::Keyword), "record OTHERS requires Oracle 21");
      const auto mismatch = complete(oracle, "DECLARE c NUMBER; BEGIN IF c%IS| THEN NULL; END IF; END;");
      check(!find(mismatch, "ISOPEN", CompletionKind::Keyword), "non-cursor variable exposes cursor attributes");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const std::string declarations = "CREATE FUNCTION inspect_order(wanted int) RETURNS numeric LANGUAGE plpgsql "
          "AS $$ DECLARE total numeric; BEGIN ";
      const auto body = [&](const std::string &sql) { return declarations + sql + " END; $$;"; };
      const auto checkAt = [&](const std::string &sql, const std::string &name, CompletionKind kind) {
        expect(complete(pg, sql, &catalog), name, kind);
      };
      checkAt("DO $$ DECLARE total numeric DEFAULT u.id FROM us| u; BEGIN NULL; END; $$;",
              "users", CompletionKind::Table);
      checkAt("DO $$ DECLARE total numeric DEFAULT o.amo| FROM orders o; BEGIN NULL; END; $$;",
              "amount", CompletionKind::Column);
      checkAt(body("total := cal|(o.amount) FROM orders o WHERE o.id = wanted; RETURN total;"),
              "calculate", CompletionKind::Function);
      checkAt(body("total := o.amount FROM orders o WHERE o.user_| = wanted; RETURN total;"),
              "user_id", CompletionKind::Column);
      checkAt(body("total := o.amount FROM ord| o WHERE o.user_id = wanted; RETURN total;"),
              "orders", CompletionKind::Table);
      checkAt(body("IF u.na| IS NOT NULL FROM users u WHERE u.id = wanted THEN RETURN 1; END IF; RETURN 0;"),
              "name", CompletionKind::Column);
      checkAt(body("WHILE o.id < wanted FROM ord| o LIMIT 1 LOOP EXIT; END LOOP; RETURN 0;"),
              "orders", CompletionKind::Table);
      checkAt(body("RETURN SUM(o.amount) OVER (ORDER BY o.user_|) FROM orders o LIMIT 1;"),
              "user_id", CompletionKind::Column);
      checkAt(body("RETURN DISTINCT o.amount AS total_price FROM orders o ORDER BY total_p| LIMIT 1;"),
              "total_price", CompletionKind::Column);
      checkAt(body("RETURN o.amount FROM orders o WHERE o.id = wan|;"),
              "wanted", CompletionKind::Variable);
      checkAt(body("RETURN (SELECT max(o.amount) FROM orders o WHERE o.user_| = wanted) WHERE TRUE;"),
              "user_id", CompletionKind::Column);
      checkAt(body("total := (SELECT amount FROM ord| WHERE id = wanted); RETURN total;"),
              "orders", CompletionKind::Table);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const std::string prefix = "DO $$ DECLARE item_cursor CURSOR (min_total numeric, start_id integer) FOR "
          "SELECT id AS order_key, amount AS total_amount FROM orders WHERE amount >= min_total; "
          "live_cursor refcursor; min_value numeric; picked integer; BEGIN ";
      const auto noFinish = [&](const std::string &part) { return prefix + part + "; END; $$;"; };
      expect(complete(pg, "DO $$ DECLARE c CURSOR FOR SELECT amount FROM ord|; BEGIN NULL; END; $$;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "DO $$ DECLARE c CURSOR FOR SELECT am| FROM orders; BEGIN NULL; END; $$;", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "DO $$ DECLARE c CURSOR FOR SELECT calc|(amount) FROM orders; BEGIN NULL; END; $$;", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, noFinish("OPEN item_c|")), "item_cursor", CompletionKind::Cursor);
      expect(complete(pg, noFinish("OPEN item_cursor(min_to| => 1, start_id => 2)")),
             "min_total", CompletionKind::RoutineParameter);
      expect(complete(pg, noFinish("OPEN item_cursor(min_total => min_v|, start_id => 2)")),
             "min_value", CompletionKind::Variable);
      expect(complete(pg, noFinish("FETCH PRIOR FROM item_c| INTO picked")), "item_cursor", CompletionKind::Cursor);
      expect(complete(pg, noFinish("FETCH item_cursor INTO pick|")), "picked", CompletionKind::Variable);
      expect(complete(pg, noFinish("OPEN live_cursor FOR SELECT o.am| FROM orders o"), &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, noFinish("OPEN live_cursor FOR EXECUTE 'SELECT o.am| FROM orders o'"), &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, noFinish("FOR result_row IN item_c|(min_value, 1) LOOP NULL; END LOOP"),
                      &catalog), "item_cursor", CompletionKind::Cursor);
      expect(complete(pg, noFinish("FOR result_row IN item_cursor(min_value, 1) LOOP "
                                   "CALL process_order(result_row.order_k|); END LOOP"), &catalog),
             "order_key", CompletionKind::Column);
    }
    for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "", "local_items", {{"wrong_column", ValueType::Integer}}, true, true});
      catalog.tables.push_back({"archive", "", "inventory",
          {{"id", ValueType::Integer}, {"pending_count", ValueType::Integer}}, true, true});
      catalog.routines.push_back({"archive", "", "normalize_amount", 1, 1, false, false});
      catalog.routines.push_back({"archive", "", "fill_items", 0, 0, true, false});
      const std::string header = "CREATE EVENT archive.rotate_items ON SCHEDULE EVERY 1 DAY DO ";
      const auto relation = complete(dialect, header + "UPDATE inv|", &catalog);
      expect(relation, "inventory", CompletionKind::Table);
      check(!find(relation, "local_items", CompletionKind::Table), "event target uses outer database");
      expect(complete(dialect, header + "UPDATE inventory SET pending_| = 1;", &catalog), "pending_count", CompletionKind::Column);
      expect(complete(dialect, header + "UPDATE inventory SET pending_count = normalize_a|;", &catalog),
             "normalize_amount", CompletionKind::Function);
      expect(complete(dialect, header + "CALL fill_i|;", &catalog), "fill_items", CompletionKind::Procedure);
      expect(complete(dialect, header + "BEGIN DECLARE item_id INT; UPDATE inventory SET pending_count = item_i|; END;", &catalog),
             "item_id", CompletionKind::Variable);
      expect(complete(dialect, "ALTER EVENT archive.rotate_items DO CALL fill_i|;", &catalog),
             "fill_items", CompletionKind::Procedure);
      expect(complete(dialect, "CREATE EVENT rotate_items ON SCHEDULE |", &catalog), "EVERY", CompletionKind::Keyword);
      expect(complete(dialect, "CREATE EVENT rotate_items ON SCHEDULE EVERY 1 DA|", &catalog), "DAY", CompletionKind::Keyword);
    }
    {
      constexpr auto ora = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "PUBLIC", "INCOMING",
          {{"ORDER_ID", ValueType::Integer}, {"QTY", ValueType::Decimal}, {"PRIVATE_NOTE", ValueType::String}},
          true, true});
      catalog.tables.push_back({"app", "PUBLIC", "SHIP_NOW",
          {{"ID", ValueType::Integer}, {"ORDER_QTY", ValueType::Decimal}}, true, true});
      catalog.routines.push_back({"app", "PUBLIC", "NORMALIZE_QTY", 1, 1, false, false});
      const std::string tail = " SELECT i.order_id AS order_key, i.qty AS adjusted_qty FROM incoming i;";
      expect(complete(ora, "INSERT ALL INTO ship_n| (id, order_qty) VALUES (order_key, adjusted_qty)" + tail,
                      &catalog, "PUBLIC"), "SHIP_NOW", CompletionKind::Table);
      expect(complete(ora, "INSERT ALL INTO ship_now (id, order_q|) VALUES (order_key, adjusted_qty)" + tail,
                      &catalog, "PUBLIC"), "ORDER_QTY", CompletionKind::Column);
      expect(complete(ora, "INSERT FIRST WHEN adjusted_q| > 3 THEN INTO ship_now (id, order_qty)" + tail,
                      &catalog, "PUBLIC"), "ADJUSTED_QTY", CompletionKind::Column);
      expect(complete(ora, "INSERT ALL INTO ship_now (id, order_qty) VALUES (order_key, adjusted_q|)" + tail,
                      &catalog, "PUBLIC"), "ADJUSTED_QTY", CompletionKind::Column);
      expect(complete(ora, "INSERT ALL INTO ship_now (id, order_qty) VALUES (order_key, normalize_q|)" + tail,
                      &catalog, "PUBLIC"), "NORMALIZE_QTY", CompletionKind::Function);
      expect(complete(ora, "INSERT ALL INTO ship_now (id, order_qty) SELECT i.order_id, i.qt| FROM incoming i;",
                      &catalog, "PUBLIC"), "QTY", CompletionKind::Column);
      const auto invalid = complete(ora, "INSERT ALL INTO ship_now (id, order_qty) VALUES (order_key, private_n|)" + tail,
                      &catalog, "PUBLIC");
      check(!find(invalid, "PRIVATE_NOTE", CompletionKind::Column),
            "an unprojected input column leaked into Oracle multi-table INSERT");
    }
    {
      const auto pg = Dialect::PostgreSQL;
      const std::string source = "DO $$ DECLARE row_cursor refcursor; row_total integer; BEGIN "
          "DELETE FROM orders WHERE CURRENT OF row_|; END; $$;";
      const auto names = complete(pg, source);
      expect(names, "row_cursor", CompletionKind::Variable);
      check(!find(names, "row_total", CompletionKind::Variable), "integer offered as a PostgreSQL cursor");
    }
    {
      const auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      const std::string head = "BEGIN; DECLARE target_rows CURSOR FOR SELECT id FROM orders FOR UPDATE; ";
      expect(complete(pg, head + "UPDATE orders SET amount = 3 WHERE CURRENT OF target_r|", &catalog),
             "target_rows", CompletionKind::Cursor);
      expect(complete(pg, head + "DELETE FROM orders WHERE CURRENT O|", &catalog), "OF", CompletionKind::Keyword);
      const auto closed = complete(pg, head + "CLOSE target_rows; DELETE FROM orders WHERE CURRENT OF target_r|", &catalog);
      check(!find(closed, "target_rows", CompletionKind::Cursor), "closed cursor remained visible in CURRENT OF");
      const auto ora = Dialect::Oracle;
      const std::string header = "DECLARE CURSOR target_rows IS SELECT 1 AS id FROM dual FOR UPDATE; BEGIN ";
      expect(complete(ora, header + "DELETE FROM orders WHERE CURRENT OF target_r|; END;", nullptr, "PUBLIC"),
             "TARGET_ROWS", CompletionKind::Cursor);
      expect(complete(Dialect::SQLServer, "UPDATE dbo.orders SET amount = 3 WHERE CURRENT OF GLO|"),
             "GLOBAL", CompletionKind::Keyword);
    }
}
