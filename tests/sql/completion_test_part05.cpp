#include "quesail/sql/compiler/compiler.hpp"
#include "completion_test_common.hpp"

void runCompletionSuitePart05() {
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      expect(complete(pg, "DECLARE page_rows NO SCROLL CURSOR FOR SELECT * FROM ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "DECLARE page_rows CURSOR FOR SELECT o.am| FROM orders o", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "EXPLAIN (COSTS OFF) DECLARE page_rows CURSOR FOR SELECT calc| FROM orders", &catalog),
             "calculate", CompletionKind::Function);
      const std::string head = "BEGIN; DECLARE page_rows SCROLL CURSOR FOR SELECT id FROM orders; ";
      expect(complete(pg, head + "FETCH FORWARD 10 FROM page_r|", &catalog), "page_rows", CompletionKind::Cursor);
      expect(complete(pg, head + "MOVE ABSOLUTE 2 IN page_r|", &catalog), "page_rows", CompletionKind::Cursor);
      expect(complete(pg, head + "CLOSE page_r|", &catalog), "page_rows", CompletionKind::Cursor);
      expect(complete(pg, head + "FETCH FORW|", &catalog), "FORWARD", CompletionKind::Keyword);
      const auto closed = complete(pg, head + "COMMIT; FETCH page_r|", &catalog);
      check(!find(closed, "page_rows", CompletionKind::Cursor), "transaction ended but cursor still appeared");
      expect(complete(pg, "BEGIN; DECLARE page_rows CURSOR WITH HOLD FOR SELECT 1; COMMIT; FETCH page_r|",
                      &catalog), "page_rows", CompletionKind::Cursor);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      const std::string head = "PREPARE lookup_order(integer) AS SELECT id FROM orders WHERE id >= $1; ";
      expect(complete(pg, "PREPARE lookup_order AS SEL|", &catalog), "SELECT", CompletionKind::Keyword);
      expect(complete(pg, "PREPARE lookup_order(integer) AS SELECT * FROM ord|", &catalog), "orders", CompletionKind::Table);
      expect(complete(pg, "PREPARE lookup_order(integer) AS SELECT o.am| FROM orders o WHERE o.id >= $1", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(pg, "PREPARE lookup_order(integer) AS SELECT calc| FROM orders", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, head + "EXECUTE lookup_o|", &catalog), "lookup_order", CompletionKind::PreparedStatement);
      expect(complete(pg, head + "EXPLAIN (FORMAT JSON) EXECUTE lookup_o|", &catalog),
             "lookup_order", CompletionKind::PreparedStatement);
      expect(complete(pg, head + "DEALLOCATE PREPARE lookup_o|", &catalog),
             "lookup_order", CompletionKind::PreparedStatement);
      expect(complete(pg, head + "EXECUTE lookup_order(calc|);", &catalog),
             "calculate", CompletionKind::Function);
      const auto closed = complete(pg, head + "DEALLOCATE ALL; EXECUTE lookup_o|", &catalog);
      check(!find(closed, "lookup_order", CompletionKind::PreparedStatement), "closed handle still appeared in completion");
    }
    {
      constexpr auto dialect = Dialect::TiDB;
      const auto catalog = fixture();
      expect(complete(dialect, "REC|"), "RECOVER TABLE", CompletionKind::Keyword);
      expect(complete(dialect, "RECOVER T|"), "TABLE", CompletionKind::Keyword);
      expect(complete(dialect, "RECOVER TABLE B|"), "BY JOB", CompletionKind::Keyword);
      expect(complete(dialect, "RECOVER TABLE BY |"), "JOB", CompletionKind::Keyword);
      expect(complete(dialect, "DROP TABLE old_orders; RECOVER TABLE old_|", &catalog),
             "old_orders", CompletionKind::Table);
      expect(complete(dialect, "DROP TABLE archive.old_orders; FLASHBACK TABLE archive.old|", &catalog),
             "old_orders", CompletionKind::Table);
      expect(complete(dialect, "FLASHBACK TABLE old_orders T|"), "TO", CompletionKind::Keyword);
      expect(complete(dialect, "DROP TABLE users; FLASHBACK TABLE u|", &catalog),
             "users", CompletionKind::Table);
      expect(complete(dialect, "TRUNCATE TABLE users; FLASHBACK TABLE u|", &catalog),
             "users", CompletionKind::Table);
      expect(complete(dialect, "DROP DATABASE old_data; FLASHBACK DATABASE old|", &catalog),
             "old_data", CompletionKind::Database);
      check(!find(complete(dialect, "RECOVER TABLE u|", &catalog), "users", CompletionKind::Table),
            "live table suggested as a historical name");
      check(!find(complete(dialect, "TRUNCATE TABLE users; RECOVER TABLE u|", &catalog), "users", CompletionKind::Table),
            "current table suggested as an unqualified recovery destination after TRUNCATE");
      check(!find(complete(dialect, "FLASHBACK TABLE old_orders TO u|", &catalog), "users", CompletionKind::Table),
            "live table suggested as a new recovery name");
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      auto catalog = fixture();
      catalog.objects.push_back({CatalogObjectKind::Database, "", "", "archive", "", ""});
      TableDefinition archived;
      archived.database = archived.schema = "archive";
      archived.name = "orders";
      archived.columns = {{"archived_amount", ValueType::Integer}};
      catalog.tables.push_back(std::move(archived));
      expect(complete(mysql, "EXPLAIN AN|"), "ANALYZE", CompletionKind::Keyword);
      expect(complete(mysql, "SHOW REP|"), "REPLICA STATUS", CompletionKind::Keyword);
      expect(complete(mysql, "SHOW REPLICA STATUS FOR CH|"), "CHANNEL", CompletionKind::Keyword);
      expect(complete(mysql, "SHOW BINARY LOG ST|"), "STATUS", CompletionKind::Keyword);
      expect(complete(mysql, "EXPLAIN FORMAT = J| SELECT 1"), "JSON", CompletionKind::Keyword);
      expect(complete(mysql, "EXPLAIN ANALYZE SELECT * FROM ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(mysql, "EXPLAIN UPDATE orders SET am| = 1", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(mysql, "EXPLAIN FORMAT=JSON IN| SELECT 1"), "INTO", CompletionKind::Keyword);
      expect(complete(mysql, "EXPLAIN FOR SCH| SELECT 1"), "SCHEMA", CompletionKind::Keyword);
      expect(complete(mysql, "EXPLAIN FOR SCHEMA arch| SELECT 1", &catalog), "archive", CompletionKind::Database);
      expect(complete(mysql, "EXPLAIN FOR SCHEMA archive SELECT archived_| FROM orders", &catalog),
             "archived_amount", CompletionKind::Column);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", {}, "archive", {}, {}});
      expect(complete(pg, "GRANT SEL|"), "SELECT", CompletionKind::Keyword);
      expect(complete(pg, "GRANT SELECT ON ord| TO reader", &catalog), "orders", CompletionKind::Table);
      expect(complete(pg, "GRANT USAGE ON SCHEMA arch| TO reader", &catalog), "archive", CompletionKind::Schema);
      expect(complete(pg, "GRANT UPDATE (am|) ON orders TO reader", &catalog), "amount", CompletionKind::Column);
      expect(complete(pg, "SET LOCAL sear|"), "search_path", CompletionKind::Keyword);
      expect(complete(pg, "SET LOCAL statem|"), "statement_timeout", CompletionKind::Keyword);
      expect(complete(pg, "SET jit TO OF|"), "OFF", CompletionKind::Keyword);
      expect(complete(pg, "SET TIME ZONE INTER|"), "INTERVAL", CompletionKind::Keyword);
      expect(complete(pg, "SHOW serv|"), "server_version", CompletionKind::Keyword);
      expect(complete(pg, "RESET A|"), "ALL", CompletionKind::Keyword);
      expect(complete(pg, "SET search_path TO arch|", &catalog), "archive", CompletionKind::Schema);
      expect(complete(pg, "SET search_path TO DEFA|", &catalog), "DEFAULT", CompletionKind::Keyword);
      expect(complete(pg, "SELECT 'dog' SIMILAR T|"), "TO", CompletionKind::Keyword);
      expect(complete(pg, "SELECT 'dog' NOT SIMILAR T|"), "TO", CompletionKind::Keyword);
      expect(complete(pg, "EXP|"), "EXPLAIN", CompletionKind::Keyword);
      expect(complete(pg, "EXPLAIN (co|) SELECT 1"), "COSTS", CompletionKind::Keyword);
      expect(complete(pg, "EXPLAIN (FORMAT js|) SELECT 1"), "JSON", CompletionKind::Keyword);
      expect(complete(pg, "EXPLAIN (ANALYZE, I|) SELECT 1"), "IO", CompletionKind::Keyword);
      CompletionOptions server18;
      server18.language.postgresMajor = 18;
      const std::string ioPrefix = "EXPLAIN (ANALYZE, I";
      check(!find(completeSql(pg, ioPrefix, ioPrefix.size(), nullptr, {}, server18),
                  "IO", CompletionKind::Keyword),
            "PostgreSQL 18 offered the PostgreSQL 19 EXPLAIN IO option");
      expect(complete(pg, "REP|"), "REPACK", CompletionKind::Keyword);
      TableDefinition materialized;
      materialized.database = "app";
      materialized.schema = "public";
      materialized.name = "order_snapshot";
      materialized.kind = ObjectKind::MaterializedView;
      materialized.columns = {{"id", ValueType::Integer}};
      catalog.tables.push_back(std::move(materialized));
      catalog.objects.push_back({CatalogObjectKind::Index, "app", "public", "order_snapshot_pk", "order_snapshot"});
      catalog.objects.push_back({CatalogObjectKind::Index, "app", "public", "orders_total_idx", "orders"});
      expect(complete(pg, "CLUS|"), "CLUSTER", CompletionKind::Keyword);
      expect(complete(pg, "CLUSTER (VER|) orders"), "VERBOSE", CompletionKind::Keyword);
      expect(complete(pg, "CLUSTER orders USING orders_|", &catalog), "orders_total_idx", CompletionKind::Index);
      expect(complete(pg, "ALTER TABLE orders CLUS|"), "CLUSTER ON", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders SET ACC|"), "ACCESS METHOD", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders SET ACCESS METHOD DEF|"), "DEFAULT", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE AL|"), "ALL IN TABLESPACE", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE ALL IN TABLESPACE archive SET TABLESPACE pg_default NOW|"),
             "NOWAIT", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders CLUSTER ON orders_|", &catalog), "orders_total_idx", CompletionKind::Index);
      check(!find(complete(pg, "ALTER TABLE orders CLUSTER ON order_|", &catalog),
                  "order_snapshot_pk", CompletionKind::Index),
            "PostgreSQL CLUSTER ON offered an index from another relation");
      expect(complete(Dialect::Oracle, "ALTER TABLE orders MOD|"), "MODIFY CONSTRAINT", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle, "ALTER TABLE orders MODIFY CONSTRAINT ck INITIALLY DEF|"),
             "DEFERRED", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, "ALTER TABLE dbo.orders WITH NO|"), "NOCHECK", CompletionKind::Keyword);
      catalog.objects.push_back({CatalogObjectKind::PartitionFunction, "app", "", "pf_events", ""});
      expect(complete(Dialect::SQLServer, "CREATE PARTITION SCHEME ps_events AS PARTITION pf_|", &catalog),
             "pf_events", CompletionKind::Function);
      expect(complete(Dialect::SQLServer, "SELECT $PARTITION.pf_|", &catalog), "pf_events", CompletionKind::Function);
      expect(complete(Dialect::SQLServer, "CREATE TABLE logs (event_id int) ON ps_events (ev|)"),
             "event_id", CompletionKind::Column);
      expect(complete(Dialect::MySQL, "ALTER TABLE orders CONV|"), "CONVERT TO CHARACTER SET", CompletionKind::Keyword);
      expect(complete(Dialect::MySQL,
                 "CREATE TABLESPACE shop_space; ALTER TABLE orders TABLESPACE shop_|"),
             "shop_space", CompletionKind::Schema);
      expect(complete(Dialect::MySQL,
                 "CREATE TABLESPACE shop_space; ALTER TABLESPACE shop_|"),
             "shop_space", CompletionKind::Schema);
      expect(complete(pg, "REIN|"), "REINDEX", CompletionKind::Keyword);
      expect(complete(pg, "REINDEX (TABL|) INDEX x"), "TABLESPACE", CompletionKind::Keyword);
      expect(complete(pg, "REINDEX (VERBOSE FA|) TABLE orders"), "FALSE", CompletionKind::Keyword);
      expect(complete(pg, "REINDEX IN|"), "INDEX", CompletionKind::Keyword);
      expect(complete(pg, "REINDEX INDEX public.order_s|", &catalog), "order_snapshot_pk", CompletionKind::Index);
      expect(complete(pg, "REINDEX TABLE CONCURRENTLY order_s|", &catalog),
          "order_snapshot", CompletionKind::MaterializedView);
      expect(complete(pg, "REINDEX SCHEMA arch|", &catalog), "archive", CompletionKind::Schema);
      expect(complete(pg, "REINDEX DATABASE ap|", &catalog), "app", CompletionKind::Database);
      expect(complete(pg, "DO $$ BEGIN REINDEX INDEX public.order_s|; END; $$", &catalog),
          "order_snapshot_pk", CompletionKind::Index);
      expect(complete(pg, "CREATE PUB|"), "PUBLICATION", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PUBLICATION changes F|"), "FOR", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PUBLICATION changes FOR ALL TABLES EX|"), "EXCEPT", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PUBLICATION changes FOR TABLE ord|", &catalog), "orders", CompletionKind::Table);
      expect(complete(pg, "CREATE PUBLICATION changes FOR TABLE orders (user_|)", &catalog),
          "user_id", CompletionKind::Column);
      expect(complete(pg, "CREATE PUBLICATION changes FOR TABLE orders WHERE (amount > 0 AND user_| > 0)", &catalog),
          "user_id", CompletionKind::Column);
      expect(complete(pg, "CREATE PUBLICATION changes FOR TABLES IN SCHEMA arch|", &catalog),
          "archive", CompletionKind::Schema);
      expect(complete(pg, "CREATE PUBLICATION changes WITH (publish_gen|)"), "PUBLISH_GENERATED_COLUMNS", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PUBLICATION app_changes; ALTER PUBLICATION app_|", &catalog),
          "app_changes", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PUBLICATION changes FOR TABLE orders WHERE (ab|(amount) > 0)", &catalog),
          "abs", CompletionKind::Function);
      check(!find(complete(pg, "CREATE PUBLICATION changes FOR TABLE orders WHERE (ran|)", &catalog),
            "random", CompletionKind::Function), "publication row filters offered a volatile built-in");
      expect(complete(pg, "CREATE SUB|"), "SUBSCRIPTION", CompletionKind::Keyword);
      expect(complete(pg, "CREATE SUBSCRIPTION reports CON|"), "CONNECTION", CompletionKind::Keyword);
      expect(complete(pg, "CREATE SUBSCRIPTION reports SERVER publisher PUB|"), "PUBLICATION", CompletionKind::Keyword);
      expect(complete(pg, "ALTER SUBSCRIPTION reports REFRESH SEQ|"), "SEQUENCES", CompletionKind::Keyword);
      expect(complete(pg, "ALTER SUBSCRIPTION reports SET (streaming = PAR|)"), "PARALLEL", CompletionKind::Keyword);
      expect(complete(pg, "ALTER SUBSCRIPTION reports SKIP (lsn = NO|)"), "NONE", CompletionKind::Keyword);
      expect(complete(pg,
          "CREATE SUBSCRIPTION reports CONNECTION 'dbname=test' PUBLICATION remote_orders WITH (connect=false); "
          "ALTER SUBSCRIPTION rep|", &catalog), "reports", CompletionKind::Keyword);
      expect(complete(pg,
          "CREATE SUBSCRIPTION reports CONNECTION 'dbname=test' PUBLICATION remote_orders WITH (connect=false); "
          "ALTER SUBSCRIPTION reports DROP PUBLICATION remote_o| WITH (refresh=false)", &catalog),
          "remote_orders", CompletionKind::Keyword);
      expect(complete(pg, "CREATE EXTE|"), "EXTENSION", CompletionKind::Keyword);
      expect(complete(pg, "CREATE EXTENSION IF|"), "IF NOT EXISTS", CompletionKind::Keyword);
      expect(complete(pg, "CREATE EXTENSION hstore WITH SCHEMA arch|", &catalog), "archive", CompletionKind::Schema);
      expect(complete(pg, "ALTER EXTENSION hstore UPD|"), "UPDATE", CompletionKind::Keyword);
      expect(complete(pg, "ALTER EXTENSION hstore ADD MATERIAL|"), "MATERIALIZED VIEW", CompletionKind::Keyword);
      expect(complete(pg, "ALTER EXTENSION hstore ADD TABLE ord|", &catalog), "orders", CompletionKind::Table);
      expect(complete(pg, "REF|"), "REFRESH MATERIALIZED VIEW", CompletionKind::Keyword);
      expect(complete(pg, "REFRESH MAT|"), "MATERIALIZED VIEW", CompletionKind::Keyword);
      expect(complete(pg, "REFRESH MATERIALIZED VIEW CONC|"), "CONCURRENTLY", CompletionKind::Keyword);
      expect(complete(pg, "REFRESH MATERIALIZED VIEW CONCURRENTLY order_s|", &catalog),
             "order_snapshot", CompletionKind::MaterializedView);
      expect(complete(pg, "REFRESH MATERIALIZED VIEW order_snapshot WITH NO|"), "NO DATA", CompletionKind::Keyword);
      expect(complete(pg, "CREATE TABLE events (event_id integer) PARTITION BY HA|"), "HASH", CompletionKind::Keyword);
      expect(complete(pg, "CREATE TABLE events (event_id integer) PARTITION BY HASH (event_|)"), "event_id", CompletionKind::Column);
      expect(complete(pg, "REPACK (CONCUR|) orders"), "CONCURRENTLY", CompletionKind::Keyword);
      expect(complete(pg, "REPACK (ANALYZE) ord|", &catalog), "orders", CompletionKind::Table);
      expect(complete(pg, "REPACK (ANALYZE) orders (user_|)", &catalog), "user_id", CompletionKind::Column);
      expect(complete(pg, "ALTER TABLE orders ATT|"), "ATTACH PARTITION", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders DETACH PARTITION orders_old CONC|"), "CONCURRENTLY", CompletionKind::Keyword);
      expect(complete(pg, "CREATE TABLE orders_1 PARTITION OF orders FOR VALUES FR|"), "FROM", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders ENABLE REP|"), "REPLICA", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders DISABLE TRIGGER US|"), "USER", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE orders REPLICA IDENTITY US|"), "USING INDEX", CompletionKind::Keyword);
      expect(complete(pg, "WAIT F|"), "FOR LSN", CompletionKind::Keyword);
      expect(complete(pg, "WAIT FOR LSN '0/0' WITH (TIME|)"), "TIMEOUT", CompletionKind::Keyword);
      expect(complete(pg, "WAIT FOR LSN '0/0' WITH (MODE primary_|)"), "primary_flush", CompletionKind::Keyword);
      expect(complete(pg, "LISTEN Activity_Changed; NOTIFY activity_ch|"),
          "activity_changed", CompletionKind::Keyword);
      expect(complete(pg, R"(LISTEN "Mixed Channel"; UNLISTEN "Mixed|")"),
          "Mixed Channel", CompletionKind::Keyword);
      expect(complete(pg, "UNLISTEN |"), "*", CompletionKind::Keyword);
      expect(complete(pg, "NOTIFY activity_changed, |"), "''", CompletionKind::Snippet);
      expect(complete(pg, "SELECT pg_notif|"), "PG_NOTIFY", CompletionKind::Function);
      expect(complete(Dialect::MySQL, "LOAD DATA LO|"), "LOCAL", CompletionKind::Keyword);
      expect(complete(Dialect::MySQL, "LOAD DATA LOCAL INFILE |"), "''", CompletionKind::Snippet);
      expect(complete(Dialect::MySQL, "SELECT id FROM orders INTO OUT|"), "OUTFILE", CompletionKind::Keyword);
      expect(complete(Dialect::MySQL, "SELECT id INTO DUMPFILE |"), "''", CompletionKind::Snippet);
      expect(complete(Dialect::MySQL, "SELECT 1 INTO @previous_value; SELECT 2 INTO @pre|"),
          "@previous_value", CompletionKind::Variable);
      expect(complete(Dialect::MySQL, "SELECT 1 INTO @saved_value; SELECT 2 INTO |"),
          "@saved_value", CompletionKind::Variable);
      expect(complete(Dialect::MySQL,
          "CREATE PROCEDURE remember() BEGIN DECLARE chosen_value INT; SELECT 1, 2 INTO @seen, chosen_|; END;"),
          "chosen_value", CompletionKind::Variable);
      expect(complete(Dialect::MySQL, "SELECT (SELECT @nested_write := 7); SELECT @nested_w|"),
          "@nested_write", CompletionKind::Variable);
      check(!find(complete(Dialect::MySQL, "EXPLAIN SELECT @skipped_write := 7; SELECT @skipped_w|"),
                  "@skipped_write", CompletionKind::Variable),
            "plain MySQL EXPLAIN exposed an unevaluated variable write");
      expect(complete(Dialect::MySQL, "LOAD DATA INFILE 'fixture.csv' INTO TABLE orders FIELDS ESC|"),
          "ESCAPED BY", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, "SET QUOTED_I|"), "QUOTED_IDENTIFIER", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, "SET NOCOUNT, XACT_|"), "XACT_ABORT", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, "SET STATISTICS IO, T|"), "TIME", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, "SET NOCOUNT OF|"), "OFF", CompletionKind::Keyword);
      check(complete(Dialect::SQLServer, "SET QUOTED_IDENTIFIER OFF; SELECT \"ab|c\";").suppressed &&
            complete(Dialect::SQLServer, "SET QUOTED_IDENTIFIER OFF; SELECT \"abc|").suppressed,
            "SQL Server offered identifiers inside a double-quoted string after a SET option");
      const std::string repackPrefix = "REP";
      check(!find(completeSql(pg, repackPrefix, repackPrefix.size(), nullptr, {}, server18),
                  "REPACK", CompletionKind::Keyword), "PostgreSQL 18 offered the PostgreSQL 19 REPACK command");
      expect(complete(pg, "EXPLAIN (ANALYZE OFF) SEL|"), "SELECT", CompletionKind::Keyword);
      expect(complete(pg, "EXPLAIN (FORMAT JSON) SELECT * FROM ord|", &catalog),
          "orders", CompletionKind::Table);
      expect(complete(pg, "EXPLAIN (FORMAT JSON) SELECT o.am| FROM orders AS o", &catalog),
          "amount", CompletionKind::Column);
      expect(complete(pg, "EXPLAIN (COSTS OFF) SELECT calc| FROM orders AS o", &catalog),
          "calculate", CompletionKind::Function);
      expect(complete(pg, "EXPLAIN (ANALYZE OFF) UPDATE orders SET am| = 1", &catalog),
          "amount", CompletionKind::Column);
      expect(complete(pg, "EXPLAIN (COSTS OFF) WITH latest AS (SELECT id AS order_id FROM orders) "
          "SELECT l.order_i| FROM latest l", &catalog), "order_id", CompletionKind::Column);
      expect(complete(pg, "EXPLAIN (COSTS OFF) CREATE TABLE future AS SELECT * FROM ord|", &catalog),
          "orders", CompletionKind::Table);
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::EdbAdvancedServer;
      const auto completeSpl = [&](std::string sql) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        check(cursor != std::string::npos, "missing SPL test cursor");
        sql.erase(cursor, 1);
        return completeSql(Dialect::PostgreSQL, sql, cursor, nullptr, {"app", "public", Dialect::PostgreSQL}, options);
      };
      const std::string header = "CREATE FUNCTION total(amount IN INT) RETURN INT IS "
                                 "CURSOR values_cursor IS SELECT 1 AS value; count_value INT; BEGIN ";
      expect(completeSpl(header + "RETURN amo|; END;"), "amount", CompletionKind::Variable);
      expect(completeSpl(header + "OPEN values_c|; RETURN 0; END;"), "values_cursor", CompletionKind::Cursor);
      expect(completeSpl(header + "count_value := SQL%row|; RETURN count_value; END;"),
             "ROWCOUNT", CompletionKind::Keyword);
      expect(completeSpl(header + "IF values_cursor%notf| THEN RETURN 1; END IF; RETURN 0; END;"),
             "NOTFOUND", CompletionKind::Keyword);
      const auto absent = completeSpl(header + "RETURN missing_cursor%row|; END;");
      check(!find(absent, "ROWCOUNT", CompletionKind::Keyword), "EDB SPL offered an attribute of an undeclared cursor");
      const std::string block = "DECLARE CURSOR work_rows IS SELECT 1 AS amount; ";
      expect(completeSpl(block + "BEGIN FOR row_data IN work_r| LOOP NULL; END LOOP; END;"),
             "work_rows", CompletionKind::Cursor);
      expect(completeSpl(block + "subtotal INT; BEGIN FOR row_data IN work_rows LOOP "
             "subtotal := row_data.am|; END LOOP; END;"), "amount", CompletionKind::Column);
      expect(completeSpl(block + "row_data work_r|%ROWTYPE; BEGIN NULL; END;"),
             "work_rows", CompletionKind::Cursor);
      expect(completeSpl(block + "row_data work_rows%ROWTYPE; subtotal INT; "
             "BEGIN subtotal := row_data.am|; END;"), "amount", CompletionKind::Column);
      expect(completeSpl("DECLARE PRAGMA AUTO|; BEGIN NULL; END;"),
             "AUTONOMOUS_TRANSACTION", CompletionKind::Keyword);
    }
    {
      constexpr auto ora = Dialect::Oracle;
      const std::string header = "DECLARE CURSOR order_lines(p_min NUMBER DEFAULT 1) IS "
          "SELECT 1 AS line_qty, 2 AS line_id FROM SYS.DUAL; ";
      const std::string variables = "line order_lines%ROWTYPE; "
          "count_value NUMBER; BEGIN ";
      expect(complete(ora, header + "line order_l|%ROWTYPE; BEGIN NULL; END;", nullptr, "PUBLIC"),
          "ORDER_LINES", CompletionKind::Cursor);
      const auto suffix = complete(ora, header + "line order_lines%|; BEGIN NULL; END;", nullptr, "PUBLIC");
      expect(suffix, "ROWTYPE", CompletionKind::Keyword);
      for (const auto *head : {"OPEN ", "FETCH ", "CLOSE "})
        expect(complete(ora, header + variables + head + "order_l|; END;", nullptr, "PUBLIC"),
               "ORDER_LINES", CompletionKind::Cursor);
      expect(complete(ora, header + variables + "OPEN order_lines(p_m|); END;", nullptr, "PUBLIC"),
          "P_MIN", CompletionKind::RoutineParameter);
      expect(complete(ora, header + variables + "FETCH order_lines INTO lin|; END;", nullptr, "PUBLIC"),
          "LINE", CompletionKind::Variable);
      expect(complete(ora, header + variables + "FETCH order_lines INTO line.line_q|, count_value; END;", nullptr, "PUBLIC"),
          "LINE_QTY", CompletionKind::Column);
      expect(complete(ora, header + variables + "count_value := line.line_q|; END;", nullptr, "PUBLIC"),
          "LINE_QTY", CompletionKind::Column);
      expect(complete(ora, header + variables + "LOOP EXIT WHEN order_lines%no|; END LOOP; END;", nullptr, "PUBLIC"),
          "NOTFOUND", CompletionKind::Keyword);
      expect(complete(ora, header + variables + "count_value := SQL%row|; END;", nullptr, "PUBLIC"),
          "ROWCOUNT", CompletionKind::Keyword);
      const auto unknown = complete(ora, header + variables + "count_value := absent%row|; END;", nullptr, "PUBLIC");
      check(!find(unknown, "ROWCOUNT", CompletionKind::Keyword), "attributes leaked onto a nonexistent cursor");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "PUBLIC", "ITEMS",
                                {{"ITEM_ID", ValueType::Integer}, {"QTY", ValueType::Decimal}},
                                true, true});
      catalog.routines.push_back({"app", "PUBLIC", "NET_VALUE", 1, 1, false, false});
      const std::string head = "DECLARE minimum_qty NUMBER := 1; "
          "CURSOR order_lines(p_min NUMBER, p_cap NUMBER DEFAULT 99) IS ";
      const std::string source = "SELECT t.qty AS line_qty, t.item_id FROM items t WHERE t.qty >= p_min; ";
      const auto cursor = complete(ora, head + source +
          "BEGIN FOR line IN order_l| LOOP NULL; END LOOP; END;", &catalog, "PUBLIC");
      expect(cursor, "ORDER_LINES", CompletionKind::Cursor);
      expect(complete(ora, head + "SELECT t.it| FROM items t; BEGIN NULL; END;", &catalog, "PUBLIC"),
             "ITEM_ID", CompletionKind::Column);
      expect(complete(ora, head + "SELECT * FROM it| WHERE qty >= p_min; BEGIN NULL; END;", &catalog, "PUBLIC"),
             "ITEMS", CompletionKind::Table);
      expect(complete(ora, head + "SELECT net_v| FROM items t; BEGIN NULL; END;", &catalog, "PUBLIC"),
             "NET_VALUE", CompletionKind::Function);
      expect(complete(ora, head + "SELECT * FROM items WHERE qty >= p_m|; BEGIN NULL; END;", &catalog, "PUBLIC"),
             "P_MIN", CompletionKind::Variable);
      const auto named = complete(ora, head + source +
          "BEGIN FOR line IN order_lines(1, p_c|) LOOP NULL; END LOOP; END;", &catalog, "PUBLIC");
      const auto *formal = find(named, "P_CAP", CompletionKind::RoutineParameter);
      check(formal && formal->insertText == "P_CAP => ", "named cursor argument must insert =>");
      const auto retained = complete(ora, head + source +
          "BEGIN FOR line IN order_lines(p_m| => 1) LOOP NULL; END LOOP; END;", &catalog, "PUBLIC");
      const auto *existing = find(retained, "P_MIN", CompletionKind::RoutineParameter);
      check(existing && existing->insertText == "P_MIN", "kept arrow in named cursor argument");
      expect(complete(ora, head + source +
          "BEGIN FOR line IN order_lines(p_min => minimum_q|) LOOP NULL; END LOOP; END;", &catalog, "PUBLIC"),
          "MINIMUM_QTY", CompletionKind::Variable);
      expect(complete(ora, head + source +
          "BEGIN FOR line IN order_lines(1) LOOP minimum_qty := line.line_q|; END LOOP; END;", &catalog, "PUBLIC"),
          "LINE_QTY", CompletionKind::Column);
      expect(complete(ora, head + source +
          "BEGIN FOR line IN order_lines(1) LOOP minimum_qty := line.line_q|", &catalog, "PUBLIC"),
          "LINE_QTY", CompletionKind::Column);
      const auto outside = complete(ora, head + source +
          "BEGIN FOR line IN order_lines(1) LOOP NULL; END LOOP; minimum_qty := line.line_q|; END;", &catalog, "PUBLIC");
      check(!find(outside, "LINE_QTY", CompletionKind::Column), "named cursor record leaked outside the loop");
      const auto outsideFormals = complete(ora, head + source +
          "BEGIN minimum_qty := p_m|; END;", &catalog, "PUBLIC");
      check(!find(outsideFormals, "P_MIN", CompletionKind::Variable), "named cursor formal leaked outside its query");
    }
    {
      constexpr auto ms = Dialect::SQLServer;
      expect(complete(ms, "DECLARE @subtotal INT = 7 SELECT @sub|"), "@subtotal", CompletionKind::Variable);
      expect(complete(ms, "SELECT 1; DECLARE @subtotal INT = 7\nSET @subtotal += 1\nSELECT @sub|;"),
             "@subtotal", CompletionKind::Variable);
      expect(complete(ms, "DECLARE @subtotal INT; UPDATE items SET @sub| = amount += 2;"),
             "@subtotal", CompletionKind::Variable);
      const std::string routine = "CREATE PROCEDURE dbo.p @minimum INT AS BEGIN DECLARE @subtotal INT = 7 ";
      expect(complete(ms, routine + "SET @sub| += @minimum END;"), "subtotal", CompletionKind::Variable);
      expect(complete(ms, routine + "SET @subtotal += @mi| END;"), "minimum", CompletionKind::Variable);
      check(!find(complete(ms, "DECLARE @subtotal INT = 7\nGO\nSELECT @sub|"), "@subtotal", CompletionKind::Variable),
            "a scalar variable leaked into completion in a later SQL Server batch");
      check(!find(complete(ms, "SELECT @sub| DECLARE @subtotal INT = 7"), "@subtotal", CompletionKind::Variable),
            "a later declaration leaked into SQL Server completion");
    }
    {
      constexpr auto ms = Dialect::SQLServer;
      auto catalog = fixture();
      catalog.routines[1].maxArguments = 2;
      catalog.routines[1].minArguments = 0;
      catalog.routines[1].parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"amount", false, false, false},
                                                       {"result_code", false, false, false}});
      const auto named = complete(ms, "EXEC [public].process_order @am|", &catalog);
      const auto *argument = find(named, "@amount", CompletionKind::RoutineParameter);
      check(argument && argument->insertText == "@amount = " &&
            argument->replacement.begin > 0, "EXEC completion lost its parameter or replacement span");
      const auto retained = complete(ms, "EXEC [public].process_order @am| = 5", &catalog);
      const auto *retainedArgument = find(retained, "@amount", CompletionKind::RoutineParameter);
      check(retainedArgument && retainedArgument->insertText == "@amount", "EXEC completion duplicated the equals sign");
      const auto remaining = complete(ms, "EXEC [public].process_order @amount = 1, |", &catalog);
      expect(remaining, "@result_code", CompletionKind::RoutineParameter);
      check(!find(remaining, "@amount", CompletionKind::RoutineParameter), "EXEC completion repeated a supplied argument");
      const auto value = complete(ms, "EXEC [public].process_order @amount = |", &catalog);
      expect(value, "DEFAULT", CompletionKind::Keyword);
      check(!find(value, "public.calculate", CompletionKind::Function), "EXEC suggested a function in a literal argument");
      const std::string dynamic = "EXEC sys.sp_executesql @statement=N'SELECT @amount, @status', "
          "@signature=N'@amount int, @status nvarchar(30) OUTPUT', ";
      const auto suggested = complete(ms, dynamic + "@amo|");
      const auto *dynamicFormal = find(suggested, "@amount", CompletionKind::RoutineParameter);
      check(dynamicFormal && dynamicFormal->insertText == "@amount = ",
            "sp_executesql did not offer an argument from its literal signature");
      const auto remainingDynamic = complete(ms, dynamic + "@amount=1, @sta| = @out OUTPUT");
      const auto *remainingFormal = find(remainingDynamic, "@status", CompletionKind::RoutineParameter);
      check(remainingFormal && remainingFormal->insertText == "@status" &&
                remainingFormal->detail == "nvarchar(30) OUTPUT",
            "sp_executesql lost the pending formal's type, mode or separator");
      const auto dynamicPositional = complete(ms, "EXEC sys.sp_executesql N'SELECT @amount, @status', "
          "N'@amount int, @status nvarchar(30) OUTPUT', 1, |");
      expect(dynamicPositional, "@status", CompletionKind::RoutineParameter);
      check(!find(dynamicPositional, "@amount", CompletionKind::RoutineParameter),
            "sp_executesql suggested an already bound positional argument");
      expect(complete(ms, "EXEC [public].process_order WITH RE|", &catalog), "RECOMPILE", CompletionKind::Keyword);
      expect(complete(ms, "EXEC [public].process_order WITH RESULT SETS UN|", &catalog), "UNDEFINED", CompletionKind::Keyword);
      const auto inside = complete(ms, "CREATE PROCEDURE dbo.test_proc @counter int AS BEGIN "
                                  "EXEC [public].process_order @amount = @coun|; END;", &catalog);
      const auto *local = find(inside, "counter", CompletionKind::Variable);
      check(local && local->insertText == "@counter", "EXEC lost a variable from its enclosing procedure");
      const auto namedDefault = compile(ms, "EXEC [public].process_order @result_code = 1",
                                       {}, &catalog, {"app", "public", ms});
      check(namedDefault->ok(), "unknown SQL Server defaults created a false missing-parameter error");
      const auto unknown = compile(ms, "EXEC [public].process_order @unknown = 1",
                                   {}, &catalog, {"app", "public", ms});
      check(unknown->syntaxValid && std::any_of(unknown->diagnostics.begin(), unknown->diagnostics.end(), [](const auto &item) {
              return item.code == DiagnosticCode::RoutineArgumentName;
            }), "an unnamed SQL Server formal passed checked metadata");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.routines.push_back({"app", "PUBLIC", "PROCESS_ORDER", 1, 2, true, false});
      catalog.routines.back().parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"AMOUNT"}, {"RESULT_CODE", true}});
      catalog.routines.push_back({"app", "PUBLIC", "PROCESS_VALUE", 0, 1, false, false});
      const std::string header = "CREATE PROCEDURE relay(current_value IN NUMBER) AS BEGIN ";
      const auto names = complete(ora, header + "process_|", &catalog, "PUBLIC");
      expect(names, "PROCESS_ORDER", CompletionKind::Procedure);
      check(!find(names, "PROCESS_VALUE", CompletionKind::Function),
            "scalar function leaked into a PL/SQL procedure name");
      expect(complete(ora, header + "public.process_o|; END;", &catalog, "PUBLIC"),
             "PROCESS_ORDER", CompletionKind::Procedure);
      expect(complete(ora, header + "\"PROCESS_O|\"(); END;", &catalog, "PUBLIC"),
             "PROCESS_ORDER", CompletionKind::Procedure);
      expect(complete(ora, header + "process_order(am|); END;", &catalog, "PUBLIC"),
             "AMOUNT", CompletionKind::RoutineParameter);
      expect(complete(ora, header + "process_order(amount => curr|); END;", &catalog, "PUBLIC"),
             "CURRENT_VALUE", CompletionKind::Variable);
      expect(complete(ora, header + "process_order(amount => 1, res|", &catalog, "PUBLIC"),
             "RESULT_CODE", CompletionKind::RoutineParameter);
      expect(complete(ora, "BEGIN proce| END;", &catalog, "PUBLIC"),
             "PROCESS_ORDER", CompletionKind::Procedure);
      expect(complete(ora, "DECLARE local_amount NUMBER; BEGIN process_order(amount => local_a|); END;",
                      &catalog, "PUBLIC"), "LOCAL_AMOUNT", CompletionKind::Variable);
      expect(complete(ora, "BEGIN process_order(am|); END;", &catalog, "PUBLIC"),
             "AMOUNT", CompletionKind::RoutineParameter);
      const auto assignment = complete(ora,
          "CREATE PROCEDURE relay AS process_value NUMBER; BEGIN process_v| := 2; END;", &catalog, "PUBLIC");
      expect(assignment, "PROCESS_VALUE", CompletionKind::Variable);
      check(!find(assignment, "PROCESS_ORDER", CompletionKind::Procedure),
            "procedure suggestions leaked into an assignment target");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.routines.push_back({"app", "PUBLIC", "SAVE_AMOUNT", 1, 2, true, false});
      catalog.routines.back().packageName = "ORDER_API";
      catalog.routines.back().parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"AMOUNT"}, {"NOTE", true}});
      catalog.routines.push_back({"app", "PUBLIC", "SAVE_AMOUNT", 1, 1, true, false});
      catalog.routines.back().packageName = "ORDER_API";
      catalog.routines.back().parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"MESSAGE"}});
      catalog.routines.push_back({"app", "PUBLIC", "PARSE_AMOUNT", 1, 1, false, false});
      catalog.routines.back().packageName = "ORDER_API";
      catalog.routines.back().parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"INPUT_TEXT"}});
      const auto package = complete(ora, "BEGIN order_a| END;", &catalog, "PUBLIC");
      const auto *namespaceCandidate = find(package, "ORDER_API", CompletionKind::Package);
      check(namespaceCandidate && namespaceCandidate->insertText == "ORDER_API.",
            "Oracle package namespace was not inserted with its dot");
      const auto proc = complete(ora, "BEGIN public.order_api.save_a|; END;", &catalog, "PUBLIC");
      expect(proc, "SAVE_AMOUNT", CompletionKind::Procedure);
      check(!find(proc, "PARSE_AMOUNT", CompletionKind::Function), "package procedure slot allowed a function");
      expect(complete(ora, "SELECT order_api.parse_a| FROM DUAL", &catalog, "PUBLIC"),
             "PARSE_AMOUNT", CompletionKind::Function);
      expect(complete(ora, "SELECT public.order_api.parse_amount(inp|) FROM DUAL", &catalog, "PUBLIC"),
             "INPUT_TEXT", CompletionKind::RoutineParameter);
      const auto overloaded = complete(ora, "BEGIN order_api.save_amount(|); END;", &catalog, "PUBLIC");
      expect(overloaded, "AMOUNT", CompletionKind::RoutineParameter);
      expect(overloaded, "MESSAGE", CompletionKind::RoutineParameter);
      const auto noProcedure = complete(ora, "SELECT order_api.save_a| FROM DUAL", &catalog, "PUBLIC");
      check(!find(noProcedure, "SAVE_AMOUNT", CompletionKind::Procedure), "procedure leaked into function expression");
      const auto local = complete(ora,
          "CREATE PACKAGE public.order_api AS FUNCTION calculate(input_value NUMBER) RETURN NUMBER; "
          "END order_api;\n/\nSELECT public.order_api.calculate(input_v|) FROM DUAL;",
          &catalog, "PUBLIC");
      expect(local, "INPUT_VALUE", CompletionKind::RoutineParameter);
      const auto replaced = complete(ora,
          "CREATE OR REPLACE PACKAGE public.order_api AS FUNCTION new_amount(value NUMBER) RETURN NUMBER; "
          "END order_api;\n/\nSELECT order_api.| FROM DUAL;", &catalog, "PUBLIC");
      expect(replaced, "NEW_AMOUNT", CompletionKind::Function);
      check(!find(replaced, "PARSE_AMOUNT", CompletionKind::Function),
            "cached package member survived a script replacement");
      const auto dropped = complete(ora,
          "DROP PACKAGE public.order_api; SELECT order_api.parse_a| FROM DUAL;", &catalog, "PUBLIC");
      check(!find(dropped, "PARSE_AMOUNT", CompletionKind::Function),
            "package member survived a script DROP PACKAGE");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      const auto definition = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"user_id"}, {"order_type", true}});
      catalog.routines[0].parameters = definition;
      catalog.routines[1].parameters = definition;
      catalog.routines[1].maxArguments = 2;
      const auto named = complete(pg, "SELECT calculate(1, order_t|) FROM users", &catalog);
      const auto *parameter = find(named, "order_type", CompletionKind::RoutineParameter);
      check(parameter && parameter->insertText == "order_type => ", "named parameter template is missing");
      check(!find(named, "user_id", CompletionKind::RoutineParameter), "positional argument was offered again");
      const auto existing = complete(pg, "CALL process_order(user_| => 1)", &catalog);
      const auto *withoutArrow = find(existing, "user_id", CompletionKind::RoutineParameter);
      check(withoutArrow && withoutArrow->insertText == "user_id", "named completion added a duplicate arrow");
      const auto names = complete(pg, "SELECT calculate(user_id => 1, |) FROM users", &catalog);
      expect(names, "order_type", CompletionKind::RoutineParameter);
      check(!find(names, "user_id", CompletionKind::RoutineParameter) &&
            !find(names, "name", CompletionKind::Column), "argument names escaped into values");
      const auto values = complete(pg, "SELECT calculate(user_id => u.na|) FROM users u", &catalog);
      expect(values, "name", CompletionKind::Column);
      check(!find(values, "order_type", CompletionKind::RoutineParameter), "parameter label leaked into its value");
      CompletionOptions punctuation;
      punctuation.columnListOnly = true;
      const std::string arrow = "SELECT calculate(user_id =>) FROM users";
      const auto at = arrow.find(')');
      expect(completeSql(pg, arrow, at, &catalog, {"app", "public", pg}, punctuation),
             "name", CompletionKind::Column);
      auto compileWithCatalog = [&](const std::string &sql) {
        return compile(pg, sql, {}, &catalog, {"app", "public", pg});
      };
      for (const auto *sql : {"SELECT calculate(wrong => 5)",
                              "SELECT calculate(order_type => 7)",
                              "SELECT calculate(1, user_id => 7)"}) {
        const auto result = compileWithCatalog(sql);
        check(result->syntaxValid && std::any_of(result->diagnostics.begin(), result->diagnostics.end(), [](const auto &diag) {
                return diag.code == DiagnosticCode::RoutineArgumentName;
              }), std::string("missing named argument diagnostic in ") + sql);
      }
      check(compileWithCatalog("CALL process_order(user_id => 5)")->ok(),
            "a known optional formal parameter became required");
      expect(complete(pg, "CREATE FUNCTION label(first_value INT) RETURNS INT LANGUAGE plpgsql AS $$ "
                          "BEGIN RETURN first_value; END; $$; SELECT label(first_v|)"),
             "first_value", CompletionKind::RoutineParameter);
      const auto namespaceCase = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"Input Value"}, {"SUFFIX", true}});
      catalog.routines.push_back({"app", "PUBLIC", "FORMAT_LABEL", 1, 2, false, false});
      catalog.routines.back().parameters = namespaceCase;
      const auto oracle = complete(Dialect::Oracle, "SELECT public.format_label(\"Input V|\") FROM DUAL", &catalog);
      const auto *quoted = find(oracle, "Input Value", CompletionKind::RoutineParameter);
      check(quoted && quoted->insertText == "\"Input Value\" => ", "Oracle named formal lost its quoted spelling");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      auto outputs = std::make_shared<TableDefinition>();
      outputs->columns = {{"review_id", ValueType::Integer}, {"comment", ValueType::String}};
      catalog.routines.push_back({"app", "public", "recent_reviews", 1, 2, false, false});
      auto &routine = catalog.routines.back();
      routine.kind = RoutineKind::TableFunction;
      routine.tableResult = outputs;
      routine.parameters = std::make_shared<const std::vector<RoutineFormalParameter>>(
          std::initializer_list<RoutineFormalParameter>{{"viewer"}, {"after_id", true}});
      expect(complete(pg, "SELECT * FROM rece|", &catalog), "recent_reviews", CompletionKind::Function);
      expect(complete(pg, "SELECT * FROM ROWS FROM(rece|)", &catalog), "recent_reviews", CompletionKind::Function);
      expect(complete(pg, "SELECT r.comm| FROM recent_reviews(4) AS r", &catalog),
             "comment", CompletionKind::Column);
      expect(complete(pg, "SELECT r.ord| FROM recent_reviews(4) WITH ORDINALITY AS r", &catalog),
             "ordinality", CompletionKind::Column);
      expect(complete(pg, "SELECT r.ident| FROM read_rows(4) AS r(identity integer, label text)", &catalog),
             "identity", CompletionKind::Column);
      expect(complete(pg, "SELECT * FROM recent_reviews(view|)", &catalog),
             "viewer", CompletionKind::RoutineParameter);
      expect(complete(pg, "SELECT * FROM recent_reviews(4) WITH ORDI|", &catalog),
             "ORDINALITY", CompletionKind::Keyword);
      expect(complete(pg, "SELECT * FROM users u CROSS JOIN LATERAL recent_reviews(u.i|) AS r", &catalog),
             "id", CompletionKind::Column);
      expect(complete(pg, "SELECT * FROM users u CROSS JOIN LATERAL recent_reviews(u.i|", &catalog),
             "id", CompletionKind::Column);
      const auto forward = complete(pg, "SELECT * FROM users u CROSS JOIN LATERAL "
          "recent_reviews(vi|) AS r CROSS JOIN orders o", &catalog);
      expect(forward, "viewer", CompletionKind::RoutineParameter);
      check(!find(forward, "review_id", CompletionKind::Column) && !find(forward, "amount", CompletionKind::Column),
            "row function arguments included unavailable inputs");
      const auto assignments = complete(pg, "UPDATE orders o SET amount = 2 FROM recent_reviews(1) r WHERE r.rev|", &catalog);
      expect(assignments, "review_id", CompletionKind::Column);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      catalog.routines.push_back({"app", "public", "users_audit_trigger", 0, 0, false, false});
      catalog.routines.back().kind = RoutineKind::TriggerFunction;
      const std::string trigger = "CREATE TRIGGER audit_users AFTER UPDATE ON users ";
      expect(complete(pg, "CREATE TRIGGER audit AFTER UPDATE ON us|", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, "CREATE TRIGGER audit AFTER UPDATE OF na| ON users EXECUTE FUNCTION users_audit_trigger();",
                      &catalog), "name", CompletionKind::Column);
      expect(complete(pg, trigger + "FOR EACH ROW WHEN (new.na|", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, trigger + "FOR EACH ROW WHEN (old.na| IS DISTINCT FROM new.name)", &catalog),
             "name", CompletionKind::Column);
      const auto forbidden = complete(pg,
          "CREATE TRIGGER audit AFTER DELETE ON users FOR EACH ROW WHEN (new.na|)", &catalog);
      check(!find(forbidden, "name", CompletionKind::Column),
            "AFTER DELETE completion offered the NEW row");
      expect(complete(pg, trigger + "EXECUTE FU|", &catalog), "FUNCTION", CompletionKind::Keyword);
      expect(complete(pg, trigger + "EXECUTE FUNCTION users_audit_tr|", &catalog),
             "users_audit_trigger", CompletionKind::Function);
      expect(complete(pg, trigger + "EXECUTE PROCEDURE public.users_audit_tr|", &catalog),
             "users_audit_trigger", CompletionKind::Function);
      const auto ordinary = complete(pg, trigger + "EXECUTE FUNCTION calc|", &catalog);
      check(!find(ordinary, "calculate", CompletionKind::Function),
            "ordinary scalar function offered as a trigger handler");
      check(!find(complete(pg, "SELECT users_audit_t|", &catalog), "users_audit_trigger", CompletionKind::Function),
            "trigger function offered as a scalar call");
      expect(complete(pg, "CREATE CONSTRAINT TRIGGER audit AFTER UPDATE ON users FROM ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "DROP TRIGGER IF EXISTS audit ON us|", &catalog), "users", CompletionKind::Table);

      catalog.routines.back().tableResult = std::make_shared<const TableDefinition>(catalog.tables.front());
      const std::string body = "CREATE FUNCTION public.users_audit_trigger() RETURNS trigger "
                               "LANGUAGE plpgsql AS $$ BEGIN ";
      expect(complete(pg, body + "IF TG_OP = 'INSERT' THEN NEW.na| := 'updated'; END IF; "
                                "RETURN NEW; END; $$;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, body + "RETURN OLD.na|", &catalog), "name", CompletionKind::Column);
      expect(complete(pg, body + "RETURN users_audit_trigger.NEW.Disp|", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(pg, body + "NEW.name := TG_AR|", &catalog), "tg_argv", CompletionKind::Variable);
      expect(complete(pg, body + "INSERT INTO users SELECT NEW.Disp|", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(pg, body + "INSERT INTO users SELECT new.id FROM ord|", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, body + "NEW.name := calc|", &catalog), "calculate", CompletionKind::Function);
      const auto shadowed = complete(pg, body + "DECLARE new text; BEGIN RETURN NEW.na|", &catalog);
      check(!find(shadowed, "name", CompletionKind::Column), "outer NEW escaped a shadowing declaration");
      const auto sqlAlias = complete(pg, body + "PERFORM new.am| FROM orders new; RETURN NEW; END; $$;", &catalog);
      expect(sqlAlias, "amount", CompletionKind::Column);
      check(!find(complete(pg, "CREATE FUNCTION plain() RETURNS text AS $$ BEGIN RETURN TG_AR|", &catalog),
                  "tg_argv", CompletionKind::Variable), "trigger-only variables leaked into a scalar function");
      check(!find(complete(pg, body + "RETURN NEW.na|"), "name", CompletionKind::Column),
                  "offline completion invented trigger row fields");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      constexpr auto ora = Dialect::Oracle;
      const auto catalog = fixture();
      const std::string declaration = "CREATE FUNCTION read_user(p integer) RETURNS text "
                                      "LANGUAGE plpgsql AS $$ DECLARE ";
      expect(complete(pg, declaration + "row_data us|", &catalog), "users", CompletionKind::Table);
      expect(complete(pg, declaration + "name_copy public.users.Disp|%TYPE", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(pg, declaration + "row_data users%RO|", &catalog), "ROWTYPE", CompletionKind::Keyword);
      expect(complete(pg, declaration + "name_copy users.name%|", &catalog), "TYPE", CompletionKind::Keyword);
      expect(complete(pg, declaration + "name_copy p|%TYPE", &catalog), "p", CompletionKind::Variable);
      const auto array = declaration + "ids users.id%TYPE[]; BEGIN RETURN NULL; END; $$;";
      LanguageOptions pg16;
      pg16.postgresMajor = 16;
      const auto beforeArray = compileRoutine(pg, array, pg16);
      check(std::any_of(beforeArray.diagnostics.begin(), beforeArray.diagnostics.end(),
                        [](const auto &error) { return error.code == DiagnosticCode::UnsupportedVersion; }),
            "anchored array accepted before PostgreSQL 17");
      LanguageOptions pg17;
      pg17.postgresMajor = 17;
      check(compileRoutine(pg, array, pg17).ok(), "anchored array rejected on PostgreSQL 17");
      expect(complete(pg, "CREATE FUNCTION read_user(p users.i|%TYPE) RETURNS text", &catalog),
             "id", CompletionKind::Column);
      const auto returnType = complete(pg, "CREATE FUNCTION read_user() RETURNS users%|", &catalog);
      check(!find(returnType, "ROWTYPE", CompletionKind::Keyword), "PostgreSQL signature offered local-only %ROWTYPE");
      const auto row = declaration + "row_data users%ROWTYPE; BEGIN ";
      expect(complete(pg, row + "SELECT * INTO row_data FROM users; RETURN row_data.Disp|", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(pg, row + "row_data.na| := 'new'; RETURN row_data.name; END; $$;", &catalog),
             "name", CompletionKind::Column);
      const auto hidden = complete(pg, row + "DECLARE row_data text; BEGIN RETURN row_data.na|", &catalog);
      check(!find(hidden, "name", CompletionKind::Column), "record field escaped its declaration scope");

      MemoryCatalog oracle;
      oracle.tables.push_back({"app", "PUBLIC", "USERS", {{"ID",ValueType::Integer},{"NAME",ValueType::String}}});
      const std::string oraSource = "CREATE FUNCTION read_user(p PUBLIC.USERS.ID%TYPE) RETURN VARCHAR2 "
                                    "AS row_data PUBLIC.USERS%ROWTYPE; ";
      expect(complete(ora, "CREATE FUNCTION read_user RETURN PUBLIC.USERS.NA|%TYPE", &oracle, "PUBLIC"),
             "NAME", CompletionKind::Column);
      expect(complete(ora, oraSource + "BEGIN RETURN row_data.NA|; END;", &oracle, "PUBLIC"),
             "NAME", CompletionKind::Column);
    }
    for (auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
      MemoryCatalog catalog;
      auto &table = catalog.tables.emplace_back();
      table.name = "inventory";
      table.database = "app";
      table.columns = {{"sku", ValueType::Integer}, {"stock_on_hand", ValueType::Integer},
                       {"region", ValueType::String}};
      table.primaryKeyKnown = true;
      table.primaryKey = {"sku"};
      catalog.tables.push_back({"app", "", "inventory_report", {{"sku", ValueType::Integer}},
                                true, true, ObjectKind::View});
      catalog.objects.push_back({CatalogObjectKind::Index, "app", "", "idx_region", "inventory"});
      catalog.routines.push_back({"app", "", "stock_lookup", 1, 1});
      const auto at = [&](const std::string &sql) { return complete(dialect, sql, &catalog, ""); };
      expect(at("HANDLER app.inv| OPEN AS stock_rows;"), "inventory", CompletionKind::Table);
      const auto opened = at("HANDLER inv| OPEN;");
      check(!find(opened, "inventory_report", CompletionKind::View), "HANDLER can only open a base table");
      expect(at("HANDLER inventory OP| AS stock_rows;"), "OPEN", CompletionKind::Keyword);
      const std::string prefix = "HANDLER app.inventory OPEN AS stock_rows; ";
      expect(at(prefix + "HANDLER stock_r| READ FIRST;"), "stock_rows", CompletionKind::Alias);
      expect(at(prefix + "HANDLER stock_r| CLOSE;"), "stock_rows", CompletionKind::Alias);
      expect(at(prefix + "HANDLER stock_rows READ FI|;"), "FIRST", CompletionKind::Keyword);
      expect(at(prefix + "HANDLER stock_rows READ idx_r| FIRST;"), "idx_region", CompletionKind::Index);
      const auto primary = at(prefix + "HANDLER stock_rows READ PRI| FIRST;");
      expect(primary, "PRIMARY", CompletionKind::Index);
      check(find(primary, "PRIMARY", CompletionKind::Index)->insertText == "`PRIMARY`",
            "HANDLER primary index needs quotes");
      expect(at(prefix + "HANDLER stock_rows READ idx_region PR|;"), "PREV", CompletionKind::Keyword);
      expect(at(prefix + "HANDLER stock_rows READ FIRST WHERE stock_rows.stock_o| > 0;"),
             "stock_on_hand", CompletionKind::Column);
      expect(at(prefix + "HANDLER stock_rows READ FIRST WHERE ab|(stock_on_hand) > 0;"),
             "ABS", CompletionKind::Function);
      check(!find(at(prefix + "HANDLER stock_rows READ FIRST WHERE stock_l| > 0;"),
                  "stock_lookup", CompletionKind::Function), "HANDLER cannot use stored functions");
      const auto closed = at(prefix + "HANDLER stock_rows CLOSE; HANDLER stock_r| READ FIRST;");
      check(!find(closed, "stock_rows", CompletionKind::Alias), "close hides the session handler");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const std::string header = "CREATE FUNCTION read_user(user_key int) RETURNS text LANGUAGE SQL ";
      expect(complete(pg, header + "AS $$ SELECT u.Disp| FROM public.users AS u WHERE u.id=read_user.user_key $$;",
                      &catalog), "DisplayName", CompletionKind::Column);
      expect(complete(pg, header + "AS $$ SELECT name FROM us|", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, header + "AS $$ SELECT name FROM users WHERE id = user_k| $$;", &catalog),
             "user_key", CompletionKind::Variable);
      expect(complete(pg, header + "AS $$ SELECT name FROM users WHERE id = $| $$;", &catalog),
             "$1", CompletionKind::Variable);
      expect(complete(pg, header + "RETURN calc|", &catalog), "calculate", CompletionKind::Function);
      expect(complete(pg, "CREATE FUNCTION fetch_data(integer, double precision) RETURNS text "
                          "LANGUAGE SQL RETURN coalesce($|", &catalog), "$1", CompletionKind::Variable);
      expect(complete(pg, "CREATE FUNCTION fetch_data(integer, double precision) RETURNS text "
                          "LANGUAGE SQL RETURN coalesce($|", &catalog), "$2", CompletionKind::Variable);
      const auto output = complete(pg, "CREATE FUNCTION fetch_data(p int) "
          "RETURNS TABLE(id public.users.i|%TYPE) LANGUAGE SQL AS $$ SELECT p $$", &catalog);
      expect(output, "id", CompletionKind::Column);
      const std::string tableFunction = "CREATE FUNCTION result_for(integer) "
          "RETURNS TABLE(item_id integer, display_label text) LANGUAGE SQL AS $$ SELECT $1, 'label' $$; ";
      expect(complete(pg, tableFunction + "SELECT * FROM result_f|", &catalog),
             "result_for", CompletionKind::Function);
      expect(complete(pg, tableFunction + "SELECT r.display_l| FROM result_for(1) AS r", &catalog),
             "display_label", CompletionKind::Column);
      const auto scalarSet = complete(pg,
          "CREATE FUNCTION one_item(integer) RETURNS SETOF integer LANGUAGE SQL RETURN $1; "
          "SELECT r.one_i| FROM one_item(1) AS r", &catalog);
      expect(scalarSet, "one_item", CompletionKind::Column);
      const std::string plpgsql =
          "CREATE FUNCTION pl_results(input_value int) RETURNS TABLE(output_id int, display_label text) "
          "LANGUAGE plpgsql AS $$ BEGIN ";
      expect(complete(pg, plpgsql + "RETURN NEX|", &catalog), "NEXT", CompletionKind::Keyword);
      expect(complete(pg, plpgsql + "RETURN QUERY SEL|", &catalog), "SELECT", CompletionKind::Keyword);
      expect(complete(pg, plpgsql + "RETURN QUERY SELECT u.Disp| FROM users u; END; $$;", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(pg, plpgsql + "RETURN QUERY SELECT name FROM us|", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, plpgsql + "RETURN QUERY SELECT calc|", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, plpgsql + "output_i| := input_value; RETURN NEXT; END; $$;", &catalog),
             "output_id", CompletionKind::Variable);
      expect(complete(pg, plpgsql + "output_id := $|", &catalog), "$2", CompletionKind::Variable);
      expect(complete(pg, plpgsql + "RETURN QUERY EXECUTE 'SELECT $1' USING input_v|", &catalog),
             "input_value", CompletionKind::Variable);
      expect(complete(pg, plpgsql + "RETURN QUERY EXECUTE calc|", &catalog),
             "calculate", CompletionKind::Function);
      auto boundOutput = complete(pg, plpgsql + "output_id := 1; RETURN NEXT; END; $$; "
                                               "SELECT p.disp| FROM pl_results(1) p;", &catalog);
      expect(boundOutput, "display_label", CompletionKind::Column);
      expect(complete(pg, header + "BEGIN ATOMIC SELECT u.Disp| FROM users u; END;", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(pg, "CREATE PROCEDURE fill_data(value int) BEGIN ATOMIC "
                            "INSERT INTO ord|; END;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "CREATE PROCEDURE log_data(value int) LANGUAGE SQL BEGIN ATOMIC "
                            "CALL process_or|(value); END;", &catalog),
             "process_order", CompletionKind::Procedure);
      check(!find(complete(pg, header + "AS $$ SELECT FOU| $$;", &catalog), "found", CompletionKind::Variable),
            "PL/pgSQL status variable entered a LANGUAGE SQL body");
      const auto previous = compileRoutine(pg, header + "RETURN 'ok';");
      check(previous.ok(), "standard SQL function body did not parse");
      LanguageOptions pg13;
      pg13.postgresMajor = 13;
      const auto beforeStandardBody = compileRoutine(pg, header + "RETURN 'ok';", pg13);
      check(!beforeStandardBody.diagnostics.empty() &&
            beforeStandardBody.diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
            "standard SQL function body accepted before PostgreSQL 14");
    }
    {
      constexpr auto my = Dialect::MySQL;
      constexpr auto ma = Dialect::MariaDB;
      const auto catalog = fixture();
      expect(complete(my, "SELECT GROUP_CONCAT(name O|) FROM users"), "ORDER BY", CompletionKind::Keyword);
      expect(complete(my, "SELECT GROUP_CONCAT(name ORDER B|) FROM users"), "BY", CompletionKind::Keyword);
      expect(complete(my, "SELECT GROUP_CONCAT(name ORDER BY id DESC SE|) FROM users"),
             "SEPARATOR", CompletionKind::Keyword);
      expect(complete(my, "SELECT GROUP_CONCAT(name SEPARATOR |) FROM users"), "', '", CompletionKind::Snippet);
      expect(complete(my, "SELECT GROUP_CONCAT(o.id ORDER BY o.am|) FROM app.orders o", &catalog),
             "amount", CompletionKind::Column);
      expect(complete(ma, "SELECT GROUP_CONCAT(name SEPARATOR ',' LI|) FROM users"), "LIMIT", CompletionKind::Keyword);
      expect(complete(ma, "SELECT GROUP_CONCAT(name LIMIT 2 OF|) FROM users"), "OFFSET", CompletionKind::Keyword);
      expect(complete(ma, "SELECT GROUP_CONCAT(name LIMIT 1, |) FROM users"), "?", CompletionKind::Snippet);
      check(!find(complete(my, "SELECT GROUP_CONCAT(name LI|) FROM users"), "LIMIT", CompletionKind::Keyword),
            "MySQL completion advertised the MariaDB aggregate LIMIT");
      check(!find(complete(my, "SELECT vendor.group_concat(name SE|) FROM users"), "SEPARATOR", CompletionKind::Keyword),
            "aggregate grammar leaked to a qualified user function");
      check(complete(my, "SELECT GROUP_CONCAT(name SEPARATOR X'7|C') FROM users").suppressed,
            "completion entered a binary separator");

    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      constexpr auto my = Dialect::MySQL;
      constexpr auto ms = Dialect::SQLServer;
      constexpr auto sq = Dialect::SQLite;
      auto catalog = fixture();
      catalog.tables.push_back({"app", "public", "orders_view", {}, true, true, ObjectKind::View});
      catalog.routines.push_back({"app", "public", "read_orders", 0, 1, false, false,
                                  ValueType::Unknown, RoutineKind::TableFunction});
      catalog.routines.push_back({"app", "public", "report_total", 1, 1, false, false,
                                  ValueType::Decimal, RoutineKind::Aggregate});
      const auto relation = [&](Dialect dialect, const std::string &sql) {
        const auto result = complete(dialect, sql, &catalog);
        check(find(result, "orders", CompletionKind::Table), "missing orders in " + sql);
      };
      relation(pg, "SELECT * FROM ONLY (ord|");
      relation(pg, "DELETE FROM users USING public.ord|");
      relation(pg, "MERGE INTO users u USING public.ord|");
      relation(pg, "TRUNCATE ONLY users, ONLY public.ord|");
      relation(pg, "COPY public.ord|");
      relation(pg, "VACUUM (ANALYZE) public.ord|");
      expect(complete(pg, "COPY public.orders(am|", &catalog), "amount", CompletionKind::Column);
      const auto suggestCopy = [&](std::string sql, int major = 19) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.postgresMajor = major;
        return completeSql(pg, std::move(sql), cursor, &catalog, {"app", "public", pg}, options);
      };
      expect(suggestCopy("COPY (SELECT 1) T|"), "TO", CompletionKind::Keyword);
      expect(suggestCopy("COPY public.orders F|"), "FROM", CompletionKind::Keyword);
      expect(suggestCopy("COPY public.orders TO STD|"), "STDOUT", CompletionKind::Keyword);
      expect(suggestCopy("COPY public.orders TO STDOUT WITH (FORMAT J|"), "JSON", CompletionKind::Keyword);
      expect(suggestCopy("COPY public.orders TO STDOUT WITH (FORMAT JSON, FO|"), "FORCE_ARRAY", CompletionKind::Keyword);
      expect(suggestCopy("COPY public.orders TO STDOUT WITH (FORMAT JSON, FORCE_ARRAY F|"), "FALSE", CompletionKind::Keyword);
      check(!find(suggestCopy("COPY public.orders FROM STDIN WITH (FORMAT J|"), "JSON", CompletionKind::Keyword),
            "COPY FROM offered the export-only JSON format");
      check(!find(suggestCopy("COPY public.orders TO STDOUT WITH (FORMAT J|", 18), "JSON", CompletionKind::Keyword),
            "PostgreSQL 18 offered the later JSON COPY format");
      const auto jsonOptions = suggestCopy("COPY public.orders TO STDOUT WITH (FORMAT JSON, |");
      check(!find(jsonOptions, "FORMAT", CompletionKind::Keyword) &&
            !find(jsonOptions, "FORCE_QUOTE", CompletionKind::Keyword) &&
            !find(jsonOptions, "DELIMITER", CompletionKind::Keyword),
            "JSON COPY offered an incompatible or already specified option");
      expect(complete(pg, "VACUUM (ANALYZE) public.orders(am|", &catalog), "amount", CompletionKind::Column);
      const std::string merge = "MERGE INTO orders o USING users u ON o.user_id=u.id ";
      expect(complete(pg, merge + "WHEN MATCHED THEN UPDATE SET am|", &catalog), "amount", CompletionKind::Column);
      expect(complete(pg, merge + "WHEN NOT MATCHED THEN INSERT (am|", &catalog), "amount", CompletionKind::Column);
      check(!find(complete(pg, merge + "WHEN NOT MATCHED THEN INSERT (na|", &catalog), "name", CompletionKind::Column),
            "MERGE INSERT target columns escaped to its source");

      relation(pg, "CREATE INDEX age_index ON public.ord|");
      relation(my, "INSERT IGNORE app.ord|");
      relation(my, "UPDATE LOW_PRIORITY IGNORE app.ord|");
      relation(my, "CREATE TABLE clone LIKE ord|");
      relation(my, "RENAME TABLE users TO renamed, ord|");
      relation(ms, "UPDATE TOP (2) [public].ord|");
      relation(ms, "INSERT TOP (2) INTO [public].ord|");
      relation(ms, "DROP INDEX ix_orders ON [public].ord|");
      relation(sq, "INSERT OR IGNORE INTO ord|");
      relation(sq, "CREATE TRIGGER stream AFTER INSERT ON ord|");
      relation(pg, "CREATE PROCEDURE p() LANGUAGE plpgsql AS $$ "
                   "BEGIN DELETE FROM users USING public.ord|; END; $$;");
      const auto values = complete(my, "INSERT IGNORE ord|", &catalog);
      check(!find(values, "read_orders", CompletionKind::Function), "INSERT target offered a row function");
      const auto constraint = complete(pg, "CREATE TABLE child(id int REFERENCES ord|", &catalog);
      expect(constraint, "orders", CompletionKind::Table);
      check(!find(constraint, "orders_view", CompletionKind::View), "foreign key offered a view");
      const auto declared = complete(pg, "CREATE TABLE ord|", &catalog);
      check(!find(declared, "orders", CompletionKind::Table), "new table name offered an existing table");
      expect(complete(pg, "SELECT * FROM users, public.read_or|", &catalog), "read_orders", CompletionKind::Function);
      expect(complete(pg, "WITH candidate_orders AS (SELECT id FROM orders) "
                          "SELECT * FROM candidate_o| WHERE", &catalog), "candidate_orders", CompletionKind::Table);
      expect(complete(pg, "WITH outer_orders AS (SELECT id FROM orders), "
                          "step_two AS (SELECT * FROM outer_o| WHERE) SELECT * FROM step_two", &catalog),
             "outer_orders", CompletionKind::Table);
      const auto outside = complete(pg, "SELECT (WITH shadowed AS (SELECT 1 AS id) "
                                        "SELECT id FROM shadowed) FROM sh| WHERE", &catalog);
      check(!find(outside, "shadowed", CompletionKind::Table), "incomplete outer query inherited a nested CTE");
      const auto lateral = complete(pg, "SELECT * FROM users u CROSS JOIN LATERAL read_or|", &catalog);
      expect(lateral, "read_orders", CompletionKind::Function);
      check(!find(complete(pg, "SELECT * FROM users u CROSS JOIN LATERAL ord|", &catalog),
                  "orders", CompletionKind::Table), "PostgreSQL LATERAL suggested a bare table");
      const auto apply = complete(ms, "SELECT * FROM [public].users u CROSS APPLY [public].read_or|", &catalog);
      expect(apply, "read_orders", CompletionKind::Function);
      check(!find(complete(ms, "SELECT * FROM [public].users u CROSS APPLY ord|", &catalog),
                  "orders", CompletionKind::Table), "SQL Server APPLY suggested a bare table");
      check(!find(complete(pg, "TABLE read_or|", &catalog), "read_orders", CompletionKind::Function),
            "TABLE statement offered a function call");

      check(!find(complete(pg, "SELECT * FROM public.report_to|", &catalog), "report_total", CompletionKind::Function),
            "FROM offered an aggregate as a table source");
      const auto udf = complete(ms, "SELECT calc|", &catalog);
      const auto *sqlServerFunction = find(udf, "public.calculate", CompletionKind::Function);
      check(sqlServerFunction && sqlServerFunction->insertText == "[public].calculate()",
            "SQL Server scalar function candidate is missing its schema");
      expect(complete(pg, "CALL public.process_or|", &catalog), "process_order", CompletionKind::Procedure);
      expect(complete(ms, "EXEC @result = [public].proc|", &catalog), "process_order", CompletionKind::Procedure);
      const auto sqlServerExec = complete(ms, "EXECUTE @result = [public].calc|", &catalog);
      const auto *execFunction = find(sqlServerExec, "calculate", CompletionKind::Function);
      check(execFunction && execFunction->insertText == "calculate",
            "SQL Server EXECUTE scalar function added parentheses");
      check(!find(complete(ms, "EXECUTE (proc|", &catalog), "process_order", CompletionKind::Procedure),
            "SQL Server dynamic EXECUTE offered a stored procedure name");
      check(!find(complete(my, "EXECUTE proc|", &catalog), "process_order", CompletionKind::Procedure),
            "MySQL EXECUTE offered a stored procedure where a prepared name is required");
      expect(complete(pg, "CREATE FUNCTION repeat_value(v INT) RETURNS INT LANGUAGE plpgsql AS $$ "
                          "BEGIN RETURN repeat_v|(v); END; $$;", &catalog), "repeat_value", CompletionKind::Function);
      const auto punctuation = [&](Dialect dialect, std::string sql) {
        CompletionOptions options;
        options.columnListOnly = true;
        const auto cursor = sql.find('|');
        check(cursor != std::string::npos, "missing punctuation cursor");
        sql.erase(cursor, 1);
        return completeSql(dialect, sql, cursor, &catalog, {"app", "public", dialect}, options);
      };
      expect(punctuation(pg, "SELECT * FROM users u,|"), "orders", CompletionKind::Table);
      expect(punctuation(pg, "SELECT id,| FROM orders"), "amount", CompletionKind::Column);
      expect(punctuation(pg, "SELECT id,| FROM orders"), "calculate", CompletionKind::Function);
      expect(punctuation(my, "SELECT * FROM orders WHERE ABS(|"), "amount", CompletionKind::Column);
      expect(punctuation(pg, "SELECT * FROM orders WHERE calculate(|"), "amount", CompletionKind::Column);
      const auto create = punctuation(pg, "CREATE TABLE fresh (|");
      check(!find(create, "orders", CompletionKind::Table) && !find(create, "calculate", CompletionKind::Function),
            "punctuation offered existing objects in a column declaration");

      expect(complete(pg, "CREATE OR REPLACE VIEW v AS SELECT calculate(o.am|) FROM orders o", &catalog),
             "amount", CompletionKind::Column);
    }
    {
      constexpr auto sq = Dialect::SQLite;
      auto catalog = fixture();
      catalog.tables.push_back({"app", "main", "inventory", {{"id", ValueType::Integer}}});
      catalog.objects.push_back({CatalogObjectKind::Index,"app","main","idx_inventory","inventory",{}});
      expect(complete(sq, "VAC|"), "VACUUM", CompletionKind::Keyword);
      expect(complete(sq, "VACUUM ma|"), "main", CompletionKind::Schema);
      expect(complete(sq, "VACUUM main I|"), "INTO", CompletionKind::Keyword);
      expect(complete(sq, "VACUUM INTO |"), "'backup.sqlite'", CompletionKind::Snippet);
      expect(complete(sq, "ANA|"), "ANALYZE", CompletionKind::Keyword);
      expect(complete(sq, "ANALYZE ma|"), "main", CompletionKind::Schema);
      expect(complete(sq, "ANALYZE main.inv|", &catalog), "inventory", CompletionKind::Table);
      expect(complete(sq, "REINDEX main.idx|", &catalog), "idx_inventory", CompletionKind::Index);
      expect(complete(sq, "REINDEX NO|"), "NOCASE", CompletionKind::Keyword);
      const auto schema = complete(sq, "REINDEX ma|");
      const auto *main = find(schema, "main", CompletionKind::Schema);
      check(main && main->insertText == "main.", "REINDEX schema completion omitted the object separator");
      check(!find(complete(sq, "VACUUM main.|", &catalog), "inventory", CompletionKind::Table),
            "VACUUM completion suggested a table instead of a schema");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      expect(complete(ora, "SELECT LISTAGG(name, ', ' ON O| FROM users"), "OVERFLOW", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name ON OVERFLOW T| FROM users"), "TRUNCATE", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name ON OVERFLOW E| FROM users"), "ERROR", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name, ',' O|) FROM users"), "ON OVERFLOW", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name, ',' ON OVERFLOW TRUNCATE '...' WIT|) FROM users"),
             "WITHOUT COUNT", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name ON OVERFLOW TRUNCATE WITHOUT C|) FROM users"),
             "COUNT", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name ON OVERFLOW ERROR) W| FROM users"),
             "WITHIN GROUP", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name) WITHIN G| FROM users"), "GROUP", CompletionKind::Keyword);
      expect(complete(ora, "SELECT LISTAGG(name) WITHIN GROUP (O| FROM users"), "ORDER BY", CompletionKind::Keyword);
      const auto analytic = complete(ora, "SELECT LISTAGG(name) WITHIN GROUP (ORDER BY id) OVER (| FROM users");
      expect(analytic, "PARTITION BY", CompletionKind::Keyword);
      check(!find(analytic, "ORDER BY", CompletionKind::Keyword), "LISTAGG completion proposed an analytic ordering clause");
      check(!find(complete(ora, "SELECT vendor.listagg(name, ',' O|) FROM users"), "ON OVERFLOW", CompletionKind::Keyword),
            "Oracle LISTAGG grammar leaked to a schema-qualified user function");
    }
    {
      auto catalog = fixture();
      catalog.objects = {{CatalogObjectKind::Index,"app","public","ix_email","users",{}},
                         {CatalogObjectKind::Index,"app","public","ix_order_user","orders",{}},
                         {CatalogObjectKind::Index,"app","public","ix_order_date","orders",{}, {"user_id", "id"}},
                         {CatalogObjectKind::Index,"app","public","PRIMARY","orders",{}},
                         {CatalogObjectKind::Index,"other","public","ix_unrelated","orders",{}}};
      for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
        expect(complete(dialect, "SELECT * FROM orders o F|", &catalog), "FORCE INDEX", CompletionKind::Keyword);
        expect(complete(dialect, "SELECT * FROM orders FORCE I|", &catalog), "INDEX", CompletionKind::Keyword);
        expect(complete(dialect, "SELECT * FROM orders FORCE INDEX FOR O|", &catalog), "ORDER BY", CompletionKind::Keyword);
        expect(complete(dialect, "SELECT * FROM orders FORCE INDEX FOR ORDER B|", &catalog), "BY", CompletionKind::Keyword);
        const auto names = complete(dialect, "SELECT * FROM users u JOIN orders o USE KEY FOR JOIN (|", &catalog);
        expect(names, "ix_order_user", CompletionKind::Index);
        const auto *primary = find(names, "PRIMARY", CompletionKind::Index);
        check(primary && primary->insertText == "PRIMARY", "native primary index spelling was lost");
        check(!find(names, "ix_email", CompletionKind::Index) && !find(names, "ix_unrelated", CompletionKind::Index),
              "index completion leaked other table/schema candidates");
        const auto next = complete(dialect, "SELECT * FROM users, orders USE INDEX (ix_order_user, |)", &catalog);
        expect(next, "ix_order_date", CompletionKind::Index);
        check(!find(next, "ix_order_user", CompletionKind::Index), "index completion repeated an earlier name");
        expect(complete(dialect, "SELECT * FROM orders USE INDEX (ix_order_date) IGNORE INDEX (ix_order_u|", &catalog),
               "ix_order_user", CompletionKind::Index);
      }
      expect(complete(Dialect::MySQL, "SELECT * FROM app.orders PARTITION (p0) AS o FORCE INDEX (ix_order_u|", &catalog),
             "ix_order_user", CompletionKind::Index);
      check(!find(complete(Dialect::MySQL, "DELETE QUICK FROM orders F|", &catalog), "FORCE INDEX", CompletionKind::Keyword),
            "single-table MySQL DELETE received a source hint");
      expect(complete(Dialect::SQLite, "SELECT * FROM orders AS o IND|", &catalog), "INDEXED BY", CompletionKind::Keyword);
      expect(complete(Dialect::SQLite, "UPDATE orders INDEXED B|", &catalog), "BY", CompletionKind::Keyword);
      expect(complete(Dialect::SQLite, "DELETE FROM orders NOT I|", &catalog), "INDEXED", CompletionKind::Keyword);
      expect(complete(Dialect::SQLite, "SELECT * FROM orders INDEXED BY ix_order_d|", &catalog),
             "ix_order_date", CompletionKind::Index);
      expect(complete(Dialect::SQLite, "CREATE TABLE samples (v INT); CREATE INDEX ix_sample ON samples(v); "
                   "SELECT * FROM samples INDEXED BY ix_s|;"), "ix_sample", CompletionKind::Index);
      check(!find(complete(Dialect::SQLite, "WITH orders AS (SELECT id FROM users) "
                           "SELECT * FROM orders INDEXED BY ix_order_d|", &catalog), "ix_order_date", CompletionKind::Index),
            "index completion treated a shadowed CTE name as a physical table");
      CompletionOptions punctuation;
      punctuation.columnListOnly = true;
      const std::string list = "SELECT * FROM orders FORCE INDEX (";
      expect(completeSql(Dialect::MySQL, list, list.size(), &catalog, {"app", "public"}, punctuation),
             "ix_order_user", CompletionKind::Index);
      constexpr auto ms = Dialect::SQLServer;
      expect(complete(ms, "SELECT * FROM public.orders AS o W|", &catalog), "WITH", CompletionKind::Keyword);
      expect(complete(ms, "SELECT * FROM orders o WITH (NO|", &catalog), "NOLOCK", CompletionKind::Keyword);
      expect(complete(ms, "SELECT * FROM orders WITH (INDEX = ix_order_d|", &catalog),
             "ix_order_date", CompletionKind::Index);
      expect(complete(ms, "SELECT * FROM orders WITH (FORCESEEK (ix_order_u|", &catalog),
             "ix_order_user", CompletionKind::Index);
      const auto firstKey = complete(ms, "SELECT * FROM public.orders o WITH (FORCESEEK (ix_order_date (|", &catalog);
      expect(firstKey, "user_id", CompletionKind::Column);
      check(!find(firstKey, "id", CompletionKind::Column) && !find(firstKey, "amount", CompletionKind::Column),
            "FORCESEEK first-column candidates included nonleading columns");
      const auto secondKey = complete(ms, "SELECT * FROM orders WITH (FORCESEEK (ix_order_date (user_id, |", &catalog);
      expect(secondKey, "id", CompletionKind::Column);
      check(!find(secondKey, "user_id", CompletionKind::Column), "FORCESEEK repeated its first key");
      const auto wrongFirst = complete(ms, "SELECT * FROM orders WITH (FORCESEEK (ix_order_date (id, |", &catalog);
      check(!find(wrongFirst, "user_id", CompletionKind::Column), "FORCESEEK proposed a non-leading prefix");
      const std::string declared = "CREATE TABLE samples (id int, region int, note int); "
          "CREATE INDEX ix_region ON samples(region, id) INCLUDE (note); "
          "SELECT * FROM samples WITH (FORCESEEK (ix_region (|";
      const auto scriptKeys = complete(ms, declared);
      expect(scriptKeys, "region", CompletionKind::Column);
      check(!find(scriptKeys, "note", CompletionKind::Column), "FORCESEEK proposed an INCLUDE column");
      expect(complete(ms, "SELECT * FROM orders WITH (INDEX (ix_order_user, ix_order_d|", &catalog),
             "ix_order_date", CompletionKind::Index);
      const auto joinHints = complete(ms, "SELECT * FROM users AS u JOIN orders o WITH (INDEX (ix_|", &catalog);
      expect(joinHints, "ix_order_date", CompletionKind::Index);
      check(!find(joinHints, "ix_email", CompletionKind::Index), "SQL Server index suggestions leaked from the other side of JOIN");
      const auto compatible = complete(ms, "SELECT * FROM orders WITH (ROWLOCK, |", &catalog);
      expect(compatible, "UPDLOCK", CompletionKind::Keyword);
      check(!find(compatible, "TABLOCK", CompletionKind::Keyword) && !find(compatible, "ROWLOCK", CompletionKind::Keyword),
            "SQL Server suggestions included conflicting or repeated granularities");
      const auto write = complete(ms, "UPDATE TOP (10) orders WITH (|", &catalog);
      expect(write, "TABLOCK", CompletionKind::Keyword);
      check(!find(write, "NOLOCK", CompletionKind::Keyword) && !find(write, "INDEX", CompletionKind::Keyword),
            "SQL Server write target received inapplicable hints");
      const std::string sqlServerList = "SELECT * FROM public.orders WITH (";
      expect(completeSql(ms, sqlServerList, sqlServerList.size(), &catalog, {"app", "public"}, punctuation),
             "NOLOCK", CompletionKind::Keyword);
      check(!find(complete(ms, "WITH q AS (SELECT 1 AS id) SELECT * FROM q WHERE id IN (NO|", &catalog),
                  "NOLOCK", CompletionKind::Keyword), "SQL Server hint completion escaped its WITH list");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const std::string recursive = "WITH RECURSIVE walk(id, parent_id) AS "
          "(SELECT 1, 0 UNION ALL SELECT id+1, id FROM walk WHERE id<4) ";
      expect(complete(pg, recursive + "SE|"), "SEARCH", CompletionKind::Keyword);
      expect(complete(pg, recursive + "SEARCH B|"), "BREADTH FIRST", CompletionKind::Keyword);
      expect(complete(pg, recursive + "SEARCH DEPTH F|"), "FIRST", CompletionKind::Keyword);
      expect(complete(pg, recursive + "SEARCH DEPTH FIRST B|"), "BY", CompletionKind::Keyword);
      expect(complete(pg, recursive + "SEARCH DEPTH FIRST BY pa|"), "parent_id", CompletionKind::Column);
      const auto keys = complete(pg, recursive + "CYCLE id, |", &catalog);
      expect(keys, "parent_id", CompletionKind::Column);
      check(!find(keys, "id", CompletionKind::Column), "recursive traversal repeated a prior key candidate");
      expect(complete(pg, recursive + "CYCLE id S|"), "SET", CompletionKind::Keyword);
      expect(complete(pg, recursive + "SEARCH BREADTH FIRST BY id SET visit C|"), "CYCLE", CompletionKind::Keyword);
      expect(complete(pg, recursive + "CYCLE id SET marked T|"), "TO", CompletionKind::Keyword);
      expect(complete(pg, recursive + "CYCLE id SET marked TO TRUE D|"), "DEFAULT", CompletionKind::Keyword);
      expect(complete(pg, recursive + "CYCLE id SET marked TO TRUE DEFAULT FALSE U|"), "USING", CompletionKind::Keyword);
      expect(complete(pg, recursive + "CYCLE id SET marked USING trail SELECT w.tr| FROM walk w"),
             "trail", CompletionKind::Column);
      expect(complete(pg, recursive + "SEARCH DEPTH FIRST BY id SET visit_order SELECT w.vi| FROM walk w"),
             "visit_order", CompletionKind::Column);
      check(!find(complete(pg, "WITH RECURSIVE w(id) AS (SELECT 1) S|"), "SEARCH", CompletionKind::Keyword),
            "SEARCH suggested for a WITH item without a recursive term");
      CompletionOptions pg13;
      pg13.language.postgresMajor = 13;
      const auto oldServer = recursive + "S";
      check(!find(completeSql(pg, oldServer, oldServer.size(), &catalog, {}, pg13), "SEARCH", CompletionKind::Keyword),
            "PostgreSQL 13 received a PostgreSQL 14 traversal suggestion");
      expect(complete(pg, "SELECT id FROM orders FOR N|", &catalog), "NO KEY UPDATE", CompletionKind::Keyword);
      expect(complete(pg, "SELECT id FROM orders FOR NO KEY |", &catalog), "UPDATE", CompletionKind::Keyword);
      expect(complete(pg, "SELECT id FROM orders FOR KEY SHARE S|", &catalog), "SKIP LOCKED", CompletionKind::Keyword);
      const auto targets = complete(pg, "SELECT task.id FROM orders task FOR NO KEY UPDATE OF t|", &catalog);
      expect(targets, "task", CompletionKind::Alias);
      check(!find(targets, "orders", CompletionKind::Alias), "locking completion exposed the hidden base name");
      expect(complete(pg, "SELECT DISTINCT O|", &catalog), "ON", CompletionKind::Keyword);
      expect(complete(pg, "SELECT DISTINCT ON (u.na|) u.id FROM users u;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "SELECT DISTINCT ON (u.na| FROM users u;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "SELECT DISTINCT ON (cus|) u.name AS customer FROM users u;", &catalog),
             "customer", CompletionKind::Column);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING W|", &catalog), "WITH", CompletionKind::Keyword);
      expect(complete(pg, "INSERT INTO users OV|", &catalog), "OVERRIDING", CompletionKind::Keyword);
      expect(complete(pg, "INSERT INTO users OVERRIDING U|", &catalog), "USER VALUE", CompletionKind::Keyword);
      expect(complete(pg, "INSERT INTO users OVERRIDING SYSTEM V|", &catalog), "VALUE", CompletionKind::Keyword);
      expect(complete(pg, "INSERT INTO users OVERRIDING SYSTEM VALUE S|", &catalog), "SELECT", CompletionKind::Keyword);
      expect(complete(pg, "MERGE INTO users u USING orders o ON u.id=o.user_id WHEN NOT MATCHED THEN INSERT OVERRIDING S|", &catalog),
             "SYSTEM VALUE", CompletionKind::Keyword);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING WITH (O|", &catalog), "OLD AS", CompletionKind::Keyword);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING WITH (OLD A|", &catalog), "AS", CompletionKind::Keyword);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING WITH (OLD AS was, N|", &catalog), "NEW AS", CompletionKind::Keyword);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING old.na|;", &catalog), "name", CompletionKind::Column);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING WITH (OLD AS was) was.na|;", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "UPDATE users SET name='new' RETURNING na|;", &catalog), "name", CompletionKind::Column);
      const auto assignment = complete(pg, "UPDATE users SET name=ol| RETURNING old.name;", &catalog);
      check(!find(assignment, "old", CompletionKind::Alias), "old row leaked into UPDATE expressions");
      expect(complete(pg, "MERGE INTO users u USING orders o ON u.id=o.user_id WHEN MATCHED THEN DELETE RETURNING merg|;", &catalog),
             "MERGE_ACTION", CompletionKind::Function);
      CompletionOptions server17;
      server17.language.postgresMajor = 17;
      const auto beforeOutput = std::string("UPDATE users SET name='new' RETURNING ");
      const auto older = completeSql(pg, beforeOutput + "old", beforeOutput.size() + 3, &catalog, {"app", "public", pg}, server17);
      check(!find(older, "old", CompletionKind::Alias), "PostgreSQL 17 offered an 18 row alias");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "public", "JOBS", {{"ID", ValueType::Integer},
          {"OWNER_ID", ValueType::Integer}}, true, true});
      expect(complete(oracle, "SELECT id FROM jobs FOR UPDATE W|", &catalog), "WAIT", CompletionKind::Keyword);
      expect(complete(oracle, "SELECT id FROM jobs FOR UPDATE WAIT F|", &catalog), "FOREVER", CompletionKind::Keyword);
      const auto units = complete(oracle, "SELECT id FROM jobs FOR UPDATE OF owner_id WAIT 1 |", &catalog);
      for (const char *unit : {"SECONDS", "MILLISECONDS", "MICROSECONDS"})
        expect(units, unit, CompletionKind::Keyword);
      CompletionOptions oracle19;
      oracle19.language.oracleMajor = 19;
      const std::string afterInterval = "SELECT id FROM jobs FOR UPDATE WAIT 1 ";
      check(!find(completeSql(oracle, afterInterval, afterInterval.size(), &catalog,
                 {"app", "public", oracle}, oracle19), "MILLISECONDS", CompletionKind::Keyword),
            "Oracle 19 offered extended lock timeout units");
      const auto targets = complete(oracle, "SELECT j.id FROM jobs j FOR UPDATE OF j.o|", &catalog);
      expect(targets, "OWNER_ID", CompletionKind::Column);
      check(!find(complete(oracle, "SELECT id FROM jobs FOR |", &catalog), "SHARE", CompletionKind::Keyword),
          "Oracle offered the PostgreSQL/MySQL lock strength");
      expect(complete(oracle, "SELECT id FROM jobs CON|", &catalog), "CONNECT BY", CompletionKind::Keyword);
      expect(complete(oracle, "SELECT id FROM jobs CONNECT B|", &catalog), "BY", CompletionKind::Keyword);
      expect(complete(oracle, "SELECT id FROM jobs CONNECT BY N|", &catalog), "NOCYCLE", CompletionKind::Keyword);
      expect(complete(oracle, "SELECT id FROM jobs CONNECT BY PRI| id = owner_id;", &catalog),
             "PRIOR", CompletionKind::Keyword);
      expect(complete(oracle, "SELECT LEV| FROM DUAL CONNECT BY LEVEL <= 3;"), "LEVEL", CompletionKind::Keyword);
      expect(complete(oracle, "SELECT CON| FROM jobs CONNECT BY NOCYCLE PRIOR id = owner_id;", &catalog),
             "CONNECT_BY_ISCYCLE", CompletionKind::Keyword);
      check(!find(complete(oracle, "SELECT CON| FROM jobs CONNECT BY PRIOR id = owner_id;", &catalog),
                  "CONNECT_BY_ISCYCLE", CompletionKind::Keyword), "cycle flag requires NOCYCLE in completion");
      expect(complete(oracle, "SELECT id FROM jobs CONNECT BY PRIOR id = owner_id ORDER S|", &catalog),
             "SIBLINGS BY", CompletionKind::Keyword);
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const auto lock = complete(mysql, "(SELECT id FROM jobs j) UNION ALL "
          "(SELECT id FROM claims c) FOR UPDATE OF |");
      expect(lock, "c", CompletionKind::Alias);
      check(!find(lock, "j", CompletionKind::Alias), "trailing union lock offered a left-operand alias");
      const auto afterInto = complete(mysql, "SELECT id FROM jobs j UNION ALL "
          "(SELECT id FROM claims c) LIMIT 1 INTO @chosen FOR SHARE OF |");
      expect(afterInto, "c", CompletionKind::Alias);
      check(!find(afterInto, "j", CompletionKind::Alias), "an INTO destination changed the lock scope");
      const auto layeredLock = complete(mysql, "SELECT 9 AS id UNION ALL "
          "((SELECT c.id FROM claims c LIMIT 3) LIMIT 2) LIMIT 1 FOR UPDATE OF |");
      expect(layeredLock, "c", CompletionKind::Alias);
      check(!find(layeredLock, "__quesail_query_result", CompletionKind::Alias),
            "a layered lock offered an internal output relation instead of an operand alias");
      expect(complete(mysql, "INSERT INTO sales VALUES R|"), "ROW", CompletionKind::Keyword);
      expect(complete(mysql, "INSERT INTO sales VALUES ROW(1), R|"), "ROW", CompletionKind::Keyword);
      check(!find(complete(mysql, "INSERT INTO sales VALUE R|"), "ROW", CompletionKind::Keyword),
            "singular VALUE offered a ROW constructor");
      expect(complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTI|"), "PARTITION BY", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTITION BY R|"), "RANGE", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTITION BY RANGE C|"), "COLUMNS", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTITION BY RANGE (Y|"), "YEAR", CompletionKind::Function);
      expect(complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTITION BY RANGE (YEAR(so|"), "sold", CompletionKind::Column);
      const auto secondColumn = complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTITION BY RANGE COLUMNS (id, |");
      expect(secondColumn, "sold", CompletionKind::Column);
      check(!find(secondColumn, "id", CompletionKind::Column), "partition column completion suggested a repeated field");
      expect(complete(mysql, "CREATE TABLE sales (id INT) PARTITION BY LIST (id) (PARTITION one VA|"),
             "VALUES IN", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT) PARTITION BY RANGE (id) (PARTITION all_rows VALUES LESS THAN (MA|"),
             "MAXVALUE", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT) PARTITION BY RANGE (id) SUB|"),
             "SUBPARTITION BY", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT) PARTITION BY RANGE (id) PARTITIONS 2 SUBPARTITION BY LINEAR H|"),
             "HASH", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT, sold DATE) PARTITION BY RANGE (id) SUBPARTITION BY KEY (so|"),
             "sold", CompletionKind::Column);
      expect(complete(mysql, "CREATE TABLE sales (id INT) PARTITION BY RANGE (id) SUBPARTITION BY HASH (id) SUBP|"),
             "SUBPARTITIONS", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE TABLE sales (id INT) PARTITION BY RANGE (id) SUBPARTITION BY HASH (id) "
                             "(PARTITION p VALUES LESS THAN (10) (SUBPARTITION p1, SUB|"),
             "SUBPARTITION", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER TABLE sales TRUN|"), "TRUNCATE PARTITION", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER TABLE sales DROP PAR|"), "PARTITION", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER TABLE sales ADD PARTITION P|"), "PARTITIONS", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE archive WITHOUT V|"),
             "VALIDATION", CompletionKind::Keyword);
      const auto partitions = complete(mysql, "SELECT * FROM app.sales PAR|");
      expect(partitions, "PARTITION", CompletionKind::Keyword);
      const auto *selection = find(partitions, "PARTITION", CompletionKind::Keyword);
      check(selection->insertText == "PARTITION ()" && selection->cursor + 1 == selection->insertText.size(),
            "partition completion did not place the caret inside the name list");
    }
    {
      constexpr auto sqlite = Dialect::SQLite;
      const auto catalog = fixture();
      const auto laterTarget = complete(sqlite,
          "INSERT INTO users VALUES(1,'a','b') ON CONFLICT(id) DO NOTHING ON CONFLICT(i|", &catalog);
      expect(laterTarget, "id", CompletionKind::Column);
      expect(complete(sqlite,
          "INSERT INTO users VALUES(1,'a','b') ON CONFLICT(id) DO NOTHING ON CONFLICT DO U|", &catalog),
          "UPDATE SET", CompletionKind::Keyword);
      expect(complete(sqlite,
          "INSERT INTO users VALUES(1,'a','b') ON CONFLICT(id) DO UPDATE SET name='x' ON CONFLICT DO UPDATE SET na|",
          &catalog), "name", CompletionKind::Column);
      expect(complete(sqlite,
          "INSERT INTO users VALUES(1,'a','b') ON CONFLICT(id) DO NOTHING ON CONFLICT DO UPDATE SET name=excluded.na|;",
          &catalog), "name", CompletionKind::Column);
      const auto returning = complete(sqlite,
          "INSERT INTO users VALUES(1,'a','b') ON CONFLICT DO UPDATE SET name=excluded.name RETURNING excl|;", &catalog);
      check(!find(returning, "excluded", CompletionKind::Alias), "proposed UPSERT row leaked into RETURNING");
    }
    {
      constexpr auto sqlServer = Dialect::SQLServer;
      const auto catalog = fixture();
      expect(complete(sqlServer, "SELECT * FROM users u CROSS APPLY STRING_S|", &catalog),
             "STRING_SPLIT", CompletionKind::Function);
      expect(complete(sqlServer, "SELECT * FROM GENERATE_SER|"), "GENERATE_SERIES", CompletionKind::Function);
      expect(complete(sqlServer, "SELECT s.va| FROM GENERATE_SERIES(1,3) s;"), "value", CompletionKind::Column);
      CompletionOptions compatibility;
      compatibility.language.sqlServerMajor = 16;
      compatibility.language.sqlServerCompatibilityLevel = 150;
      const std::string seriesPrefix = "SELECT * FROM GENERATE_SER";
      check(!find(completeSql(sqlServer, seriesPrefix, seriesPrefix.size(), nullptr, {}, compatibility),
                  "GENERATE_SERIES", CompletionKind::Function), "completion offered an unavailable SQL Server built-in");
      expect(complete(sqlServer, "SELECT * FROM users u CROSS APPLY STRING_SPLIT(u.na|", &catalog),
             "name", CompletionKind::Column);
      expect(complete(sqlServer, "SELECT s.or| FROM STRING_SPLIT('a,b', ',', 1) s;", &catalog),
             "ordinal", CompletionKind::Column);
      expect(complete(sqlServer, "SELECT j.ti| FROM OPENJSON(N'{}') WITH (title nvarchar(20)) AS j;", &catalog),
             "title", CompletionKind::Column);
      expect(complete(sqlServer, "SELECT id FROM users FOR J|", &catalog),
             "JSON", CompletionKind::Keyword);
      expect(complete(sqlServer, "SELECT id FROM users FOR JSON P|", &catalog),
             "PATH", CompletionKind::Keyword);
      const auto serialized = complete(sqlServer, "SELECT id FROM users FOR JSON PATH, ROOT('x'), |", &catalog);
      expect(serialized, "INCLUDE_NULL_VALUES", CompletionKind::Keyword);
      check(!find(serialized, "WITHOUT_ARRAY_WRAPPER", CompletionKind::Keyword),
            "JSON ROOT offered an incompatible option");
      expect(complete(sqlServer, "SELECT id FROM users FOR XML PATH, ELEMENTS X|", &catalog),
             "XSINIL", CompletionKind::Keyword);
    }
    {
      expect(complete(Dialect::MariaDB, "SELECT id FROM tasks LOCK IN SHARE MODE W|"),
             "WAIT", CompletionKind::Keyword);
      expect(complete(Dialect::OceanBase, "SELECT id FROM tasks FOR UPDATE W|"),
             "WAIT", CompletionKind::Keyword);
      expect(complete(Dialect::OceanBase, "SELECT id FROM tasks FOR UPDATE NO_W|"),
             "NO_WAIT", CompletionKind::Keyword);
      check(!find(complete(Dialect::Oracle, "SELECT id FROM tasks FOR UPDATE NO_W|"),
                  "NO_WAIT", CompletionKind::Keyword), "Oracle offered the OceanBase-only WAIT alias");
      const auto mySqlLock = [](std::string version, std::string text) {
        CompletionOptions options;
        options.language.mySqlVersion = parseMySqlVersion(version);
        return completeSql(Dialect::MySQL, text, text.size(), nullptr, {}, options);
      };
      expect(mySqlLock("5.7.44", "SELECT id FROM tasks FOR U"), "UPDATE", CompletionKind::Keyword);
      check(!find(mySqlLock("5.7.44", "SELECT id FROM tasks FOR S"), "SHARE", CompletionKind::Keyword),
            "MySQL 5.7 offered FOR SHARE");
      check(!find(mySqlLock("5.7.44", "SELECT id FROM tasks FOR UPDATE N"), "NOWAIT", CompletionKind::Keyword),
            "MySQL 5.7 offered NOWAIT");
      expect(mySqlLock("8.0.1", "SELECT id FROM tasks FOR UPDATE N"), "NOWAIT", CompletionKind::Keyword);
      expect(complete(Dialect::TiDB, "SELECT id FROM tasks FOR UPDATE W|"),
             "WAIT", CompletionKind::Keyword);
      check(!find(complete(Dialect::TiDB, "SELECT id FROM tasks FOR SHARE W|"),
                  "WAIT", CompletionKind::Keyword), "TiDB FOR SHARE offered a timed wait");
      check(!find(complete(Dialect::MariaDB, "SELECT id FROM tasks FOR S|"),
                  "SHARE", CompletionKind::Keyword), "MariaDB offered the FOR SHARE syntax");
    }
    {
      CompletionOptions options;
      const auto completeExtension = [&](Dialect dialect, SqlExtension extension, std::string sql) {
        options.language.extension = extension;
        return completeSql(dialect, sql, sql.size(), nullptr, {}, options);
      };
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::DuckDb, "FR"),
             "FROM", CompletionKind::Keyword);
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::DuckDb,
                               "SELECT id FROM sales GROUP BY "),
             "ALL", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse, "SELECT id FROM sales F"),
             "FINAL", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse, "SELECT id FROM sales LIMIT 5 B"),
             "BY", CompletionKind::Keyword);
      check(!find(completeExtension(Dialect::MySQL, SqlExtension::None, "SELECT id FROM sales F"),
                  "FINAL", CompletionKind::Keyword), "FINAL leaked into MySQL completion");
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse, "SELECT id FROM sales FINAL SA"),
             "SAMPLE", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse, "SELECT id FROM sales SAMPLE 1/4 O"),
             "OFFSET", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse,
                               "SELECT id FROM sales ORDER BY id WI"),
             "WITH FILL", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse,
                               "SELECT id FROM sales ORDER BY id WITH F"),
             "FILL", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse,
                               "SELECT id FROM sales ORDER BY id WITH FILL FROM 1 "),
             "STEP", CompletionKind::Keyword);
      check(!find(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse,
                                     "SELECT id FROM sales ORDER BY id WITH FILL FROM 1 "),
                  "STALENESS", CompletionKind::Keyword), "FROM cannot be mixed with STALENESS");
      expect(completeExtension(Dialect::MySQL, SqlExtension::ClickHouse,
                               "SELECT id FROM sales ORDER BY id WITH FILL TO 10 INT"),
             "INTERPOLATE", CompletionKind::Keyword);
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::None,
                               "SELECT id FROM sales TABLESAMPLE S"),
             "SYSTEM", CompletionKind::Keyword);
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::None,
                               "SELECT id FROM sales TABLESAMPLE SYSTEM (10.5) REP"),
             "REPEATABLE", CompletionKind::Keyword);
      check(!find(completeExtension(Dialect::PostgreSQL, SqlExtension::None,
                                    "SELECT id FROM (SELECT id FROM sales) AS s TABLES"),
                  "TABLESAMPLE", CompletionKind::Keyword), "TABLESAMPLE suggested on a derived table");
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::CockroachDb,
                               "SELECT id FROM sales AS OF SYS"),
             "SYSTEM TIME", CompletionKind::Keyword);
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::CockroachDb,
                               "SELECT id FROM sales AS OF SYSTEM T"),
             "TIME", CompletionKind::Keyword);
      expect(completeExtension(Dialect::PostgreSQL, SqlExtension::YugabyteDb,
                               "CREATE TABLE sales (id INT PRIMARY KEY) SPLIT INTO 4 TAB"),
             "TABLETS", CompletionKind::Keyword);
      const auto yugabyte = [&](const std::string &sql) {
        lastCompletionInput = sql;
        return completeExtension(Dialect::PostgreSQL, SqlExtension::YugabyteDb, sql);
      };
      const std::string key = "CREATE TABLE sample (tenant_id INT, stamp INT, PRIMARY KEY ";
      expect(yugabyte(key + "(ten"), "tenant_id", CompletionKind::Column);
      expect(yugabyte(key + "((tenant_id, st"), "stamp", CompletionKind::Column);
      expect(yugabyte(key + "((tenant_id, stamp) H"), "HASH", CompletionKind::Keyword);
      expect(yugabyte(key + "(tenant_id DE"), "DESC", CompletionKind::Keyword);
      expect(yugabyte(key + "(tenant_id ASC NULLS F"), "FIRST", CompletionKind::Keyword);
      check(!find(yugabyte(key + "(tenant_id ASC, stamp HA"), "HASH", CompletionKind::Keyword),
            "Yugabyte suggested HASH following a range key");
      expect(yugabyte(key + "(tenant_id ASC, stamp)) SPL"), "SPLIT AT VALUES", CompletionKind::Keyword);
      expect(yugabyte(key + "(tenant_id ASC, stamp)) SPLIT A"), "AT VALUES", CompletionKind::Keyword);
      expect(yugabyte(key + "(tenant_id ASC, stamp)) SPLIT AT V"), "VALUES", CompletionKind::Keyword);
      expect(yugabyte(key + "(tenant_id ASC, stamp)) SPLIT AT VALUES ((MIN"), "MINVALUE", CompletionKind::Keyword);
      expect(yugabyte(key + "(tenant_id ASC, stamp)) SPLIT (AT VALUES ((1, MAX"), "MAXVALUE", CompletionKind::Keyword);
      check(!find(yugabyte(key + "(tenant_id ASC, stamp)) SPLIT I"), "INTO", CompletionKind::Keyword),
            "range table received hash-only SPLIT INTO");
      expect(yugabyte(key + "((tenant_id, stamp) HASH)) SPL"), "SPLIT INTO", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id HA"), "HASH", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id HASH, amount ASC) SP"),
             "SPLIT INTO", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id) SPLIT IN"), "INTO", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id) SPLIT INTO 2 TAB"),
             "TABLETS", CompletionKind::Keyword);
      check(!find(yugabyte("CREATE INDEX by_id ON sales (id ASC) SP"), "SPLIT INTO", CompletionKind::Keyword),
            "range index offered hash-only tablet count");
      expect(yugabyte("CREATE INDEX NONC"), "NONCONCURRENTLY", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales ((id, amount) H"), "HASH", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales ((id, amount) HASH) SP"),
             "SPLIT INTO", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id DESC) SPL"),
             "SPLIT AT VALUES", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id DESC) SPLIT AT VAL"),
             "VALUES", CompletionKind::Keyword);
      expect(yugabyte("CREATE INDEX by_id ON sales (id DESC) SPLIT AT VALUES ((MIN"),
             "MINVALUE", CompletionKind::Keyword);
      const std::string table = "CREATE TABLE sales (id INT NOT NULL, amount DECIMAL(12,2)) ";
      expect(completeExtension(Dialect::MySQL, SqlExtension::Doris, table + "UNIQUE KEY(id) ORD"),
             "ORDER BY", CompletionKind::Keyword);
      expect(completeExtension(Dialect::MySQL, SqlExtension::StarRocks,
                               table + "PRIMARY KEY(id) DISTRIBUTED BY HASH(id) ORDER BY (amo"),
             "amount", CompletionKind::Column);
      const auto columns = completeExtension(Dialect::MySQL, SqlExtension::Doris,
                                             table + "DUPLICATE KEY(id) DISTRIBUTED BY HASH(id, ");
      expect(columns, "amount", CompletionKind::Column);
      check(!find(columns, "id", CompletionKind::Column), "prior layout column was repeated");
      const auto methods = completeExtension(Dialect::MySQL, SqlExtension::StarRocks,
                                             table + "PRIMARY KEY(id) DISTRIBUTED BY ");
      expect(methods, "HASH", CompletionKind::Keyword);
      check(!find(methods, "RANDOM", CompletionKind::Keyword),
            "StarRocks primary key offered random distribution");
    }
    {
      const auto catalog = fixture();
      auto olapCatalog = catalog;
      for (auto &table : olapCatalog.tables) table.schema.clear();
      for (auto &routine : olapCatalog.routines) routine.schema.clear();
      const auto at = [&](Dialect dialect, SqlExtension extension, std::string sql) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.extension = extension;
        const bool olap = isOlapExtension(extension);
        return completeSql(dialect, std::move(sql), cursor, olap ? &olapCatalog : &catalog,
                           {"app", olap ? "" : "public", dialect}, options);
      };
      const auto duck = [&](std::string sql) {
        return at(Dialect::PostgreSQL, SqlExtension::DuckDb, std::move(sql));
      };
      const auto click = [&](std::string sql) {
        return at(Dialect::MySQL, SqlExtension::ClickHouse, std::move(sql));
      };
      const auto interpolation = click("SELECT id AS tick, amount AS total FROM orders ORDER BY tick WITH FILL "
                                       "INTERPOLATE (total, |");
      expect(interpolation, "amount", CompletionKind::Column);
      check(!find(interpolation, "total", CompletionKind::Column) &&
            !find(interpolation, "tick", CompletionKind::Column) &&
            !find(interpolation, "id", CompletionKind::Column),
            "INTERPOLATE repeated a target or offered a filling key");
      const auto star = [&](std::string sql) {
        return at(Dialect::MySQL, SqlExtension::StarRocks, std::move(sql));
      };
      const auto doris = [&](std::string sql) {
        return at(Dialect::MySQL, SqlExtension::Doris, std::move(sql));
      };
      expect(duck("SELECT 1 FROM orders WHERE COLU|"), "COLUMNS", CompletionKind::Function);
      expect(duck("SELECT COLUMNS(|) FROM orders o"), "o.*", CompletionKind::Alias);
      expect(duck("SELECT COLUMNS(LA|) FROM orders"), "LAMBDA", CompletionKind::Snippet);
      expect(duck("SELECT COLUMNS(lambda columnName, position: col|) FROM orders"),
             "columnName", CompletionKind::Variable);
      expect(duck("SELECT COLUMNS(lambda columnName, position: po|) FROM orders"),
             "position", CompletionKind::Variable);
      check(!find(duck("SELECT COLUMNS(lambda n: am|) FROM orders"), "amount", CompletionKind::Column),
            "DuckDB COLUMNS lambda offered a row value");
      expect(duck("SELECT q.am| FROM (SELECT COLUMNS(lambda n: n = 'amount') FROM orders) q"),
             "amount", CompletionKind::Column);
      expect(duck("SELECT COLUMNS(o.|) FROM orders o"), "*", CompletionKind::Keyword);
      expect(duck("SELECT COLUMNS([am|]) FROM orders"), "amount", CompletionKind::Column);
      const auto literal = duck("SELECT COLUMNS(['am|']) FROM orders");
      expect(literal, "amount", CompletionKind::Column);
      check(find(literal, "amount", CompletionKind::Column)->insertText == "'amount'",
            "DuckDB column selector needs a quoted SQL string");
      const auto pending = duck("SELECT * FROM orders WHERE COLUMNS(['am|");
      expect(pending, "amount", CompletionKind::Column);
      const auto remaining = duck("SELECT COLUMNS(['id', |]) FROM orders");
      expect(remaining, "amount", CompletionKind::Column);
      check(!find(remaining, "id", CompletionKind::Column), "DuckDB repeated a selected name");
      expect(duck("SELECT q.am| FROM (SELECT COLUMNS(['amount','id']) FROM orders) q"),
             "amount", CompletionKind::Column);
      expect(duck("SELECT * EXC| FROM users"), "EXCLUDE", CompletionKind::Keyword);
      expect(duck("SELECT * REPL| FROM orders"), "REPLACE", CompletionKind::Keyword);
      expect(duck("SELECT * EXCLUDE (id) REPLACE (user_id + 1 AS am|) FROM orders"),
             "amount", CompletionKind::Column);
      check(!find(duck("SELECT * EXCLUDE (id) REPLACE (user_id + 1 AS |) FROM orders"),
                  "id", CompletionKind::Column), "excluded field was offered for REPLACE");
      expect(duck("SELECT * EXCLUDE (o.am|) FROM orders o JOIN users u ON u.id = o.user_id"),
             "amount", CompletionKind::Column);
      expect(duck("SELECT o.* REPLACE (u.na| AS amount) FROM orders o JOIN users u ON u.id = o.user_id"),
             "name", CompletionKind::Column);
      expect(duck("SELECT * EXCLUDE id RENAME (am| FROM orders"), "amount", CompletionKind::Column);
      check(!find(duck("SELECT * RENAME (amount AS |) FROM orders"), "id", CompletionKind::Column),
            "rename alias should not insert input columns");
      const auto aliasScope = duck("SELECT * EXCLUDE (o.id) RENAME (u.|) FROM orders o JOIN users u ON u.id = o.user_id");
      expect(aliasScope, "id", CompletionKind::Column);
      check(!find(aliasScope, "user_id", CompletionKind::Column),
            "qualified DuckDB wildcard candidates crossed relation scope");
      expect(click("SELECT * EXC| FROM users"), "EXCEPT", CompletionKind::Keyword);
      expect(duck("SELECT * EXCLUDE na| FROM public.users"), "name", CompletionKind::Column);
      expect(duck("SELECT * EXCLUDE (na| FROM public.users"), "name", CompletionKind::Column);
      const auto selected = duck("SELECT o.* EXCLUDE (\"ID\", |) FROM orders o JOIN users u ON u.id = o.user_id");
      expect(selected, "amount", CompletionKind::Column);
      check(!find(selected, "id", CompletionKind::Column) &&
            !find(selected, "name", CompletionKind::Column),
            "exclusion should omit assigned columns and columns of other relations");
      expect(click("SELECT * EXCEPT (am|) FROM app.orders"), "amount", CompletionKind::Column);
      expect(doris("SELECT * EXC| FROM app.orders"), "EXCEPT", CompletionKind::Keyword);
      expect(doris("SELECT * EXCEPT (o.am|) FROM app.orders o JOIN app.users u ON o.id = u.id"),
             "amount", CompletionKind::Column);
      const auto ambiguous = doris("SELECT * EXCEPT (i|) FROM app.orders o JOIN app.users u ON o.id = u.id");
      expect(ambiguous, "o.id", CompletionKind::Column);
      expect(ambiguous, "u.id", CompletionKind::Column);
      check(!find(ambiguous, "id", CompletionKind::Column), "Doris offered an ambiguous bare exclusion");
      const auto alreadyExcluded = doris(
          "SELECT * EXCEPT (o.ID, |) FROM app.orders o JOIN app.users u ON o.id = u.id");
      check(!find(alreadyExcluded, "o.id", CompletionKind::Column) &&
             find(alreadyExcluded, "u.id", CompletionKind::Column),
            "a qualified Doris exclusion must leave homonyms from other tables available");
      expect(doris("SELECT * REP| FROM app.orders"), "REPLACE", CompletionKind::Keyword);
      expect(doris("SELECT * EXCEPT (status) REP| FROM app.orders"), "REPLACE", CompletionKind::Keyword);
      expect(doris("SELECT * REPLACE (amount * 2 AS amount) EXC| FROM app.orders"), "EXCEPT", CompletionKind::Keyword);
      expect(doris("SELECT * REPLACE (am| * 2 AS amount) FROM app.orders"), "amount", CompletionKind::Column);
      const auto replacementTarget = doris(
          "SELECT * EXCEPT (user_id) REPLACE (amount * 2 AS amount, 5 AS |) FROM app.orders");
      expect(replacementTarget, "id", CompletionKind::Column);
      check(!find(replacementTarget, "user_id", CompletionKind::Column) &&
             !find(replacementTarget, "amount", CompletionKind::Column),
            "Doris must not offer excluded or already replaced columns");
      const auto reverseOrder = doris(
          "SELECT * REPLACE (amount * 2 AS amount) EXCEPT (|) FROM app.orders");
      expect(reverseOrder, "user_id", CompletionKind::Column);
      check(!find(reverseOrder, "amount", CompletionKind::Column),
            "Doris cannot exclude a column already replaced");
      const auto modifiers = star("SELECT * EXC| FROM app.orders");
      expect(modifiers, "EXCLUDE", CompletionKind::Keyword);
      expect(modifiers, "EXCEPT", CompletionKind::Keyword);
      expect(star("SELECT * EXCEPT (am|) FROM app.orders"), "amount", CompletionKind::Column);
      const auto starColumns = star("SELECT o.* EXCLUDE (ID, |) FROM orders o JOIN users u ON u.id = o.user_id");
      expect(starColumns, "amount", CompletionKind::Column);
      check(!find(starColumns, "id", CompletionKind::Column) && !find(starColumns, "name", CompletionKind::Column),
            "StarRocks wildcard candidates must omit exclusions and columns of other relations");
      expect(star("SELECT id FROM app.orders QUA|"), "QUALIFY", CompletionKind::Keyword);
      expect(star("SELECT id FROM app.orders QUALIFY ROW_N|"), "ROW_NUMBER", CompletionKind::Function);
      expect(star("SELECT id FROM app.orders QUALIFY am|"), "amount", CompletionKind::Column);
      expect(star("SELECT id FROM app.orders QUALIFY RANK() OV|"), "OVER", CompletionKind::Keyword);
      expect(star("SELECT id FROM app.orders QUALIFY RANK() OVER (ORDER BY am|) <= 2"),
             "amount", CompletionKind::Column);
      expect(star("SELECT id FROM app.orders QUALIFY RANK() OVER (ORDER BY amount) |"),
             "= 1", CompletionKind::Keyword);
      const auto projected = star("SELECT id AS order_id, status FROM app.orders "
                                  "QUALIFY RANK() OVER (ORDER BY amount) = 1 ORDER BY |");
      expect(projected, "order_id", CompletionKind::Column);
      expect(projected, "status", CompletionKind::Column);
      check(!find(projected, "amount", CompletionKind::Column) && !find(projected, "id", CompletionKind::Column),
            "StarRocks ORDER BY after QUALIFY can only see projected names");
      check(!find(at(Dialect::PostgreSQL, SqlExtension::None, "SELECT * EXC| FROM users"),
                  "EXCLUDE", CompletionKind::Keyword), "DuckDB exclusion leaked into PostgreSQL");
    }
    {
      const auto catalog = fixture();
      const auto at = [&](std::string sql) { return complete(Dialect::PostgreSQL, sql, &catalog); };
      expect(at("CREATE STAT|"), "STATISTICS", CompletionKind::Keyword);
      expect(at("CREATE STATISTICS metrics (mc|) ON id, amount FROM orders"), "mcv", CompletionKind::Keyword);
      expect(at("CREATE STATISTICS metrics ON am|, id FROM orders"), "amount", CompletionKind::Column);
      expect(at("CREATE STATISTICS metrics ON id, (am| + 1) FROM orders"), "amount", CompletionKind::Column);
      expect(at("CREATE STATISTICS metrics ON id, amount FRO| orders"), "FROM", CompletionKind::Keyword);
      expect(at("CREATE STATISTICS metrics ON id, amount FROM or|"), "orders", CompletionKind::Table);
      expect(at("ALTER STATISTICS metrics SET STATISTICS DEF|"), "DEFAULT", CompletionKind::Keyword);
      expect(at("ALTER STATISTICS metrics OWNER TO CUR|"), "CURRENT_USER", CompletionKind::Keyword);
      expect(at("DROP STATISTICS IF EX|"), "EXISTS", CompletionKind::Keyword);
    }
    {
      auto catalog = fixture();
      catalog.tables.front().primaryKeyKnown = true;
      catalog.tables.front().primaryKey = {"id"};
      const auto at = [&](SqlExtension extension, std::string sql) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.extension = extension;
        return completeSql(Dialect::PostgreSQL, std::move(sql), cursor, &catalog,
                           {"app", "public", Dialect::PostgreSQL}, options);
      };
      const auto cockroach = SqlExtension::CockroachDb;
      expect(at(cockroach, "CREATE INDEX idx ON users (name) STOR|"), "STORING", CompletionKind::Keyword);
      expect(at(cockroach, "CREATE INDEX idx ON users (name) COV|"), "COVERING", CompletionKind::Keyword);
      const auto choices = at(cockroach, "CREATE INDEX idx ON users (name) STORING (|)");
      expect(choices, "DisplayName", CompletionKind::Column);
      check(!find(choices, "id", CompletionKind::Column) && !find(choices, "name", CompletionKind::Column),
            "CockroachDB storing list offered a key column");
      expect(at(cockroach, "CREATE INDEX idx ON users (name) COVERING (Dis|"),
             "DisplayName", CompletionKind::Column);
      check(!find(at(SqlExtension::None, "CREATE INDEX idx ON users (name) STOR|"),
                  "STORING", CompletionKind::Keyword), "CockroachDB syntax leaked into PostgreSQL");
    }
}
