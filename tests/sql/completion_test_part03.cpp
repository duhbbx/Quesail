#include "completion_test_common.hpp"

void runCompletionSuitePart03() {
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::PolarDbPostgres;
      options.language.postgresMajor = 17;
      const std::string attach = "ALTER TABLE events ATTACH PARTITION january FOR VALUES FROM (1) TO (2) NOC";
      expect(completeSql(Dialect::PostgreSQL, attach, attach.size(), nullptr, {}, options),
             "NOCHECK_CONSTRAINT", CompletionKind::Keyword);
      const std::string setting = "SET polar_enable_skip_partition_constraint_check TO O";
      const auto settings = completeSql(Dialect::PostgreSQL, setting, setting.size(), nullptr, {}, options);
      expect(settings, "ON", CompletionKind::Keyword);
      expect(settings, "OFF", CompletionKind::Keyword);
      const auto completeSetting = [&](std::string text) {
        lastCompletionInput = text;
        return completeSql(Dialect::PostgreSQL, text, text.size(), nullptr, {}, options);
      };
      expect(completeSetting("ALTER SYS"), "SYSTEM", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM FO"), "FOR CLUSTER", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM FOR C"), "CLUSTER", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM FOR CLUSTER REL"), "RELOAD", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM FOR CLUSTER RELOAD FO"), "FORCE", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM FOR CLUSTER RELOAD SET statement_t"),
             "statement_timeout", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM RELOAD RESET A"), "ALL", CompletionKind::Keyword);
      expect(completeSetting("ALTER SYSTEM SET jit TO O"), "OFF", CompletionKind::Keyword);
      options.language.postgresMajor = 11;
      check(!find(completeSetting("ALTER SYSTEM FO"), "FOR CLUSTER", CompletionKind::Keyword),
            "PolarDB 11 suggested a later cluster option");
      options.language.postgresMajor = 16;
      check(!find(completeSql(Dialect::PostgreSQL, attach, attach.size(), nullptr, {}, options),
                  "NOCHECK_CONSTRAINT", CompletionKind::Keyword), "old PolarDB suggested new partition validation grammar");
      options.language.extension = SqlExtension::None;
      options.language.postgresMajor = 17;
      check(!find(completeSetting("ALTER SYSTEM REL"), "RELOAD", CompletionKind::Keyword),
            "PostgreSQL suggested a PolarDB system option");
      expect(completeSetting("ALTER SYSTEM SET work_m"), "work_mem", CompletionKind::Keyword);
      check(!find(completeSql(Dialect::PostgreSQL, attach, attach.size(), nullptr, {}, options),
                  "NOCHECK_CONSTRAINT", CompletionKind::Keyword), "standard PostgreSQL suggested a PolarDB partition option");
    }
    {
      constexpr auto ms = Dialect::SQLServer;
      expect(complete(ms, "EXEC dbo.report WITH RESULT SETS NON|"), "NONE", CompletionKind::Keyword);
      expect(complete(ms, "EXEC dbo.report WITH RESULT SETS (AS FOR X|"), "XML", CompletionKind::Keyword);
      expect(complete(ms, "EXEC dbo.report WITH RESULT SETS ((amount DEC|"), "DECIMAL", CompletionKind::Type);
      auto catalog = fixture();
      expect(complete(ms, "EXEC dbo.report WITH RESULT SETS (AS OBJECT or|", &catalog),
             "orders", CompletionKind::Table);
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::EdbAdvancedServer;
      const std::string body = "CREATE PACKAGE stocks AS current_stock integer; END; "
          "CREATE PACKAGE BODY stocks AS FUNCTION amount RETURN integer IS BEGIN RETURN current_st";
      const auto candidates = completeSql(Dialect::PostgreSQL, body, body.size(), nullptr,
                                          {"app", "public", Dialect::PostgreSQL}, options);
      expect(candidates, "current_stock", CompletionKind::Variable);
      const std::string specification = "CREATE PACKAGE stocks AS TYPE stock_row IS RECORD (quantity integer); END; ";
      const auto completePackage = [&](std::string source) {
        const auto cursor = source.find('|');
        check(cursor != std::string::npos, "missing EDB package type test cursor");
        lastCompletionInput = source;
        source.erase(cursor, 1);
        return completeSql(Dialect::PostgreSQL, source, cursor, nullptr,
                           {"app", "public", Dialect::PostgreSQL}, options);
      };
      expect(completePackage(specification + "CREATE PACKAGE BODY stocks AS PROCEDURE update_stock IS "
          "row_value stock_r|; BEGIN NULL; END; END;"), "stock_row", CompletionKind::Type);
      expect(completePackage(specification + "DECLARE row_value stocks.stock_r|; BEGIN NULL; END;"),
             "stock_row", CompletionKind::Type);
      expect(completePackage(specification + "DECLARE row_value stocks.stock_row; "
          "BEGIN row_value.quan| := 1; END;"), "quantity", CompletionKind::Column);
    }
    {
      auto catalog = fixture();
      catalog.tables[1].primaryKey = {"id"};
      catalog.tables[1].primaryKeyKnown = true;
      CompletionOptions options;
      options.language.extension = SqlExtension::SpannerPostgres;
      const auto completeStream = [&](std::string text) {
        lastCompletionInput = text;
        return completeSql(Dialect::PostgreSQL, text, text.size(), &catalog, {"app", "", Dialect::PostgreSQL}, options);
      };
      expect(completeStream("CREATE CHANGE STREAM changes FOR or"), "orders", CompletionKind::Table);
      expect(completeStream("CREATE CHANGE STREAM changes FOR public.orders(am"), "amount", CompletionKind::Column);
      const auto candidates = completeStream("CREATE CHANGE STREAM changes FOR orders(amount, ");
      expect(candidates, "user_id", CompletionKind::Column);
      check(!find(candidates, "amount", CompletionKind::Column), "change stream offered a selected column");
      check(!find(candidates, "id", CompletionKind::Column), "change stream offered an implicitly watched primary key");
      const auto optionsList = completeStream("ALTER CHANGE STREAM changes SET (retention_period = '2d', val");
      expect(optionsList, "VALUE_CAPTURE_TYPE", CompletionKind::Keyword);
      const auto stream = completeStream("CREATE CHANGE STREAM change_log; ALTER CHANGE STREAM change_l");
      expect(stream, "change_log", CompletionKind::Keyword);
      catalog.objects.push_back({CatalogObjectKind::ChangeStream, "app", "public", "change_log"});
      const auto reader = completeStream("SELECT * FROM spanner.read_json_change");
      const auto *readCall = find(reader, "read_json_change_log", CompletionKind::Function);
      check(readCall && readCall->insertText == "read_json_change_log()", "missing Spanner PostgreSQL reader completion");
      expect(completeStream("SELECT * FROM spanner.read_json_change_log(start_time"),
             "start_timestamp =>", CompletionKind::Keyword);
      expect(completeStream("SELECT * FROM spanner.read_json_change_log(start_timestamp => $1, heartbeat"),
             "heartbeat_milliseconds =>", CompletionKind::Keyword);
      options.language.extension = SqlExtension::Spanner;
      const auto completeGoogleStream = [&](std::string text) {
        lastCompletionInput = text;
        return completeSql(Dialect::GoogleSql, text, text.size(), &catalog,
                           {"app", "public", Dialect::GoogleSql}, options);
      };
      expect(completeGoogleStream("CREATE CHANGE STREAM changes FOR PUBLIC.ORDERS(am"), "amount", CompletionKind::Column);
      const auto googleColumns = completeGoogleStream("CREATE CHANGE STREAM changes FOR ORDERS(AMOUNT, ");
      expect(googleColumns, "user_id", CompletionKind::Column);
      check(!find(googleColumns, "amount", CompletionKind::Column), "GoogleSQL offered a selected column");
      check(!find(googleColumns, "id", CompletionKind::Column), "GoogleSQL offered an implicitly watched primary key");
      expect(completeGoogleStream("ALTER CHANGE STREAM changes SET OPTIONS (retention_period = '2d', val"),
             "VALUE_CAPTURE_TYPE", CompletionKind::Keyword);
      expect(completeGoogleStream("CREATE CHANGE STREAM change_log; ALTER CHANGE STREAM change_l"), "change_log",
             CompletionKind::Keyword);
      expect(completeGoogleStream("SELECT * FROM READ_change"), "READ_change_log", CompletionKind::Function);
      expect(completeGoogleStream("SELECT * FROM READ_change_log(start_timestamp => @first, heartbeat"),
             "heartbeat_milliseconds =>", CompletionKind::Keyword);
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::SpannerPostgres;
      const auto completeView = [&](Dialect dialect, std::string text) {
        lastCompletionInput = text;
        return completeSql(dialect, text, text.size(), nullptr, {}, options);
      };
      expect(completeView(Dialect::PostgreSQL, "CREATE VIEW report SQL SECURITY INV"),
             "INVOKER", CompletionKind::Keyword);
      expect(completeView(Dialect::PostgreSQL, "CREATE VIEW report WITH (security_inv"),
             "security_invoker", CompletionKind::Keyword);
      options.language.extension = SqlExtension::Spanner;
      expect(completeView(Dialect::GoogleSql, "CREATE OR REPLACE VIEW report SQL SECURITY DEF"),
             "DEFINER", CompletionKind::Keyword);
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::Redshift;
      MemoryCatalog catalog;
      const auto type = catalogTypeFromText({Dialect::PostgreSQL, SqlExtension::Redshift}, "SUPER");
      check(type.has_value(), "missing Redshift SUPER type");
      catalog.tables.push_back({"app", "public", "events", {{"payload", valueCategory(*type),
          std::make_shared<const SqlType>(*type)}}, true, true});
      const auto suggest = [&](std::string source) {
        const auto cursor = source.find('|');
        check(cursor != std::string::npos, "missing test cursor");
        lastCompletionInput = source;
        source.erase(cursor, 1);
        return completeSql(Dialect::PostgreSQL, source, cursor, &catalog, {"app", "public", Dialect::PostgreSQL}, options);
      };
      expect(suggest("SELECT * FROM events e, UNNE|"), "UNNEST", CompletionKind::Keyword);
      expect(suggest("SELECT u.it| FROM events e, UNNEST(e.payload) WITH OFFSET AS u(item)"),
             "item", CompletionKind::Column);
      expect(suggest("SELECT u.off| FROM events e, UNNEST(e.payload) WITH OFFSET AS u(item)"),
             "offset_col", CompletionKind::Column);
    }
    {
      constexpr auto db2 = Dialect::Db2;
      expect(complete(db2, "UPDATE policies FOR PORT|"), "PORTION OF BUSINESS_TIME", CompletionKind::Keyword);
      expect(complete(db2, "DELETE FROM policies FOR PORTION OF BUS|"), "BUSINESS_TIME", CompletionKind::Keyword);
      expect(complete(db2, "UPDATE policies FOR PORTION OF BUSINESS_TIME FR|"), "FROM", CompletionKind::Keyword);
      expect(complete(db2, "DELETE FROM policies FOR PORTION OF BUSINESS_TIME FROM '2024-01-01' T|"), "TO",
             CompletionKind::Keyword);
    }
    {
      constexpr auto snow = Dialect::Snowflake;
      expect(complete(snow, "SELECT * FROM TAB|"), "TABLE", CompletionKind::Function);
      expect(complete(snow, "SELECT * FROM (SELECT [1] items) d, LATERAL FLA|"),
             "FLATTEN", CompletionKind::Function);
      expect(complete(snow, "SELECT * FROM TABLE(FLA|)"), "FLATTEN", CompletionKind::Function);
      expect(complete(snow, "SELECT * FROM TABLE(FLATTEN(INPUT => [1], OUT|))"),
             "OUTER", CompletionKind::Keyword);
      expect(complete(snow, "SELECT item.VAL| FROM TABLE(FLATTEN(INPUT => [1])) item"),
             "VALUE", CompletionKind::Column);
      expect(complete(snow, "SELECT * FROM (SELECT [1] items) d, LATERAL FLATTEN(INPUT => d.IT|) f"),
             "ITEMS", CompletionKind::Column);
      expect(complete(snow, "SELECT PARSE_J|"), "PARSE_JSON", CompletionKind::Function);
      expect(complete(snow, "SELECT * FROM events AT(TIM|"), "TIMESTAMP", CompletionKind::Keyword);
      expect(complete(snow, "SELECT * FROM events AT(VERSION_R|"), "VERSION_REF", CompletionKind::Keyword);
      expect(complete(snow, "SELECT * FROM events BEFORE(STA|"), "STATEMENT", CompletionKind::Keyword);
      check(!find(complete(snow, "SELECT * FROM events BEFORE(VER|"), "VERSION", CompletionKind::Keyword),
            "Iceberg snapshots are only offered in AT clauses");
      expect(complete(snow, "CREATE DATABASE report CLONE warehouse AT(OFF|"), "OFFSET", CompletionKind::Keyword);
      expect(complete(snow, "SELECT * FROM events BEFORE(STATEMENT => LAST_QUERY_|"), "LAST_QUERY_ID",
             CompletionKind::Function);
      expect(complete(snow, "SELECT OBJECT_CONS|"), "OBJECT_CONSTRUCT", CompletionKind::Function);
      expect(complete(snow, "SELECT GET_PATH(TRY_PARSE_J|, 'items[0]')"), "TRY_PARSE_JSON", CompletionKind::Function);
      check(!find(complete(Dialect::PostgreSQL, "SELECT PARSE_J|"), "PARSE_JSON", CompletionKind::Function),
            "PostgreSQL suggested a Snowflake semi-structured function");
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::Redshift;
      const auto completeRedshift = [&](std::string input) {
        lastCompletionInput = input;
        return completeSql(Dialect::PostgreSQL, input, input.size(), nullptr, {}, options);
      };
      expect(completeRedshift("SELECT JSON_PAR"), "JSON_PARSE", CompletionKind::Function);
      expect(completeRedshift("SET enable_case_sensitive_su"), "ENABLE_CASE_SENSITIVE_SUPER_ATTRIBUTE",
             CompletionKind::Keyword);
      expect(completeRedshift("SET enable_case_sensitive_identifier TO OF"), "OFF", CompletionKind::Keyword);
      expect(completeRedshift("RESET navigate_super"), "NAVIGATE_SUPER_NULL_ON_ERROR", CompletionKind::Keyword);
      expect(completeRedshift("CREATE TABLE events (document SUP"), "SUPER", CompletionKind::Type);
      expect(completeRedshift("CREATE TABLE events (serialized VARB"), "VARBYTE", CompletionKind::Type);
      check(!find(complete(Dialect::PostgreSQL, "SELECT JSON_SERI|"), "JSON_SERIALIZE", CompletionKind::Function),
            "PostgreSQL suggested the Redshift SUPER serializer");
    }
    {
      const auto bulk = "BULK INSERT dbo.target FROM 'file.csv' WITH (";
      expect(complete(Dialect::SQLServer, bulk + std::string("FORM|)")), "FORMAT", CompletionKind::Keyword);
      expect(complete(Dialect::SQLServer, bulk + std::string("KEEPID|)")), "KEEPIDENTITY", CompletionKind::Keyword);
      CompletionOptions options;
      options.language.extension = SqlExtension::FabricWarehouse;
      const std::string fabric = bulk + std::string("KEEPID");
      check(!find(completeSql(Dialect::SQLServer, fabric, fabric.size(), nullptr, {}, options),
                  "KEEPIDENTITY", CompletionKind::Keyword), "Fabric suggested the SQL Server KEEPIDENTITY option");
      const std::string hints = bulk + std::string("ROWS_P");
      expect(completeSql(Dialect::SQLServer, hints, hints.size(), nullptr, {}, options),
             "ROWS_PER_BATCH", CompletionKind::Keyword);
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      const std::string header = "CREATE FUNCTION audit_change(seed_value INT) RETURNS INT "
          "DETERMINISTIC BEGIN ";
      expect(complete(mysql, header + "D|; RETURN 1; END;"), "DO", CompletionKind::Keyword);
      expect(complete(mysql, header + "DO ABS(seed_v|); RETURN 1; END;"),
             "seed_value", CompletionKind::Variable);
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "app", "inventory",
                                {{"quantity", ValueType::Integer}}, true, true});
      const std::string subject = " UPDATE ON inventory FOR EACH ROW BEGIN ";
      const auto inTrigger = [&](const char *timing, const char *body) {
        return complete(mysql, "CREATE TRIGGER audit_qty " + std::string(timing) + subject + body,
                        &catalog, "app");
      };
      expect(complete(mysql, "CREATE TRIGGER audit_qty BEF|"), "BEFORE", CompletionKind::Keyword);
      expect(inTrigger("BEFORE", "SET NEW.qu| = OLD.quantity; END;"),
             "quantity", CompletionKind::Column);
      expect(inTrigger("BEFORE", "SET NEW.quantity = NEW.qu|"),
             "quantity", CompletionKind::Column);
      expect(inTrigger("AFTER", "DO OLD.qu|; END;"), "quantity", CompletionKind::Column);
      check(!find(inTrigger("AFTER", "SET NEW.qu| = 1; END;"), "quantity", CompletionKind::Column),
            "AFTER trigger suggested a write to its read-only NEW row");
      check(!find(inTrigger("BEFORE", "SET OLD.qu| = 1; END;"), "quantity", CompletionKind::Column),
            "trigger suggested a write to its read-only OLD row");
    }
    {
      constexpr auto maria = Dialect::MariaDB;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "app", "stock", {{"id", ValueType::Integer}, {"quantity", ValueType::Integer}}});
      const auto inTrigger = [&](const std::string &timing, const std::string &body) {
        return complete(maria, "CREATE OR REPLACE DEFINER = CURRENT_ROLE TRIGGER update_stock " + timing +
                               " UPDATE ON stock FOR EACH ROW BEGIN " + body, &catalog, "app");
      };
      expect(inTrigger("BEFORE", "SET NEW.qu| = OLD.quantity; END;"), "quantity", CompletionKind::Column);
      expect(inTrigger("AFTER", "DO OLD.qu|; END;"), "quantity", CompletionKind::Column);
      check(!find(inTrigger("AFTER", "SET NEW.qu| = 3; END;"), "quantity", CompletionKind::Column),
            "MariaDB AFTER trigger offered a writable NEW field");
      const auto fieldDefaults = inTrigger("BEFORE", "SET NEW.quantity = DEF|; END;");
      const auto *fieldDefault = find(fieldDefaults, "DEFAULT", CompletionKind::Keyword);
      check(fieldDefault && fieldDefault->detail.find("trigger field") != std::string::npos,
            "MariaDB trigger DEFAULT was confused with a declared variable default");

      CompletionOptions options;
      const auto at = [&](std::string sql, int major = 12, int minor = 0) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        options.language.mariaDbVersion = std::pair{major, minor};
        return completeSql(maria, sql, cursor, &catalog, {"app", "app", maria}, options);
      };
      expect(at("CREATE TRIGGER tr AFTER UPDATE O|"), "OF", CompletionKind::Keyword);
      expect(at("CREATE TRIGGER tr AFTER UPDATE O|"), "OR", CompletionKind::Keyword);
      check(!find(at("CREATE TRIGGER tr AFTER UPDATE O|", 11, 8), "OR", CompletionKind::Keyword),
            "MariaDB 11.8 offered a second trigger event");
      expect(at("CREATE TRIGGER tr AFTER UPDATE OR DE|"), "DELETE", CompletionKind::Keyword);
      expect(at("CREATE TRIGGER tr AFTER UPDATE OF qu| ON stock FOR EACH ROW DO NEW.quantity;", 11, 8),
             "quantity", CompletionKind::Column);
      const std::string multi = "CREATE TRIGGER tr BEFORE INSERT OR UPDATE ON stock FOR EACH ROW BEGIN ";
      expect(at(multi + "IF UPD| THEN SET @q=1; END IF; END;"), "UPDATING", CompletionKind::Keyword);
      check(!find(at(multi + "IF DEL| THEN SET @q=1; END IF; END;"), "DELETING", CompletionKind::Keyword),
            "MariaDB offered a trigger predicate for an absent event");
      expect(at(multi + "SET NEW.quantity = OLD.qu|; END;"), "quantity", CompletionKind::Column);
      check(!find(at("CREATE TRIGGER tr BEFORE UPDATE OR DELETE ON stock FOR EACH ROW SET NEW.qu|"),
                  "quantity", CompletionKind::Column), "MariaDB DELETE arm offered a writable NEW field");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string loop = "BEGIN FOR item IN (SELECT 1 AS order_id, 'open' AS order_status FROM DUAL) ";
      expect(complete(oracle, loop + "WHILE item.order_s| = 'open' LOOP NULL; END LOOP; END;"),
             "ORDER_STATUS", CompletionKind::Column);
      expect(complete(oracle, loop + "WHILE item.order_id<3 WHEN item.order_s| = 'open' LOOP NULL; END LOOP; END;"),
             "ORDER_STATUS", CompletionKind::Column);
      expect(complete(oracle, "BEGIN FOR item IN VALUES OF (SEL| FROM DUAL) LOOP NULL; END LOOP; END;"),
             "SELECT", CompletionKind::Keyword);
      expect(complete(oracle, "DECLARE CURSOR current_items IS SELECT 1 AS id FROM DUAL; "
                              "BEGIN FOR item IN (SELECT 2 AS id FROM DUAL), current_i| LOOP NULL; END LOOP; END;"),
             "CURRENT_ITEMS", CompletionKind::Cursor);
      const std::string streams = "DECLARE TYPE item_t IS RECORD (order_id NUMBER); "
          "TYPE stream_t IS REF CURSOR RETURN item_t; strong_stream stream_t; weak_stream SYS_REFCURSOR; BEGIN ";
      expect(complete(oracle, streams + "FOR item IN strong_s| LOOP NULL; END LOOP; END;"),
             "STRONG_STREAM", CompletionKind::Cursor);
      check(!find(complete(oracle, streams + "FOR item IN weak_s| LOOP NULL; END LOOP; END;"),
                  "WEAK_STREAM", CompletionKind::Cursor), "a first implicit Oracle iterand offered a weak cursor");
      expect(complete(oracle, streams + "FOR item item_t IN VALUES OF weak_s| LOOP NULL; END LOOP; END;"),
             "WEAK_STREAM", CompletionKind::Cursor);
      expect(complete(oracle, streams + "FOR item IN strong_stream WHEN item.order_| = 1 LOOP NULL; END LOOP; END;"),
             "ORDER_ID", CompletionKind::Column);
      expect(complete(oracle, "BEGIN FOR item NUMBER IN (EXE|) LOOP NULL; END LOOP; END;"),
             "EXECUTE IMMEDIATE", CompletionKind::Keyword);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string heading = "DECLARE TYPE nums IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "TYPE collected_t IS RECORD (values_out nums, scalar_out NUMBER); "
          "acc_values nums; acc_scalar NUMBER; acc_record collected_t; BEGIN ";
      const auto prefix = heading + "DELETE FROM products WHERE id=7 RETURNING id ";
      const auto bulk = complete(oracle, prefix + "BULK COLLECT INTO acc_|; END;");
      expect(bulk, "ACC_VALUES", CompletionKind::Variable);
      check(!find(bulk, "ACC_SCALAR", CompletionKind::Variable),
            "Oracle RETURNING BULK COLLECT suggested a scalar destination");
      const auto scalar = complete(oracle, prefix + "INTO acc_s|; END;");
      expect(scalar, "ACC_SCALAR", CompletionKind::Variable);
      expect(complete(oracle, prefix + "BULK CO|; END;"), "COLLECT INTO", CompletionKind::Keyword);
      const auto field = complete(oracle, prefix + "BULK COLLECT INTO acc_record.|; END;");
      expect(field, "VALUES_OUT", CompletionKind::Column);
      check(!find(field, "SCALAR_OUT", CompletionKind::Column),
            "Oracle RETURNING BULK COLLECT suggested a scalar record field");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string heading = "DECLARE TYPE stock_t IS RECORD (label VARCHAR2(30), quantity NUMBER); "
          "TYPE stocks_t IS TABLE OF stock_t INDEX BY PLS_INTEGER; "
          "stock stocks_t; selected_index PLS_INTEGER; BEGIN ";
      expect(complete(oracle, heading + "DBMS_OUTPUT.PUT_LINE(stock(1).la|); END;"),
             "LABEL", CompletionKind::Column);
      expect(complete(oracle, heading + "stock(1).qu| := 3; END;"),
             "QUANTITY", CompletionKind::Column);
      expect(complete(oracle, heading + "UPDATE inventory SET qty=stock(selected_i|).quantity; END;"),
             "SELECTED_INDEX", CompletionKind::Variable);
      const auto bulkField = complete(oracle, "DECLARE TYPE vals_t IS TABLE OF NUMBER; "
          "TYPE stock_t IS RECORD (label VARCHAR2(30), quantities vals_t); "
          "TYPE stocks_t IS TABLE OF stock_t INDEX BY PLS_INTEGER; inv stocks_t; "
          "BEGIN DELETE FROM inventory RETURNING qty BULK COLLECT INTO inv(1).|; END;");
      expect(bulkField, "QUANTITIES", CompletionKind::Column);
      check(!find(bulkField, "LABEL", CompletionKind::Column),
            "Oracle bulk output suggested a scalar field of a collection element");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string declaration =
          "DECLARE TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "picked_ids ids_t; picked_id NUMBER; BEGIN ";
      expect(complete(oracle, declaration + "SELECT id BU| FROM inventory; END;"),
             "BULK COLLECT INTO", CompletionKind::Keyword);
      expect(complete(oracle, declaration + "SELECT id BULK CO| FROM inventory; END;"),
             "COLLECT INTO", CompletionKind::Keyword);
      const auto targets = complete(oracle, declaration + "SELECT id BULK COLLECT INTO picked_| FROM inventory; END;");
      expect(targets, "PICKED_IDS", CompletionKind::Variable);
      check(!find(targets, "PICKED_ID", CompletionKind::Variable),
            "Oracle SELECT BULK COLLECT suggested a scalar destination");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string declaration =
          "DECLARE TYPE ids_t IS TABLE OF NUMBER; TYPE result_t IS RECORD (values_out ids_t, scalar_out NUMBER); "
          "TYPE results_t IS TABLE OF result_t INDEX BY PLS_INTEGER; "
          "picked_ids ids_t; picked_id NUMBER; picked_rows results_t; batch_size NUMBER; "
          "CURSOR items IS SELECT id FROM inventory; BEGIN OPEN items; ";
      const auto fetch = declaration + "FETCH items ";
      expect(complete(oracle, fetch + "BU|; END;"), "BULK COLLECT INTO", CompletionKind::Keyword);
      expect(complete(oracle, fetch + "BULK CO|; END;"), "COLLECT INTO", CompletionKind::Keyword);
      const auto targets = complete(oracle, fetch + "BULK COLLECT INTO picked_| LIMIT 2; END;");
      expect(targets, "PICKED_IDS", CompletionKind::Variable);
      check(!find(targets, "PICKED_ID", CompletionKind::Variable),
            "Oracle FETCH BULK COLLECT suggested a scalar destination");
      const auto field = complete(oracle, fetch + "BULK COLLECT INTO picked_rows(1).| LIMIT 2; END;");
      expect(field, "VALUES_OUT", CompletionKind::Column);
      check(!find(field, "SCALAR_OUT", CompletionKind::Column),
            "Oracle FETCH BULK COLLECT suggested a scalar field");
      expect(complete(oracle, fetch + "BULK COLLECT INTO picked_ids LI|; END;"), "LIMIT", CompletionKind::Keyword);
      expect(complete(oracle, fetch + "BULK COLLECT INTO picked_ids LIMIT batch_|; END;"),
             "BATCH_SIZE", CompletionKind::Variable);
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "PUBLIC", "ITEMS", {{"ID", ValueType::Integer}, {"QTY", ValueType::Integer}}});
      catalog.tables.push_back({"app", "PUBLIC", "SHIPPING",
          {{"ID", ValueType::Integer}, {"SHIPPED", ValueType::Integer}}});
      const auto at = [&](std::string text) { return complete(oracle, std::move(text), &catalog, "PUBLIC"); };
      expect(at("UPDATE items SET qty=qty+1 RETURNING OL| INTO :prior_qty;"), "OLD", CompletionKind::Keyword);
      expect(at("UPDATE items SET qty=qty+1 RETURNING OLD q| INTO :prior_qty;"), "QTY", CompletionKind::Column);
      const auto local = at("DECLARE qty_local NUMBER; target NUMBER; BEGIN "
          "UPDATE items SET qty=qty+1 RETURNING OLD q| INTO target; END;");
      expect(local, "QTY", CompletionKind::Column);
      check(!find(local, "QTY_LOCAL", CompletionKind::Variable),
            "Oracle OLD proposed a lexical variable without a row version");
      const auto output = at("MERGE INTO items t USING shipping s ON (t.id=s.id) "
          "WHEN MATCHED THEN UPDATE SET t.qty=s.shipped RETURNING | INTO :result;");
      expect(output, "QTY", CompletionKind::Column);
      check(!find(output, "SHIPPED", CompletionKind::Column),
            "Oracle MERGE RETURNING proposed a source column");
      expect(at("SELECT t.| FROM items PARTITION(p30) t"), "QTY", CompletionKind::Column);
      expect(at("SELECT t.| FROM items SUBPARTITION(sp1) t"), "ID", CompletionKind::Column);
      expect(at("SELECT t.| FROM items PARTITION FOR (DATE '2026-01-01') t"), "QTY", CompletionKind::Column);
      check(!find(at("SELECT t.| FROM items PARTITION(p30) t"), "PARTITION", CompletionKind::Alias),
            "Oracle PARTITION clause was treated as table alias");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string header = "CREATE PROCEDURE audit_change() LANGUAGE plpgsql AS $$\n";
      expect(complete(pg, header + "#VAR|\nBEGIN NULL; END $$;"),
             "VARIABLE_CONFLICT", CompletionKind::Keyword);
      expect(complete(pg, header + "#variable_conflict use_c|\nBEGIN NULL; END $$;"),
             "USE_COLUMN", CompletionKind::Keyword);
      expect(complete(pg, "DO $$\n#print_strict_params o|\nBEGIN NULL; END $$;"),
             "OFF", CompletionKind::Keyword);
      expect(complete(pg, "DO $$\n#option d|\nBEGIN NULL; END $$;"),
             "DUMP", CompletionKind::Keyword);
      expect(complete(pg, "SET LOCAL plpgsql.variable_conflict TO USE_V|"),
             "USE_VARIABLE", CompletionKind::Keyword);
      expect(complete(pg, "SET \"plpgsql.variable_conflict\" = USE_C|"),
             "USE_COLUMN", CompletionKind::Keyword);
      auto catalog = fixture();
      expect(complete(pg, "DO $$\n#variable_conflict use_column\nDECLARE total_amount int; "
                          "BEGIN SELECT amount INTO total_a| FROM orders; END $$;", &catalog),
             "total_amount", CompletionKind::Variable);
    }
    {
      constexpr auto firebird = Dialect::Firebird;
      expect(complete(firebird, "CREATE TABLE metrics (sample IN|)"), "INT128", CompletionKind::Type);
      expect(complete(firebird, "SELECT CAST(1 AS DECF|) FROM RDB$DATABASE"), "DECFLOAT", CompletionKind::Type);
      expect(complete(firebird, "CREATE TABLE metrics (last_seen TIME|)"),
             "TIME WITH TIME ZONE", CompletionKind::Type);
      CompletionOptions legacy;
      legacy.language.nativeProductVersion = parseEngineVersion("3.0.13");
      const std::string legacyType = "CREATE TABLE metrics (sample IN)";
      check(!find(completeSql(firebird, legacyType, legacyType.size() - 1, nullptr, {}, legacy),
                  "INT128", CompletionKind::Type), "Firebird 3 suggested the Firebird 4 INT128 type");
      expect(complete(firebird, "SET DECFLOAT ROUND HALF_E|"), "HALF_EVEN", CompletionKind::Keyword);
      expect(complete(firebird, "SET DECFLOAT TRAPS TO OVERFLOW, DIV|"), "DIVISION_BY_ZERO", CompletionKind::Keyword);
      expect(complete(firebird, "ALTER SESSION RE|"), "RESET", CompletionKind::Keyword);
      const std::string function = "CREATE FUNCTION f(customer_id INTEGER) RETURNS INTEGER AS "
          "DECLARE VARIABLE total_value INTEGER DEFAULT 0; BEGIN RETURN total_v|; END";
      expect(complete(firebird, function), "TOTAL_VALUE", CompletionKind::Variable);
      const std::string block = "SET TERM ^;\nEXECUTE BLOCK (customer_id INTEGER = ?) RETURNS (v INTEGER) AS\n"
          "BEGIN SELECT 1 FROM RDB$DATABASE WHERE 1 = :customer_i| INTO :v; SUSPEND; END^\nSET TERM ;^";
      const auto explicitLocal = complete(firebird, block);
      expect(explicitLocal, "CUSTOMER_ID", CompletionKind::Variable);
      check(find(explicitLocal, "CUSTOMER_ID", CompletionKind::Variable)->insertText == "CUSTOMER_ID",
            "Firebird completion repeated the existing colon");
      const auto conditional = complete(firebird,
          "EXECUTE BLOCK RETURNS (v INTEGER) AS\nBEGIN\n  I|\nEND");
      expect(conditional, "IF", CompletionKind::Snippet);
      check(find(conditional, "IF", CompletionKind::Snippet)->insertText.find("IF (condition) THEN") == 0,
            "Firebird completion must use PSQL control syntax");
      expect(complete(firebird, "EXECUTE BLOCK RETURNS (v INTEGER) AS BEGIN SUS| END"),
             "SUSPEND", CompletionKind::Keyword);
      const std::string cursor = "EXECUTE BLOCK RETURNS (v INTEGER) AS "
          "DECLARE event_rows SCROLL CURSOR FOR (SELECT 12 AS row_value FROM RDB$DATABASE); "
          "BEGIN OPEN event_rows; FETCH FIRST FROM event_rows; v = event_rows.row_v|; SUSPEND; END";
      expect(complete(firebird, cursor), "ROW_VALUE", CompletionKind::Column);
      expect(complete(firebird, "EXECUTE BLOCK AS DECLARE event_rows CURSOR FOR "
          "(SELECT 1 FROM RDB$DATABASE); BEGIN OPEN event_r|; END"), "EVENT_ROWS", CompletionKind::Cursor);
      expect(complete(firebird, "EXECUTE BLOCK AS DECLARE event_rows CURSOR FOR "
          "(SELECT 1 FROM RDB$DATABASE); BEGIN DELETE FROM events WHERE CURRENT OF event_r|; END"),
          "EVENT_ROWS", CompletionKind::Cursor);
      const std::string forSelect = "EXECUTE BLOCK RETURNS (v INT) AS BEGIN "
          "FOR SELECT 12 AS row_value FROM RDB$DATABASE AS CURSOR event_rows DO ";
      expect(complete(firebird, forSelect + "BEGIN v = event_rows.row_v|; SUSPEND; END END"),
          "ROW_VALUE", CompletionKind::Column);
      expect(complete(firebird, forSelect + "DELETE FROM events WHERE CURRENT OF event_r|; END"),
          "EVENT_ROWS", CompletionKind::Cursor);
      MemoryCatalog triggers;
      triggers.tables.push_back({"app", "public", "EVENTS", {{"AMOUNT", ValueType::Decimal}}, true, true});
      expect(complete(firebird, "SELECT AM| FROM EVENTS", &triggers), "AMOUNT", CompletionKind::Column);
      expect(complete(firebird, "EXECUTE BLOCK AS BEGIN EXECUTE STA| END"),
             "STATEMENT", CompletionKind::Keyword);
      expect(complete(firebird, "EXECUTE BLOCK AS BEGIN FOR EXE| END"),
             "EXECUTE STATEMENT", CompletionKind::Keyword);
      expect(complete(firebird, "EXECUTE BLOCK RETURNS (result_val INT) AS DECLARE input_val INT = 1; "
             "BEGIN EXECUTE STATEMENT ('SELECT CAST(? AS INTEGER) FROM RDB$DATABASE') "
             "(:input_v|) INTO :result_val; SUSPEND; END"),
             "INPUT_VAL", CompletionKind::Variable);
      expect(complete(firebird, "EXECUTE BLOCK RETURNS (result_val INT) AS BEGIN "
             "EXECUTE STATEMENT 'SELECT AM| FROM EVENTS' INTO :result_val; SUSPEND; END", &triggers),
             "AMOUNT", CompletionKind::Column);
      expect(complete(firebird, "EXECUTE BLOCK RETURNS (result_val INT) AS BEGIN "
             "EXECUTE STATEMENT q'{SELECT AM| FROM EVENTS}' INTO :result_val; SUSPEND; END", &triggers),
             "AMOUNT", CompletionKind::Column);
      expect(complete(firebird, "SELECT FIR| FROM EVENTS", &triggers), "FIRST", CompletionKind::Keyword);
      expect(complete(firebird, "CREATE TRIGGER ev BEFORE INSERT ON ev| AS BEGIN END", &triggers),
             "EVENTS", CompletionKind::Table);
      expect(complete(firebird, "CREATE TRIGGER ev BEFORE UPDATE ON EVENTS AS BEGIN NEW.amount = OLD.am|; END", &triggers),
             "AMOUNT", CompletionKind::Column);
      expect(complete(firebird, "CREATE TRIGGER ev BEFORE INSERT ON EVENTS AS BEGIN IF (INSER|) THEN EXIT; END", &triggers),
             "INSERTING", CompletionKind::Keyword);
      expect(complete(firebird, "EXECUTE BLOCK AS BEGIN EXCEPTION; WHEN SQLS| DO EXIT; END"),
             "SQLSTATE", CompletionKind::Keyword);
      expect(complete(firebird, "EXECUTE BLOCK RETURNS (msg VARCHAR(1024)) AS BEGIN "
             "EXCEPTION; WHEN ANY DO msg = RDB$ERROR(MESS|); END"),
             "MESSAGE", CompletionKind::Keyword);
      expect(complete(firebird, "EXECUTE BLOCK AS BEGIN loop_rows: WHILE (TRUE) DO LEAVE loo|; END"),
             "LOOP_ROWS", CompletionKind::Label);
      expect(complete(firebird, "EXECUTE BLOCK RETURNS (v INTEGER) AS BEGIN v = ROW_C|; END"),
             "ROW_COUNT", CompletionKind::Keyword);
    }
    {
      auto catalog = fixture();
      const auto suggest = [&](std::string sql, int major = 16) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.sqlServerMajor = major;
        return completeSql(Dialect::SQLServer, sql, cursor, &catalog, {"app", "public", Dialect::SQLServer}, options);
      };
      for (const auto *fn : {"DATEFROMPARTS", "EOMONTH", "DATETIMEFROMPARTS", "SMALLDATETIMEFROMPARTS",
                             "TIMEFROMPARTS", "DATETIME2FROMPARTS", "DATETIMEOFFSETFROMPARTS"}) {
        auto prefix = "SELECT " + std::string(fn);
        prefix.back() = '|';
        expect(suggest(prefix, 11), fn, CompletionKind::Function);
        check(!find(suggest(prefix, 10), fn, CompletionKind::Function), "SQL Server 2008 constructor leaked");
      }
      expect(suggest("SELECT DATEFROMPARTS(u.i|,1,1) FROM users u"), "id", CompletionKind::Column);
      expect(suggest("SELECT EOMONTH(u.i|) FROM users u"), "id", CompletionKind::Column);
      expect(suggest("SELECT TIMEFROMPARTS(1,2,3,ISNULL(ms,0), |"), "7", CompletionKind::Snippet);
      expect(suggest("SELECT DATETIME2FROMPARTS(2024,1,1,0,0,0,0, |"), "0", CompletionKind::Snippet);
      expect(suggest("SELECT DATETIMEOFFSETFROMPARTS(2024,1,1,0,0,0,0,8,0, |"), "3", CompletionKind::Snippet);
      check(!find(suggest("SELECT dbo.TIMEFROMPARTS(1,2,3,4, |"), "7", CompletionKind::Snippet) &&
            !find(suggest("SELECT TIMEFROMPARTS(1,2,3,4, |",10), "7", CompletionKind::Snippet) &&
            !find(suggest("SELECT TIMEFROMPARTS(1,2,3, |"), "7", CompletionKind::Snippet) &&
            !find(suggest("SELECT DATEFROMPARTS(ye|"), "YEAR", CompletionKind::Keyword),
            "T-SQL constructor completion ignored the argument slot, version or schema");
      expect(suggest("SELECT DATEDIFF_B|", 13), "DATEDIFF_BIG", CompletionKind::Function);
      expect(suggest("SELECT DATETR|"), "DATETRUNC", CompletionKind::Function);
      check(!find(suggest("SELECT DATETR|", 15), "DATETRUNC", CompletionKind::Function) &&
            !find(suggest("SELECT DATEDIFF_B|", 12), "DATEDIFF_BIG", CompletionKind::Function),
            "T-SQL version filter missing from date functions");
      expect(suggest("SELECT DATEPART(TZ|"), "TZOFFSET", CompletionKind::Keyword);
      expect(suggest("SELECT DATEADD(MC|"), "MCS", CompletionKind::Keyword);
      expect(suggest("SELECT DATEDIFF_BIG(NS|"), "NS", CompletionKind::Keyword);
      expect(suggest("SELECT DATETRUNC(ISO|"), "ISO_WEEK", CompletionKind::Keyword);
      expect(suggest("SELECT DATEDIFF(dd, DATEADD(MIC|"), "MICROSECOND", CompletionKind::Keyword);
      check(!find(suggest("SELECT DATETRUNC(NAN|"), "NANOSECOND", CompletionKind::Keyword) &&
            !find(suggest("SELECT DATETRUNC(WEEKD|"), "WEEKDAY", CompletionKind::Keyword) &&
            !find(suggest("SELECT DATEADD(TZ|"), "TZOFFSET", CompletionKind::Keyword) &&
            !find(suggest("SELECT dbo.DATEPART(ISOW|"), "ISOWW", CompletionKind::Keyword),
            "T-SQL date part suggested outside its grammar");
      expect(suggest("SELECT DATEADD(dd, u.i|, GETDATE()) FROM users u"), "id", CompletionKind::Column);
    }
    {
      auto catalog = fixture();
      const auto suggest = [&](const std::string &sql) { return complete(Dialect::MySQL, sql, &catalog); };
      expect(suggest("SELECT TIMESTAMPD|"), "TIMESTAMPDIFF", CompletionKind::Function);
      expect(suggest("SELECT TIMESTAMPA|"), "TIMESTAMPADD", CompletionKind::Function);
      expect(suggest("SELECT TIMESTAMPDIFF(MIC|"), "MICROSECOND", CompletionKind::Keyword);
      expect(suggest("SELECT TIMESTAMPADD(SQL_TSI_Q|"), "SQL_TSI_QUARTER", CompletionKind::Keyword);
      expect(suggest("SELECT TIMESTAMPDIFF(day, TIMESTAMPADD(W|"), "WEEK", CompletionKind::Keyword);
      expect(suggest("SELECT TIMESTAMPADD(MONTH, u.i|, CURRENT_DATE) FROM users u"), "id", CompletionKind::Column);
      expect(suggest("SELECT DATEDIFF(u.i|, CURRENT_DATE) FROM users u"), "id", CompletionKind::Column);
      check(!find(suggest("SELECT TIMESTAMPADD(SQL_TSI_F|"), "SQL_TSI_FRAC_SECOND", CompletionKind::Keyword) &&
            !find(suggest("SELECT TIMESTAMPDIFF(DA|"), "DAY_HOUR", CompletionKind::Keyword) &&
            !find(suggest("SELECT app.TIMESTAMPDIFF(SQL_TSI_D|"), "SQL_TSI_DAY", CompletionKind::Keyword),
            "MySQL offered a date part outside the single-interval grammar");
    }
    {
      auto catalog = fixture();
      const auto suggest = [&](std::string sql, int major = 15) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.postgresMajor = major;
        return completeSql(Dialect::PostgreSQL, sql, cursor, &catalog, {"app", "public", Dialect::PostgreSQL}, options);
      };
      expect(suggest("SELECT date_p|"), "DATE_PART", CompletionKind::Function);
      expect(suggest("SELECT pg_catalog.date_b|",14), "DATE_BIN", CompletionKind::Function);
      check(!find(suggest("SELECT date_b|",13), "DATE_BIN", CompletionKind::Function), "date_bin suggested before PG14");
      const auto month = suggest("SELECT date_trunc(mon|");
      const auto item = find(month, "month", CompletionKind::Snippet);
      check(item && item->insertText == "'month'", "PostgreSQL date_trunc needs quoted text");
      expect(suggest("SELECT pg_catalog.date_part(iso|"), "isodow", CompletionKind::Snippet);
      expect(suggest("SELECT date_bin(int|"), "INTERVAL '15 minutes'", CompletionKind::Snippet);
      expect(suggest("SELECT date_trunc(na|, CURRENT_DATE) FROM users"), "name", CompletionKind::Column);
      check(!find(suggest("SELECT app.date_part(iso|"), "isodow", CompletionKind::Snippet) &&
            !find(suggest("SELECT date_trunc(iso|"), "isodow", CompletionKind::Snippet) &&
            !find(suggest("SELECT date_bin(int|", 13), "INTERVAL '1 day'", CompletionKind::Snippet),
            "PostgreSQL date hints leaked between functions or versions");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      expect(complete(ora, "SELECT last_d| FROM DUAL"), "LAST_DAY", CompletionKind::Function);
      expect(complete(ora, "SELECT CEIL(SYSDATE, hh|) FROM DUAL"), "HH24", CompletionKind::Snippet);
      CompletionOptions older;
      older.language.oracleMajor = 21;
      const std::string oldText = "SELECT FLOOR(SYSDATE, iw";
      check(!find(completeSql(ora, oldText, oldText.size(), nullptr, {"", "APP", ora}, older),
                  "IW", CompletionKind::Snippet), "Oracle 21 suggested datetime FLOOR");
      const auto hints = complete(ora, "SELECT TRUNC(ADD_MONTHS(SYSDATE, 1), iw|) FROM DUAL");
      const auto *week = find(hints, "IW", CompletionKind::Snippet);
      check(week && week->insertText == "'IW'", "Oracle date formats must insert quoted strings");
      expect(complete(ora, "SELECT ROUND(DATE '2024-02-29', yy|) FROM DUAL"), "YYYY", CompletionKind::Snippet);
      for (const auto *query : {"SELECT TRUNC(1.25, iw|)", "SELECT ROUND(MONTHS_BETWEEN(a,b), iw|)",
                                 "SELECT TRUNC(col, fmt, iw|)", "SELECT app.TRUNC(dt, iw|)",
                                 "SELECT LAST_DAY(dt, iw|)"})
        check(!find(complete(ora, query), "IW", CompletionKind::Snippet), "Oracle format hint escaped its slot");
    }
    {
      constexpr auto dameng = Dialect::Oracle;
      CompletionOptions options;
      options.language.extension = SqlExtension::Dameng;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "DEMO", "LEDGER", {{"ID", ValueType::Integer}}, true, true});
      const auto suggest = [&](std::string sql) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        return completeSql(dameng, std::move(sql), cursor, &catalog, {"app", "DEMO", dameng}, options);
      };
      expect(suggest("CREATE SPAT|"), "SPATIAL INDEX", CompletionKind::Keyword);
      expect(suggest("CREATE BITM|"), "BITMAP INDEX", CompletionKind::Keyword);
      expect(suggest("SELECT CAST(1 AS DATET|)"), "DATETIME", CompletionKind::Type);
      expect(suggest("SELECT CAST(1 AS TIM|)"), "TIME WITH TIME ZONE", CompletionKind::Type);
      expect(suggest("SELECT CAST(1 AS TIMEST|)"), "TIMESTAMP WITH LOCAL TIME ZONE", CompletionKind::Type);
      expect(suggest("SELECT DATET|"), "DATETIME literal", CompletionKind::Snippet);
      expect(suggest("SELECT TIM|"), "TIME literal", CompletionKind::Snippet);
      expect(suggest("SELECT EXTRACT(TIMEZONE_H|"), "TIMEZONE_HOUR", CompletionKind::Keyword);
      expect(suggest("SELECT EXTRACT(WE|"), "WEEK", CompletionKind::Keyword);
      check(!find(suggest("SELECT EXTRACT(TIMEZONE_R|"), "TIMEZONE_REGION", CompletionKind::Keyword),
            "Oracle EXTRACT field leaked into DM8");
      expect(suggest("SELECT GETDA|"), "GETDATE", CompletionKind::Function);
      expect(suggest("SELECT DATEA|"), "DATEADD", CompletionKind::Function);
      expect(suggest("SELECT BIGDATE|"), "BIGDATEDIFF", CompletionKind::Function);
      expect(suggest("SELECT DATEADD(SQL_TSI_F|"), "SQL_TSI_FRAC_SECOND", CompletionKind::Keyword);
      expect(suggest("SELECT DATEPART(WE|"), "WEEKDAY", CompletionKind::Keyword);
      expect(suggest("SELECT DATE_PART(DY|"), "DY", CompletionKind::Keyword);
      expect(suggest("SELECT DATE_PART(I|, 'year') FROM LEDGER"), "ID", CompletionKind::Column);
      expect(suggest("SELECT DATE_PART(COALESCE(a,b), YEA|)"), "YEAR", CompletionKind::Snippet);
      check(!find(suggest("SELECT app.DATE_PART(a, YEA|)"), "YEAR", CompletionKind::Snippet) &&
            !find(suggest("SELECT DATE_PART(a,b, YEA|)"), "YEAR", CompletionKind::Snippet),
            "DM date field snippet appeared outside its argument");
      expect(suggest("SELECT BIGDATEDIFF(MIC|"), "MICROSECOND", CompletionKind::Keyword);
      expect(suggest("SELECT DATEDIFF(Q|"), "QUARTER", CompletionKind::Keyword);
      expect(suggest("SELECT DATEDIFF(I|, CURRENT_DATE) FROM LEDGER"), "ID", CompletionKind::Column);
      expect(suggest("SELECT DATEADD(DAY, I|, CURRENT_DATE) FROM LEDGER"), "ID", CompletionKind::Column);
      check(!find(suggest("SELECT app.DATEADD(SQL_TSI_F|"), "SQL_TSI_FRAC_SECOND", CompletionKind::Keyword),
            "DM date unit suggested in schema-qualified routine");
      expect(suggest("SELECT CAST(1 AS INTERV|)"), "INTERVAL", CompletionKind::Type);
      expect(suggest("SELECT INTERVAL '1' DA|"), "DAY", CompletionKind::Keyword);
      expect(suggest("SELECT INTERVAL '1-2' YEAR TO M|"), "MONTH", CompletionKind::Keyword);
      expect(suggest("SELECT CAST(NULL AS INTERVAL DAY(3) TO S|)"), "SECOND", CompletionKind::Keyword);
      expect(suggest("CREATE TABLE t (duration INTERVAL HOUR TO MI|)"), "MINUTE", CompletionKind::Keyword);
      check(!find(suggest("SELECT INTERVAL '1' YEAR TO H|"), "HOUR", CompletionKind::Keyword),
            "DM8 offered a day-time field in a year-month interval");
      expect(suggest("SELECT CURTI|"), "CURTIME", CompletionKind::Function);
      expect(suggest("SELECT CURRENT_TIMES|"), "CURRENT_TIMESTAMP", CompletionKind::Function);
      expect(suggest("SET IDEN|"), "IDENTITY_INSERT", CompletionKind::Keyword);
      expect(suggest("SET IDENTITY_INSERT LED|"), "LEDGER", CompletionKind::Table);
      expect(suggest("SET IDENTITY_INSERT LEDGER OF|"), "OFF", CompletionKind::Keyword);
      expect(suggest("SET IDENTITY_INSERT LEDGER ON WITH REPL|"), "REPLACE NULL", CompletionKind::Keyword);
      expect(suggest("CREATE TABLE LEDGER (ID INT IDEN|)"), "IDENTITY", CompletionKind::Keyword);
      expect(suggest("CREATE TABLE LEDGER (ID INT AUTO_|)"), "AUTO_INCREMENT", CompletionKind::Keyword);
      expect(suggest("ALTER TABLE LEDGER AUTO_|"), "AUTO_INCREMENT", CompletionKind::Keyword);
      expect(suggest("SELECT IDENT_SE| FROM DUAL"), "IDENT_SEED", CompletionKind::Function);
      expect(suggest("SELECT GREA| FROM DUAL"), "GREAT", CompletionKind::Function);
      expect(suggest("SELECT GREA| FROM DUAL"), "GREATEST", CompletionKind::Function);
      expect(suggest("SELECT LEAS| FROM DUAL"), "LEAST", CompletionKind::Function);
      expect(suggest("SELECT GREAT(1,I|) FROM LEDGER"), "ID", CompletionKind::Column);
      expect(suggest("SELECT IFN| FROM DUAL"), "IFNULL", CompletionKind::Function);
      expect(suggest("SELECT DECOD| FROM DUAL"), "DECODE", CompletionKind::Function);
      expect(suggest("SELECT ISN| FROM DUAL"), "ISNULL", CompletionKind::Function);
      expect(suggest("SELECT I| FROM LEDGER"), "ID", CompletionKind::Column);
      expect(suggest("SELECT TO| FROM LEDGER"), "TOP", CompletionKind::Keyword);
    }
    {
      constexpr auto monet = Dialect::MonetDb;
      MemoryCatalog catalog;
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", "", "billing"});
      catalog.tables.push_back({"app", "billing", "ledger", {{"debit", ValueType::Integer}}, true, true});
      expect(complete(monet, "SET SCHEMA bi|", &catalog), "billing", CompletionKind::Schema);
      expect(complete(monet, "SET CURRENT_SCHEMA bi|", &catalog), "billing", CompletionKind::Schema);
      expect(complete(monet, "SET SCHEMA billing; SELECT de| FROM ledger", &catalog), "debit", CompletionKind::Column);
    }
    {
      constexpr auto cnos = Dialect::CnosDb;
      expect(complete(cnos, "SHOW QU|"), "QUERIES", CompletionKind::Keyword);
      expect(complete(cnos, "DESCRIBE TA|"), "TABLE", CompletionKind::Keyword);
      expect(complete(cnos, "DESC DATA|"), "DATABASE", CompletionKind::Keyword);
    }
    {
      constexpr auto trino = Dialect::Trino;
      expect(complete(trino, "EXPLAIN ANA|"), "ANALYZE", CompletionKind::Keyword);
      expect(complete(trino, "PREPARE report FR|"), "FROM", CompletionKind::Keyword);
      expect(complete(trino, "PREPARE report FROM SEL|"), "SELECT", CompletionKind::Keyword);
      expect(complete(trino, "PREPARE report FROM SELECT ?; EXECUTE rep|"),
             "report", CompletionKind::PreparedStatement);
      expect(complete(trino, "PREPARE report FROM SELECT ?; DESCRIBE INPUT rep|"),
             "report", CompletionKind::PreparedStatement);
      expect(complete(trino, "PREPARE report FROM SELECT ?; DEALLOCATE PREPARE rep|"),
             "report", CompletionKind::PreparedStatement);
      expect(complete(trino, "EXECUTE IMM|"), "IMMEDIATE", CompletionKind::Keyword);
      expect(complete(trino, "EXECUTE IMMEDIATE 'SEL|'"), "SELECT", CompletionKind::Keyword);


      expect(complete(trino, "EXPLAIN ANALYZE VER|"), "VERBOSE", CompletionKind::Keyword);
      expect(complete(trino, "EXPLAIN (TY|"), "TYPE", CompletionKind::Keyword);
      expect(complete(trino, "EXPLAIN (TYPE DI|"), "DISTRIBUTED", CompletionKind::Keyword);
      expect(complete(trino, "EXPLAIN (TYPE VALIDATE, FORMAT GR|"), "GRAPHVIZ", CompletionKind::Keyword);
      auto warehouse = fixture();
      warehouse.objects.push_back({CatalogObjectKind::Database, "warehouse", {}, "warehouse", {}, {}});
      warehouse.objects.push_back({CatalogObjectKind::Schema, "warehouse", "tiny", "tiny", {}, {}});
      warehouse.tables.push_back({"warehouse", "tiny", "orders", {{"orderkey", ValueType::Integer}}, true, true});
      expect(complete(trino, "SHOW CAT|"), "CATALOGS", CompletionKind::Keyword);
      expect(complete(trino, "SHOW SCHEMAS FROM ware|", &warehouse), "warehouse", CompletionKind::Database);
      expect(complete(trino, "SHOW TABLES FROM warehouse.ti|", &warehouse), "tiny", CompletionKind::Schema);
      expect(complete(trino, "SHOW COLUMNS FROM warehouse.tiny.ord|", &warehouse), "orders", CompletionKind::Table);
      expect(complete(trino, "USE warehouse.ti|", &warehouse), "tiny", CompletionKind::Schema);
      expect(complete(trino, "CREATE TABLE warehouse.tiny.copy (LIKE ord|)", &warehouse),
             "orders", CompletionKind::Table);
      expect(complete(trino, "CREATE VIEW summary SECURITY INV| AS SELECT 1"), "INVOKER", CompletionKind::Keyword);
      expect(complete(trino, "ALTER TABLE orders SET PROPERTIES retention = DEF|"), "DEFAULT", CompletionKind::Keyword);

      expect(complete(trino, "USE warehouse.tiny; SELECT orderk| FROM orders", &warehouse), "orderkey", CompletionKind::Column);
      const auto source = complete(trino, "SELECT * FROM UNN|");
      const auto *unnest = find(source, "UNNEST", CompletionKind::Function);
      check(unnest && unnest->insertText == "UNNEST()", "Trino FROM omitted the UNNEST row source");
      expect(complete(trino, "SELECT u.sc| FROM UNNEST(ARRAY[1]) AS u(score)"),
             "score", CompletionKind::Column);
      const auto argument = complete(trino,
          "SELECT * FROM (VALUES ARRAY[1]) AS v(existing_scores) CROSS JOIN UNNEST(v.ex|) AS u(expanded_score)");
      expect(argument, "existing_scores", CompletionKind::Column);
      check(!find(argument, "expanded_score", CompletionKind::Column), "Trino UNNEST exposed its own outputs in its arguments");
      expect(complete(trino, "SELECT * FROM UNNEST(ARRAY[1]) WI|"),
             "WITH ORDINALITY", CompletionKind::Keyword);
    }
    {
      MemoryCatalog catalog;
      const auto data = catalogTypeFromText(Dialect::Trino, "ROW(detail ROW(rating INTEGER, label VARCHAR), enabled BOOLEAN)");
      check(data.has_value(), "cannot construct Trino ROW fixture");
      catalog.tables.push_back({"app", "public", "records",
          {{"payload", ValueType::Unknown, std::make_shared<const SqlType>(*data)}}, true, true});
      for (const auto extension : {SqlExtension::None, SqlExtension::PrestoSql}) {
        CompletionOptions options;
        options.language.extension = extension;
        const auto trino = [&](std::string source) {
          lastCompletionInput = source;
          const auto position = source.find('|');
          source.erase(position, 1);
          return completeSql(Dialect::Trino, source, position, &catalog, {"app", "public", Dialect::Trino}, options);
        };
        expect(trino("SELECT payload.detail.rat| FROM records"), "rating", CompletionKind::Column);
        expect(trino("SELECT r.payload.detail.la| FROM records r"), "label", CompletionKind::Column);
        expect(trino("SELECT r.payload.detail.| FROM records r"), "*", CompletionKind::Keyword);
        check(!find(trino("SELECT 1 FROM records r WHERE r.payload.detail.|"), "*", CompletionKind::Keyword),
              "Trino offered projection-only ROW expansion in the predicate");
        expect(trino("SELECT CAST(ROW(1, 'x') AS ROW(quantity BIGINT, label VARCHAR)).q|"),
               "quantity", CompletionKind::Column);
        expect(trino("SELECT ARRAY[CAST(ROW(1) AS ROW(quantity BIGINT))][1].q|"),
               "quantity", CompletionKind::Column);
      }
    }
    {
      constexpr auto tsql = Dialect::SQLServer;
      auto root = complete(tsql, "SELECT sys.hierarchyid::Ge|");
      expect(root, "GetRoot", CompletionKind::Function);
      check(find(root, "GetRoot", CompletionKind::Function)->insertText == "GetRoot()",
            "hierarchyid methods preserve CLR method case");
      auto instance = complete(tsql, "DECLARE @p hierarchyid; SELECT @p.Ge|;");
      expect(instance, "GetAncestor", CompletionKind::Function);
      expect(instance, "GetLevel", CompletionKind::Function);
      check(!find(instance, "GetRoot", CompletionKind::Function),
            "static methods are excluded from instance completion");
      expect(complete(tsql, "SELECT hierarchyid::Parse('/7/').To|"),
             "ToString", CompletionKind::Function);
      auto call = complete(tsql, "SELECT hierarchyid::Ge|();");
      expect(call, "GetRoot", CompletionKind::Function);
      check(find(call, "GetRoot", CompletionKind::Function)->insertText == "GetRoot",
            "hierarchyid completion duplicated existing parentheses");
      check(!find(complete(tsql, "DECLARE @p int; SELECT @p.Ge|;"),
                  "GetLevel", CompletionKind::Function),
            "hierarchyid methods suggested for an integer");
      const std::string paths = "CREATE TABLE #paths (path hierarchyid); ";
      expect(complete(tsql, paths + "SELECT path.Ge| FROM #paths;"), "GetLevel", CompletionKind::Function);
      expect(complete(tsql, paths + "SELECT p.path.Ge| FROM #paths AS p;"),
             "GetLevel", CompletionKind::Function);
      expect(complete(tsql, "WITH h AS (SELECT hierarchyid::GetRoot() AS path) SELECT h.path.To| FROM h;"),
             "ToString", CompletionKind::Function);
      const auto quoted = complete(tsql, "SELECT hierarchyid::[Ge|]();");
      expect(quoted, "GetRoot", CompletionKind::Function);
      check(find(quoted, "GetRoot", CompletionKind::Function)->insertText == "[GetRoot]",
            "hierarchyid completion lost method identifier quoting");
    }
    {
      constexpr auto tsql = Dialect::SQLServer;
      const auto document = complete(tsql, "DECLARE @doc xml; SELECT @doc.|;");
      expect(document, "exist", CompletionKind::Function);
      expect(document, "query", CompletionKind::Function);
      expect(document, "value", CompletionKind::Function);
      check(!find(document, "GetLevel", CompletionKind::Function),
            "hierarchyid methods suggested for XML");
      expect(complete(tsql, "DECLARE @doc xml; SELECT @doc.query('/r').va|;"),
             "value", CompletionKind::Function);
      expect(complete(tsql, "CREATE TABLE #docs (body xml); SELECT d.body.qu| FROM #docs d;"),
             "query", CompletionKind::Function);
      expect(complete(tsql, "SELECT CAST('<r/>' AS xml).ex|;"),
             "exist", CompletionKind::Function);
      expect(complete(tsql, "DECLARE @doc xml(DOCUMENT dbo.order_schema); SELECT @doc.ex|;"),
             "exist", CompletionKind::Function);
      expect(complete(tsql, "DECLARE @doc xml(DOC|);"), "DOCUMENT", CompletionKind::Keyword);
      expect(complete(tsql, "DECLARE @doc xml; SELECT n.item.va| FROM @doc.nodes('/r') AS n(item);"),
             "value", CompletionKind::Function);
      expect(complete(tsql, "DECLARE @doc xml; SELECT 1 FROM @doc.no|;"),
             "nodes", CompletionKind::Function);
      expect(complete(tsql, "CREATE TABLE #docs (body xml); SELECT 1 FROM #docs d CROSS APPLY d.body.no|;"),
             "nodes", CompletionKind::Function);
      check(!find(document, "modify", CompletionKind::Function), "XML mutator leaked into the SELECT list");
      const auto written = complete(tsql, "DECLARE @doc xml; SET @doc.mo|;");
      expect(written, "modify", CompletionKind::Function);
      check(find(written, "modify", CompletionKind::Function)->insertText == "modify('')",
            "XML mutator did not place an editable string argument");
      check(!find(complete(tsql, "DECLARE @doc int; SET @doc.mo|;"), "modify", CompletionKind::Function),
            "XML mutator suggested for an integer variable");
      const auto quotedWrite = complete(tsql, "DECLARE @doc xml; SET @doc.[mo|]();");
      expect(quotedWrite, "modify", CompletionKind::Function);
      check(find(quotedWrite, "modify", CompletionKind::Function)->insertText == "[modify]",
            "XML mutator did not reuse its quoted name and existing parentheses");
      expect(complete(tsql, "CREATE TABLE #docs (body xml); UPDATE #docs SET body.mo|;"),
             "modify", CompletionKind::Function);
      check(!find(complete(tsql, "CREATE TABLE #docs (body int); UPDATE #docs SET body.mo|;"),
                  "modify", CompletionKind::Function), "XML mutator suggested for an integer column");
      expect(complete(tsql, "CREATE PROCEDURE dbo.edit_doc @doc xml AS BEGIN SET @doc.mo|; END;"),
             "modify", CompletionKind::Function);
    }
    {
      constexpr auto maria = Dialect::MariaDB;
      MemoryCatalog catalog;
      catalog.objects.push_back({CatalogObjectKind::Sequence, "app", "", "invoice_seq"});
      catalog.tables.push_back({"app", "", "anchor_items",
        {{"amount", ValueType::Decimal}, {"title", ValueType::String}}, true, true});
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE r ROW TY|; END;"),
             "TYPE OF", CompletionKind::Keyword);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE r RO|; END;"),
             "ROW TYPE OF", CompletionKind::Keyword);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE r RO|; END;"),
             "ROW", CompletionKind::Snippet);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE r ROW (Price DECIMAL(9,3), Caption VARCHAR(20)); SELECT r.ca|; END;"),
             "Caption", CompletionKind::Column);
      expect(complete(maria, "CREATE PROCEDURE p(p ROW (Price DECIMAL(9,3))) BEGIN SELECT p.pr|; END;"),
             "Price", CompletionKind::Column);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE r ROW TYPE OF anc|; END;", &catalog, ""),
             "anchor_items", CompletionKind::Table);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE v TYPE OF anchor_items.am|; END;", &catalog, ""),
             "amount", CompletionKind::Column);
      expect(complete(maria, "CREATE PROCEDURE p(seed INT) BEGIN DECLARE v TYPE OF se|; END;"),
             "seed", CompletionKind::Variable);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE rec ROW TYPE OF anchor_items; SELECT REC.ti|; END;", &catalog, ""),
             "title", CompletionKind::Column);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE rec ROW TYPE OF anchor_items; SET rec.am| = 1; END;", &catalog, ""),
             "amount", CompletionKind::Column);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE cur CURSOR FOR SELECT 7 AS label; BEGIN DECLARE r ROW TYPE OF cu|; END; END;"),
             "cur", CompletionKind::Cursor);
      expect(complete(maria, "CREATE PROCEDURE p() BEGIN DECLARE cur CURSOR FOR SELECT 7 AS label; BEGIN DECLARE r ROW TYPE OF cur; SELECT r.la|; END; END;"),
             "label", CompletionKind::Column);
      expect(complete(maria, "SELECT PREV|", &catalog), "PREVIOUS VALUE FOR", CompletionKind::Keyword);
      expect(complete(maria, "SELECT NEXT VA|", &catalog), "VALUE FOR", CompletionKind::Keyword);
      expect(complete(maria, "SELECT NEXT VALUE F|", &catalog), "FOR", CompletionKind::Keyword);
      expect(complete(maria, "SELECT NEXT VALUE FOR inv|;", &catalog, ""), "invoice_seq", CompletionKind::Sequence);
      expect(complete(maria, "SELECT LASTVAL(inv|);", &catalog, ""), "invoice_seq", CompletionKind::Sequence);
      expect(complete(maria, "SELECT SETVAL(inv|, 12);", &catalog, ""), "invoice_seq", CompletionKind::Sequence);
      expect(complete(maria, "SHOW CREATE SEQUENCE inv|;", &catalog, ""), "invoice_seq", CompletionKind::Sequence);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string declared = "CREATE TYPE public.address AS (code integer, \"Zip Code\" integer); ";
      expect(complete(pg, "ALTER TY|"), "TYPE", CompletionKind::Keyword);
      expect(complete(pg, declared + "ALTER TYPE addr|"), "address", CompletionKind::Type);
      expect(complete(pg, declared + "ALTER TYPE address REN|"), "RENAME ATTRIBUTE", CompletionKind::Keyword);
      expect(complete(pg, declared + "ALTER TYPE address DROP ATTRIBUTE co|"), "code", CompletionKind::Column);
      auto quoted = complete(pg, declared + "ALTER TYPE address RENAME ATTRIBUTE \"Zi|\"");
      expect(quoted, "Zip Code", CompletionKind::Column);
      const auto changed = complete(pg, declared + "ALTER TYPE address DROP ATTRIBUTE code; "
                                                   "SELECT (ROW(9)::address).|");
      expect(changed, "Zip Code", CompletionKind::Column);
      check(!find(changed, "code", CompletionKind::Column), "deleted composite field remains suggested");
      const auto nested = declared + "CREATE TYPE public.parcel AS (destination address, previous address[]); ";
      expect(complete(pg, nested + "SELECT (NULL::parcel).destination.\"Zi|\""),
             "Zip Code", CompletionKind::Column);
      expect(complete(pg, nested + "SELECT (NULL::parcel).previous[1].|"),
             "Zip Code", CompletionKind::Column);
      expect(complete(pg, declared + "SELECT (ARRAY[ROW(8,9)::address])[1].|"),
             "Zip Code", CompletionKind::Column);
      check(!find(complete(pg, declared + "SELECT (ARRAY[ROW(8,9)::address])[1:1].|"),
                  "Zip Code", CompletionKind::Column), "composite field suggested for an array slice");
      const auto function = nested + "CREATE FUNCTION deliver(p parcel) RETURNS bigint LANGUAGE plpgsql AS $$ "
                                     "DECLARE loc parcel := p; BEGIN ";
      expect(complete(pg, function + "RETURN p.des|; END $$"), "destination", CompletionKind::Column);
      expect(complete(pg, function + "RETURN (p.destination).|; END $$"), "Zip Code", CompletionKind::Column);
      expect(complete(pg, function + "loc.destination.\"Zi|\" := 7; RETURN 7; END $$"),
             "Zip Code", CompletionKind::Column);
      expect(complete(pg, function + "RETURN p.previous[1].|; END $$"), "Zip Code", CompletionKind::Column);
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::CockroachDb;
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      const auto complete = [&](std::string sql) {
        lastCompletionInput = sql;
        auto at = sql.find('|');
        check(at != std::string::npos, "missing CockroachDB completion cursor");
        sql.erase(at, 1);
        return completeSql(pg, sql, at, &catalog, {"app", "public", pg}, options);
      };
      expect(complete("ups|"), "UPSERT INTO", CompletionKind::Keyword);
      expect(complete("UPSERT |"), "INTO", CompletionKind::Keyword);
      expect(complete("UPSERT INTO ord|"), "orders", CompletionKind::Table);
      expect(complete("UPSERT INTO orders(id,am|) VALUES(1,2)"), "amount", CompletionKind::Column);
      expect(complete("UPSERT INTO orders(id,amount) VALUES(1,2) RETURNING NO|"), "NOTHING", CompletionKind::Keyword);
      expect(complete("UPSERT INTO orders(id,amount) VALUES(1,2) RETURNING am|"), "amount", CompletionKind::Column);
      options.automatic = true;
      options.keywordCase = KeywordCase::Lower;
      const auto historical = complete("SELECT * FROM orders AS O|");
      const auto *tail = find(historical, "OF SYSTEM TIME", CompletionKind::Keyword);
      check(tail && tail->insertText == "of system time" && tail->replacement.begin == 24 &&
            tail->replacement.end == 25, "CockroachDB AS OF continuation lost typed range or case");
      options.automatic = false;
      options.keywordCase = KeywordCase::Upper;
      expect(complete("SELECT * FROM public.orders AS /* as-of */ of|"), "OF SYSTEM TIME", CompletionKind::Keyword);
      check(!find(complete("DELETE FROM orders AS o|"), "OF SYSTEM TIME", CompletionKind::Keyword),
            "delete target offered a historical table read");
      check(!find(complete("SELECT * FROM orders AS o|rd"), "OF SYSTEM TIME", CompletionKind::Keyword),
            "edited alias suffix offered a historical table read");
      expect(complete("SELECT * FROM orders AS OF SYS|"), "SYSTEM TIME", CompletionKind::Keyword);
      expect(complete("SELECT * FROM orders AS OF SYSTEM T|"), "TIME", CompletionKind::Keyword);
      check(!find(complete("SELECT id AS o| FROM orders"), "OF SYSTEM TIME", CompletionKind::Keyword),
            "projection alias offered a historical table read");
      check(!find(complete("SELECT * FROM orders AS \"o|\""), "OF SYSTEM TIME", CompletionKind::Keyword),
            "quoted alias offered a historical table read");
      expect(complete("SELECT * FROM orders AS OF SYSTEM TIME fol|"), "follower_read_timestamp", CompletionKind::Function);
      expect(complete("BEGIN AS|"), "AS OF SYSTEM TIME", CompletionKind::Keyword);
      expect(complete("SET TRANSACTION AS OF SYS|"), "SYSTEM TIME", CompletionKind::Keyword);
      expect(complete("BEGIN PRIORITY H|"), "HIGH", CompletionKind::Keyword);
      expect(complete("SELECT unique_|"), "UNIQUE_ROWID", CompletionKind::Function);
      expect(complete("SELECT pg_catalog.cluster_logical_|"), "CLUSTER_LOGICAL_TIMESTAMP", CompletionKind::Function);
      expect(complete("SELECT hlc_to_|"), "HLC_TO_TIMESTAMP", CompletionKind::Function);
      expect(complete("EXPLAIN (OP|"), "OPT", CompletionKind::Keyword);
      options.language.nativeProductVersion = parseEngineVersion("25.2.3");
      check(!find(complete("EXPLAIN (FIN|"), "FINGERPRINT", CompletionKind::Keyword),
            "EXPLAIN FINGERPRINT suggested before its product release");
      options.language.nativeProductVersion = parseEngineVersion("26.1.0");
      expect(complete("EXPLAIN (FIN|"), "FINGERPRINT", CompletionKind::Keyword);
      expect(complete("EXPLAIN (OPT, EN|"), "ENV", CompletionKind::Keyword);
      check(!find(complete("EXPLAIN ANALYZE (OP|"), "OPT", CompletionKind::Keyword),
            "optimizer EXPLAIN mode suggested with ANALYZE");
      expect(complete("SELECT id FROM orders FOR KEY SHARE SK|"), "SKIP LOCKED", CompletionKind::Keyword);
      expect(complete("SELECT o.id FROM orders o FOR UPDATE OF o|"), "o", CompletionKind::Alias);
      expect(complete("BEGIN AS OF SYSTEM TIME fol|"), "follower_read_timestamp", CompletionKind::Function);
      const auto exactTime = complete("BEGIN AS OF SYSTEM TIME with_|");
      check(!find(exactTime, "with_min_timestamp", CompletionKind::Function) &&
            !find(exactTime, "WITH_MIN_TIMESTAMP", CompletionKind::Function),
            "bounded timestamp suggested inside a CockroachDB transaction");
      check(!find(complete("BEGIN AS OF SYSTEM TIME 100; SELECT am| FROM orders"), "amount", CompletionKind::Column),
            "historical transaction used today's physical column metadata");
      expect(complete("BEGIN AS OF SYSTEM TIME 100; COMMIT; SELECT am| FROM orders"), "amount", CompletionKind::Column);
      check(!find(complete("SELECT am| FROM orders AS OF SYSTEM TIME '2026-04-15'"),
                  "amount", CompletionKind::Column), "historical read used today's physical column metadata");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      CompletionOptions options;
      options.language.extension = SqlExtension::YugabyteDb;
      const auto explain = [&](std::string sql) {
        lastCompletionInput = sql;
        const auto at = sql.find('|');
        sql.erase(at, 1);
        return completeSql(pg, sql, at, nullptr, {}, options);
      };
      expect(explain("EXPLAIN (ANALYZE, DI|) SELECT 1"), "DIST", CompletionKind::Keyword);
      expect(explain("EXPLAIN (ANALYZE, DIST, DE|) SELECT 1"), "DEBUG", CompletionKind::Keyword);
      check(!find(explain("EXPLAIN (ME|) SELECT 1"), "MEMORY", CompletionKind::Keyword),
            "PostgreSQL-only EXPLAIN option suggested for YugabyteDB");
      options.language.nativeProductVersion = parseEngineVersion("2025.2.2.0");
      check(!find(explain("EXPLAIN (PLAN|) SELECT 1"), "PLANID", CompletionKind::Keyword),
            "YugabyteDB PLANID suggested before its product release");
      options.language.nativeProductVersion = parseEngineVersion("2025.2.3.0");
      expect(explain("EXPLAIN (PLAN|) SELECT 1"), "PLANID", CompletionKind::Keyword);
      expect(explain("SELECT id FROM items FOR KEY SHARE SK|"), "SKIP LOCKED", CompletionKind::Keyword);
      expect(explain("SELECT i.id FROM items AS i FOR UPDATE OF i|"), "i", CompletionKind::Alias);
      check(!find(explain("SELECT id FROM items FOR UPDATE W|"), "WAIT", CompletionKind::Keyword),
            "YugabyteDB inherited an unsupported numeric row-lock wait");
      expect(explain("SELECT * FROM yb_serv|"), "YB_SERVERS", CompletionKind::Function);
      expect(explain("SELECT * FROM pg_catalog.yb_table_p|"), "YB_TABLE_PROPERTIES", CompletionKind::Function);
      expect(explain("SELECT s.po| FROM yb_servers() AS s"), "port", CompletionKind::Column);
      expect(explain("SELECT s.uni| FROM yb_servers() AS s"), "universe_uuid", CompletionKind::Column);
      expect(explain("SELECT * FROM yb_table_properties(table_o|)"), "table_oid", CompletionKind::RoutineParameter);
      expect(explain("SELECT yb_is_database_colocated(check_l|)"), "check_legacy", CompletionKind::RoutineParameter);
      expect(explain("SELECT (yb_table_properties('items'::regclass)).num_t|"), "num_tablets", CompletionKind::Column);
      expect(explain("SELECT (ROW(42, 'name')).f|"), "f2", CompletionKind::Column);
      expect(explain("SELECT (t).x| FROM (SELECT 5 AS x) AS t"), "x", CompletionKind::Column);
      expect(explain("SELECT (yb_table_properties('items'::regclass)).* ORDER BY num_t|"),
             "num_tablets", CompletionKind::Alias);
      expect(explain("CREATE TY|"), "TYPE", CompletionKind::Keyword);
      expect(explain("CREATE TYPE account_status AS EN|"), "ENUM", CompletionKind::Keyword);
      expect(explain("CREATE TYPE account_address AS (city text); DROP TYPE account_a|"),
             "account_address", CompletionKind::Type);
      expect(explain("CREATE TYPE account_address AS (city text); "
                     "SELECT (ROW('Shanghai')::account_address).ci|"), "city", CompletionKind::Column);
      options.language.nativeProductVersion = parseEngineVersion("2.20.0.0");
      check(!find(explain("SELECT s.uni| FROM yb_servers() AS s"), "universe_uuid", CompletionKind::Column),
            "YugabyteDB system-function completion used the wrong native release");
    }
    {
      CompletionOptions options;
      options.language.extension = SqlExtension::OpenGauss;
      const std::string query = "CREATE DATABASE workspace dbco";
      const auto completion = completeSql(Dialect::PostgreSQL, query, query.size(), nullptr, {}, options);
      check(find(completion, "DBCOMPATIBILITY", CompletionKind::Keyword), "openGauss database mode keyword missing");
      const std::string prefix = "CREATE DATABASE workspace DBCOMPATIBILITY = ";
      const auto modes = completeSql(Dialect::PostgreSQL, prefix, prefix.size(), nullptr, {}, options);
      check(find(modes, "'PG'", CompletionKind::Keyword) && find(modes, "'B'", CompletionKind::Keyword),
            "openGauss compatibility mode values missing");
      const auto postgres = completeSql(Dialect::PostgreSQL, query, query.size());
      check(!find(postgres, "DBCOMPATIBILITY", CompletionKind::Keyword), "PostgreSQL inherited an openGauss database option");
      constexpr auto pg = Dialect::PostgreSQL;
      const auto catalog = fixture();
      options.language.openGaussVersion = parseEngineVersion("5.0.3");
      options.language.openGaussMode = OpenGaussMode::PostgreSql;
      const std::string insert = "INSERT INTO orders VALUES(1, 2, 3) ON ";
      const auto complete = [&](const std::string &suffix) {
        lastCompletionInput = insert + suffix;
        auto source = lastCompletionInput;
        auto end = source.find('|');
        if (end == std::string::npos) end = source.size();
        else source.erase(end, 1);
        return completeSql(pg, source, end, &catalog, {"app", "public", pg}, options);
      };
      expect(complete("DUPLICATE K"), "KEY UPDATE", CompletionKind::Keyword);
      expect(complete("DUPLICATE KEY UPDATE "), "NOTHING", CompletionKind::Keyword);
      expect(complete("DUPLICATE KEY UPDATE am"), "amount", CompletionKind::Column);
      expect(complete("DUPLICATE KEY UPDATE amount = excluded.am"), "amount", CompletionKind::Column);
      expect(complete("DUPLICATE KEY UPDATE amount = VAL"), "VALUES", CompletionKind::Snippet);
      expect(complete("DUPLICATE KEY UPDATE amount = VALUES(am|)"), "amount", CompletionKind::Column);
      check(!find(complete("CONFLICT (id) DO "), "NOTHING", CompletionKind::Keyword),
            "openGauss 5 suggested ON CONFLICT DO NOTHING");
      options.language.openGaussVersion = parseEngineVersion("7.0");
      expect(complete("CONFLICT (id) DO "), "UPDATE SET", CompletionKind::Keyword);
      const auto json = [&](const std::string &sql) {
        return completeSql(pg, sql, sql.size(), nullptr, {}, options);
      };
      expect(json("SELECT CURRENT_TIMESTAMP AT T"), "TIME ZONE", CompletionKind::Keyword);
      check(!find(json("SELECT CURRENT_TIMESTAMP AT LO"), "LOCAL", CompletionKind::Keyword),
            "openGauss completion offered unavailable AT LOCAL");
      check(find(json("SELECT '{}'::jsonb #> "), "ARRAY of keys", CompletionKind::Snippet),
            "openGauss JSON extraction lost the path array completion");
      check(!find(json("SELECT '{}'::jsonb #- "), "ARRAY of keys", CompletionKind::Snippet),
            "openGauss suggested a PostgreSQL-only JSONB mutation");
    }
    {
      constexpr auto oracle = Dialect::Oracle;
      const std::string signature = "CREATE FUNCTION tally(p_count NUMBER) RETURN VARCHAR2 ";
      expect(complete(oracle, signature + "sql_m|"), "SQL_MACRO", CompletionKind::Keyword);
      expect(complete(oracle, signature + "SQL_MACRO(sca|"), "SCALAR", CompletionKind::Keyword);
      expect(complete(oracle, signature + "SQL_MACRO(TYPE => tab|"), "TABLE", CompletionKind::Keyword);
      expect(complete(oracle, signature + "SQL_MACRO(SCALAR) AS BEGIN RETURN p_co|"), "P_COUNT",
             CompletionKind::Variable);
      CompletionOptions legacy;
      legacy.language.oracleMajor = 19;
      legacy.language.oracleReleaseUpdate = 6;
      const auto partial = signature + "sql_m";
      check(!find(completeSql(oracle, partial, partial.size(), nullptr, {}, legacy), "SQL_MACRO",
                  CompletionKind::Keyword), "Oracle 19.6 suggested SQL_MACRO");
      const auto rows = "CREATE FUNCTION reports_for(p NUMBER) RETURN VARCHAR2 SQL_MACRO AS "
          "BEGIN RETURN 'SELECT 1 AS id FROM dual'; END;\n/\n";
      expect(complete(oracle, std::string(rows) + "SELECT * FROM repor|"),
             "REPORTS_FOR", CompletionKind::Function);
      check(!find(complete(oracle, std::string(rows) + "SELECT repor| FROM dual"),
                  "REPORTS_FOR", CompletionKind::Function), "Oracle table macro was offered as a scalar expression");
      expect(complete(oracle, "SELECT * FROM (SELECT 1 AS region FROM dual) d, reports_for(d.re|) r"),
             "REGION", CompletionKind::Column);
      MemoryCatalog descriptors;
      descriptors.tables.push_back({"app", "APP", "SALES", {{"NET_TOTAL", ValueType::Integer}}});
      descriptors.routines.push_back({"app", "APP", "PROJECT_INPUT", 2, 2, false, false});
      auto &project = descriptors.routines.back();
      project.oracleSqlMacro = OracleSqlMacroKind::Table;
      const auto formals = std::make_shared<std::vector<RoutineFormalParameter>>();
      formals->push_back({"INPUT_ROWS"});
      formals->push_back({"ATTRS"});
      formals->at(0).oracleMacroOperand = OracleMacroOperandKind::Relation;
      formals->at(1).oracleMacroOperand = OracleMacroOperandKind::ColumnNames;
      project.parameters = formals;
      expect(complete(oracle, "SELECT * FROM project_input(sa|,COLUMNS(net_total))", &descriptors, "APP"),
             "SALES", CompletionKind::Table);
      expect(complete(oracle, "SELECT * FROM project_input(sa|", &descriptors, "APP"),
             "SALES", CompletionKind::Table);
      expect(complete(oracle, "SELECT * FROM project_input(SALES,col|)", &descriptors, "APP"),
             "COLUMNS", CompletionKind::Snippet);
      expect(complete(oracle, "SELECT * FROM project_input(SALES,COLUMNS(net|))", &descriptors, "APP"),
             "NET_TOTAL", CompletionKind::Column);
      expect(complete(oracle, "SELECT * FROM project_input(SALES,COLUMNS(net|", &descriptors, "APP"),
             "NET_TOTAL", CompletionKind::Column);
      expect(complete(oracle, "WITH dataset AS (SELECT 42 AS sample_score FROM dual) "
             "SELECT * FROM project_input(attrs=>COLUMNS(sample_|),input_rows=>dataset)", &descriptors, "APP"),
             "SAMPLE_SCORE", CompletionKind::Column);
      expect(complete(oracle, "CREATE PACKAGE reporting AS FUNCTION f RETURN VARCHAR2 sql_m|; END;"),
             "SQL_MACRO", CompletionKind::Keyword);
      expect(complete(oracle, "CREATE PACKAGE reporting AS FUNCTION f RETURN VARCHAR2 SQL_MACRO(sca|); END;"),
             "SCALAR", CompletionKind::Keyword);
      const std::string package = "CREATE PACKAGE reporting AS FUNCTION list_rows(p NUMBER) "
          "RETURN VARCHAR2 SQL_MACRO(TABLE); END;\n/\n";
      expect(complete(oracle, package + "SELECT * FROM reporting.list_r|", &descriptors, "APP"),
             "LIST_ROWS", CompletionKind::Function);
    }
    {
      constexpr auto mysql = Dialect::MySQL;
      expect(complete(mysql, "INSERT DEL|"), "DELAYED", CompletionKind::Keyword);
      expect(complete(mysql, "REPLACE DEL|"), "DELAYED", CompletionKind::Keyword);
      expect(complete(mysql, "SET ses|"), "SESSION", CompletionKind::Keyword);
      expect(complete(mysql, "SET SESSION sql_m|"), "sql_mode", CompletionKind::Variable);
      expect(complete(mysql, "SET @customer.id = 1; SELECT @|"), "@customer.id", CompletionKind::Variable);
      expect(complete(mysql, "SET @'search-key' = 1; SELECT @search|"), "@`search-key`", CompletionKind::Variable);
      const auto absent = complete(mysql, "SELECT @search|; SET @'search-key' = 1;");
      check(!find(absent, "@`search-key`", CompletionKind::Variable), "MySQL session variable leaked backwards in the script");
      expect(complete(mysql, "CREATE US|"), "USER", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE RO|"), "ROLE", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE USER reader IDENTIFIED W|"), "WITH", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE USER reader IDENTIFIED WITH cach|"), "caching_sha2_password", CompletionKind::Keyword);
      expect(complete(mysql, "CREATE USER reader IDENTIFIED BY RA|"), "RANDOM PASSWORD", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER USER reader REQU|"), "REQUIRE", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER USER reader REQUIRE X5|"), "X509", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER USER reader WITH MAX_U|"), "MAX_USER_CONNECTIONS", CompletionKind::Keyword);
      expect(complete(mysql, "ALTER USER reader PASSWORD HIS|"), "HISTORY", CompletionKind::Keyword);
      CompletionOptions older;
      older.language.mySqlVersion = MySqlVersion{8, 0, 17};
      const std::string incomplete = "CREATE USER reader IDENTIFIED BY RA";
      check(!find(completeSql(mysql, incomplete, incomplete.size(), nullptr, {}, older), "RANDOM PASSWORD", CompletionKind::Keyword),
            "MySQL 8.0.17 offered newer random-password syntax");
      const std::string accounts = "CREATE USER writer@localhost; CREATE ROLE scheduler; ";
      const auto target = complete(mysql, accounts + "ALTER USER wri|");
      const auto *writer = find(target, "writer@localhost", CompletionKind::Keyword);
      check(writer && writer->insertText == "`writer`@`localhost`", "missing or incorrectly quoted MySQL account suggestion");
      expect(complete(mysql, accounts + "ALTER USER writer@localhost DEFAULT ROLE sch|"),
             "scheduler@%", CompletionKind::Keyword);
      expect(complete(mysql, accounts + "SET PASSWORD FOR wri|"), "writer@localhost", CompletionKind::Keyword);
      const auto dropped = complete(mysql, accounts + "DROP USER writer@localhost; ALTER USER wri|");
      check(!find(dropped, "writer@localhost", CompletionKind::Keyword), "dropped account remained in completion");
      expect(complete(mysql, "RESET BIN|"), "BINARY LOGS AND GTIDS", CompletionKind::Keyword);
      expect(complete(mysql, "START REP|"), "REPLICA", CompletionKind::Keyword);
      expect(complete(mysql, "START REPLICA IO_THREAD, SQ|"), "SQL_THREAD", CompletionKind::Keyword);
      expect(complete(mysql, "START REPLICA UNTIL SOURCE_LOG_FILE='fixture.000001', SOURCE_LOG_P|"),
             "SOURCE_LOG_POS", CompletionKind::Keyword);
      expect(complete(mysql, "CHANGE REPLICATION SOURCE TO SOURCE_HOST='localhost', SOURCE_SSL_CA|"),
             "SOURCE_SSL_CA", CompletionKind::Keyword);
      expect(complete(mysql, "RESET REPLICA ALL FOR CH|"), "CHANNEL", CompletionKind::Keyword);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string callback = "CREATE FUNCTION monitor_event() RETURNS event_trigger "
          "LANGUAGE plpgsql AS $$ BEGIN RETURN; END; $$; ";
      expect(complete(pg, "CREATE EVENT TR|"), "TRIGGER", CompletionKind::Keyword);
      expect(complete(pg, "CREATE EVENT TRIGGER inspect_ddl ON ddl_command_e|"),
             "ddl_command_end", CompletionKind::Keyword);
      expect(complete(pg, callback + "CREATE EVENT TRIGGER inspect_ddl ON ddl_command_end EXECUTE FUNCTION monitor_|();"),
             "monitor_event", CompletionKind::Function);
      const auto created = callback + "CREATE EVENT TRIGGER inspect_ddl ON ddl_command_end EXECUTE FUNCTION monitor_event(); ";
      expect(complete(pg, created + "ALTER EVENT TRIGGER inspect_|"), "inspect_ddl", CompletionKind::Trigger);
      expect(complete(pg, "CREATE FUNCTION monitor_event() RETURNS event_trigger LANGUAGE plpgsql "
                          "AS $$ BEGIN IF tg_t| = 'CREATE TABLE' THEN RETURN; END IF; END; $$;"),
             "tg_tag", CompletionKind::Variable);
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      expect(complete(pg, "CREATE FOREIGN D|"), "DATA WRAPPER", CompletionKind::Keyword);
      const std::string setup = "CREATE FOREIGN DATA WRAPPER remote_wrapper; "
          "CREATE SERVER lookup_srv FOREIGN DATA WRAPPER remote_wrapper; "
          "CREATE FOREIGN TABLE external_orders (item_id bigint) SERVER lookup_srv; ";
      expect(complete(pg, setup + "CREATE SERVER other FOREIGN DATA WRAPPER remote_wr|;"),
             "remote_wrapper", CompletionKind::Keyword);
      expect(complete(pg, setup + "IMPORT FOREIGN SCHEMA upstream FROM SERVER lookup_| INTO public;"),
             "lookup_srv", CompletionKind::Keyword);
      expect(complete(pg, setup + "CREATE FOREIGN TABLE other(id int) SERVER lookup_|;"),
             "lookup_srv", CompletionKind::Keyword);
      expect(complete(pg, setup + "SELECT i| FROM external_orders;"), "item_id", CompletionKind::Column);
      check(!find(complete(pg, setup + "DROP SERVER lookup_srv CASCADE; ALTER SERVER lookup_|"),
                  "lookup_srv", CompletionKind::Keyword), "dropped foreign server was offered for completion");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      expect(complete(pg, "SELECT RANDOM(mi|)"), "min", CompletionKind::RoutineParameter);
      expect(complete(pg, "SELECT RANDOM(10, ma|)"), "max", CompletionKind::RoutineParameter);
      expect(complete(pg, "SELECT RANDOM_NORMAL(std|)"), "stddev", CompletionKind::RoutineParameter);
      CompletionOptions pg16;
      pg16.language.postgresMajor = 16;
      const std::string input = "SELECT RANDOM(mi";
      const auto old = completeSql(pg, input, input.size(), nullptr, {}, pg16);
      check(!find(old, "min", CompletionKind::RoutineParameter), "PostgreSQL 16 offered bounded RANDOM parameters");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      std::string prelude = "CREATE TEMP TABLE local_sample (sample_value integer);\n";
      for (int i = 0; i < 512; ++i)
        prelude += "SELECT sample_value FROM local_sample WHERE sample_value > 0;\n";
      expect(complete(pg, prelude + "SELECT s.sam| FROM local_sample s;"), "sample_value", CompletionKind::Column);
      const auto removed = complete(pg, prelude + "DROP TABLE local_sample; SELECT s.sam| FROM local_sample s;");
      check(!find(removed, "sample_value", CompletionKind::Column), "long SELECT prelude masked a table drop");
      const auto altered = complete(pg, prelude + "ALTER TABLE local_sample ADD COLUMN generated_value numeric; "
                                                    "SELECT s.gen| FROM local_sample s;");
      expect(altered, "generated_value", CompletionKind::Column);
      CompletionOptions bounded;
      bounded.language.limits.statements = 2;
      const std::string calls = "SELECT abs(1); SELECT abs(2); SELECT 7 INTO TEMP TABLE local_result; SELECT ";
      const auto stopped = completeSql(pg, calls, calls.size(), nullptr, {}, bounded);
      check(std::any_of(stopped.diagnostics.begin(), stopped.diagnostics.end(), [](const auto &diagnostic) {
        return diagnostic.code == DiagnosticCode::Stopped;
      }), "calls or SELECT INTO bypassed the prelude budget");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      auto catalog = fixture();
      catalog.objects.push_back({CatalogObjectKind::Sequence, "app", "APP", "ENTRY_SEQ", {}, {}});
      catalog.objects.push_back({CatalogObjectKind::Sequence, "app", "ARCHIVE", "HISTORY_SEQ", {}, {}});
      catalog.objects.front().comment = "invoice number";
      catalog.tables.push_back({"app", "APP", "ENTRY_TABLE", {}});
      catalog.tables.push_back({"app", "APP", "ENTRY_VIEW", {}, true, true, ObjectKind::View});
      catalog.routines.push_back({"app", "APP", "ENTRY_FUNC", 0, 0, false, false});
      catalog.routines.push_back({"app", "APP", "ENTRY_PROC", 0, 0, true, false});
      const auto ddl = [&](const char *sql) { return complete(ora, sql, &catalog, "APP"); };
      expect(ddl("DROP SEQUENCE |"), "IF EXISTS", CompletionKind::Keyword);
      expect(ddl("DROP SEQUENCE |"), "ENTRY_SEQ", CompletionKind::Sequence);
      expect(ddl("DROP SEQUENCE IF |"), "EXISTS", CompletionKind::Keyword);
      check(!find(ddl("DROP SEQUENCE IF |"), "ENTRY_SEQ", CompletionKind::Sequence), "expected mandatory EXISTS");
      expect(ddl("DROP SEQUENCE IF EXISTS EN|"), "ENTRY_SEQ", CompletionKind::Sequence);
      expect(ddl("DROP TABLE EN|"), "ENTRY_TABLE", CompletionKind::Table);
      expect(ddl("ALTER TABLE APP.EN|"), "ENTRY_TABLE", CompletionKind::Table);
      expect(ddl("DROP VIEW EN|"), "ENTRY_VIEW", CompletionKind::View);
      expect(ddl("DROP FUNCTION EN|"), "ENTRY_FUNC", CompletionKind::Function);
      expect(ddl("DROP PROCEDURE EN|"), "ENTRY_PROC", CompletionKind::Procedure);
      for (const auto profile : {SqlExtension::None, SqlExtension::Dameng, SqlExtension::OceanBaseOracle}) {
        CompletionOptions options;
        options.language.extension = profile;
        const auto suggest = [&](std::string sql) {
          const auto at = sql.find('|');
          sql.erase(at, 1);
          return completeSql(ora, sql, at, &catalog, {"app", "APP", ora}, options);
        };
        constexpr auto sequence = CompletionKind::Sequence;
        const auto member = suggest("SELECT ENTRY_SEQ.N|EXTVAL FROM dual");
        const auto *next = find(member, "NEXTVAL", sequence);
        check(next && next->insertText == "NEXTVAL" && next->comment == "invoice number" &&
              next->replacement.end - next->replacement.begin == 7,
              "sequence member lost the original edit range or comment");
        expect(suggest("SELECT ENTRY_| FROM dual"), "ENTRY_SEQ", sequence);
        expect(suggest("SELECT ARCHIVE.HIST| FROM dual"), "HISTORY_SEQ", sequence);
        options.suggestSequenceNames = false;
        check(!find(suggest("SELECT E| FROM dual"), "ENTRY_SEQ", sequence),
              "sequence name still offered with automatic sequence suggestions disabled");
        check(!find(suggest("SELECT ARCHIVE.HIST| FROM dual"), "HISTORY_SEQ", sequence),
              "schema prefix ignored disabled sequence suggestions");
        expect(suggest("SELECT ENTRY_SEQ.N| FROM dual"), "NEXTVAL", sequence);
        expect(suggest("DROP SEQUENCE ENTRY_|"), "ENTRY_SEQ", sequence);
        expect(suggest("ALTER SEQUENCE APP.ENT|"), "ENTRY_SEQ", sequence);
        check(!find(suggest("CREATE SEQUENCE ENTRY_|"), "ENTRY_SEQ", sequence),
              "sequence declaration suggested an existing name");
        expect(suggest("SELECT ARCHIVE.HISTORY_SEQ.C| FROM dual"), "CURRVAL", sequence);
        for (const auto *sql : {"INSERT INTO logs (id) SELECT entry_seq.n| FROM dual",
                                "INSERT INTO logs (id) VALUES(entry_seq.n|)",
                                "UPDATE logs SET id=entry_seq.n|",
                                "SELECT NVL(entry_seq.n|, 0) FROM dual",
                                "SELECT entry_seq.n|, ROW_NUMBER() OVER (ORDER BY dummy) FROM dual",
                                "CREATE SEQUENCE local_seq; SELECT local_seq.n| FROM dual"})
          check(find(suggest(sql), "NEXTVAL", sequence), std::string("missing sequence at ") + sql);
        for (const auto *sql : {"SELECT (SELECT entry_seq.n| FROM dual) FROM dual",
                                "SELECT entry_seq.n| FROM dual UNION SELECT 1 FROM dual",
                                "SELECT 1 FROM dual UNION SELECT entry_seq.n| FROM dual",
                                "SELECT SUM(entry_seq.n|) FROM dual",
                                "SELECT entry_seq.n|, COUNT(*) FROM dual",
                                "SELECT ROW_NUMBER() OVER (ORDER BY entry_seq.n|) FROM dual",
                                "UPDATE logs SET id=1 WHERE id=entry_seq.n|",
                                "SELECT entry_seq.n| FROM (SELECT 1 AS nextval FROM dual) entry_seq"})
          check(!find(suggest(sql), "NEXTVAL", sequence), std::string("unexpected sequence at ") + sql);
      }
      expect(complete(ora, "SELECT ENTRY_| FROM dual", &catalog, "APP"), "ENTRY_SEQ", CompletionKind::Sequence);
      expect(complete(ora, "SELECT ENTRY_SEQ.N| FROM dual", &catalog, "APP"), "NEXTVAL", CompletionKind::Sequence);
      expect(complete(ora, "SELECT ARCHIVE.HISTORY_SEQ.C| FROM dual", &catalog, "APP"), "CURRVAL", CompletionKind::Sequence);
      expect(complete(ora, "CREATE SEQUENCE LOCAL_SEQ; SELECT LOCAL_SEQ.N| FROM dual", nullptr, "APP"),
             "NEXTVAL", CompletionKind::Sequence);
      const auto invalid = complete(ora, "SELECT dummy FROM dual WHERE ENTRY_SEQ.N| > 1", &catalog, "APP");
      check(!find(invalid, "NEXTVAL", CompletionKind::Sequence), "NEXTVAL was offered inside a WHERE predicate");
    }
    {
      constexpr auto ora = Dialect::Oracle;
      auto catalog = fixture();
      expect(complete(ora, "DELETE FROM \"users\" u US|"), "USING", CompletionKind::Keyword);
      expect(complete(ora, "DELETE FROM \"users\" u FR|"), "FROM", CompletionKind::Keyword);
      expect(complete(ora, "DELETE FROM \"users\" u USING ord|", &catalog), "orders", CompletionKind::Table);
      expect(complete(ora, "DELETE FROM \"users\" u FROM \"orders\" o WHERE o.am|", &catalog),
             "amount", CompletionKind::Column);
      CompletionOptions old;
      old.language.oracleMajor = 19;
      const std::string sql = "DELETE FROM \"users\" u US";
      check(!find(completeSql(ora, sql, sql.size(), &catalog, {"app", "public", ora}, old),
                  "USING", CompletionKind::Keyword), "Oracle 19c offered a direct delete join");
    }
    {
      constexpr auto ora = Dialect::Oracle, ob = Dialect::OceanBase, ti = Dialect::TiDB;
      expect(complete(ora, "SELECT 1 FROM DUAL MINUS A|"), "ALL", CompletionKind::Keyword);
      expect(complete(ora, "SELECT 1 FROM DUAL EXCEPT ALL |"), "SELECT", CompletionKind::Keyword);
      const auto first = complete(ob, "SELECT 1 MINUS |");
      expect(first, "SELECT", CompletionKind::Keyword);
      check(!find(first, "ALL", CompletionKind::Keyword) && !find(first, "DISTINCT", CompletionKind::Keyword),
            "OceanBase offered an unavailable difference quantifier");
      const auto tidb = complete(ti, "SELECT 1 INTERSECT |");
      expect(tidb, "DISTINCT", CompletionKind::Keyword);
      check(!find(tidb, "ALL", CompletionKind::Keyword), "TiDB offered INTERSECT ALL");
      CompletionOptions before21;
      before21.language.oracleMajor = 19;
      const std::string old = "SELECT 1 FROM DUAL INTERSECT ";
      const auto early = completeSql(ora, old, old.size(), nullptr, {}, before21);
      check(!find(early, "ALL", CompletionKind::Keyword), "Oracle 19c offered INTERSECT ALL");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL, ora = Dialect::Oracle, ms = Dialect::SQLServer;
      expect(complete(pg, "CREATE SEQUENCE orders START W|"), "WITH", CompletionKind::Keyword);
      expect(complete(ora, "CREATE SEQUENCE orders NOCA|"), "NOCACHE", CompletionKind::Keyword);
      expect(complete(ms, "CREATE SEQUENCE orders NO |"), "CACHE", CompletionKind::Keyword);
      const auto partial = complete(pg, "CREATE SEQUENCE orders CACHE 1 |");
      expect(partial, "INCREMENT BY", CompletionKind::Keyword);
      check(!find(partial, "CACHE", CompletionKind::Keyword), "duplicate CACHE was suggested");
    }
    {
      constexpr auto tidb = Dialect::TiDB;
      const std::string definition = "CREATE TABLE logs(id integer, created_at TIMESTAMP, expires_on DATE) ";
      expect(complete(tidb, definition + "TT|"), "TTL", CompletionKind::Keyword);
      const auto fields = complete(tidb, definition + "TTL = |");
      expect(fields, "created_at", CompletionKind::Column);
      expect(fields, "expires_on", CompletionKind::Column);
      check(!find(fields, "id", CompletionKind::Column), "TiDB TTL suggested an integer column");
      expect(complete(tidb, definition + "TTL = created_at + |"), "INTERVAL", CompletionKind::Keyword);
      expect(complete(tidb, definition + "TTL = created_at + INTERVAL 1 DA|"), "DAY", CompletionKind::Keyword);
      expect(complete(tidb, definition + "TTL = created_at + INTERVAL 1 DAY TTL_EN|"),
             "TTL_ENABLE", CompletionKind::Keyword);
      expect(complete(tidb, "ALTER TABLE logs REMOVE |"), "TTL", CompletionKind::Keyword);
      CompletionOptions options;
      options.language.tiDbVersion = parseEngineVersion("6.4.0");
      const auto legacy = completeSql(tidb, definition, definition.size(), nullptr, {}, options);
      check(!find(legacy, "TTL", CompletionKind::Keyword), "TiDB 6.4 suggested TTL");
    }
    {
      constexpr auto pg = Dialect::PostgreSQL;
      const std::string prefix = "CREATE TABLE readings (reading integer, display_value integer ";
      expect(complete(pg, prefix + "GENERATED AL|"), "ALWAYS", CompletionKind::Keyword);
      expect(complete(pg, prefix + "GENERATED ALWAYS AS (reading + 1) VI|"), "VIRTUAL", CompletionKind::Keyword);
      expect(complete(pg, prefix + "GENERATED ALWAYS AS (reading + 1) ST|"), "STORED", CompletionKind::Keyword);
      const auto prior = prefix + "GENERATED ALWAYS AS (reading + 1) ";
      CompletionOptions options;
      options.language.postgresMajor = 17;
      const auto legacy = completeSql(pg, prior, prior.size(), nullptr, {}, options);
      check(find(legacy, "STORED", CompletionKind::Keyword), "PostgreSQL 17 lost STORED after a generation expression");
      check(!find(legacy, "VIRTUAL", CompletionKind::Keyword), "PostgreSQL 17 suggested virtual generated columns");
      const auto columns = complete(pg, "CREATE TABLE readings(a integer, display_value integer "
          "GENERATED ALWAYS AS (a + 1)); INSERT INTO readings (disp|)");
      const auto *generated = find(columns, "display_value", CompletionKind::Column);
      check(generated && generated->detail.find("virtual generated") != std::string::npos,
            "PostgreSQL generated storage was not carried into write completion");
      const std::string alter = "ALTER TABLE readings ALTER COLUMN display_value ";
      expect(complete(pg, alter + "SET EXP|"), "EXPRESSION AS", CompletionKind::Keyword);
      expect(complete(pg, alter + "DROP EXPRESSION IF |"), "EXISTS", CompletionKind::Keyword);
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "public", "readings",
                                {{"reading", ValueType::Integer}, {"display_value", ValueType::Integer},
                                 {"generated_value", ValueType::Integer}}});
      catalog.tables.front().columns.back().postgresGenerated = PostgresGeneratedStorage::Stored;
      const auto expression = complete(pg, alter + "SET EXPRESSION AS (|", &catalog);
      expect(expression, "reading", CompletionKind::Column);
      check(!find(expression, "display_value", CompletionKind::Column) &&
            !find(expression, "generated_value", CompletionKind::Column),
            "generation expression suggested a self-reference or another generated column");
      options.language.postgresMajor = 16;
      const auto older = completeSql(pg, alter, alter.size(), nullptr, {}, options);
      check(!find(older, "SET EXPRESSION AS", CompletionKind::Keyword) &&
            find(older, "DROP EXPRESSION", CompletionKind::Keyword), "ALTER EXPRESSION version gates are incorrect");

    }
    {
      const auto d = Dialect::Db2;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "SALES", "ORDERS", {{"ORDER_ID", ValueType::Integer}}});
      expect(complete(d, "SET CURRENT PA|", &catalog), "PATH", CompletionKind::Keyword);
      expect(complete(d, "LOC|"), "LOCK TABLE", CompletionKind::Keyword);
      expect(complete(d, "LOCK TABLE sales.or|", &catalog, "SALES"), "ORDERS", CompletionKind::Table);
      expect(complete(d, "LOCK TABLE orders I|", &catalog, "SALES"), "IN", CompletionKind::Keyword);
      expect(complete(d, "LOCK TABLE orders IN EX|", &catalog, "SALES"), "EXCLUSIVE", CompletionKind::Keyword);
      expect(complete(d, "LOCK TABLE orders IN SHARE M|", &catalog, "SALES"), "MODE", CompletionKind::Keyword);
      check(!find(complete(d, "LOCK TABLE orders IN |", &catalog, "SALES"), "ROW SHARE", CompletionKind::Keyword),
            "Db2 table lock completion offered an Oracle row lock mode");
      expect(complete(d, "SET CURRENT LOC|"), "LOCK TIMEOUT", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT LOCK TIM|"), "TIMEOUT", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT LOCK TIMEOUT = N|"), "NOT WAIT", CompletionKind::Keyword);
      expect(complete(d, "SET LOCK TIMEOUT NOT W|"), "WAIT", CompletionKind::Keyword);
      expect(complete(d, "VALUES CURRENT LOCK T|"), "TIMEOUT", CompletionKind::Keyword);
      expect(complete(d, "EXPLA|"), "EXPLAIN", CompletionKind::Keyword);
      expect(complete(d, "EXPLAIN PL|"), "PLAN SELECTION", CompletionKind::Keyword);
      expect(complete(d, "EXPLAIN ALL FOR SN|"), "SNAPSHOT", CompletionKind::Keyword);
      expect(complete(d, "EXPLAIN ALL WITH R|"), "REOPT ONCE", CompletionKind::Keyword);
      expect(complete(d, "EXPLAIN ALL SET QUERYNO = 13 SET QUERYT|"), "QUERYTAG", CompletionKind::Keyword);
      expect(complete(d, "EXPLAIN PLAN SET QUERYTAG = 'monthly' FOR SE|"), "SELECT", CompletionKind::Keyword);
      expect(complete(d, "EXPLAIN PLAN FOR SELECT o.or| FROM orders o", &catalog, "SALES"),
             "ORDER_ID", CompletionKind::Column);
      expect(complete(d, "MER|"), "MERGE INTO", CompletionKind::Keyword);
      expect(complete(d, "MERGE INTO sales.or|", &catalog, "SALES"), "ORDERS", CompletionKind::Table);
      const std::string merge = "MERGE INTO orders o USING (VALUES 1) AS s(id) ON o.order_id=s.id ";
      expect(complete(d, merge + "WHEN NOT M|"), "MATCHED", CompletionKind::Keyword);
      expect(complete(d, merge + "WHEN MATCHED THEN SIG|"), "SIGNAL SQLSTATE", CompletionKind::Keyword);
      expect(complete(d, merge + "WHEN NOT MATCHED THEN SIGNAL SQLST|"), "SQLSTATE", CompletionKind::Keyword);
      expect(complete(d, merge + "WHEN MATCHED THEN SIGNAL SQLSTATE '70001' SET MESS|"),
             "MESSAGE_TEXT", CompletionKind::Keyword);
      expect(complete(d, merge + "WHEN MATCHED THEN UPDATE SET or|", &catalog, "SALES"),
             "ORDER_ID", CompletionKind::Column);
      expect(complete(d, merge + "WHEN MATCHED THEN DELETE EL|"), "ELSE IGNORE", CompletionKind::Keyword);
      expect(complete(d, merge + "WHEN MATCHED THEN DELETE ELSE IGN|"), "IGNORE", CompletionKind::Keyword);
      expect(complete(d, merge + "WHEN MATCHED THEN DELETE ELSE IGNORE WITH R|"), "RR", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT_PATH = SY|", &catalog), "SYSTEM PATH", CompletionKind::Keyword);
      expect(complete(d, "SET PATH = SALES, CURRENT PACKAGE P|", &catalog), "PATH", CompletionKind::Keyword);
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", "SALES", "SALES"});
      expect(complete(d, "SET PATH = SA|", &catalog), "SALES", CompletionKind::Schema);
      catalog.routines.push_back({"app", "SALES", "REPORT_TOTAL", 1, 1, false, false, ValueType::Integer, RoutineKind::Scalar});
      catalog.routines.push_back({"app", "HISTORY", "REPORT_TOTAL", 1, 1, false, false, ValueType::Integer, RoutineKind::Scalar});
      const auto pathRoutines = complete(d, "SET PATH = SALES; VALUES (report_to|)", &catalog);
      const auto *visible = find(pathRoutines, "SALES.REPORT_TOTAL", CompletionKind::Function);
      const auto *other = find(pathRoutines, "HISTORY.REPORT_TOTAL", CompletionKind::Function);
      check(visible && other && visible->detail.find("SQL path") != std::string::npos &&
            other->detail.find("SQL path") == std::string::npos,
            "Db2 routine completion ignored SQL path scope");
      catalog.tables.push_back({"app", "ARCHIVE", "ORDERS", {{"ARCHIVE_ID", ValueType::Integer}}});
      catalog.objects.push_back({CatalogObjectKind::Schema, "app", "ARCHIVE", "ARCHIVE"});
      catalog.routines.push_back({"app", "SALES", "REPORT", 0, 0, false, false});
      expect(complete(d, "SELECT * FROM or|", &catalog, "SALES"), "ORDERS", CompletionKind::Table);
      expect(complete(d, "SELECT o.or| FROM orders o", &catalog, "SALES"), "ORDER_ID", CompletionKind::Column);
      expect(complete(d, "SELECT * FROM orders |"), "OPTIMIZE FOR", CompletionKind::Keyword);
      expect(complete(d, "SELECT * FROM orders WITH R|"), "RS", CompletionKind::Keyword);
      expect(complete(d, "SELECT * FROM orders WITH R|"), "RR", CompletionKind::Keyword);
      expect(complete(d, "SELECT * FROM orders WITH RR USE AND KEEP UP|"), "UPDATE LOCKS", CompletionKind::Keyword);
      expect(complete(d, "SELECT * FROM orders FOR RE|"), "READ ONLY", CompletionKind::Keyword);
      expect(complete(d, "VALUES CUR|"), "CURRENT SCHEMA", CompletionKind::Keyword);
      expect(complete(d, "VALUES CURRENT TIM|"), "TIMESTAMP", CompletionKind::Keyword);
      expect(complete(d, "SELECT CURRENT IS| FROM orders"), "ISOLATION", CompletionKind::Keyword);
      check(!find(complete(d, "SELECT t.CUR| FROM orders t", &catalog, "SALES"),
                  "CURRENT SCHEMA", CompletionKind::Keyword), "qualified Db2 expression offered a session register");
      expect(complete(d, "SELECT count_b| FROM orders"), "COUNT_BIG", CompletionKind::Function);
      expect(complete(d, "SELECT CAST(amount AS decf|) FROM orders"), "DECFLOAT", CompletionKind::Type);
      expect(complete(d, "SET SCH|"), "SCHEMA", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT SQ|"), "SQLID", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT ISO|"), "ISOLATION", CompletionKind::Keyword);
      expect(complete(d, "SET ISOLATION TO RE|"), "RESET", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT ISOLATION READ C|"), "COMMITTED", CompletionKind::Keyword);
      expect(complete(d, "DELETE FROM orders WHERE id = 3 WITH R|"), "RS", CompletionKind::Keyword);
      expect(complete(d, "INSERT INTO orders(id) SELECT id FROM sales.orders WITH C|"), "CS", CompletionKind::Keyword);
      expect(complete(d, "SET SCHEMA = SES|"), "SESSION_USER", CompletionKind::Keyword);
      expect(complete(d, "SET CURRENT SCHEMA = AR|", &catalog, "SALES"), "ARCHIVE", CompletionKind::Schema);
      expect(complete(d, "SET SCHEMA archive; SELECT a.ar| FROM orders a", &catalog, "SALES"),
             "ARCHIVE_ID", CompletionKind::Column);
      const auto unknownSchema = complete(d, "SET SCHEMA USER; SELECT a.or| FROM orders a", &catalog, "SALES");
      check(!find(unknownSchema, "ORDER_ID", CompletionKind::Column), "unknown Db2 schema leaked previous table columns");
      expect(complete(d, "SET SCHEMA USER; SELECT a.or| FROM sales.orders a", &catalog, "SALES"),
             "ORDER_ID", CompletionKind::Column);
      expect(complete(d, "SELECT rep| FROM orders", &catalog, "SALES"), "SALES.REPORT", CompletionKind::Function);
      const auto cs = complete(d, "SELECT * FROM orders WITH CS |");
      check(!find(cs, "USE AND KEEP", CompletionKind::Keyword), "Db2 CS offered retained locks");
    }
    {
      expect(complete(Dialect::SQLServer, "SELECT 1 WHERE 2 IS NOT DIS|"),
             "DISTINCT FROM", CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL, "SELECT 1 WHERE 2 IS DISTINCT FR|"),
             "FROM", CompletionKind::Keyword);
      const std::string input = "SELECT 1 WHERE 2 IS DIS";
      CompletionOptions legacy;
      legacy.language.sqlServerMajor = 15;
      const auto old = completeSql(Dialect::SQLServer, input, input.size(), nullptr, {}, legacy);
      check(!find(old, "DISTINCT FROM", CompletionKind::Keyword), "SQL Server 2019 offered a later predicate");
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "app", "jobs", {{"contact", ValueType::String}, {"number", ValueType::Integer}}});
      catalog.objects.push_back({CatalogObjectKind::Index, "app", "app", "ix_contact", "jobs"});
      for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
        expect(complete(dialect, "ALTER TABLE jobs ADD IN|", &catalog, "app"), "INDEX", CompletionKind::Keyword);
        expect(complete(dialect, "ALTER TABLE jobs ADD INDEX ix_num (num|)", &catalog, "app"),
               "number", CompletionKind::Column);
        expect(complete(dialect, "ALTER TABLE jobs DROP INDEX ix_c|", &catalog, "app"),
               "ix_contact", CompletionKind::Index);
        expect(complete(dialect, "ALTER TABLE jobs RENAME KEY ix_contact T|", &catalog, "app"),
               "TO", CompletionKind::Keyword);
      }
      expect(complete(Dialect::TiDB, "ALTER TABLE jobs ADD INDEX IF N|", &catalog, "app"),
             "NOT EXISTS", CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB, "ALTER TABLE jobs DROP INDEX I|", &catalog, "app"),
             "IF EXISTS", CompletionKind::Keyword);
      check(!find(complete(Dialect::OceanBase, "ALTER TABLE jobs DROP INDEX I|", &catalog, "app"),
                  "IF EXISTS", CompletionKind::Keyword), "OceanBase inherited unsupported index guards");
      const auto script = std::string("CREATE TABLE scratch (id INT, INDEX ix_inline (id)); ") +
          "ALTER TABLE scratch ADD INDEX ix_extra (id); " +
          "ALTER TABLE scratch RENAME KEY ix_inline TO ix_current; " +
          "ALTER TABLE scratch DROP KEY ix_extra; ALTER TABLE scratch DROP INDEX ix_|";
      const auto scoped = complete(Dialect::MySQL, script, nullptr, "app");
      expect(scoped, "ix_current", CompletionKind::Index);
      check(!find(scoped, "ix_inline", CompletionKind::Index) &&
            !find(scoped, "ix_extra", CompletionKind::Index), "index completion used the pre-DDL state");
      for (const auto dialect : {Dialect::MySQL, Dialect::TiDB, Dialect::OceanBase}) {
        expect(complete(dialect, "CREATE INDEX ix ON jobs ((num| + 1))", &catalog, "app"),
               "number", CompletionKind::Column);
        expect(complete(dialect, "ALTER TABLE jobs ADD INDEX ix ((ABS(num|)))", &catalog, "app"),
               "number", CompletionKind::Column);
        expect(complete(dialect, "CREATE TABLE draft (number INT, KEY ix ((num| + 1)))", nullptr, "app"),
               "number", CompletionKind::Column);
        expect(complete(dialect, "CREATE TABLE draft (number INT, KEY ix ((ABS(num|", nullptr, "app"),
               "number", CompletionKind::Column);
        expect(complete(dialect, "CREATE INDEX ix ON jobs ((JSON_L|))", &catalog, "app"),
               "JSON_LENGTH", CompletionKind::Function);
      }
      check(!find(complete(Dialect::TiDB, "CREATE INDEX ix ON jobs ((AB|))", &catalog, "app"),
                  "ABS", CompletionKind::Function), "TiDB completion offered a function unavailable by default");
      expect(complete(Dialect::MySQL, "ALTER TABLE jobs ALTER IN|", &catalog, "app"),
             "INDEX", CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB, "ALTER TABLE jobs ALTER KEY ix_c|", &catalog, "app"),
             "ix_contact", CompletionKind::Index);
      expect(complete(Dialect::MariaDB, "ALTER TABLE jobs ALTER KEY ix_contact NOT IG|", &catalog, "app"),
             "IGNORED", CompletionKind::Keyword);
      expect(complete(Dialect::TiDB, "ALTER TABLE jobs ALTER INDEX ix_contact IN|", &catalog, "app"),
             "INVISIBLE", CompletionKind::Keyword);
      expect(complete(Dialect::MySQL, "CREATE INDEX ix ON jobs (contact) VIS|", &catalog, "app"),
             "VISIBLE", CompletionKind::Keyword);
    }
    {
      const auto suggest = [&](Dialect dialect, std::string sql, LanguageOptions language = {}) {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language = language;
        return completeSql(dialect, std::move(sql), cursor, nullptr, {}, options);
      };
      constexpr auto mysql = Dialect::MySQL, maria = Dialect::MariaDB;
      expect(suggest(mysql, "ALTER TABLE jobs AL|"), "ALGORITHM", CompletionKind::Keyword);
      expect(suggest(mysql, "ALTER TABLE jobs ADD COLUMN v INT, LO|"), "LOCK", CompletionKind::Keyword);
      expect(suggest(mysql, "ALTER TABLE jobs ALGORITHM = INS|"), "INSTANT", CompletionKind::Keyword);
      expect(suggest(maria, "ALTER TABLE jobs ALGORITHM NO|"), "NOCOPY", CompletionKind::Keyword);
      const auto instant = suggest(mysql, "ALTER TABLE jobs ALGORITHM=INSTANT, LOCK=|");
      expect(instant, "DEFAULT", CompletionKind::Keyword);
      check(!find(instant, "NONE", CompletionKind::Keyword), "MySQL instant ALTER offered an unavailable lock");
      expect(suggest(maria, "ALTER TABLE jobs ALGORITHM=COPY, LOCK=NO|"), "NONE", CompletionKind::Keyword);
      LanguageOptions old;
      old.mySqlVersion = MySqlVersion{8, 0, 11};
      check(!find(suggest(mysql, "ALTER TABLE jobs ALGORITHM INS|", old), "INSTANT", CompletionKind::Keyword),
            "MySQL 8.0.11 offered the later INSTANT algorithm");
      constexpr auto tidb = Dialect::TiDB;
      expect(suggest(tidb, "ALTER TABLE jobs AL|"), "ALGORITHM", CompletionKind::Keyword);
      expect(suggest(tidb, "ALTER TABLE jobs ADD COLUMN quantity INT, ALGORITHM = INS|"), "INSTANT", CompletionKind::Keyword);
      const auto indexBuild = suggest(tidb, "ALTER TABLE jobs ADD INDEX ix(quantity), ALGORITHM = |");
      expect(indexBuild, "INPLACE", CompletionKind::Keyword);
      check(!find(indexBuild, "INSTANT", CompletionKind::Keyword), "TiDB index backfill requires INPLACE");
      LanguageOptions legacy;
      legacy.tiDbVersion = parseEngineVersion("2.1.19");
      check(!find(suggest(tidb, "ALTER TABLE jobs AL|", legacy), "ALGORITHM", CompletionKind::Keyword),
            "TiDB 2.1 offered unsupported online DDL syntax");
    }
    {
      constexpr auto tidb = Dialect::TiDB;
      auto catalog = fixture();
      catalog.tables.push_back({"app", "app", "jobs", {{"score", ValueType::Integer}, {"label", ValueType::String}}});
      const auto suggest = [&](std::string sql, std::string_view version = "8.5.7") {
        lastCompletionInput = sql;
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        CompletionOptions options;
        options.language.tiDbVersion = parseEngineVersion(version);
        return completeSql(tidb, std::move(sql), cursor, &catalog, {"app", "app", tidb}, options);
      };
      expect(suggest("CREATE INDEX ix ON jobs (label) WH|"), "WHERE", CompletionKind::Keyword);
      expect(suggest("ALTER TABLE jobs ADD INDEX ix (label) WH|"), "WHERE", CompletionKind::Keyword);
      const auto columns = suggest("CREATE INDEX ix ON jobs (label) WHERE sc|");
      expect(columns, "score", CompletionKind::Column);
      check(!find(columns, "COUNT", CompletionKind::Function), "TiDB partial index offered a function");
      expect(suggest("ALTER TABLE jobs ADD INDEX ix (label) WHERE 5 < sco|"), "score", CompletionKind::Column);
      expect(suggest("CREATE TABLE jobtwo (id INT, score INT, INDEX ix (id) WHERE sco|"), "score", CompletionKind::Column);
      expect(suggest("CREATE INDEX ix ON jobs (label) WHERE score IS N|"), "NOT NULL", CompletionKind::Keyword);
      check(!find(suggest("CREATE INDEX ix ON jobs (label) WH|", "8.5.6"), "WHERE", CompletionKind::Keyword),
            "TiDB 8.5.6 offered a partial index predicate");
    }
}
