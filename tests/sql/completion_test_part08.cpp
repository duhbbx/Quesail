#include "completion_test_common.hpp"

void runCompletionSuitePart08() {
  auto c = extendedFixture();
  [[maybe_unused]] auto pg = Dialect::PostgreSQL, my = Dialect::MySQL,
      ora = Dialect::Oracle, ms = Dialect::SQLServer;
    {
      MemoryCatalog catalog;
      catalog.tables = {
          {"app", "public", "order_items", {{"user_id", ValueType::Integer}}},
          {"app", "public", "orderitems_audit", {{"visible_at", ValueType::String}}},
          {"other", "public", "private_order_items", {{"hidden_id", ValueType::Integer}}}};
      const auto tables = complete(my, "SELECT * FROM orderitems|", &catalog);
      expect(tables, "order_items", CompletionKind::Table);
      check(tables.items.front().label == "orderitems_audit", "fuzzy match outranked a literal prefix");
      expect(complete(my, "SELECT * FROM ITMS|", &catalog), "order_items", CompletionKind::Table);
      const auto suffix = complete(my, "SELECT * FROM items|", &catalog);
      expect(suffix, "order_items", CompletionKind::Table);
      check(!find(suffix, "private_order_items", CompletionKind::Table),
            "fuzzy table name bypassed database visibility");
      const auto column = complete(my, "SELECT i.usrid| FROM order_items i "
                                       "CROSS JOIN orderitems_audit audit", &catalog);
      check(find(column, "user_id", CompletionKind::Column), "missing fuzzy qualified user_id");
      check(find(column, "user_id", CompletionKind::Column)->insertText == "user_id",
            "fuzzy column completion did not preserve the original identifier");
      check(!find(complete(my, "SELECT audit.usrid| FROM order_items i "
                               "CROSS JOIN orderitems_audit audit", &catalog),
                  "user_id", CompletionKind::Column),
            "fuzzy column name bypassed its qualifier");
      const auto quoted = complete(my, "SELECT * FROM order_items i WHERE i.`userid|", &catalog);
      const auto *quotedColumn = find(quoted, "user_id", CompletionKind::Column);
      check(quotedColumn && quotedColumn->insertText == "`user_id`", "missing fuzzy quoted user_id");
      for (int i = 0; i != 150; ++i)
        catalog.tables.push_back({"app", "public", "a_" + std::to_string(i) + "_order_items", {}});
      catalog.tables.push_back({"app", "public", "orderitems", {}});
      CompletionOptions limited;
      limited.maxItems = 1;
      const std::string sql = "SELECT * FROM orderitems";
      const auto top = completeSql(my, sql, sql.size(), &catalog, {"app", "public", my}, limited);
      check(top.items.size() == 1 && top.items.front().label == "orderitems" && top.truncated,
            "many fuzzy candidates displaced a late exact match");
    }
    expect(complete(my, "INSERT INTO t(a,b) VALUES(1,2) AS incoming(new_a,new_b) "
                        "ON DUPLICATE KEY UPDATE c=incoming.new_|;"),
           "new_a",CompletionKind::Column);
    check(!find(complete(my, "INSERT INTO t(a,b) VALUES(incoming.new_|,2) AS incoming(new_a,new_b) "
                             "ON DUPLICATE KEY UPDATE c=incoming.new_b;"),
                "new_a",CompletionKind::Column), "incoming row leaked into inserted expressions");
    expect(complete(pg, "BEGIN; CREATE TABLE saved_demo(id INT); SAVEPOINT mark; "
                        "DROP TABLE saved_demo; ROLLBACK TO mark; SELECT * FROM saved_|;"),
           "saved_demo",CompletionKind::Table);
    check(!find(complete(pg, "BEGIN; SAVEPOINT mark; CREATE TABLE discarded_demo(id INT); "
                             "ROLLBACK TO mark; SELECT * FROM discarded_|;"),
                "discarded_demo",CompletionKind::Table), "rolled-back declaration leaked into completion");
    expect(complete(my, "SELECT j.val FROM (SELECT '[]' AS document) src "
                        "JOIN JSON_TABLE(src.docu|,'$[*]' COLUMNS(val INT PATH '$')) j ON TRUE;"),
           "document",CompletionKind::Column);
    expect(complete(my, "SELECT * FROM (SELECT '[]' AS document) src CROSS JOIN JSON_TABLE(src.docu|"),
           "document",CompletionKind::Column);
    check(!find(complete(my, "SELECT j.val FROM (SELECT '[]' AS doc) src "
                             "JOIN JSON_TABLE(future.docu|,'$[*]' COLUMNS(val INT PATH '$')) j ON TRUE "
                             "JOIN (SELECT '[]' AS document) future ON TRUE;"),
                "document",CompletionKind::Column), "JSON_TABLE document saw a future join sibling");
    expect(complete(pg, "SELECT d.re| FROM (VALUES (1,2)) AS d(renamed,other);"),
           "renamed", CompletionKind::Column);
    expect(complete(pg, "WITH d(renamed) AS (SELECT 1 AS old_name, 2 AS retained) SELECT d.ret| FROM d;"),
           "retained", CompletionKind::Column);
    expect(complete(pg, "WITH RECURSIVE a AS (SELECT b.ret| FROM b), b AS (SELECT 2 AS retained) SELECT * FROM a;"),
           "retained", CompletionKind::Column);
    expect(complete(pg, "SELECT id FROM t ORDER BY id FETCH FIRST 3 ROWS W|"),
           "WITH TIES", CompletionKind::Keyword);
    expect(complete(ora, "SELECT id FROM t ORDER BY id FETCH FIRST ROW WITH T|"),
           "TIES", CompletionKind::Keyword);
    check(!find(complete(ms, "SELECT id FROM t ORDER BY id OFFSET 1 ROW FETCH NEXT 3 ROWS |"),
                "WITH TIES", CompletionKind::Keyword), "SQL Server FETCH offered unsupported WITH TIES");
    expect(complete(ms, "SELECT d.re| FROM (VALUES (1,2)) AS d(renamed,other);"),
           "renamed", CompletionKind::Column);
    expect(complete(my, "DELIMITER $$\nCREATE FUNCTION loop_f(p INT) RETURNS INT BEGIN "
                        "DECLARE local_value INT DEFAULT 0; REPEAT SET local_value=local_value+1; "
                        "UNTIL loc| >= p END REPEAT; RETURN local_value; END$$\nDELIMITER ;"),
           "local_value", CompletionKind::Variable);
    expect(complete(pg, "CREATE FUNCTION loop_f(p INT) RETURNS INT LANGUAGE plpgsql AS $$ "
                        "DECLARE local_value INT:=0; BEGIN LOOP local_value:=local_value+1; "
                        "EXIT WHEN loc| >= p; END LOOP; RETURN local_value; END; $$;"),
           "local_value", CompletionKind::Variable);
    expect(complete(pg, "CREATE FUNCTION read_f(p INT) RETURNS INT LANGUAGE plpgsql AS $$ "
                        "DECLARE local_value INT; BEGIN SELECT 1 INTO STRICT loc|; "
                        "RETURN local_value; END; $$;"), "local_value", CompletionKind::Variable);
    expect(complete(pg, "CREATE FUNCTION read_f() RETURNS BOOL LANGUAGE plpgsql AS $$ "
                        "BEGIN RETURN read_f.fou|; END; $$;"), "found", CompletionKind::Variable);
    expect(complete(pg, "CREATE FUNCTION read_f() RETURNS TEXT LANGUAGE plpgsql AS $$ "
                        "BEGIN RETURN 'ok'; EXCEPTION WHEN OTHERS THEN RETURN sqlerr|; END; $$;"),
           "sqlerrm", CompletionKind::Variable);
    expect(complete(pg, "CREATE FUNCTION read_f() RETURNS TEXT LANGUAGE plpgsql AS $$ "
                        "BEGIN <<failed_step>> BEGIN RETURN 'ok'; EXCEPTION WHEN OTHERS THEN "
                        "RETURN failed_step.sqlsta|; END; END; $$;"), "sqlstate", CompletionKind::Variable);
    check(!find(complete(pg, "CREATE FUNCTION read_f() RETURNS TEXT LANGUAGE plpgsql AS $$ "
                             "BEGIN BEGIN NULL; EXCEPTION WHEN OTHERS THEN NULL; END; RETURN sqlerr|; END; $$;"),
                "sqlerrm", CompletionKind::Variable), "exception status leaked out of its handler");
    expect(complete(pg, "CREATE FUNCTION f() RETURNS TEXT LANGUAGE plpgsql AS $$ "
                        "DECLARE err_msg TEXT; BEGIN RETURN 'ok'; EXCEPTION WHEN OTHERS THEN "
                        "GET STACKED DIAGNOSTICS err_| = MESSAGE_TEXT; RETURN err_msg; END; $$;"),
           "err_msg", CompletionKind::Variable);
    const auto stacked=complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                                    "DECLARE v TEXT; BEGIN NULL; EXCEPTION WHEN OTHERS THEN "
                                    "GET STACKED DIAGNOSTICS v := |; END; $$;");
    expect(stacked,"MESSAGE_TEXT",CompletionKind::Keyword);
    expect(stacked,"PG_CONTEXT",CompletionKind::Keyword);
    check(!find(stacked,"ROW_COUNT",CompletionKind::Keyword), "ROW_COUNT appeared in stacked diagnostics");
    const auto current=complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                                     "DECLARE v BIGINT; BEGIN GET CURRENT DIAGNOSTICS v = row_|; END; $$;");
    expect(current,"ROW_COUNT",CompletionKind::Keyword);
    check(!find(current,"MESSAGE_TEXT",CompletionKind::Keyword), "MESSAGE_TEXT appeared in current diagnostics");
    const auto catchCompletion=complete(ms,"CREATE PROCEDURE p AS BEGIN TRY DECLARE @prior INT = 1; "
                                           "END TRY BEGIN CATCH SELECT ERROR_M|; END CATCH;");
    expect(catchCompletion,"ERROR_MESSAGE",CompletionKind::Function);
    expect(complete(ms,"CREATE PROCEDURE p AS BEGIN TRY DECLARE @prior INT = 1; END TRY "
                       "BEGIN CATCH SELECT @pri|; END CATCH;"),"prior",CompletionKind::Variable);
    expect(complete(pg, "CREATE FUNCTION loop_f() RETURNS INT LANGUAGE plpgsql AS $$ "
                        "BEGIN FOR loop_index IN 1..3 LOOP RETURN loop_in|; END LOOP; RETURN 0; END; $$;"),
           "loop_index", CompletionKind::Variable);
    check(!find(complete(pg, "CREATE FUNCTION loop_f() RETURNS INT LANGUAGE plpgsql AS $$ "
                             "BEGIN FOR loop_index IN 1..3 LOOP NULL; END LOOP; RETURN loop_in|; END; $$;"),
                "loop_index", CompletionKind::Variable), "numeric FOR index leaked outside its scope");
    expect(complete(my, "DELIMITER $$\nCREATE FUNCTION read_f(p INT) RETURNS INT BEGIN "
                        "DECLARE local_value INT; SELECT n FROM t INTO loc|; RETURN local_value; END$$\nDELIMITER ;"),
           "local_value", CompletionKind::Variable);
    for(auto dialect:{pg,my,ora,ms}) {
      for(const auto& text:{std::string("s|"),std::string("-- next statement\ns|"),std::string("SELECT 1;s|")}) {
        auto start=complete(dialect,text,&c);
        check(!start.items.empty() && start.items.front().label=="SELECT" && start.items.front().kind==CompletionKind::Keyword,"statement start does not prefer SELECT");
        check(!find(start,"SUBSTRING",CompletionKind::Function),"expression function leaked into statement start");
      }
      auto nested=complete(dialect,"WITH q AS(s|) SELECT * FROM q;",&c);
      check(!nested.items.empty() && nested.items.front().label=="SELECT","CTE query start does not prefer SELECT");
    }
    expect(complete(pg, "CREATE TABLE entry_child (id INT) INH|", &c), "INHERITS", CompletionKind::Keyword);
    expect(complete(pg, "CREATE TABLE entry_child () INHERITS (ord|", &c), "orders", CompletionKind::Table);
    expect(complete(pg, "CREATE TABLE entry_base (tag TEXT); "
                        "CREATE TABLE entry_child () INHERITS (entry_base); SELECT ta| FROM entry_child"),
           "tag", CompletionKind::Column);
    expect(complete(pg,"CREATE SEQ|",&c),"SEQUENCE",CompletionKind::Keyword);
    expect(complete(pg,"CREATE MAT|",&c),"MATERIALIZED VIEW",CompletionKind::Snippet);
    expect(complete(pg,"CREATE IND|",&c),"INDEX",CompletionKind::Snippet);
    check(!find(complete(Dialect::SQLite,"CREATE FUN|",&c),"FUNCTION",CompletionKind::Keyword),"unsupported SQLite CREATE FUNCTION keyword offered");
    expect(complete(pg,"DROP INDEX IF EXISTS idx_|",&c),"idx_users_name",CompletionKind::Index);
    expect(complete(pg,"DROP SEQUENCE public.order_|",&c),"order_seq",CompletionKind::Sequence);
    expect(complete(pg,"DROP TRIGGER users_| ON users",&c),"users_audit",CompletionKind::Trigger);
    expect(complete(pg,"ALTER TYPE order_|",&c),"order_state",CompletionKind::Type);
    expect(complete(pg,"SET search_path TO pub|",&c),"public",CompletionKind::Schema);
    expect(complete(my,"USE ap|",&c),"app",CompletionKind::Database);
    expect(complete(pg,"REFRESH MATERIALIZED VIEW users_|",&c),"users_summary",CompletionKind::MaterializedView);
    expect(complete(pg,"CREATE TABLE t(state order_|)",&c),"order_state",CompletionKind::Type);
    expect(complete(pg,"SELECT 1::public.order_|",&c),"order_state",CompletionKind::Type);
    expect(complete(pg,"SELECT CAST(1 AS public.order_|)",&c),"order_state",CompletionKind::Type);
    expect(complete(pg,"CREATE TABLE t(state public.order_|)",&c),"order_state",CompletionKind::Type);
    expect(complete(pg,"ALTER TABLE users ALTER COLUMN id TYPE order_|",&c),"order_state",CompletionKind::Type);
    auto dropped=complete(pg,"DROP FUNCTION cal|",&c);expect(dropped,"calculate",CompletionKind::Function);
    expect(complete(pg, "DROP FUNCTION IF EXISTS public.calculate(integer), public.cal|", &c),
           "calculate", CompletionKind::Function);
    const auto routineTargets = complete(pg, "DROP ROUTINE public.|", &c);
    expect(routineTargets, "calculate", CompletionKind::Function);
    expect(routineTargets, "process_order", CompletionKind::Procedure);
    const auto commentProc = complete(pg, "COMMENT ON PROCEDURE public.pro|", &c);
    const auto *namedProc = find(commentProc, "process_order", CompletionKind::Procedure);
    check(namedProc && namedProc->insertText == "process_order",
          "routine identity completion added a call signature");
    expect(complete(pg, "COMMENT ON FUNCTION public.cal|", &c), "calculate", CompletionKind::Function);
    auto routineIdentityCatalog = c;
    for (auto &routine : routineIdentityCatalog.routines)
      if (routine.name == "calculate")
        routine.parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
            std::initializer_list<RoutineFormalParameter>{{"arg_value", false, false, true, "numeric(12,2)"}});
    const auto identityTypes = complete(pg, "DROP FUNCTION public.calculate(num|)", &routineIdentityCatalog);
    const auto *identityType = find(identityTypes, "numeric(12,2)", CompletionKind::Type);
    check(identityType && identityType->insertText == "numeric(12,2)",
          "routine identity completion lost the catalog's type");
    expect(complete(pg, "DROP FUNCTION public.calculate(public.users.Disp|%TYPE)", &c),
           "DisplayName", CompletionKind::Column);
    expect(complete(pg, "COMMENT ON COLUMN us|", &c), "users", CompletionKind::Table);
    expect(complete(pg, "COMMENT ON COLUMN public.us|", &c), "users", CompletionKind::Table);
    expect(complete(pg, "COMMENT ON COLUMN public.users.Disp|", &c), "DisplayName", CompletionKind::Column);
    expect(complete(pg, "COMMENT ON COLUMN users.| IS 'label'", &c), "name", CompletionKind::Column);
    const auto unrelated = complete(pg, "COMMENT ON COLUMN users.na|", &c);
    check(!find(unrelated, "amount", CompletionKind::Column), "column comment completion leaked from unrelated tables");
    expect(complete(Dialect::SQLServer, "DROP PROC IF EXISTS public.pro|", &c),
           "process_order", CompletionKind::Procedure);
    expect(complete(Dialect::MySQL, "DROP PROCEDURE IF EXISTS app.pro|", &c),
           "process_order", CompletionKind::Procedure);
    check(find(dropped,"calculate",CompletionKind::Function)->insertText=="calculate","DDL routine completion inserted call parentheses");
    dropped=complete(ms,"EXEC pro|",&c);expect(dropped,"process_order",CompletionKind::Procedure);
    check(find(dropped,"process_order",CompletionKind::Procedure)->insertText=="process_order","EXEC completion inserted invalid parentheses");
    check(!find(complete(pg,"DROP INDEX sec|",&c),"secret_index",CompletionKind::Index),"cross-database object leaked");
    check(!find(complete(pg,"CREATE INDEX idx_|",&c),"idx_users_name",CompletionKind::Index),"CREATE declaration suggested existing index");
    expect(complete(pg,"CREATE INDEX fresh_idx ON us|",&c),"users",CompletionKind::Table);
    expect(complete(pg,"CREATE INDEX scripted_idx ON users(name);DROP INDEX script|",&c),"scripted_idx",CompletionKind::Index);
    expect(complete(pg, "DROP INDEX CONCUR|", &c), "CONCURRENTLY", CompletionKind::Keyword);
    expect(complete(pg, "CREATE INDEX scripted_idx ON users(name);DROP INDEX CONCURRENTLY script|;", &c),
           "scripted_idx", CompletionKind::Index);
    check(!find(complete(pg,"CREATE INDEX scripted_idx ON users(name);DROP INDEX scripted_idx;DROP INDEX script|",&c),"scripted_idx",CompletionKind::Index),"dropped script index remained visible");
    expect(complete(pg,"CREATE SEQUENCE scripted_seq;DROP SEQUENCE script|",&c),"scripted_seq",CompletionKind::Sequence);
    auto expression=complete(my,"SELECT s|",&c);expect(expression,"SUBSTRING",CompletionKind::Function);
    auto r = complete(pg,"CREATE FUNCTION script_f(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$; SELECT script_|;",&c);
    expect(r,"script_f",CompletionKind::Function);
    r=complete(my,"DELIMITER $$\nCREATE FUNCTION script_f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p;$$\nDELIMITER ;\nSELECT script_|;",&c);
    expect(r,"script_f",CompletionKind::Function);
    r=complete(pg,"CREATE TABLE script_owned(id INTEGER,n INTEGER); CREATE FUNCTION script_f(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$; SELECT s.| FROM script_owned s;",&c);
    expect(r,"id",CompletionKind::Column);expect(r,"n",CompletionKind::Column);
    r=complete(pg,"SELECT 1; CREATE FUNCTION script_f(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $$ DECLARE visible_local INTEGER; BEGIN RETURN visi|; END; $$; SELECT 2;",&c);
    expect(r,"visible_local",CompletionKind::Variable);
    r=complete(ms,"CREATE PROC script_p @p INTEGER AS BEGIN SELECT @p; END;\nGO\nEXEC script_|;",&c);
    expect(r,"script_p",CompletionKind::Procedure);
    r = complete(pg, "SELECT * FROM us|", &c);
    expect(r, "users", CompletionKind::Table);
    check(!find(r, "secret", CompletionKind::Table),
          "cross-database completion leaked");
    r = complete(pg, "SELECT u.na| FROM users u;", &c);
    expect(r, "name", CompletionKind::Column);
    check(r.parsedScope, "query AST not used");
    check(r.replacement.begin == 9 && r.replacement.end == 11,
          "prefix range wrong");
    r = complete(pg, "SELECT u.| FROM users u;", &c);
    expect(r, "DisplayName", CompletionKind::Column);
    check(find(r, "DisplayName", CompletionKind::Column)->insertText ==
              "\"DisplayName\"",
          "quoted case lost");
    check(!find(r, "SELECT", CompletionKind::Keyword),
          "keywords after qualifier");
    r = complete(pg, "SELECT | FROM users u JOIN orders o ON o.user_id=u.id;",
                 &c);
    expect(r, "u.id", CompletionKind::Column);
    expect(r, "o.id", CompletionKind::Column);
    check(!find(r, "id", CompletionKind::Column),
          "ambiguous bare column offered");
    expect(r, "u", CompletionKind::Alias);
    r = complete(
        pg,
        "SELECT 1 FROM users u WHERE EXISTS(SELECT 1 FROM orders o WHERE u.|);",
        &c);
    expect(r, "name", CompletionKind::Column);
    r = complete(
        pg,
        "SELECT 1 FROM users u WHERE EXISTS(SELECT 1 FROM orders u WHERE u.|);",
        &c);
    expect(r, "amount", CompletionKind::Column);
    check(!find(r, "name", CompletionKind::Column),
          "outer alias shadowing broken");
    r = complete(pg, "SELECT d.| FROM (SELECT id AS code,name FROM users) d;",
                 &c);
    expect(r, "code", CompletionKind::Column);
    expect(r, "name", CompletionKind::Column);
    r = complete(pg, "WITH chosen AS(SELECT id FROM users) SELECT * FROM ch|;",
                 &c);
    expect(r, "chosen", CompletionKind::Table);
    r = complete(pg, "CALL public.pro|", &c);
    expect(r, "process_order", CompletionKind::Procedure);
    r = complete(pg, "SELECT cal|", &c);
    expect(r, "calculate", CompletionKind::Function);
    for (const auto &[dialect, value] : std::vector<std::pair<Dialect, std::string>>{
        {pg, "CURRENT_TIMESTAMP"}, {ms, "GETDATE()"}, {ora, "SYSTIMESTAMP"}}) {
      expect(complete(dialect, "SELECT " + value + " AT T|"), "TIME ZONE", CompletionKind::Keyword);
      expect(complete(dialect, "SELECT " + value + " AT TIME Z|"), "ZONE", CompletionKind::Keyword);
      const auto local = complete(dialect, "SELECT " + value + " AT LO|");
      check(bool(find(local, "LOCAL", CompletionKind::Keyword)) == (dialect != ms),
            "AT LOCAL completion ignored the active SQL dialect");
    }
    expect(complete(pg, "SELECT s.timez| FROM (SELECT CURRENT_TIMESTAMP AT LOCAL) AS s"),
           "timezone", CompletionKind::Column);
    expect(complete(my, "SELECT CAST(received AT T|"), "TIME ZONE", CompletionKind::Keyword);
    expect(complete(my, "SELECT CAST(received AT TIME ZONE '+00:00' AS DATE|"), "DATETIME", CompletionKind::Keyword);
    const auto tidbZone = complete(Dialect::TiDB, "SELECT CAST(received AT T|");
    check(!find(tidbZone, "TIME ZONE", CompletionKind::Keyword), "TiDB completion offered the MySQL UTC CAST clause");
    expect(complete(Dialect::H2, "SELECT CURRENT_TIMESTAMP AT LO|"), "LOCAL", CompletionKind::Keyword);
    expect(complete(Dialect::H2, "SELECT CURRENT_TIMESTAMP AT T|"), "TIME ZONE", CompletionKind::Keyword);
    CompletionOptions legacyH2;
    legacyH2.language.nativeProductVersion = parseEngineVersion("1.4.197");
    const std::string zonedH2 = "SELECT CURRENT_TIMESTAMP AT LO";
    check(!find(completeSql(Dialect::H2, zonedH2, zonedH2.size(), nullptr, {}, legacyH2), "LOCAL", CompletionKind::Keyword),
          "legacy H2 completion offered unavailable AT LOCAL");
    const auto fb = Dialect::Firebird;
    expect(complete(fb, "SELECT _UT|"), "_UTF8", CompletionKind::Keyword);
    expect(complete(fb, "SELECT CURRENT_TIMESTAMP AT T|"), "TIME ZONE", CompletionKind::Keyword);
    expect(complete(fb, "SELECT CURRENT_TIMESTAMP AT LO|"), "LOCAL", CompletionKind::Keyword);
    expect(complete(fb, "SET TIME Z|"), "ZONE", CompletionKind::Keyword);
    expect(complete(fb, "SET TIME ZONE LO|"), "LOCAL", CompletionKind::Keyword);
    expect(complete(fb, "SELECT EXTRACT(TIMEZONE_M|"), "TIMEZONE_MINUTE", CompletionKind::Keyword);
    CompletionOptions legacyFirebird;
    legacyFirebird.language.nativeProductVersion = parseEngineVersion("3.0.13");
    const std::string oldFirebirdZone = "SELECT EXTRACT(TIMEZONE_M";
    check(!find(completeSql(fb, oldFirebirdZone, oldFirebirdZone.size(), nullptr, {}, legacyFirebird),
                "TIMEZONE_MINUTE", CompletionKind::Keyword),
          "Firebird 3 completion offered a Firebird 4 EXTRACT field");
    r = complete(pg, "CALL pro|", &c);
    expect(r, "process_order", CompletionKind::Procedure);
    r = complete(pg, "CREATE TA|");
    expect(r, "TABLE", CompletionKind::Snippet);
    auto *snippet = find(r, "TABLE", CompletionKind::Snippet);
    check(snippet->replacement.begin == 0 &&
              snippet->insertText.rfind("CREATE TABLE", 0) == 0,
          "snippet leaves duplicate CREATE");
    check(snippet->insertText.substr(snippet->cursor, snippet->selection) ==
              "object_name",
          "snippet placeholder wrong");
    for (auto d : {pg, my, ora, ms}) {
      r = complete(d, "CREATE |");
      expect(r, "FUNCTION", CompletionKind::Snippet);
      expect(r, "PROCEDURE", CompletionKind::Snippet);
      expect(r, "TRIGGER", CompletionKind::Snippet);
    }
    r=complete(pg,"CREATE TABLE local_owned(id INTEGER,title TEXT);SELECT t.| FROM local_owned AS t;");
    expect(r,"id",CompletionKind::Column);expect(r,"title",CompletionKind::Column);
    r=complete(pg,"CREATE TABLE local_owned(id INTEGER);SELECT * FROM local_o|;");
    expect(r,"local_owned",CompletionKind::Table);
    r = complete(pg, "CREATE TABLE t(id |)");
    expect(r, "INTEGER", CompletionKind::Type);
    r = complete(ora, "CREATE TABLE t(id |)");
    expect(complete(ora, "CREATE TABLE t(id NUMBER inv|)"), "INVISIBLE", CompletionKind::Keyword);
    expect(complete(my, "ALTER TABLE users ALTER COLUMN id SET inv|"), "INVISIBLE", CompletionKind::Keyword);
    expect(r, "NUMBER", CompletionKind::Type);
    r = complete(my, "SELECT IFN|");
    expect(r, "IFNULL", CompletionKind::Function);
    r = complete(ora, "SELECT NV|");
    expect(r, "NVL", CompletionKind::Function);
    r = complete(ms, "SELECT GET|");
    expect(r, "GETDATE", CompletionKind::Function);
    for (auto s : {"SELECT 'us|'", "SELECT 1 -- us|", "SELECT /*us|*/ 1",
                   "SELECT $s$us|$s$"}) {
      r = complete(pg, s, &c);
      check(r.suppressed && r.items.empty(), "completion inside opaque text");
    }
    for (auto pair : std::vector<std::pair<Dialect, std::string>>{
             {my, "SELECT \"abc|"},
             {ms, "SELECT N'abc|"},
             {pg, "SELECT E'abc|"},
             {ora, "SELECT q'[abc|"}}) {
      r = complete(pair.first, pair.second, &c);
      check(r.suppressed && r.items.empty(),
            "unfinished dialect string was not opaque");
    }
    r = complete(pg, "SELECT 'a'|", &c);
    check(!r.suppressed, "closed string boundary remains opaque");
    r = complete(pg, "SELECT /*a*/|", &c);
    check(!r.suppressed, "closed comment boundary remains opaque");
    r = complete(pg, "SELECT * FROM \"us|", &c);
    expect(r, "users", CompletionKind::Table);
    check(find(r, "users", CompletionKind::Table)->insertText == "\"users\"",
          "unfinished quoted identifier mishandled");
    expect(complete(my, "TABLE us|", &c), "users", CompletionKind::Table);
    expect(complete(ms, "SELECT r.n FROM users u CROSS APPLY (SELECT u.na| AS n) r;", &c),
           "name", CompletionKind::Column);
    r = complete(pg, "-- 中文😀\nSELECT u.na| FROM users u;", &c);
    expect(r, "name", CompletionKind::Column);
    check(r.replacement.begin == 23, "UTF8 source replacement changed");
    r = complete(
        pg,
        "CREATE FUNCTION f(p INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $$ "
        "DECLARE local_value INTEGER:=p; BEGIN RETURN loc|; END; $$;",
        &c);
    expect(r, "local_value", CompletionKind::Variable);
    r = complete(pg, "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL "
                     "SELECT n+1 FROM seq WHERE seq.|<6) SELECT n FROM seq;");
    expect(r, "n", CompletionKind::Column);
    r = complete(ms,
                 "CREATE FUNCTION f(@p INTEGER) RETURNS INTEGER AS BEGIN "
                 "DECLARE @local_value INTEGER=@p; RETURN @loc|; END;",
                 &c);
    expect(r, "local_value", CompletionKind::Variable);
    check(find(r, "local_value", CompletionKind::Variable)->insertText ==
              "@local_value",
          "T-SQL variable prefix lost");
    r = complete(pg,
                 "CREATE FUNCTION f(p_value INTEGER) RETURNS INTEGER LANGUAGE plpgsql AS $body$ "
                 "DECLARE local_value INTEGER := p_value; BEGIN RETURN loc|");
    expect(r, "local_value", CompletionKind::Variable);
    check(!r.suppressed, "an unfinished PL/pgSQL dollar body is not a string context");
    r = complete(pg, "CREATE PROCEDURE p(p_value INT) LANGUAGE plpgsql AS $$\n"
                     "DECLARE local_value INT := p_value;\nBEGIN\n  local_value := loc|", &c);
    expect(r, "local_value", CompletionKind::Variable);
    check(r.items.front().label == "local_value", "local variable should precede builtin names");
    r = complete(pg, "CREATE FUNCTION f(p_value INT) RETURNS INT LANGUAGE plpgsql AS $$ "
                     "DECLARE local_value INT := p_value; BEGIN CASE WHEN loc| > 0 "
                     "THEN RETURN local_value; ELSE RETURN 0; END CASE; END; $$;");
    expect(r, "local_value", CompletionKind::Variable);
    r = complete(pg,
                 "CREATE PROCEDURE p(p_value INTEGER) LANGUAGE plpgsql AS $$ "
                 "BEGIN RAISE NOTICE 'p_va|");
    check(r.suppressed && r.items.empty(), "strings inside a partial routine stay opaque");
    r = complete(pg, "SELECT $$AS BEGIN sel|");
    check(r.suppressed && r.items.empty(), "a standalone unfinished dollar string stays opaque");
    r = complete(ms, "CREATE OR ALTER PROC dbo.p @p_value INT AS BEGIN "
                    "SET NOCOUNT ON; DECLARE @local_value INT = @p_value; SELECT @loc|");
    expect(r, "local_value", CompletionKind::Variable);
    check(find(r, "local_value", CompletionKind::Variable)->insertText == "@local_value",
          "CREATE OR ALTER procedure lost the local variable spelling");
    r = complete(ms, "ALTER PROCEDURE dbo.p AS BEGIN "
                    "SET NOCOUNT OFF; DECLARE @local_value INT = 1; SELECT @loc|");
    expect(r, "local_value", CompletionKind::Variable);
    r = complete(my, "CREATE PROCEDURE p(IN p_value INT) BEGIN "
                    "DECLARE local_value INT DEFAULT p_value; SELECT loc|");
    expect(r, "local_value", CompletionKind::Variable);
    for (const auto dialect : {my, Dialect::MariaDB}) {
      const std::string head = "CREATE PROCEDURE p(IN seed INT) BEGIN DECLARE local_value INT; "
                               "DECLARE other_value INT; SET local_value=seed, ";
      for (const auto *target : {"oth|=local_value; END;", "|", "oth|"}) {
        const auto write = complete(dialect, head + target, &c);
        expect(write, "other_value", CompletionKind::Variable);
        check(find(write, "other_value", CompletionKind::Variable)->insertText == "other_value",
              "later SET target completion inserted a new statement");
      }
      expect(complete(dialect, head + "other_value=loc|; END;", &c), "local_value", CompletionKind::Variable);
      const auto defaults = complete(dialect, head + "other_value=DEF|; END;", &c);
      check(bool(find(defaults, "DEFAULT", CompletionKind::Keyword)) == (dialect == Dialect::MariaDB),
            "local SET DEFAULT completion failed to respect the dialect");
    }
    {
      const std::string prefix =
          "DELIMITER //\nCREATE PROCEDURE p() BEGIN DECLARE item_id INT; "
          "DECLARE main_cursor CURSOR FOR SELECT 1; ";
      for (const auto *use : {"OPEN main|; END//", "FETCH NEXT FROM main| INTO item_id; END//",
                              "CLOSE main|; END//"})
        expect(complete(my, prefix + use), "main_cursor", CompletionKind::Cursor);
      expect(complete(my, prefix + "OPEN main_cursor; FETCH main_cursor INTO item|; END//"),
             "item_id", CompletionKind::Variable);
      const auto inside = complete(my, prefix +
          "BEGIN DECLARE local_cursor CURSOR FOR SELECT 2; OPEN loc|; END; END//");
      expect(inside, "local_cursor", CompletionKind::Cursor);
      const auto outside = complete(my, prefix +
          "BEGIN DECLARE local_cursor CURSOR FOR SELECT 2; END; OPEN loc|; END//");
      check(!find(outside, "local_cursor", CompletionKind::Cursor), "cursor completion leaked a closed scope");
    }
    for (auto dialect : {my, Dialect::MariaDB, Dialect::OceanBase}) {
      const std::string prefix =
          "-- 中文\nDELIMITER\t$$\nCREATE FUNCTION f_get_quantity(_id INT) "
          "RETURNS INT READS SQL DATA\nBEGIN\nIF _id > 0 THEN\n";
      const std::string suffix =
          "RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id); "
          "ELSE RETURN (SELECT SUM(id) FROM t_activity); END IF; END$$";
      const auto start = complete(dialect, prefix + "  _i|\n" + suffix);
      expect(start, "_id", CompletionKind::Variable);
      const auto *assignment = find(start, "_id", CompletionKind::Variable);
      check(assignment->insertText == "SET _id = " &&
            assignment->replacement.begin == prefix.size() + 2 &&
            assignment->replacement.end == prefix.size() + 4,
            "statement-start completion did not offer a SET assignment at the original location");
      const auto expression = complete(dialect, prefix +
          "RETURN (SELECT SUM(id) FROM t_activity WHERE id = _i|); "
          "ELSE RETURN 0; END IF; END$$\nDELIMITER ;");
      expect(expression, "_id", CompletionKind::Variable);
      check(find(expression, "_id", CompletionKind::Variable)->insertText == "_id",
            "expression completion replaced a parameter with a statement");
      expect(complete(dialect, prefix + "SET _i| = 1; " + suffix),
             "_id", CompletionKind::Variable);
      const auto close = complete(dialect, prefix + "RETURN 1;\n  en|\nEND$$");
      expect(close, "END IF;", CompletionKind::Keyword);
      check(close.items.front().insertText == "END IF;", "END IF did not rank first in its block");
      const auto completedEnd = complete(dialect, prefix + "RETURN 1;\n  END I|;\nEND$$");
      expect(completedEnd, "END IF;", CompletionKind::Keyword);
      const auto *ending = find(completedEnd, "END IF;", CompletionKind::Keyword);
      check(ending->replacement.end - ending->replacement.begin == 6 &&
                completedEnd.items.front().insertText == "END IF;",
            "END IF completion did not replace the complete clause and existing semicolon");
      const auto blank = complete(dialect, prefix + "RETURN 1;\n  |\nEND$$");
      check(!blank.items.empty() && blank.items.front().label == "END IF;",
            "IF body did not prioritize its full closing clause on a new line");
      const auto editEnd = complete(dialect, prefix + "RETURN 1;\n  END| IF;\nEND$$");
      expect(editEnd, "END IF;", CompletionKind::Keyword);
      const auto *wholeEnd = find(editEnd, "END IF;", CompletionKind::Keyword);
      check(wholeEnd->replacement.end - wholeEnd->replacement.begin == 7,
            "editing a full END IF duplicated the suffix");
      const auto delimiter = complete(dialect, prefix + "RETURN 1;\nEND|$$");
      expect(delimiter, "END IF;", CompletionKind::Keyword);
      check(find(delimiter, "END IF;", CompletionKind::Keyword)->replacement.end ==
                prefix.size() + std::string_view("RETURN 1;\nEND").size(),
            "completing END IF consumed part of the client delimiter");
      auto semiPrefix = prefix;
      semiPrefix.replace(semiPrefix.find("$$"), 2, ";;");
      const auto semiDelimiter = complete(dialect, semiPrefix + "RETURN 1;\nEND|;;");
      expect(semiDelimiter, "END IF;", CompletionKind::Keyword);
      check(find(semiDelimiter, "END IF;", CompletionKind::Keyword)->replacement.end ==
                semiPrefix.size() + std::string_view("RETURN 1;\nEND").size(),
            "a custom client delimiter starting with semicolon became part of the edit");
      check(!find(complete(dialect, prefix + "BEGIN RETURN 1;\nEND|;\nEND IF; END$$"),
                  "END IF;", CompletionKind::Keyword),
            "END within a nested BEGIN picked the enclosing IF");
      const auto nestedIf = complete(dialect, prefix + "RETURN 1;\n  ELSE\n    if|\nEND IF; END$$");
      expect(nestedIf, "IF", CompletionKind::Snippet);
      const auto *block = find(nestedIf, "IF", CompletionKind::Snippet);
      check(block->insertText == "IF condition THEN\n      \n    END IF;" &&
                block->cursor == 3 && block->selection == 9 &&
                !find(nestedIf, "IF", CompletionKind::Function),
            "statement completion inserted a scalar IF function or lost its condition selection");
      const auto scalarIf = complete(dialect, prefix + "RETURN if|; END IF; END$$");
      expect(scalarIf, "IF", CompletionKind::Function);
      check(find(scalarIf, "IF", CompletionKind::Function)->insertText == "IF()" &&
                !find(scalarIf, "IF", CompletionKind::Snippet),
            "scalar IF completion became a control statement");
    }
    r = complete(ora, "CREATE OR REPLACE PROCEDURE p(p_value IN NUMBER) AS "
                     "local_value NUMBER := p_value; BEGIN local_value := loc|");
    expect(r, "LOCAL_VALUE", CompletionKind::Variable);
    r = complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                    "BEGIN SELECT na|; SELECT name FROM users; END; $$;", &c);
    check(!find(r, "name", CompletionKind::Column),
          "partial embedded SQL suggested a column from a later statement");
    r = complete(pg, "CREATE FUNCTION p(p_count BIGINT) RETURNS BIGINT LANGUAGE plpgsql AS $$ "
                     "BEGIN RETURN $|; END; $$;");
    expect(r, "$1", CompletionKind::Variable);
    const auto *positional = find(r, "$1", CompletionKind::Variable);
    check(positional->insertText == "$1" && positional->detail.find("BIGINT") != std::string::npos,
          "positional argument completion lost its name or type");
    r = complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                     "DECLARE v INTEGER; BEGIN RAISE NOTICE 'routine says ; then END'; "
                     "WITH staged AS (SELECT 1 AS staged_id) SELECT s.st| INTO v FROM staged s; END; $$;");
    expect(r, "staged_id", CompletionKind::Column);
    check(r.parsedScope, "incomplete routine SQL lost the parsed CTE");
    r = complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                     "BEGIN PERFORM u.na| FROM users u; END; $$;", &c);
    expect(r, "name", CompletionKind::Column);
    r = complete(pg, "CREATE PROCEDURE p(name TEXT) LANGUAGE plpgsql AS $$ "
                     "BEGIN PERFORM na| FROM users u; END; $$;", &c);
    expect(r, "u.name", CompletionKind::Column);
    expect(r, "name", CompletionKind::Variable);
    check(find(r,"u.name",CompletionKind::Column)->insertText=="u.name" &&
          find(r,"name",CompletionKind::Variable)->insertText=="p.name",
          "column/parameter collision suggested an ambiguous reference");
    expect(complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                        "BEGIN PERFORM cal|; END; $$;", &c), "calculate", CompletionKind::Function);
    expect(complete(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                        "BEGIN CALL proc|; END; $$;", &c), "process_order", CompletionKind::Procedure);
    r = complete(pg, "CREATE FUNCTION p() RETURNS INT LANGUAGE plpgsql AS $$ "
                     "<<outer_block>> DECLARE local_value BIGINT := 1; BEGIN "
                     "DECLARE local_value INTEGER := loc|; BEGIN NULL; END; RETURN 1; END outer_block; $$;");
    expect(r, "local_value", CompletionKind::Variable);
    check(find(r, "local_value", CompletionKind::Variable)->detail.find("BIGINT") != std::string::npos,
          "initializer looked up its own unfinished declaration");
    r = complete(pg, "CREATE FUNCTION prior() RETURNS INT LANGUAGE plpgsql AS $$ "
                     "BEGIN RAISE NOTICE 'skipped'; RETURN 1; END; $$; "
                     "CREATE FUNCTION current_f(p_value INT) RETURNS INT LANGUAGE plpgsql AS $$ "
                     "BEGIN RETURN p_va|; END; $$;");
    expect(r, "p_value", CompletionKind::Variable);
    r = complete(ora, "CREATE PROCEDURE p(input_value IN NUMBER, out_value OUT NUMBER) "
                      "AS BEGIN SELECT 1 INTO | FROM SYS.DUAL; END;");
    expect(r, "OUT_VALUE", CompletionKind::Variable);
    check(!find(r, "INPUT_VALUE", CompletionKind::Variable), "read-only Oracle IN parameter suggested as a write target");
    r = complete(ora, "CREATE PROCEDURE p AS i NUMBER; BEGIN FOR i IN 1..3 LOOP "
                     "SELECT 1 INTO i| FROM SYS.DUAL; END LOOP; END;");
    check(!find(r, "I", CompletionKind::Variable),
          "read-only innermost symbol did not hide the writable outer declaration");
    expect(complete(ora, "CREATE PROCEDURE p(input_value IN NUMBER, out_value OUT NUMBER) "
                         "AS BEGIN out_value := in|; END;"), "INPUT_VALUE", CompletionKind::Variable);
    r = complete(ms, "CREATE PROCEDURE p @p_value INT AS BEGIN DECLARE @local_value INT; SET @| = @p_value; END;");
    expect(r, "local_value", CompletionKind::Variable);
    const auto *tsqlVariable = find(r,"local_value",CompletionKind::Variable);
    check(tsqlVariable->insertText=="@local_value" && tsqlVariable->replacement.end-tsqlVariable->replacement.begin==1,
          "completing a bare T-SQL @ would duplicate the prefix");
    for (const auto dialect:{my,Dialect::MariaDB}) {
      expect(complete(dialect,"CREATE PROCEDURE p() BEGIN SIG|; END;"),"SIGNAL",CompletionKind::Keyword);
      const auto condition=complete(dialect,"CREATE PROCEDURE p() BEGIN "
          "DECLARE denied_access CONDITION FOR SQLSTATE '45000'; "
          "DECLARE errno_only CONDITION FOR 1213; SIGNAL |; END;");
      expect(condition,"SQLSTATE",CompletionKind::Keyword);
      expect(condition,"denied_access",CompletionKind::Variable);
      check(!find(condition,"errno_only",CompletionKind::Variable),"error-code condition suggested for SIGNAL");
      const auto item=complete(dialect,"CREATE PROCEDURE p() BEGIN SIGNAL SQLSTATE '45000' "
          "SET MESSAGE_TEXT='x', |; END;");
      expect(item,"MYSQL_ERRNO",CompletionKind::Keyword);
      check(!find(item,"MESSAGE_TEXT",CompletionKind::Keyword),"duplicate SIGNAL information field suggested");
      const auto value=complete(dialect,"CREATE PROCEDURE p(IN p_message VARCHAR(50)) BEGIN "
          "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT=p_me|; END;");
      expect(value,"p_message",CompletionKind::Variable);
      check(!find(value,"p_message",CompletionKind::Column),"scope variable presented as a table column");
      expect(complete(dialect,"CREATE PROCEDURE p() BEGIN DECLARE EXIT HANDLER FOR SQLEXCEPTION "
          "RESIGNAL SE|; DO 0; END;"),"SET",CompletionKind::Keyword);
    }
    for (const auto dialect:{my,Dialect::MariaDB,Dialect::OceanBase}) {
      const auto area=complete(dialect,"CREATE PROCEDURE p() BEGIN GET |; END;");
      expect(area,"DIAGNOSTICS",CompletionKind::Keyword);
      check(bool(find(area,"STACKED",CompletionKind::Keyword))==(dialect!=Dialect::MariaDB),
            "diagnostic stack completion leaked across dialects");
      const auto target=complete(dialect,"CREATE PROCEDURE p() BEGIN DECLARE v_count INT; "
          "GET DIAGNOSTICS |; END;");
      expect(target,"CONDITION",CompletionKind::Keyword);
      expect(target,"v_count",CompletionKind::Variable);
      const auto statement=complete(dialect,"CREATE PROCEDURE p() BEGIN DECLARE v_count INT; "
          "GET DIAGNOSTICS v_count = |; END;");
      expect(statement,"ROW_COUNT",CompletionKind::Keyword);
      expect(statement,"NUMBER",CompletionKind::Keyword);
      check(!find(statement,"MESSAGE_TEXT",CompletionKind::Keyword),"condition field offered for statement diagnostic");
      const auto field=complete(dialect,"CREATE PROCEDURE p() BEGIN DECLARE v_code INT; "
          "GET DIAGNOSTICS CONDITION 1 v_code = |; END;");
      expect(field,"MYSQL_ERRNO",CompletionKind::Keyword);
      check(bool(find(field,"ROW_NUMBER",CompletionKind::Keyword))==(dialect==Dialect::MariaDB),
            "ROW_NUMBER diagnostic suggested in wrong dialect");
      check(bool(find(field,"TABLE_NAME",CompletionKind::Keyword))==(dialect!=Dialect::OceanBase),
            "OceanBase condition diagnostic fields exceeded engine support");
      check(!find(field,"ROW_COUNT",CompletionKind::Keyword),"statement field offered for condition diagnostic");
    }
    for (const auto dialect:{my,Dialect::MariaDB,Dialect::OceanBase}) {
      const std::string surroundings="CREATE PROCEDURE p() outer_block: BEGIN "
          "again_loop: LOOP inner_block: BEGIN ";
      const auto leave=complete(dialect,surroundings+"LEAVE |; END inner_block; "
          "END LOOP again_loop; END outer_block;");
      expect(leave,"inner_block",CompletionKind::Label);
      expect(leave,"outer_block",CompletionKind::Label);
      expect(leave,"again_loop",CompletionKind::Label);
      const auto iterate=complete(dialect,surroundings+"ITERATE |; END inner_block; "
          "END LOOP again_loop; END outer_block;");
      expect(iterate,"again_loop",CompletionKind::Label);
      check(!find(iterate,"inner_block",CompletionKind::Label),"ITERATE advertised a block label");
      const auto handler=complete(dialect,"CREATE PROCEDURE p() outer_block: BEGIN "
          "DECLARE EXIT HANDLER FOR SQLEXCEPTION handler_block: BEGIN "
          "LEAVE |; END handler_block; DO 0; END outer_block;");
      expect(handler,"handler_block",CompletionKind::Label);
      check(!find(handler,"outer_block",CompletionKind::Label),"hidden outer label advertised inside handler");
      const auto closed=complete(dialect,"CREATE PROCEDURE p() outer_block: BEGIN "
          "done_block: BEGIN DO 0; END done_block; LEAVE |; END outer_block;");
      expect(closed,"outer_block",CompletionKind::Label);
      check(!find(closed,"done_block",CompletionKind::Label),"closed block's label remained visible");
    }
    for (const auto dialect:{my,Dialect::MariaDB,Dialect::OceanBase,Dialect::TiDB}) {
      const auto start=complete(dialect,"CREATE TABLE draft (user_id INT,nickname VARCHAR(30), KEY idx (|");
      expect(start,"user_id",CompletionKind::Column);
      expect(start,"nickname",CompletionKind::Column);
      const auto columns=complete(dialect,"CREATE TEMPORARY TABLE draft (user_id INT,nickname VARCHAR(30), "
          "UNIQUE INDEX idx USING BTREE (nickname(4), ui|");
      expect(columns,"user_id",CompletionKind::Column);
      const auto remaining=complete(dialect,"CREATE TABLE draft (user_id INT,nickname VARCHAR(30), "
          "KEY idx (nickname(4), |");
      expect(remaining,"user_id",CompletionKind::Column);
      check(!find(remaining,"nickname",CompletionKind::Column),"duplicate inline index key offered");
      const auto latter=complete(dialect,"CREATE TABLE draft (INDEX idx (ni|),nickname VARCHAR(30))");
      expect(latter,"nickname",CompletionKind::Column);
      const auto unrelated=complete(dialect,"CREATE TABLE draft (nickname VARCHAR(30), note VARCHAR(|");
      check(!find(unrelated,"nickname",CompletionKind::Column),"index fields suggested in a length slot");
    }
    {
      constexpr auto ms = Dialect::SQLServer;
      auto catalog = fixture();
      catalog.tables[1].columns.push_back({"名'字", ValueType::String});
      expect(complete(ms, "EXEC (N'SELECT * FROM [public].ord|');", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(ms, "EXEC (N'SELECT o.am| FROM [public].orders o');", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(ms, "EXEC (N'SELECT [public].cal|(o.id) FROM public.orders o');", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(ms, "EXEC (N'EXEC [public].process_or| 1');", &catalog),
             "process_order", CompletionKind::Procedure);
      const std::string body = "CREATE PROCEDURE dbo.read_dynamic @local_value int AS BEGIN ";
      expect(complete(ms, body + "EXEC (N'SELECT o.am| FROM [public].orders o'); END;", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(ms, "EXEC (N'SELECT * FROM [public].ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(ms, "EXEC (N'SELECT * FROM [public].ord|'", &catalog),
             "orders", CompletionKind::Table);
      check(complete(ms, "EXEC (N'SELECT * FROM [public].ord|') AT reports;", &catalog).suppressed,
            "remote SQL acquired local metadata");
      check(complete(ms, "EXEC (N'SELECT * FROM [public].ord|') AS USER = 'reader';", &catalog).suppressed,
            "impersonated SQL acquired local metadata");
      check(complete(ms, "EXEC (N'SELECT * FROM [public].ord|' + @suffix);", &catalog).suppressed,
            "dynamic concatenation acquired direct literal completion");
      check(complete(ms, "SELECT N'SELECT * FROM [public].ord|';", &catalog).suppressed,
            "ordinary SQL Server text acquired SQL completion");
      const auto quoted = complete(ms, "EXEC (N'SELECT N''前缀'', o.[名|] FROM [public].orders o');", &catalog);
      const auto *candidate = find(quoted, "名'字", CompletionKind::Column);
      check(candidate && candidate->insertText == "[名''字]" &&
            candidate->cursor == candidate->insertText.size(),
            "SQL Server N-string completion corrupts an escaped identifier");
      NameResolutionContext context{"app", "public", ms};
      context.locals.push_back({{"@local_value"}, 1, ValueType::Integer});
      std::string sql = "EXEC (N'SELECT @local_');";
      const auto local = completeSql(ms, sql, sql.find("@local_") + 7, &catalog, context);
      check(!find(local, "@local_value", CompletionKind::Variable),
            "execution batches acquired the enclosing variable scope");
      expect(complete(ms, "EXEC sys.sp_executesql @stmt=N'SELECT * FROM public.ord|';", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(ms, "EXEC sp_executesql N'SELECT o.user_| FROM public.orders o', N'@needed int';", &catalog),
             "user_id", CompletionKind::Column);
      expect(complete(ms, "EXEC sys.sp_executesql "
                          "@stmt=N'SELECT [public].cal|(@needed) FROM public.orders', @params=N'@needed int';", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(ms, "EXEC sp_executesql N'EXEC public.process_or| @needed', N'@needed int';", &catalog),
             "process_order", CompletionKind::Procedure);
      const std::string tableType = "CREATE TYPE dbo.LineList AS TABLE (line_id int, quantity decimal(12,3)); ";
      expect(complete(ms, tableType + "DECLARE @rows dbo.LineList; SELECT r.qua| FROM @rows AS r;"),
             "quantity", CompletionKind::Column);
      expect(complete(ms, tableType + "EXEC sys.sp_executesql N'SELECT r.qua| FROM @lines AS r;', "
             "N'@lines dbo.LineList READONLY';"), "quantity", CompletionKind::Column);
      expect(complete(ms, tableType + "EXEC sys.sp_executesql N'SELECT * FROM @li|', "
             "N'@lines dbo.LineList READONLY';"), "@lines", CompletionKind::Table);
      expect(complete(ms, tableType + "EXEC (N'SELECT 1') WITH RESULT SETS (AS TYPE dbo.LineL|"),
             "LineList", CompletionKind::Type);
      expect(complete(ms, "CREATE TYPE dbo.Indexed AS TABLE (id int, label nvarchar(30), INDEX ix NONC|"),
             "NONCLUSTERED", CompletionKind::Keyword);
      expect(complete(ms, "CREATE TYPE dbo.Indexed AS TABLE (id int, category int, label nvarchar(30), INDEX ix (cat|"),
             "category", CompletionKind::Column);
      expect(complete(ms, "DECLARE @t TABLE (id int, label nvarchar(30), INDEX ix (id DESC) INCLUDE (lab|"),
             "label", CompletionKind::Column);
      check(!find(complete(ms, "DECLARE @t TABLE (id int, label nvarchar(30), INDEX ix (id) INCLUDE (i|"),
                  "id", CompletionKind::Column), "SQL Server INCLUDE offered a key column a second time");
      expect(complete(ms, "CREATE TYPE dbo.Hashed AS TABLE (id int, INDEX ix NONCLUSTERED HA|"),
             "HASH", CompletionKind::Keyword);
      expect(complete(ms, "CREATE TYPE dbo.Hashed AS TABLE (id int, INDEX ix HASH (id) WITH (BUCK|"),
             "BUCKET_COUNT", CompletionKind::Keyword);
      expect(complete(ms, "CREATE TYPE dbo.Hashed AS TABLE (id int, INDEX ix (id)) WITH (MEMORY_OPT|"),
             "MEMORY_OPTIMIZED", CompletionKind::Keyword);
      expect(complete(ms, "CREATE TYPE dbo.RowList AS TABLE (id int PRIMARY KEY) WITH (MEMORY_OPTIMIZED = OF|"),
             "OFF", CompletionKind::Keyword);
      const std::string loopPrefix = "CREATE PROCEDURE dbo.proc_loop @n int AS BEGIN "
                                     "WHILE @n > 0 BEGIN SET @n -= 1; ";
      expect(complete(ms, loopPrefix + "BR| END; END;"), "BREAK", CompletionKind::Keyword);
      expect(complete(ms, loopPrefix + "IF @n = 2 CON| END; END;"), "CONTINUE", CompletionKind::Keyword);
      check(!find(complete(ms, loopPrefix + "END; BR| END;"), "BREAK", CompletionKind::Keyword),
            "T-SQL loop completion leaked past its WHILE");
      expect(complete(ms, "DECLARE @flag int = 2; WHILE @flag > 0 BEGIN SET @flag -= 1; BR| END;"),
             "BREAK", CompletionKind::Keyword);
      const auto activeBatch = complete(ms, "DECLARE @var_old int = 1; IF @var_old > 0 SELECT @var_old;\nGO\n"
          "DECLARE @var_current int = 2; WHILE @var_current > 0 BEGIN SELECT @var_|; BREAK; END;");
      expect(activeBatch, "var_current", CompletionKind::Variable);
      check(!find(activeBatch, "var_old", CompletionKind::Variable),
            "control batch completion saw a variable from before GO");
      const std::string localTables = tableType +
          "CREATE TYPE dbo.Unrelated AS TABLE (line_id int); "
          "DECLARE @correct dbo.LineList; DECLARE @incorrect dbo.Unrelated; DECLARE @scalar int; ";
      const auto call = complete(ms, localTables + "EXEC sys.sp_executesql N'SELECT * FROM @lines', "
          "N'@lines dbo.LineList READONLY', @lines = @|;");
      expect(call, "@correct", CompletionKind::Variable);
      check(!find(call, "@incorrect", CompletionKind::Variable) && !find(call, "@scalar", CompletionKind::Variable),
            "EXECUTE value completion included variables of the wrong type");
      auto type = std::make_shared<const TableDefinition>(TableDefinition{"app", "dbo", "LineList",
          {{"line_id", ValueType::Integer}, {"quantity", ValueType::Decimal}}});
      CatalogObjectDefinition entry{CatalogObjectKind::Type, "app", "dbo", "LineList"};
      entry.sqlServerTableType = type;
      catalog.objects.push_back(std::move(entry));
      auto formal = RoutineFormalParameter{"lines", true, false, true, "dbo.LineList"};
      formal.sqlServerReadOnly = true;
      formal.sqlServerTableType = std::move(type);
      RoutineDefinition procedure{"app", "dbo", "consume_lines", 0, 1, true, false};
      procedure.parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(1, std::move(formal));
      RoutineDefinition function{"app", "dbo", "count_lines", 1, 1, false, false};
      function.parameters = procedure.parameters;
      catalog.routines.push_back(std::move(procedure));
      catalog.routines.push_back(std::move(function));
      const auto slot = complete(ms, "EXEC dbo.consume_lines @li|", &catalog);
      const auto *parameter = find(slot, "@lines", CompletionKind::RoutineParameter);
      check(parameter && parameter->detail.find("dbo.LineList READONLY") != std::string::npos,
            "ordinary procedure parameter completion lost its READONLY table type");
      expect(complete(ms, "DECLARE @correct dbo.LineList; EXEC dbo.consume_lines @lines=@co|;", &catalog),
             "@correct", CompletionKind::Variable);
      expect(complete(ms, "DECLARE @correct dbo.LineList; SELECT dbo.count_lines(@co|);", &catalog),
             "@correct", CompletionKind::Variable);
      expect(complete(ms, "CREATE PROCEDURE dbo.inspect @lines dbo.LineList READ| AS "
                          "BEGIN SELECT 1; END;", &catalog),
             "READONLY", CompletionKind::Keyword);
      expect(complete(ms, "CREATE PROCEDURE dbo.inspect @lines dbo.LineList READONLY AS "
                          "BEGIN SELECT r.qua| FROM @lines r; END;", &catalog),
             "quantity", CompletionKind::Column);
      expect(complete(ms, "CREATE PROCEDURE dbo.inspect @lines dbo.LineList READONLY AS "
                          "BEGIN DECLARE @copies AS dbo.LineList; SELECT r.qua| FROM @copies r; END;", &catalog),
             "quantity", CompletionKind::Column);
      check(!find(complete(ms, "CREATE PROCEDURE dbo.inspect @lines dbo.LineList READONLY AS "
                               "BEGIN UPDATE @lines SET |", &catalog), "quantity", CompletionKind::Column),
            "READONLY table parameter offered as a write target");
      expect(complete(ms, "CREATE PROCEDURE dbo.inspect @lines dbo.LineList READONLY AS "
                          "BEGIN DECLARE @copies AS dbo.LineList; INSERT INTO @copies (|", &catalog),
             "quantity", CompletionKind::Column);
      expect(complete(ms, "CREATE PROCEDURE dbo.inspect @lines dbo.LineList READONLY AS "
                          "BEGIN SELECT * FROM @li|; END;", &catalog),
             "@lines", CompletionKind::Table);
      const auto declarations = complete(ms,
          "EXEC sys.sp_executesql @stmt=N'SELECT @nee|', @params=N'@needed DECIMAL(9,2), @output NVARCHAR(20) OUTPUT';",
          &catalog);
      const auto *bound = find(declarations, "@needed", CompletionKind::Variable);
      check(bound && bound->insertText == "@needed" &&
            bound->detail.find("DECIMAL(9,2)") != std::string::npos,
            "sp_executesql parameter candidate lost its parsed type");
      expect(complete(ms, body + "EXEC sys.sp_executesql N'SELECT @out|', N'@outcome int OUTPUT'; END;", &catalog),
             "@outcome", CompletionKind::Variable);
      check(!find(complete(ms, body +
                  "EXEC sys.sp_executesql N'SELECT @local_v|', N'@needed int'; END;", &catalog),
                  "@local_value", CompletionKind::Variable), "sp_executesql leaked the enclosing procedure's variables");
      expect(complete(ms, "EXEC sys.sp_executesql N'SELECT * FROM public.ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(ms, "EXEC [other].sys.sp_executesql N'SELECT * FROM public.sec|';", &catalog),
             "secret", CompletionKind::Table);
      check(!find(complete(ms, "EXEC [other].sys.sp_executesql N'SELECT * FROM public.ord|';", &catalog),
                  "orders", CompletionKind::Table), "three-part sp_executesql reused the wrong database scope");
      check(complete(ms, "EXEC dbo.sp_executesql N'SELECT * FROM public.ord|';", &catalog).suppressed,
            "non-system procedure with the same name acquired SQL completion");
      check(complete(ms, "EXEC [remote].[app].sys.sp_executesql N'SELECT * FROM public.ord|';", &catalog).suppressed,
            "remote system batch acquired local catalog suggestions");
      check(complete(ms, "EXEC sys.sp_executesql N'SELECT @ids', N'@ids d|bo.ItemList READONLY';", &catalog).suppressed,
            "parameter declaration text used the statement completion mode");
      check(!find(complete(ms, "EXEC sys.sp_executesql N'SELECT @nee|', N'@needed nonsense ..';", &catalog),
                  "@needed", CompletionKind::Variable), "incomplete parameter declarations leaked unbound variables");

    }
    {
      constexpr auto ora = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "OWNED", "ITEMS",
          {{"ID", ValueType::Integer}, {"QUANTITY", ValueType::Integer},
           {"na]'me", ValueType::Integer}}, true, true});
      catalog.routines.push_back({"app", "OWNED", "TOTAL_FOR", 1, 1, false, false});
      catalog.routines.push_back({"app", "OWNED", "PROCESS_ITEM", 1, 1, true, false});
      const std::string block = "DECLARE result_value NUMBER; payload OWNED.ITEMS%ROWTYPE; BEGIN ";
      const auto oracle = [&](std::string sql) { return complete(ora, std::move(sql), &catalog, "OWNED"); };
      expect(oracle(block + "FOR row_data IN (SELECT * FROM OWNED.IT|) LOOP NULL; END LOOP; END;"),
             "ITEMS", CompletionKind::Table);
      expect(oracle(block + "FOR row_data IN (SELECT i.QUA| FROM OWNED.ITEMS i) LOOP NULL; END LOOP; END;"),
             "QUANTITY", CompletionKind::Column);
      expect(oracle(block + "FOR row_data IN (SELECT TOT|(i.ID) FROM OWNED.ITEMS i) LOOP NULL; END LOOP; END;"),
             "TOTAL_FOR", CompletionKind::Function);
      expect(oracle(block + "FOR row_data IN (|) LOOP NULL; END LOOP; END;"),
             "SELECT", CompletionKind::Keyword);
      expect(oracle(block + "FOR row_data IN (SELECT i.*, i.quantity+1 AS expanded_qty FROM OWNED.ITEMS i) LOOP "
                            "result_value := row_data.EXPANDED_Q|; END LOOP; END;"),
             "EXPANDED_QTY", CompletionKind::Column);
      expect(oracle(block + "FOR row_data IN (SELECT i.* FROM OWNED.ITEMS i) LOOP "
                            "row_data.QUANTITY := 4; PROCESS_IT|(row_data.QUANTITY); END LOOP; END;"),
             "PROCESS_ITEM", CompletionKind::Procedure);
      check(!find(oracle(block + "FOR row_data IN (SELECT i.* FROM OWNED.ITEMS i) LOOP NULL; END LOOP; "
                                "result_value := row_data.QUA|; END;"),
                  "QUANTITY", CompletionKind::Column), "Oracle loop record escaped its declared scope");
      expect(oracle(block + "EXECUTE IMMEDIATE q'[SELECT * FROM OWNED.IT|]' INTO payload; END;"),
             "ITEMS", CompletionKind::Table);
      expect(oracle(block + "EXECUTE IMMEDIATE 'SELECT i.QUA| FROM OWNED.ITEMS i' INTO result_value; END;"),
             "QUANTITY", CompletionKind::Column);
      expect(oracle(block + "EXECUTE IMMEDIATE q'[SELECT TOT|(:id) FROM dual]' INTO result_value USING 1; END;"),
             "TOTAL_FOR", CompletionKind::Function);
      expect(oracle(block + "EXECUTE IMMEDIATE q'!BEGIN PROCESS_IT|(:id); END;!' USING 1; END;"),
             "PROCESS_ITEM", CompletionKind::Procedure);
      for (const std::string delimiter : {"é", "界", "😀"}) {
        const auto prefix = block + "EXECUTE IMMEDIATE NQ'" + delimiter + "SELECT i.";
        for (const auto &tail : {std::string{}, delimiter + "' INTO result_value; END;"}) {
          const auto choices = oracle(prefix + "QU| FROM OWNED.ITEMS i" + tail);
          const auto *field = find(choices, "QUANTITY", CompletionKind::Column);
          check(field && field->replacement.begin == prefix.size() && field->replacement.end == prefix.size() + 2,
                "multibyte delimiter shifted a dynamic SQL edit");
        }
      }
      expect(oracle(block + "EXECUTE IMMEDIATE NQ'[SELECT * FROM OWNED.IT|"),
             "ITEMS", CompletionKind::Table);
      expect(oracle(block + "EXECUTE IMMEDIATE N'SELECT * FROM OWNED.IT|' INTO payload; END;"),
             "ITEMS", CompletionKind::Table);
      expect(oracle(block + "EXECUTE IMMEDIATE q'[SELECT * FROM OWNED.IT|"),
             "ITEMS", CompletionKind::Table);
      expect(oracle(block + "EXECUTE IMMEDIATE 'SELECT 1 FROM dual' INTO RESULT_V|; END;"),
             "RESULT_VALUE", CompletionKind::Variable);
      expect(oracle(block + "EXECUTE IMMEDIATE 'BEGIN :val := 1; END;' USING OUT payload.QUA|; END;"),
             "QUANTITY", CompletionKind::Column);
      expect(oracle(block + "EXECUTE IMMEDIATE 'DELETE FROM items RETURNING id INTO :v' "
                            "RETURNING INTO RESULT_V|; END;"), "RESULT_VALUE", CompletionKind::Variable);
      check(oracle(block + "EXECUTE IMMEDIATE 'SELECT * FROM OWNED.IT|' || result_value; END;").suppressed,
            "Oracle concatenation incorrectly parsed as a direct SQL literal");
      check(oracle(block + "result_value := LENGTH(q'[SELECT * FROM OWNED.IT|]'); END;").suppressed,
            "ordinary Oracle alternative quote acquired completion");
      check(!find(oracle(block + "EXECUTE IMMEDIATE q'[SELECT i.\"na|\" FROM OWNED.ITEMS i]' "
                                "INTO result_value; END;"),
                  "na]'me", CompletionKind::Column), "candidate would terminate the alternative quote");
      const auto normal = oracle(block + "EXECUTE IMMEDIATE 'SELECT i.\"na|\" FROM OWNED.ITEMS i' "
                                         "INTO result_value; END;");
      const auto *normalColumn = find(normal, "na]'me", CompletionKind::Column);
      check(normalColumn && normalColumn->insertText == "\"na]''me\"",
            "ordinary Oracle string lost escaped quote in candidate");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      catalog.tables[1].columns.push_back({"lock$body$column", ValueType::Integer});
      catalog.tables[1].columns.push_back({"lock$cmd$column", ValueType::Integer});
      catalog.tables[1].columns.push_back({"名'值", ValueType::Integer});
      const std::string block =
          "CREATE FUNCTION lookup(input_value int) RETURNS SETOF integer LANGUAGE plpgsql AS $body$ "
          "DECLARE result_value int; row_value public.orders%ROWTYPE; BEGIN ";
      const std::string end = " END; $body$;";
      expect(complete(pg, "DO $$ BEGIN PERFORM 1 FROM public.ord|; END $$;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "DO LANGUAGE plpgsql $body$ BEGIN PERFORM o.am| FROM orders o; END $body$;", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "DO $$ BEGIN PERFORM cal|(1); END $$ LANGUAGE plpgsql;", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, "DO $$ BEGIN CALL public.process_or|(1); END $$;", &catalog),
             "process_order", CompletionKind::Procedure);
      expect(complete(pg, "DO $work$ DECLARE v_id int; BEGIN EXECUTE 'SELECT id FROM ord|' INTO v_id; END $work$;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "DO LANGUAGE plpgsql $pending$ BEGIN PERFORM 1 FROM public.ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "CREATE TABLE public.draft(id int); "
                          "DO $pending$ BEGIN PERFORM id FROM public.dra|", &catalog),
             "draft", CompletionKind::Table);
      expect(complete(pg, "CREATE TABLE public.draft(id int); "
                          "CREATE PROCEDURE p() LANGUAGE plpgsql AS $code$ BEGIN PERFORM 1 FROM public.dra|", &catalog),
             "draft", CompletionKind::Table);
      expect(complete(pg, "DO $$ DECLARE v_result int; BEGIN SELECT 1 INTO v_res|; END $$;", &catalog),
             "v_result", CompletionKind::Variable);
      check(complete(pg, "DO $$ BEGIN PERFORM 'SELECT * FROM ord|'; END $$;", &catalog).suppressed,
            "ordinary string inside a DO block acquired SQL completion");
      expect(complete(pg, block + "EXECUTE 'SELECT * FROM public.ord|';" + end, &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, block + "EXECUTE E'SELECT o.am| FROM public.orders o' INTO result_value;" + end, &catalog),
             "amount", CompletionKind::Column);
      const auto continuedSql = block + "EXECUTE E'S\\x45LECT o.' -- retain this comment\n"
          "'am| FROM public.orders o' INTO result_value;" + end;
      const auto continued = complete(pg, continuedSql, &catalog);
      expect(continued, "amount", CompletionKind::Column);
      const auto *continuedColumn = find(continued, "amount", CompletionKind::Column);
      check(continuedColumn && continuedColumn->replacement.begin == continuedSql.find("'am|") + 1 &&
                continuedColumn->replacement.end == continuedSql.find('|'),
            "PostgreSQL completion did not preserve the continuation and its comment");
      expect(complete(pg, block + "EXECUTE $cmd$SELECT cal| FROM public.orders$cmd$;" + end, &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, block + "RETURN QUERY EXECUTE $cmd$SELECT o.am| FROM orders o$cmd$;" + end, &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, block + "EXECUTE $cmd$CALL process_or|($1)$cmd$ USING input_value;" + end, &catalog),
             "process_order", CompletionKind::Procedure);
      expect(complete(pg, block + "EXECUTE 'SELECT $1' INTO STRICT result_v| USING input_value;" + end, &catalog),
             "result_value", CompletionKind::Variable);
      expect(complete(pg, block + "EXECUTE 'SELECT $1' USING input_v| INTO result_value;" + end, &catalog),
             "input_value", CompletionKind::Variable);
      expect(complete(pg, block + "EXECUTE 'SELECT $1' INTO row_value.am| USING input_value;" + end, &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, block + "EXECUTE 'SELECT * FROM public.ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, block + "EXECUTE 'SELECT * FROM public.ord| $body$;", &catalog),
             "orders", CompletionKind::Table);
      check(complete(pg, block + "EXECUTE 'SELECT * FROM public.ord|' || input_value;" + end, &catalog).suppressed,
            "composed command incorrectly acquired static SQL completion");
      check(complete(pg, block + "PERFORM 'SELECT * FROM public.ord|';" + end, &catalog).suppressed,
            "ordinary PostgreSQL text incorrectly acquired SQL completion");
      check(!find(complete(pg, block + "EXECUTE 'SELECT input_v|';" + end, &catalog), "input_value",
                  CompletionKind::Variable), "runtime SQL acquired an enclosing PL/pgSQL variable");
      expect(complete(pg,
          "DO $$ DECLARE item record; BEGIN FOR item IN SELECT * FROM public.ord| LOOP NULL; END LOOP; END $$;",
          &catalog), "orders", CompletionKind::Table);
      expect(complete(pg,
          "DO $$ DECLARE item record; BEGIN FOR item IN SELECT o.am| FROM orders o LOOP NULL; END LOOP; END $$;",
          &catalog), "amount", CompletionKind::Column);
      expect(complete(pg,
          "DO $$ DECLARE item record; BEGIN FOR item IN SELECT calc|(o.id) FROM orders o LOOP NULL; END LOOP; END $$;",
          &catalog), "calculate", CompletionKind::Function);
      expect(complete(pg,
          "DO $$ DECLARE item record; BEGIN FOR item IN | LOOP NULL; END LOOP; END $$;",
          &catalog), "SELECT", CompletionKind::Keyword);
      expect(complete(pg, "DO $$ DECLARE item record; BEGIN FOR item IN "
          "SELECT o.*, 1 AS report_count FROM orders o LOOP PERFORM item.report_c|; END LOOP; END $$;",
          &catalog), "report_count", CompletionKind::Column);
      expect(complete(pg, "DO $$ DECLARE item record; BEGIN FOR item IN "
          "UPDATE orders SET amount=0 RETURNING user_id AS target_user LOOP PERFORM item.target_u|; END LOOP; END $$;",
          &catalog), "target_user", CompletionKind::Column);
      check(!find(complete(pg, "DO $$ DECLARE item record; BEGIN FOR item IN "
          "SELECT 1 AS report_count LOOP NULL; END LOOP; PERFORM item.report_c|; END $$;", &catalog),
          "report_count", CompletionKind::Column), "loop-specific record shape leaked past a possibly empty loop");
      check(!find(complete(pg, "DO $$ DECLARE item record; BEGIN FOR item IN SELECT 1 AS report_count LOOP "
          "SELECT 2 AS replacement INTO item; PERFORM item.report_c|; END LOOP; END $$;", &catalog),
          "report_count", CompletionKind::Column), "record reassignment left contradictory loop fields");
      expect(complete(pg, "DO $$ DECLARE item record; BEGIN "
          "FOR item IN EXECUTE 'SELECT * FROM public.ord|' LOOP NULL; END LOOP; END $$;", &catalog),
          "orders", CompletionKind::Table);
      expect(complete(pg, "DO $$ DECLARE item record; BEGIN "
          "FOR item IN EXECUTE $cmd$SELECT u.na| FROM users u WHERE id=$1$cmd$ USING 1 "
          "LOOP NULL; END LOOP; END $$;", &catalog), "name", CompletionKind::Column);
      expect(complete(pg, "DO $$ DECLARE item record; search_id int; BEGIN "
          "FOR item IN EXECUTE 'SELECT * FROM users WHERE id=$1' USING search_i| "
          "LOOP NULL; END LOOP; END $$;", &catalog), "search_id", CompletionKind::Variable);
      expect(complete(pg, "DO $$ DECLARE item record; BEGIN "
          "FOR item IN EXECUTE 'SELECT amount AS distinct_amount FROM orders WHERE id=$1' USING 1 LOOP "
          "PERFORM item.distinct_a|; END LOOP; END $$;", &catalog), "distinct_amount", CompletionKind::Column);
      expect(complete(pg, "DO $$ DECLARE item record; BEGIN "
          "FOR item IN | LOOP NULL; END LOOP; END $$;", &catalog), "EXECUTE", CompletionKind::Keyword);
      check(!find(complete(pg, "DO $$ DECLARE item record; command text; BEGIN "
          "FOR item IN EXECUTE command LOOP PERFORM item.am|; END LOOP; END $$;", &catalog),
          "amount", CompletionKind::Column), "computed SQL fabricated a row shape");
      const auto collision = complete(pg, block +
          "EXECUTE $cmd$SELECT o.lock| FROM public.orders o$cmd$;" + end, &catalog);
      check(!find(collision, "lock$body$column", CompletionKind::Column) &&
            !find(collision, "lock$cmd$column", CompletionKind::Column),
            "candidate could terminate the surrounding PostgreSQL dollar quote");
      const auto quoted = complete(pg, block +
          "EXECUTE E'SELECT ''前缀'', o.\"名|\" FROM public.orders o';" + end, &catalog);
      const auto *candidate = find(quoted, "名'值", CompletionKind::Column);
      check(candidate && candidate->insertText == "\"名''值\"" &&
            candidate->cursor == candidate->insertText.size(),
            "PostgreSQL SQL string completion lost the escape or caret");
    }
    {
      auto catalog = fixture();
      for (auto &table : catalog.tables) table.schema.clear();
      for (auto &routine : catalog.routines) routine.schema.clear();
      catalog.tables[0].columns.push_back({"名'字", ValueType::String});
      catalog.tables[0].columns.push_back({"path\\part", ValueType::String});
      for (auto dialect : {my, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
        expect(complete(dialect, "PREPARE lookup FROM 'SELECT * FROM ord|';", &catalog, ""),
               "orders", CompletionKind::Table);
        expect(complete(dialect, "PREPARE lookup FROM 'SELECT u.na| FROM users u';", &catalog, ""),
               "name", CompletionKind::Column);
        expect(complete(dialect, "PREPARE lookup FROM \"SELECT cal| FROM orders\";", &catalog, ""),
               "calculate", CompletionKind::Function);
        expect(complete(dialect, "PREPARE lookup FROM 'SELECT * FROM ord|", &catalog, ""),
               "orders", CompletionKind::Table);
        check(complete(dialect, "SELECT 'SELECT * FROM ord|';", &catalog, "").suppressed,
              "ordinary string opened SQL completion");
        check(complete(dialect, "PREPARE lookup FROM 'SELECT ''ord|''';", &catalog, "").suppressed,
              "nested SQL string opened its own SQL completion");
        check(complete(dialect, "PREPARE lookup FROM 'SELECT ''%\\|_ord''';", &catalog, "").suppressed,
              "completion opened inside a retained LIKE escape");
      }
      auto apply = [&](std::string marked, const std::string &label, std::string expected,
                       CompletionOptions options = {}) {
        auto cursor = marked.find('|');
        check(cursor != std::string::npos, "missing test cursor");
        marked.erase(cursor, 1);
        const auto result = completeSql(my, marked, cursor, &catalog, {"app", "", my}, options);
        const auto *candidate = find(result, label, CompletionKind::Column);
        check(candidate && candidate->replacement.end <= marked.size(),
              "missing escaped SQL literal column candidate for " + marked);
        check(candidate->cursor == candidate->insertText.size() && !candidate->selection,
              "escaped literal candidate has an invalid caret");
        marked.replace(candidate->replacement.begin,
                       candidate->replacement.end - candidate->replacement.begin,
                       candidate->insertText);
        check(marked == expected, "embedded SQL edit corrupted the surrounding literal: " + marked);
      };
      apply("PREPARE s FROM 'SELECT ''前缀'', u.`名|` FROM users u';", "名'字",
            "PREPARE s FROM 'SELECT ''前缀'', u.`名''字` FROM users u';");
      apply("PREPARE s FROM 'SELECT ''\\n'', u.pa| FROM users u';", "path\\part",
            "PREPARE s FROM 'SELECT ''\\n'', u.`path\\\\part` FROM users u';");
      CompletionOptions noEscapes;
      noEscapes.language.mysqlNoBackslashEscapes = true;
      apply("PREPARE s FROM 'SELECT u.pa| FROM users u';", "path\\part",
            "PREPARE s FROM 'SELECT u.`path\\part` FROM users u';", noEscapes);
      expect(complete(my, "CREATE TABLE draft(id INT); PREPARE s FROM 'SELECT * FROM dr|", &catalog, ""),
             "draft", CompletionKind::Table);
      for (auto dialect : {my, Dialect::MariaDB}) {
        const std::string procedure =
            "DELIMITER $$\nCREATE PROCEDURE p(IN local_name INT) BEGIN IF local_name > 0 THEN ";
        expect(complete(dialect, procedure +
                    "PREPARE s FROM 'SELECT u.na| FROM users u'; END IF; END$$\nDELIMITER ;",
                        &catalog, ""), "name", CompletionKind::Column);
        expect(complete(dialect, procedure + "PREPARE s FROM 'SELECT * FROM ord|", &catalog, ""),
               "orders", CompletionKind::Table);
        check(!find(complete(dialect, procedure +
                            "PREPARE s FROM 'SELECT local_n|'; END IF; END$$\nDELIMITER ;",
                            &catalog, ""), "local_name", CompletionKind::RoutineParameter),
              "prepared SQL saw the outer routine parameter");
        check(complete(dialect,
              "CREATE FUNCTION f() RETURNS INT BEGIN PREPARE s FROM 'SELECT * FROM ord|'; RETURN 1; END;",
              &catalog, "").suppressed, "stored function exposed illegal PREPARE SQL");
      }
    }
    for (const auto dialect:{my,Dialect::MariaDB}) {
      const std::string body="CREATE PROCEDURE p() BEGIN PREPARE recent_handle FROM 'SELECT 1'; ";
      expect(complete(dialect,body+"EXECUTE rec|; END;"),"recent_handle",CompletionKind::PreparedStatement);
      expect(complete(dialect,body+"DEALLOCATE PREPARE |; END;"),"recent_handle",CompletionKind::PreparedStatement);
      expect(complete(dialect,body+"EXECUTE recent_handle US|; END;"),"USING",CompletionKind::Keyword);
      expect(complete(dialect,"CREATE PROCEDURE p() BEGIN PREPARE test_handle FR|; END;"),"FROM",CompletionKind::Keyword);
      check(!find(complete(dialect,body+"DROP PREPARE recent_handle; EXECUTE |; END;"),
                  "recent_handle",CompletionKind::PreparedStatement),"released prepared handle suggested");
      check(!find(complete(dialect,"CREATE FUNCTION f() RETURNS INT BEGIN PRE|; RETURN 1; END;"),
                  "PREPARE",CompletionKind::Keyword),"stored function offered dynamic PREPARE");
      expect(complete(dialect,"CREATE AG|"),"AGGREGATE FUNCTION",CompletionKind::Keyword);
      expect(complete(dialect,"CREATE AGGREGATE FU|"),"FUNCTION",CompletionKind::Keyword);
      expect(complete(dialect,"CREATE FUNCTION loader RET|"),"RETURNS",CompletionKind::Keyword);
      expect(complete(dialect,"CREATE FUNCTION loader RETURNS IN|"),"INTEGER",CompletionKind::Keyword);
      expect(complete(dialect,"CREATE AGGREGATE FUNCTION IF NOT EXISTS load_it RETURNS DECIMAL SON|"),
             "SONAME",CompletionKind::Keyword);
      check(!find(complete(dialect,"CREATE FUNCTION f() RETURNS INT SO|"),"SONAME",CompletionKind::Keyword),
            "SONAME offered for a stored function");
    }
    expect(complete(Dialect::MariaDB,"CREATE OR REPLACE AGGREGATE FUNCTION loader RETURNS REAL S|"),
           "SONAME",CompletionKind::Keyword);
    check(!find(complete(Dialect::TiDB,"CREATE FUNCTION loader RETURNS REAL S|"),"SONAME",CompletionKind::Keyword),
          "TiDB offered loadable-function keywords");
    {
      MemoryCatalog indexCatalog;
      TableDefinition indexed;
      indexed.database="app";
      indexed.schema="public";
      indexed.name="index_source";
      indexed.columns={{"account_id",ValueType::Integer},{"display_name",ValueType::String},
                       {"other_name",ValueType::String}};
      indexCatalog.tables.push_back(indexed);
      indexed.name="INDEX_SOURCE";
      indexed.columns={{"ACCOUNT_ID",ValueType::Integer},{"DISPLAY_NAME",ValueType::String}};
      MemoryCatalog oracleCatalog;
      oracleCatalog.tables.push_back(indexed);
      expect(complete(my, "SHOW WARN|"), "WARNINGS", CompletionKind::Keyword);
      expect(complete(my, "SHOW WARNINGS LI|"), "LIMIT", CompletionKind::Keyword);
      expect(complete(my, "SHOW COUNT(*) ER|"), "ERRORS", CompletionKind::Keyword);
      expect(complete(my, "SIGN|"), "SIGNAL", CompletionKind::Keyword);
      expect(complete(my, "SIGNAL SQLST|"), "SQLSTATE", CompletionKind::Keyword);
      expect(complete(my, "SIGNAL SQLSTATE '45000' SET MESS|"), "MESSAGE_TEXT", CompletionKind::Keyword);
      expect(complete(my, "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'problem', MYSQL_|"),
             "MYSQL_ERRNO", CompletionKind::Keyword);
      check(!find(complete(my, "SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'problem', MESS|"),
                  "MESSAGE_TEXT", CompletionKind::Keyword), "standalone SIGNAL suggested a used diagnostic field");
      const std::string create = "CREATE TABLE activity (account_id NUMBER, observed_on DATE) ";
      expect(complete(Dialect::Oracle, create + "PARTI|"), "PARTITION BY", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, create + "PARTITION BY RA|"), "RANGE", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, create + "PARTITION BY RANGE (observ|)"), "OBSERVED_ON", CompletionKind::Column);
      expect(complete(Dialect::Oracle, create + "PARTITION BY RANGE (observed_on) INTE|"), "INTERVAL", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, create + "PARTITION BY RANGE (observed_on) SUBPARTITION BY HASH (acc|)"),
             "ACCOUNT_ID", CompletionKind::Column);
      expect(complete(Dialect::Oracle, "ALTER TABLE activity SPL|"), "SPLIT PARTITION", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, "ALTER TABLE activity SPLIT PARTITION p_old I|"), "INTO", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, "ALTER TABLE activity EXCHANGE PARTITION p_old W|"), "WITH TABLE", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, "ALTER TABLE activity EXCHANGE PARTITION p_old WITH TABLE ind|",
                      &oracleCatalog), "INDEX_SOURCE", CompletionKind::Table);
      const std::string domain = "CREATE INDEX idx ON index_source (display_name) ";
      expect(complete(Dialect::Oracle, domain + "INDEXT|", &oracleCatalog), "INDEXTYPE IS", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, domain + "INDEXTYPE IS CTXSYS.CON|", &oracleCatalog), "CONTEXT", CompletionKind::Type);
      expect(complete(Dialect::Oracle, domain + "INDEXTYPE IS CTXSYS.CONTEXT FILTER BY ACC|", &oracleCatalog),
             "ACCOUNT_ID", CompletionKind::Column);
      for (const auto &[dialect,prefix]:std::vector<std::pair<Dialect,std::string>>{
          {my,"CREATE INDEX idx ON index_source ("},
          {pg,"CREATE UNIQUE INDEX idx ON index_source USING btree ("},
          {Dialect::Oracle,"CREATE INDEX idx ON index_source ("},
          {Dialect::SQLServer,"CREATE INDEX idx ON index_source ("}}) {
        const auto *catalog=dialect==Dialect::Oracle?&oracleCatalog:&indexCatalog;
        const auto fields=complete(dialect,prefix+"|",catalog);
        expect(fields,dialect==Dialect::Oracle?"ACCOUNT_ID":"account_id",CompletionKind::Column);
        const auto remaining=complete(dialect,prefix+"account_id DESC, |",catalog);
        expect(remaining,dialect==Dialect::Oracle?"DISPLAY_NAME":"display_name",CompletionKind::Column);
        check(!find(remaining,dialect==Dialect::Oracle?"ACCOUNT_ID":"account_id",CompletionKind::Column),
              "used column suggested again for a standalone index");
      }
      expect(complete(my,"CREATE TABLE scratch (short_id INT,nickname VARCHAR(40)); "
                         "CREATE INDEX idx ON scratch (nick|"),
             "nickname",CompletionKind::Column);
      check(!find(complete(my,"CREATE INDEX idx ON missing_table (|",&indexCatalog),
                  "account_id",CompletionKind::Column),"standalone index leaked another table's columns");
      for (const auto dialect:{pg,Dialect::SQLServer}) {
        const std::string include=dialect==Dialect::SQLServer?
            "CREATE INDEX idx ON [public].index_source (account_id DESC) INCLUDE (":
            "CREATE INDEX idx ON public.index_source (account_id DESC) INCLUDE (";
        expect(complete(dialect,"CREATE INDEX idx ON index_source (account_id) INC|",&indexCatalog),
               "INCLUDE",CompletionKind::Keyword);
        const auto fields=complete(dialect,include+"|",&indexCatalog);
        expect(fields,"display_name",CompletionKind::Column);
        check(!find(fields,"account_id",CompletionKind::Column),"index key repeated in INCLUDE");
        const auto remaining=complete(dialect,include+"display_name, |",&indexCatalog);
        expect(remaining,"other_name",CompletionKind::Column);
        check(!find(remaining,"display_name",CompletionKind::Column),"already included column suggested");
        const auto predicate=complete(dialect,include+"display_name) |",&indexCatalog);
        expect(predicate,"WHERE",CompletionKind::Keyword);
        check(!find(predicate,"INCLUDE",CompletionKind::Keyword),"duplicate INCLUDE clause suggested");
      }
      const auto expression=complete(pg,"CREATE INDEX idx ON index_source (LOWER(display_name)) INCLUDE (di|",
                                     &indexCatalog);
      expect(expression,"display_name",CompletionKind::Column);
    }
    expect(complete(pg,"SELECT * FROM pg_catalog.unnest(CAST('{1}' AS integer[])) W|"),
           "WITH ORDINALITY",CompletionKind::Keyword);
    expect(complete(pg,"SELECT * FROM gen|"),"generate_series",CompletionKind::Function);
    expect(complete(pg,"SELECT * FROM pg_catalog.gen|"),"generate_series",CompletionKind::Function);
    expect(complete(pg,"SELECT * FROM pg_catalog.generate_series(1,3) W|"),
           "WITH ORDINALITY",CompletionKind::Keyword);
    expect(complete(pg,"SELECT * FROM (VALUES (1)) a, pg_catalog.generate_series(1,3) WITH OR|"),
           "ORDINALITY",CompletionKind::Keyword);
    expect(complete(pg,"SELECT g.ord| FROM generate_series(1,3) WITH ORDINALITY AS g(v,ord)"),
           "ord",CompletionKind::Column);
    check(!find(complete(pg,"SELECT 1,generate_series(1,3) W|"),"WITH ORDINALITY",CompletionKind::Keyword),
          "ordinality completion leaked into a scalar projection");
    expect(complete(pg,"SELECT ARR|"),"ARRAY",CompletionKind::Keyword);
    {
      const auto catalog=fixture();
      expect(complete(pg,"SELECT ARRAY[id,na|] FROM public.users",&catalog),"name",CompletionKind::Column);
      expect(complete(pg,"SELECT ARRAY[[id,na| FROM public.users",&catalog),"name",CompletionKind::Column);
      expect(complete(pg,"SELECT ARRAY (SE|",&catalog),"SELECT",CompletionKind::Keyword);
      expect(complete(pg,"SELECT ARRAY(SELECT na| FROM public.users)",&catalog),"name",CompletionKind::Column);
      expect(complete(pg,"SELECT (ARRAY[1,2])[i| FROM public.users",&catalog),"id",CompletionKind::Column);
      expect(complete(pg,"SELECT (ARRAY[1,2])[:i|] FROM public.users",&catalog),"id",CompletionKind::Column);
      expect(complete(pg,"SELECT id = ANY(ARR| FROM public.users",&catalog),"ARRAY",CompletionKind::Keyword);
      expect(complete(pg,"SELECT id = ANY(ARRAY[i| FROM public.users",&catalog),"id",CompletionKind::Column);
      expect(complete(pg,"SELECT id <> ALL(ARRAY[i|]) FROM public.users",&catalog),"id",CompletionKind::Column);
    }
    {
      MemoryCatalog catalog;
      SqlType integer;
      integer.family=TypeFamily::Integer;
      integer.bits=32;
      integer.unsignedInteger=false;
      auto array=integer;
      array.arrayDimensions=1;
      catalog.tables.push_back({"app","public","samples",{
          {"sample_index",ValueType::Integer,std::make_shared<const SqlType>(integer)},
          {"values_array",ValueType::Unknown,std::make_shared<const SqlType>(array)}
      }});
      expect(complete(pg,"UPDATE public.samples SET values_array[samplei|",&catalog),
             "sample_index",CompletionKind::Column);
      expect(complete(pg,"UPDATE public.samples SET values_array[d.po| FROM (VALUES (1,2)) d(position,amount)",
                      &catalog),"position",CompletionKind::Column);
      expect(complete(pg,"UPDATE public.samples SET values_array[d.po|] = d.amount "
                         "FROM (VALUES (1,2)) d(position,amount)",&catalog),"position",CompletionKind::Column);
      expect(complete(pg,"UPDATE public.samples SET values_array[1]=9, values_a|",&catalog),
             "values_array",CompletionKind::Column);
    }
    expect(complete(pg,"SELECT * FROM users CROSS JOIN LATERAL unnest(users.items) WITH OR|"),
           "ORDINALITY",CompletionKind::Keyword);
    check(!find(complete(pg,"SELECT unnest(CAST('{1}' AS integer[])) W|"),
                "WITH ORDINALITY",CompletionKind::Keyword),
          "ordinality suggested for a scalar projection");
    expect(complete(pg,"SELECT * FROM utils.unnest(CAST('{1}' AS integer[])) WITH OR|"),
           "ORDINALITY",CompletionKind::Keyword);
    expect(complete(pg,"SELECT u.po| FROM pg_catalog.unnest(CAST('{1}' AS integer[])) "
                       "WITH ORDINALITY AS u(element, position);"),"position",CompletionKind::Column);
    expect(complete(pg,"SELECT u.ord| FROM pg_catalog.unnest(CAST('{1}' AS integer[])) "
                       "WITH ORDINALITY AS u(element);"),"ordinality",CompletionKind::Column);
    check(!find(complete(pg,"SELECT u.ord| FROM pg_catalog.unnest(CAST('{1}' AS integer[])) "
                           "WITH ORDINALITY AS u(element, pos);"),"ordinality",CompletionKind::Column),
          "renamed ordinal column suggested under its default name");
    {
      constexpr auto sqlite = Dialect::SQLite;
      const auto rows = complete(sqlite, "SELECT * FROM json_e|");
      expect(rows, "json_each", CompletionKind::Function);
      check(find(rows, "json_each", CompletionKind::Function)->insertText == "json_each()",
            "SQLite JSON walker did not insert an invocation");
      expect(complete(sqlite, "SELECT * FROM main.json_t|"), "json_tree", CompletionKind::Function);
      expect(complete(sqlite, "SELECT j.fullk| FROM json_tree('[1,2]') AS j;"),
             "fullkey", CompletionKind::Column);
      expect(complete(sqlite, "SELECT j.ro| FROM json_each AS j WHERE j.json='[1]';"),
             "root", CompletionKind::Column);
      expect(complete(sqlite, "WITH d AS (SELECT '[1,2]' AS payload) "
                             "SELECT * FROM d, json_each(d.pay|"), "payload", CompletionKind::Column);
      expect(complete(sqlite, "SELECT * FROM json_each('[1]', |"), "'$'", CompletionKind::Keyword);
      CompletionOptions old;
      old.language.sqliteBinaryJsonWalk = false;
      const std::string from = "SELECT * FROM json";
      auto textOnly = completeSql(sqlite, from, from.size(), nullptr, {}, old);
      check(find(textOnly, "json_each", CompletionKind::Function) &&
            !find(textOnly, "jsonb_each", CompletionKind::Function),
            "SQLite completion ignored actual JSON module availability");
    }
    {
      constexpr auto ti = Dialect::TiDB;
      auto catalog = fixture();
      expect(complete(ti, "SELECT * FROM orders AS O AS O|", &catalog), "OF TIMESTAMP", CompletionKind::Keyword);
      expect(complete(ti, "SELECT * FROM orders AS OF TIM|", &catalog), "TIMESTAMP", CompletionKind::Keyword);
      expect(complete(ti, "SELECT * FROM orders AS OF TIMESTAMP N|", &catalog), "NOW", CompletionKind::Function);
      const auto value = complete(ti, "SELECT * FROM orders AS OF TIMESTAMP |", &catalog);
      expect(value, "TIDB_BOUNDED_STALENESS", CompletionKind::Function);
      check(!find(value, "amount", CompletionKind::Column), "TiDB snapshot expression suggested a row column");
      expect(complete(ti, "EXPLAIN AN|", &catalog), "ANALYZE", CompletionKind::Keyword);
      expect(complete(ti, "EXPLAIN ANALYZE F|", &catalog), "FORMAT", CompletionKind::Keyword);
      const auto modes = complete(ti, "EXPLAIN FORMAT = |", &catalog);
      expect(modes, "TIDB_JSON", CompletionKind::Keyword);
      check(!find(modes, "JSON", CompletionKind::Keyword), "TiDB suggested unavailable JSON format");
      expect(complete(ti, "DESC FORMAT=ROW FOR CON|", &catalog), "CONNECTION", CompletionKind::Keyword);
      expect(complete(ti, "EXPLAIN ANALYZE SELECT o.am| FROM orders o", &catalog), "amount", CompletionKind::Column);
      expect(complete(ti, "RECO|", &catalog), "RECOMMEND INDEX", CompletionKind::Keyword);
      expect(complete(ti, "RECOMMEND IN|", &catalog), "INDEX", CompletionKind::Keyword);
      expect(complete(ti, "RECOMMEND INDEX |", &catalog), "RUN", CompletionKind::Keyword);
      expect(complete(ti, "RECOMMEND INDEX RUN F|", &catalog), "FOR", CompletionKind::Keyword);
      expect(complete(ti, "RECOMMEND INDEX SET max_i|", &catalog), "max_index_columns", CompletionKind::Keyword);
      expect(complete(ti, "RECOMMEND INDEX RUN WITH timeout=|", &catalog), "30s", CompletionKind::Snippet);
      expect(complete(ti, "RECOMMEND INDEX RUN FOR 'SELECT o.am| FROM orders o';", &catalog), "amount", CompletionKind::Column);
      expect(complete(ti, "RECOMMEND INDEX RUN FOR 'SELECT * FROM ord|", &catalog), "orders", CompletionKind::Table);
      expect(complete(ti, "START TRANSACTION READ ONLY AS OF TIM|", &catalog), "TIMESTAMP", CompletionKind::Keyword);
      expect(complete(ti, "SET TRANSACTION R|", &catalog), "READ ONLY AS OF TIMESTAMP", CompletionKind::Keyword);
      expect(complete(ti, "SET SESSION TRANSACTION READ ON|", &catalog), "ONLY AS OF TIMESTAMP", CompletionKind::Keyword);
      expect(complete(ti, "SET TRANSACTION READ ONLY AS OF TIMESTAMP N|", &catalog), "NOW", CompletionKind::Function);
    }
    {
      constexpr auto ora = Dialect::Oracle;
      CompletionOptions modern;
      modern.language.oracleMajor = 23;
      MemoryCatalog catalog;
      catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
      const NameResolutionContext names{"APP", "PUBLIC", ora};
      const auto at = [&](std::string sql, const CompletionOptions &language) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        return completeSql(ora, sql, cursor, &catalog, names, language);
      };
      const std::string group = "SELECT x + 1 AS BUCKET, COUNT(*) AS FOUND FROM sales GROUP BY BU|";
      expect(at(group, modern), "BUCKET", CompletionKind::Column);
      expect(at("SELECT x + 1 AS BUCKET, COUNT(*) AS FOUND FROM sales GROUP BY ROLLUP(BU|)", modern),
             "BUCKET", CompletionKind::Column);
      expect(at("SELECT x AS BUCKET, COUNT(*) AS FOUND FROM sales GROUP BY BUCKET HAVING COALESCE(FO|,0)>1", modern),
             "FOUND", CompletionKind::Column);
      check(!find(at("SELECT x AS BUCKET, COUNT(*) AS FOUND FROM sales GROUP BY FO|", modern), "FOUND", CompletionKind::Column),
            "Oracle recommended an aggregate alias as a grouping key");
      auto legacy = modern;
      legacy.language.oracleMajor = 19;
      check(!find(at(group, legacy), "BUCKET", CompletionKind::Column), "Oracle 19c offered a 23ai grouping alias");
      modern.language.oracleReleaseUpdate = 26;
      const std::string positions = "SELECT x+1 AS BUCKET, COUNT(*) AS FOUND FROM sales GROUP BY |";
      expect(at(positions, modern), "ALL", CompletionKind::Keyword);
      check(!find(at(positions, legacy), "ALL", CompletionKind::Keyword), "Oracle 19c offered GROUP BY ALL");
      expect(at("ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE; " + positions, modern), "1", CompletionKind::Keyword);
      check(!find(at("ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE; " + positions, modern),
                  "2", CompletionKind::Keyword), "Oracle proposed an ordinal for an aggregate");
      check(!find(at(positions, modern), "1", CompletionKind::Keyword),
            "Oracle offered unsupported positions before GROUP_BY_POSITION_ENABLED");
      expect(at("ALTER SESSION SET GROUP_BY_POSITION_ENABLED = TR|", modern), "TRUE", CompletionKind::Keyword);
    }
    {
      constexpr auto ss = Dialect::SQLServer;
      CompletionOptions current;
      current.language.sqlServerMajor = 16;
      current.language.sqlServerCompatibilityLevel = 110;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "dbo", "orders", {{"amount", ValueType::Integer}, {"region", ValueType::String}}});
      const auto at = [&](std::string sql, const CompletionOptions &language) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        return completeSql(ss, sql, cursor, &catalog, {"app", "dbo", ss}, language);
      };
      auto legacyEngine = current;
      legacyEngine.language.sqlServerMajor = 15;
      expect(at("SELECT ISN|", legacyEngine), "ISNULL", CompletionKind::Function);
      expect(at("SELECT II|", legacyEngine), "IIF", CompletionKind::Function);
      auto beforeIif = legacyEngine;
      beforeIif.language.sqlServerMajor = 10;
      check(!find(at("SELECT II|", beforeIif), "IIF", CompletionKind::Function), "IIF before SQL Server 2012");
      auto currentExtreme = legacyEngine;
      currentExtreme.language.sqlServerMajor = 16;
      expect(at("SELECT GREATE|", currentExtreme), "GREATEST", CompletionKind::Function);
      expect(at("SELECT LEAS|", currentExtreme), "LEAST", CompletionKind::Function);
      check(!find(at("SELECT LEAS|", legacyEngine), "LEAST", CompletionKind::Function), "LEAST before SQL Server 2022");
      expect(at("SELECT CHOO|", legacyEngine), "CHOOSE", CompletionKind::Function);
      expect(at("SELECT CHOOSE(2, o.re|, NULL) FROM orders o", legacyEngine), "region", CompletionKind::Column);
      check(!find(at("SELECT CHOO|", beforeIif), "CHOOSE", CompletionKind::Function), "CHOOSE before SQL Server 2012");
      check(!find(at("SELECT dbo.CHOO|", legacyEngine), "CHOOSE", CompletionKind::Function), "qualified CHOOSE offered");
      expect(at("SELECT STRING_AG|", legacyEngine), "STRING_AGG", CompletionKind::Function);
      expect(at("SELECT STRING_AGG(amount, ',') W| FROM orders", legacyEngine), "WITHIN GROUP", CompletionKind::Keyword);
      expect(at("SELECT STRING_AGG(amount, ',') WITHIN GROUP (ORDER BY o.re|) FROM orders o", legacyEngine),
             "region", CompletionKind::Column);
      auto limitedAgg = legacyEngine;
      limitedAgg.language.sqlServerCompatibilityLevel = 100;
      expect(at("SELECT STRING_AG|", limitedAgg), "STRING_AGG", CompletionKind::Function);
      check(!find(at("SELECT STRING_AGG(amount, ',') W| FROM orders", limitedAgg),
                  "WITHIN GROUP", CompletionKind::Keyword), "SQL Server STRING_AGG offered unsupported sort syntax");
      limitedAgg.language.sqlServerMajor = 13;
      check(!find(at("SELECT STRING_AG|", limitedAgg), "STRING_AGG", CompletionKind::Function),
            "SQL Server 2016 offered unsupported STRING_AGG");
      const auto exact = at("SELECT PERCENTILE_C|", legacyEngine);
      const auto *snippet = find(exact, "PERCENTILE_CONT", CompletionKind::Function);
      check(snippet && snippet->insertText.find("OVER ()") != std::string::npos,
            "SQL Server analytic percentile snippet omitted OVER");
      expect(at("SELECT PERCENTILE_DISC(|)", legacyEngine), "0.5", CompletionKind::Snippet);
      expect(at("SELECT PERCENTILE_DISC(0.5) W|", legacyEngine), "WITHIN GROUP", CompletionKind::Keyword);
      expect(at("SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY amount) OV| FROM orders", legacyEngine),
             "OVER", CompletionKind::Keyword);
      expect(at("SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY amount) OVER (PAR|) FROM orders", legacyEngine),
             "PARTITION BY", CompletionKind::Keyword);
      expect(at("SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY amount) OVER (PARTITION BY o.re|) FROM orders o", legacyEngine),
             "region", CompletionKind::Column);
      const auto partition = at("SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY amount) OVER (|) FROM orders", legacyEngine);
      check(!find(partition, "ORDER BY", CompletionKind::Keyword), "SQL Server percentile window offered a second ORDER BY");
      expect(at("SELECT APPROX_PERCENTILE_C|", current), "APPROX_PERCENTILE_CONT", CompletionKind::Function);
      expect(at("SELECT APPROX_PERCENTILE_DISC(|)", current), "0.5", CompletionKind::Snippet);
      expect(at("SELECT APPROX_PERCENTILE_DISC(0.5) W|", current), "WITHIN GROUP", CompletionKind::Keyword);
      expect(at("SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORD|", current), "ORDER BY", CompletionKind::Keyword);
      expect(at("SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY o.am|) FROM orders o", current),
             "amount", CompletionKind::Column);
      auto old = current;
      old.language.sqlServerCompatibilityLevel = 100;
      check(!find(at("SELECT APPROX_PERCENTILE_C|", old), "APPROX_PERCENTILE_CONT", CompletionKind::Function),
            "SQL Server suggested WITHIN GROUP below compatibility level 110");
    }
}
