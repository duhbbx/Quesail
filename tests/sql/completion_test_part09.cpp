#include "quesail/sql/compiler/compiler.hpp"
#include "completion_test_common.hpp"

void runCompletionSuitePart09() {
  auto c = extendedFixture();
  [[maybe_unused]] auto pg = Dialect::PostgreSQL, my = Dialect::MySQL,
      ora = Dialect::Oracle, ms = Dialect::SQLServer;
    {
      CompletionOptions duck;
      duck.language.extension = SqlExtension::DuckDb;
      auto catalog = fixture();
      auto at = [&](std::string text) {
        lastCompletionInput = text;
        const auto cursor = text.find('|');
        check(cursor != std::string::npos, "missing DuckDB completion cursor");
        text.erase(cursor, 1);
        return completeSql(pg, text, cursor, &catalog, {"app", "public", pg}, duck);
      };
      expect(at("SELECT list_fi|"), "list_filter", CompletionKind::Function);
      expect(at("CREATE MAC|"), "MACRO", CompletionKind::Snippet);
      expect(at("CREATE FUNCTION scale(p_value INT) AS p_v|"), "p_value", CompletionKind::RoutineParameter);
      expect(at("CREATE MACRO selector(p_value) AS TABLE (SELECT p_v| + 1)"),
             "p_value", CompletionKind::RoutineParameter);
      check(!find(at("CREATE MACRO selector(p_value) AS p_value; SELECT p_v|"), "p_value",
                  CompletionKind::RoutineParameter), "DuckDB macro parameter escaped its body");
      expect(at("CREATE MACRO sqr_factor(val) AS val * val; SELECT sqr_f|"),
             "sqr_factor", CompletionKind::Function);
      expect(at("CREATE MACRO macro_rows(val) AS TABLE SELECT val AS OutItem;\n"
                "SELECT OutI| FROM macro_rows(2)"),
             "OutItem", CompletionKind::Column);
      const auto dropTableMacro = at("CREATE MACRO macro_list(n) AS TABLE SELECT n AS item;\n"
                                     "CREATE MACRO macro_len(n) AS n; DROP MACRO TABLE macr|");
      expect(dropTableMacro, "macro_list", CompletionKind::Function);
      check(!find(dropTableMacro, "macro_len", CompletionKind::Function),
            "DROP MACRO TABLE suggested a scalar macro");
      expect(at("SELECT list_transform([1], lam|)"), "LAMBDA", CompletionKind::Snippet);
      expect(at("SELECT list_transform([1], lambda item, position: it| + position)"), "item", CompletionKind::Variable);
      expect(at("SELECT list_transform([1], lambda item: item + id|) FROM users"), "id", CompletionKind::Column);
      const auto nested = at("SELECT list_transform([1], lambda outer_value: "
                             "list_transform([2], lambda inner_value: |))");
      expect(nested, "outer_value", CompletionKind::Variable);
      expect(nested, "inner_value", CompletionKind::Variable);
      check(!find(at("SELECT list_transform([1], lambda item: item), it|"),
                  "item", CompletionKind::Variable), "DuckDB lambda parameter escaped its lexical scope");
    }
    {
      CompletionOptions hyper;
      auto at = [&](std::string text, const CompletionOptions &options) {
        lastCompletionInput = text;
        const auto cursor = text.find('|');
        check(cursor != std::string::npos, "missing HyperSQL completion cursor");
        text.erase(cursor, 1);
        return completeSql(Dialect::HsqlDb, text, cursor, nullptr, {"PUBLIC", "PUBLIC", Dialect::HsqlDb}, options);
      };
      expect(at("SELECT * FROM history_rows FOR SYSTEM_TIME AS O|", hyper), "OF", CompletionKind::Keyword);
      expect(at("SELECT * FROM history_rows FOR SYSTEM_TIME AS OF CURRENT_TIM|", hyper),
             "CURRENT_TIMESTAMP", CompletionKind::Keyword);
      expect(at("CREATE TABLE history_rows (started TIMESTAMP GENERATED ALWAYS AS ROW ST|", hyper),
             "START", CompletionKind::Keyword);
      expect(at("SELECT PE|", hyper), "PERIOD", CompletionKind::Keyword);
      expect(at("SELECT PERIOD(started, finished) CONTA|", hyper), "CONTAINS", CompletionKind::Keyword);
      expect(at("SELECT PERIOD(started, finished) IMMEDIATELY PRE|", hyper), "PRECEDES", CompletionKind::Keyword);
      expect(at("SELECT PERIOD(started, finished) OVERLAPS PE|", hyper), "PERIOD", CompletionKind::Keyword);
      expect(at("CREATE TABLE history_rows(started DATE, finished DATE); "
                "SELECT * FROM history_rows WHERE PERIOD(sta|, finished) CONTAINS finished", hyper),
             "STARTED", CompletionKind::Column);
      expect(at("CREATE TABLE history_rows(started DATE, finished DATE); "
                "SELECT * FROM history_rows WHERE PERIOD(started, finished) CONTAINS sta|", hyper),
             "STARTED", CompletionKind::Column);
      auto old = hyper;
      old.language.nativeProductVersion = EngineVersion{2, 4, {}, {}};
      check(!find(at("SELECT * FROM history_rows FOR SYSTEM_TIME AS O|", old), "OF", CompletionKind::Keyword),
            "HyperSQL offered history syntax on a server before 2.5");
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "APP", "INVENTORY", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
      catalog.tables.push_back({"app", "APP", "INCOMING", {{"ID", ValueType::Integer}, {"QUANTITY", ValueType::Integer}}});
      auto derby = [&](std::string sql) {
        return complete(Dialect::Derby, std::move(sql), &catalog, "APP");
      };
      expect(derby("MERGE IN|"), "INTO", CompletionKind::Keyword);
      expect(derby("MERGE INTO INV|"), "INVENTORY", CompletionKind::Table);
      expect(derby("MERGE INTO inventory d USING INC|"), "INCOMING", CompletionKind::Table);
      expect(derby("MERGE INTO inventory d USING incoming s ON d.id=s.id WHEN MAT|"), "MATCHED", CompletionKind::Keyword);
      expect(derby("MERGE INTO inventory d USING incoming s ON d.id=s.id WHEN MATCHED THEN UPDATE SET AM|=s.quantity"),
             "AMOUNT", CompletionKind::Column);
      expect(derby("MERGE INTO inventory d USING TABLE(SYSCS_DIAG.SPACE_TABLE('APP','INVENTORY')) s "
                   "ON d.id = s.NUMALL| WHEN MATCHED THEN DELETE"),
             "NUMALLOCATEDPAGES", CompletionKind::Column);
    }
    {
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "public", "local_ledger", {{"current_balance", ValueType::Integer}}});
      catalog.tables.push_back({"archive", "finance", "ledger", {{"archived_balance", ValueType::Integer}}});
      auto informix = [&](std::string sql) {
        return complete(Dialect::Informix, std::move(sql), &catalog);
      };
      expect(informix("SELECT * FROM archive:finance.le|"), "ledger", CompletionKind::Table);
      expect(informix("SELECT a.arch| FROM archive:finance.ledger a"), "archived_balance", CompletionKind::Column);
      expect(informix("UPDATE archive:finance.ledger SET arch|=2"), "archived_balance", CompletionKind::Column);
      expect(informix("INSERT INTO archive:finance.ledger (arch|) VALUES (2)"), "archived_balance", CompletionKind::Column);
      check(!find(informix("UPDATE app@edge:public.local_ledger SET curr|=2"), "current_balance", CompletionKind::Column),
            "Informix offered a local target column on a remote server");
      check(!find(informix("SELECT a.curr| FROM app@edge:public.local_ledger a"), "current_balance", CompletionKind::Column),
            "Informix leaked a local column into a remote relation");
      check(!find(informix("SELECT * FROM archive@edge:finance.le|"), "ledger", CompletionKind::Table),
            "Informix suggested a local cached relation for a remote server");
      catalog.objects.push_back({CatalogObjectKind::Database, {}, {}, "archive"});
      catalog.tables.push_back({"archive", "public", "local_ledger", {{"historic_balance", ValueType::Integer}}});
      expect(informix("DATA|"), "DATABASE", CompletionKind::Keyword);
      expect(informix("DATABASE ar|"), "archive", CompletionKind::Database);
      expect(informix("DATABASE archive EXCL|"), "EXCLUSIVE", CompletionKind::Keyword);
      expect(informix("CLOSE DATA|"), "DATABASE", CompletionKind::Keyword);
      expect(informix("DATABASE archive; SELECT hist| FROM local_ledger"), "historic_balance", CompletionKind::Column);
      check(!find(informix("DATABASE archive@edge; SELECT hist| FROM local_ledger"),
                  "historic_balance", CompletionKind::Column), "Informix offered local metadata in a remote session");
      check(!find(informix("DATABASE archive; CLOSE DATABASE; SELECT hist| FROM local_ledger"),
                  "historic_balance", CompletionKind::Column), "Informix offered columns after CLOSE DATABASE");
    }
    {
      auto at = [&](std::string text) {
        lastCompletionInput = text;
        const auto cursor = text.find('|');
        check(cursor != std::string::npos, "missing Vertica completion cursor");
        text.erase(cursor, 1);
        return completeSql(Dialect::Vertica, text, cursor, nullptr, {"", "public", Dialect::Vertica}, {});
      };
      expect(at("CREATE PROJECTION trade_p (city ENCODING RL|"), "RLE", CompletionKind::Keyword);
      expect(at("ALTER PROJECTION trade_p DIS|"), "DISABLE", CompletionKind::Keyword);
      expect(at("CREATE TABLE trade(id INT); CREATE PROJECTION trade_open AS SELECT id FROM trade; DROP PROJECTION trade_o|"),
             "trade_open", CompletionKind::Table);
    }
    {
      auto at = [&](std::string text) {
        lastCompletionInput = text;
        const auto cursor = text.find('|');
        check(cursor != std::string::npos, "missing Teradata completion cursor");
        text.erase(cursor, 1);
        return completeSql(Dialect::Teradata, text, cursor, nullptr, {}, {});
      };
      expect(at("SELECT id FROM sales.customers SAM|"), "SAMPLE", CompletionKind::Keyword);
      expect(at("SELECT id FROM sales.customers SAMPLE RAN|"), "RANDOMIZED ALLOCATION", CompletionKind::Keyword);
      expect(at("SELECT id FROM sales.customers SAMPLE WHEN state='WI' THEN 1 EL|"),
             "ELSE", CompletionKind::Keyword);
      expect(at("SELECT id FROM sales.customers SAMPLE 2 ORDER BY SAM|"), "SAMPLEID", CompletionKind::Keyword);
      expect(at("CREATE TABLE copy AS source WI|"), "WITH DATA", CompletionKind::Keyword);
      expect(at("CREATE TABLE copy AS source WITH N|"), "NO DATA", CompletionKind::Keyword);
      expect(at("CREATE TABLE copy AS source WITH DATA AND N|"), "NO STATISTICS", CompletionKind::Keyword);
      expect(at("CREATE VOLATILE TABLE copy AS (SELECT id FROM source) WITH DATA ON COMMIT PRE|"),
             "PRESERVE ROWS", CompletionKind::Keyword);
      expect(at("CREATE TABLE source_table(id INTEGER); CREATE TABLE report AS source_t|"),
             "source_table", CompletionKind::Table);
    }
    {
      MemoryCatalog rankCatalog;
      TableDefinition t1{"app", "public", "axxxbxxxc",
          {{"account_badge_code", ValueType::String}, {"category_id", ValueType::Integer}}, true, true};
      t1.columns[0].comment = "account comment";
      t1.columns[1].comment = "cat col";
      t1.comment = "custom table comment";
      rankCatalog.tables.push_back(std::move(t1));
      TableDefinition t2{"app", "public", "cart_items", {{"cart_id", ValueType::Integer}}, true, true};
      t2.comment = "cart comment";
      rankCatalog.tables.push_back(std::move(t2));
      RoutineDefinition r1{"app", "public", "agg_batch_count", 0, 0, false, false};
      r1.comment = "routine comment";
      rankCatalog.routines.push_back(std::move(r1));
      CatalogObjectDefinition s1{CatalogObjectKind::Sequence, "app", "public", "seq_ax_bx_cx", {}, "sequence"};
      s1.comment = "seq comment";
      rankCatalog.objects.push_back(std::move(s1));
      const auto fuzzyTable = complete(pg, "SELECT * FROM abc|", &rankCatalog, "public");
      const auto *matchedTable = find(fuzzyTable, "axxxbxxxc", CompletionKind::Table);
      check(matchedTable && matchedTable->comment == "custom table comment",
            "fuzzy abc did not match axxxbxxxc with comment");
      const auto fuzzyCol = complete(pg, "SELECT abc| FROM axxxbxxxc", &rankCatalog, "public");
      const auto *matchedCol = find(fuzzyCol, "account_badge_code", CompletionKind::Column);
      check(matchedCol && matchedCol->comment == "account comment",
            "fuzzy abc did not match account_badge_code column with comment");
      const auto fuzzyRoutine = complete(pg, "SELECT abc|() FROM axxxbxxxc", &rankCatalog, "public");
      const auto *matchedRoutine = find(fuzzyRoutine, "agg_batch_count", CompletionKind::Function);
      check(matchedRoutine && matchedRoutine->comment == "routine comment",
            "fuzzy abc did not match agg_batch_count function with comment");
      const auto fuzzySeq = complete(pg, "DROP SEQUENCE abc|", &rankCatalog, "public");
      const auto *matchedSeq = find(fuzzySeq, "seq_ax_bx_cx", CompletionKind::Sequence);
      check(matchedSeq && matchedSeq->comment == "seq comment",
            "fuzzy abc did not match seq_ax_bx_cx sequence");
      const auto ordered = complete(pg, "SELECT c| FROM cart_items", &rankCatalog, "public");
      std::size_t colPos = std::size_t(-1), kwPos = std::size_t(-1), fnPos = std::size_t(-1);
      for (std::size_t i = 0; i < ordered.items.size(); ++i) {
        const auto &item = ordered.items[i];
        if (colPos == std::size_t(-1) && item.label == "cart_id" && item.kind == CompletionKind::Column) colPos = i;
        if (kwPos == std::size_t(-1) && item.label == "CASE" && item.kind == CompletionKind::Keyword) kwPos = i;
        if (fnPos == std::size_t(-1) && (item.label == "COALESCE" || item.label == "COUNT") && item.kind == CompletionKind::Function) fnPos = i;
      }
      check(colPos != std::size_t(-1) && kwPos != std::size_t(-1) && fnPos != std::size_t(-1) &&
            colPos < kwPos && kwPos < fnPos,
            "columns must rank before keywords, which rank before built-in functions");
      const auto orderedFrom = complete(pg, "SELECT * FROM c|", &rankCatalog, "public");
      std::size_t tblPos = std::size_t(-1), fromKwPos = std::size_t(-1);
      for (std::size_t i = 0; i < orderedFrom.items.size(); ++i) {
        const auto &item = orderedFrom.items[i];
        if (tblPos == std::size_t(-1) && item.label == "cart_items" && item.kind == CompletionKind::Table) tblPos = i;
        if (fromKwPos == std::size_t(-1) && item.kind == CompletionKind::Keyword) fromKwPos = i;
      }
      check(tblPos != std::size_t(-1) && (fromKwPos == std::size_t(-1) || tblPos < fromKwPos),
            "tables must rank before keywords in FROM clause");
    }
    {
      MemoryCatalog tsqlCatalog;
      tsqlCatalog.tables.push_back({"app", "hr", "departments",
                                    {{"budget", ValueType::Decimal},
                                     {"cost_center", ValueType::String},
                                     {"department_id", ValueType::Integer},
                                     {"name", ValueType::String}}});
      const auto triggerTarget = complete(Dialect::SQLServer, "DISABLE TRIGGER ALL ON |", &tsqlCatalog, "hr");
      expect(triggerTarget, "departments", CompletionKind::Table);
      expect(triggerTarget, "DATABASE", CompletionKind::Keyword);
      expect(triggerTarget, "ALL SERVER", CompletionKind::Keyword);
      const auto whereCols = complete(Dialect::SQLServer, "SELECT * FROM hr.departments WHERE |", &tsqlCatalog, "dbo");
      check(!find(whereCols, "WITH", CompletionKind::Keyword),
            "SQL Server offered WITH table hint after WHERE");
      std::size_t maxColPos = 0;
      int foundCols = 0;
      std::size_t firstFuncPos = std::size_t(-1);
      for (std::size_t i = 0; i < whereCols.items.size(); ++i) {
        const auto &item = whereCols.items[i];
        if (item.kind == CompletionKind::Column) {
          ++foundCols;
          maxColPos = std::max(maxColPos, i);
        } else if (firstFuncPos == std::size_t(-1) && item.kind == CompletionKind::Function) {
          firstFuncPos = i;
        }
      }
      check(foundCols == 4 && (firstFuncPos == std::size_t(-1) || maxColPos < firstFuncPos),
            "columns must rank before CONTAINS/FREETEXT/APPROX_PERCENTILE functions in SQL Server WHERE");
      const auto fromTables = complete(Dialect::SQLServer, "SELECT * FROM |", &tsqlCatalog, "dbo");
      std::size_t deptPos = std::size_t(-1), rowFnPos = std::size_t(-1);
      for (std::size_t i = 0; i < fromTables.items.size(); ++i) {
        const auto &item = fromTables.items[i];
        if (deptPos == std::size_t(-1) && item.label == "hr.departments" && item.kind == CompletionKind::Table)
          deptPos = i;
        if (rowFnPos == std::size_t(-1) && item.kind == CompletionKind::Function)
          rowFnPos = i;
      }
      check(deptPos != std::size_t(-1) && (rowFnPos == std::size_t(-1) || deptPos < rowFnPos),
            "catalog tables must rank before built-in row-source functions in SQL Server FROM");
    }
    {
      // Phase 3: recovered partial AST scope must survive syntax errors before or around the cursor.
      MemoryCatalog recoveryCatalog;
      recoveryCatalog.tables.push_back({"app", "public", "users",
                                        {{"id", ValueType::Integer}, {"email", ValueType::String}}});
      recoveryCatalog.tables.push_back({"app", "public", "orders",
                                        {{"order_id", ValueType::Integer}, {"user_id", ValueType::Integer}}});
      const auto pgComplete = [&](std::string sql) {
        return complete(Dialect::PostgreSQL, std::move(sql), &recoveryCatalog, "public");
      };
      const auto projRecovery = pgComplete("SELECT a +, u.| FROM users u");
      check(projRecovery.parsedScope, "recovered projection error did not expose parsed AST scope");
      expect(projRecovery, "email", CompletionKind::Column);

      const auto callRecovery = pgComplete("SELECT COALESCE(a +, u.|) FROM users u");
      check(callRecovery.parsedScope, "recovered function call argument error did not expose parsed AST scope");
      expect(callRecovery, "email", CompletionKind::Column);

      const auto joinWhereRecovery = pgComplete(
          "SELECT * FROM users u JOIN orders o ON u.id = o.user_id WHERE u.id = AND o.|");
      check(joinWhereRecovery.parsedScope, "recovered WHERE error lost JOIN alias scope");
      expect(joinWhereRecovery, "order_id", CompletionKind::Column);

      const auto cteRecovery = pgComplete(
          "WITH active AS (SELECT id, email FROM users) SELECT a +, act.| FROM active act");
      check(cteRecovery.parsedScope, "recovered query with CTE lost CTE column scope");
      expect(cteRecovery, "email", CompletionKind::Column);
    }
    {
      // Milestone 7A: FK/heuristic JOIN ON synthesis, expected-type WHERE scoring, PK/IDX & MRU boosts.
      MemoryCatalog mc;
      TableDefinition users{"app", "public", "users",
                            {{"id", ValueType::Integer},
                             {"tenant_id", ValueType::Integer},
                             {"username", ValueType::String},
                             {"is_active", ValueType::Boolean},
                             {"age", ValueType::Integer},
                             {"created_at", ValueType::String,
                              std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp, Nullability::Nullable})}}};
      users.primaryKey = {"id"};
      users.primaryKeyKnown = true;
      users.indexPrefixes.push_back({"username", "tenant_id"});
      mc.tables.push_back(users);

      TableDefinition orders{"app", "public", "orders",
                             {{"order_id", ValueType::Integer},
                              {"user_id", ValueType::Integer},
                              {"tenant_id", ValueType::Integer},
                              {"total", ValueType::Decimal}}};
      orders.primaryKey = {"order_id"};
      orders.primaryKeyKnown = true;
      orders.foreignKeys.push_back({"fk_orders_user", {"user_id"}, "app", "public", "users", {"id"}});
      orders.foreignKeys.push_back({"fk_orders_tenant", {"tenant_id", "user_id"}, "app", "public", "users", {"tenant_id", "id"}});
      mc.tables.push_back(orders);

      TableDefinition invoices{"app", "public", "invoices",
                               {{"id", ValueType::Integer},
                                {"user_id", ValueType::Integer},
                                {"notes", ValueType::String}}};
      invoices.primaryKey = {"id"};
      invoices.primaryKeyKnown = true;
      mc.tables.push_back(invoices);

      // 1. Exact FK JOIN ON synthesis in both directions (orders->users and users->orders).
      const auto joinFwd = complete(Dialect::PostgreSQL,
                                    "SELECT * FROM users u JOIN orders o ON |", &mc, "public");
      check(!joinFwd.items.empty() && joinFwd.items.front().kind == CompletionKind::Snippet &&
                (joinFwd.items.front().insertText == "o.user_id = u.id" ||
                 joinFwd.items.front().insertText == "u.id = o.user_id" ||
                 joinFwd.items.front().insertText == "o.tenant_id = u.tenant_id AND o.user_id = u.id"),
            "exact FK JOIN ON snippet should rank #1");
      expect(joinFwd, "o.tenant_id = u.tenant_id AND o.user_id = u.id", CompletionKind::Snippet);

      const auto joinRev = complete(Dialect::PostgreSQL,
                                    "SELECT * FROM orders o JOIN users u ON |", &mc, "public");
      check(!joinRev.items.empty() && joinRev.items.front().kind == CompletionKind::Snippet &&
                joinRev.items.front().detail.rfind("FK:", 0) == 0,
            "reverse FK JOIN ON should still synthesize Tier-1 FK snippet #1");

      // 2. Heuristic PK -> <table>_id JOIN ON fallback when no FK constraint exists.
      const auto joinHeur = complete(Dialect::PostgreSQL,
                                     "SELECT * FROM users u JOIN invoices i ON |", &mc, "public");
      check(!joinHeur.items.empty() && joinHeur.items.front().kind == CompletionKind::Snippet &&
                (joinHeur.items.front().insertText == "u.id = i.user_id" ||
                 joinHeur.items.front().insertText == "i.user_id = u.id"),
            "heuristic PK -> user_id JOIN ON should rank #1 when no FK exists");

      // 3. Type-aware WHERE ranking: Boolean offers TRUE/FALSE; Integer prefers int/decimal; Timestamp prefers timestamp/CURRENT_TIMESTAMP.
      const auto whereBool = complete(Dialect::PostgreSQL,
                                      "SELECT * FROM users u WHERE u.is_active = |", &mc, "public");
      expect(whereBool, "TRUE", CompletionKind::Keyword);
      expect(whereBool, "FALSE", CompletionKind::Keyword);
      const auto posTrue = std::find_if(whereBool.items.begin(), whereBool.items.end(),
                                        [](const auto &it) { return it.label == "TRUE"; });
      const auto posStr = std::find_if(whereBool.items.begin(), whereBool.items.end(),
                                       [](const auto &it) { return it.label == "username" || it.label == "u.username"; });
      check(posTrue != whereBool.items.end() && posStr != whereBool.items.end() && posTrue < posStr,
            "Boolean comparison should rank TRUE above unrelated string columns");

      const auto whereInt = complete(Dialect::PostgreSQL,
                                     "SELECT * FROM users u WHERE u.age = |", &mc, "public");
      const auto posId = std::find_if(whereInt.items.begin(), whereInt.items.end(),
                                      [](const auto &it) { return it.label == "id" || it.label == "u.id"; });
      const auto posAgeStr = std::find_if(whereInt.items.begin(), whereInt.items.end(),
                                          [](const auto &it) { return it.label == "username" || it.label == "u.username"; });
      check(posId != whereInt.items.end() && posAgeStr != whereInt.items.end() && posId < posAgeStr,
            "Integer comparison should rank integer columns above string columns");

      const auto whereTs = complete(Dialect::PostgreSQL,
                                    "SELECT * FROM users u WHERE u.created_at >= |", &mc, "public");
      expect(whereTs, "CURRENT_TIMESTAMP", CompletionKind::Function);
      const auto posCurTs = std::find_if(whereTs.items.begin(), whereTs.items.end(),
                                         [](const auto &it) { return it.label == "CURRENT_TIMESTAMP"; });
      const auto posTsStr = std::find_if(whereTs.items.begin(), whereTs.items.end(),
                                         [](const auto &it) { return it.label == "username" || it.label == "u.username"; });
      check(posCurTs != whereTs.items.end() && posTsStr != whereTs.items.end() && posCurTs < posTsStr,
            "Timestamp comparison should rank CURRENT_TIMESTAMP above string columns");

      // 4. PK & indexPrefixes boost and IDX detail tag.
      const auto whereIdx = complete(Dialect::PostgreSQL,
                                     "SELECT * FROM users WHERE |", &mc, "public");
      const auto *idxCol = find(whereIdx, "username", CompletionKind::Column);
      check(idxCol && idxCol->detail.find("IDX") != std::string::npos,
            "leading indexed column should expose IDX tag");
      const auto posPk = std::find_if(whereIdx.items.begin(), whereIdx.items.end(),
                                      [](const auto &it) { return it.label == "id"; });
      const auto posNonIdx = std::find_if(whereIdx.items.begin(), whereIdx.items.end(),
                                          [](const auto &it) { return it.label == "is_active"; });
      check(posPk != whereIdx.items.end() && posNonIdx != whereIdx.items.end() && posPk < posNonIdx,
            "PK column should outrank unindexed column when prefix is empty");

      // 5. recentUsage MRU boost never overrides an exact match, and lifts recent columns when empty.
      CompletionOptions mruOpts;
      mruOpts.recentUsage["username"] = 10;
      const auto exactStillWins = completeSql(Dialect::PostgreSQL,
                                              "SELECT age FROM users WHERE id", 30, &mc,
                                              {"app", "public", Dialect::PostgreSQL}, mruOpts);
      // Verify prefix match vs exact: 'id' exact matches 'id' even if another column with prefix 'id_' existed.
      check(!exactStillWins.items.empty() && exactStillWins.items.front().label == "id",
            "MRU boost must not displace an exact match");
      const auto emptyMru = completeSql(Dialect::PostgreSQL,
                                        "SELECT is_active, created_at FROM users WHERE ", 46, &mc,
                                        {"app", "public", Dialect::PostgreSQL}, mruOpts);
      const auto mruUser = std::find_if(emptyMru.items.begin(), emptyMru.items.end(),
                                        [](const auto &it) { return it.label == "username"; });
      const auto nonMru = std::find_if(emptyMru.items.begin(), emptyMru.items.end(),
                                       [](const auto &it) { return it.label == "is_active"; });
      check(mruUser != emptyMru.items.end() && nonMru != emptyMru.items.end() && mruUser < nonMru,
            "MRU boost should promote recently used column when prefix is empty");
    }
    {
      // Milestone 7B: Signature Help (nested calls, catalog overloads, variadic clamping, INSERT VALUES).
      MemoryCatalog scCat;
      scCat.tables.push_back({"app", "public", "users",
                              {{"id", ValueType::Integer},
                               {"username", ValueType::String},
                               {"is_active", ValueType::Boolean}},
                              true, true});
      auto params1 = std::make_shared<std::vector<RoutineFormalParameter>>();
      params1->push_back({"item_id", false, false, true, "INTEGER"});
      RoutineDefinition r1{"app", "public", "calc_price", 1, 1, false, false, ValueType::Decimal,
                           RoutineKind::Scalar, FunctionVolatility::Unknown, {}, {}, params1};
      auto params2 = std::make_shared<std::vector<RoutineFormalParameter>>();
      params2->push_back({"item_id", false, false, true, "INTEGER"});
      params2->push_back({"coupon", false, false, true, "VARCHAR"});
      RoutineDefinition r2{"app", "public", "calc_price", 2, 2, false, false, ValueType::Decimal,
                           RoutineKind::Scalar, FunctionVolatility::Unknown, {}, {}, params2};
      scCat.routines.push_back(r1);
      scCat.routines.push_back(r2);

      auto sigAt = [&](Dialect d, std::string sql) {
        const auto pos = sql.find('|');
        check(pos != std::string::npos, "missing signature test cursor");
        sql.erase(pos, 1);
        return sqlSignatureHelp(d, sql, pos, &scCat, {"app", "public", d});
      };

      const auto nested = sigAt(Dialect::PostgreSQL, "SELECT COALESCE(a, SUBSTR(b, |))");
      check(!nested.signatures.empty() && nested.signatures.front().label.rfind("SUBSTR(", 0) == 0 &&
                nested.activeParameter == 1,
            "nested call should resolve innermost SUBSTR parameter 1");

      const auto variadicClamp = sigAt(Dialect::PostgreSQL, "SELECT COALESCE(a, b, c, d, |)");
      check(!variadicClamp.signatures.empty() && variadicClamp.activeParameter == 1,
            "COALESCE variadic parameter index must clamp to variadic parameter");

      const auto overload = sigAt(Dialect::PostgreSQL, "SELECT calc_price(42, |)");
      check(overload.signatures.size() == 2 && overload.activeSignature == 1 && overload.activeParameter == 1,
            "catalog routine overload should select 2-arg signature at parameter 1");

      const auto insertExplicit = sigAt(Dialect::PostgreSQL,
                                        "INSERT INTO users (id, username) VALUES (1, 'a'), (2, |)");
      check(insertExplicit.signatures.size() == 1 &&
                insertExplicit.signatures.front().parameters.size() == 2 &&
                insertExplicit.signatures.front().parameters[1].label == "username" &&
                insertExplicit.signatures.front().parameters[1].type == "STRING" &&
                insertExplicit.activeParameter == 1,
            "explicit INSERT VALUES should highlight 2nd column 'username'");

      const auto insertImplicit = sigAt(Dialect::PostgreSQL, "INSERT INTO users VALUES (1, |)");
      check(insertImplicit.signatures.size() == 1 &&
                insertImplicit.signatures.front().parameters.size() == 3 &&
                insertImplicit.signatures.front().parameters[1].label == "username" &&
                insertImplicit.activeParameter == 1,
            "implicit INSERT VALUES should list all table columns in order");
    }
    {
      // Milestone 7C: Diagnostic severity defaults, Symbol inspection, Occurrences, and 5 Quick-Fixes.
      MemoryCatalog cat;
      TableDefinition users{"app", "public", "users",
                            {{"id", ValueType::Integer},
                             {"username", ValueType::String},
                             {"is_active", ValueType::Boolean}}};
      users.primaryKey = {"id"};
      users.primaryKeyKnown = true;
      cat.tables.push_back(users);
      TableDefinition orders{"app", "public", "orders",
                             {{"id", ValueType::Integer},
                              {"user_id", ValueType::Integer}}};
      orders.primaryKey = {"id"};
      orders.primaryKeyKnown = true;
      cat.tables.push_back(orders);
      const NameResolutionContext ctx{"app", "public", Dialect::PostgreSQL};

      auto applyEdits = [](std::string sql, const std::vector<TextEdit> &edits) {
        auto sorted = edits;
        std::sort(sorted.begin(), sorted.end(), [](const TextEdit &a, const TextEdit &b) {
          return a.range.begin != b.range.begin ? a.range.begin > b.range.begin : a.range.end > b.range.end;
        });
        for (const auto &e : sorted)
          sql.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
        return sql;
      };

      const std::string symSql =
          "WITH active AS (SELECT u.id FROM users u) SELECT a.id, COALESCE(a.id, 0) FROM active a";
      const auto symComp = compile(Dialect::PostgreSQL, symSql, {}, &cat, ctx);
      check(symComp && symComp->ok(), "symbol inspection query must compile");

      // Inspect CTE reference 'active' in FROM active a
      const auto cteUsePos = symSql.rfind("active");
      const auto cteSym = inspectSqlSymbol(Dialect::PostgreSQL, symSql, *symComp, &cat, ctx, cteUsePos);
      check(cteSym.kind == SqlSymbolKind::Cte && cteSym.canJumpToDefinition &&
                cteSym.definitionRange.begin == symSql.find("active"),
            "CTE inspection must expose declaration jump range");

      // Inspect Alias 'u' inside u.id -> jumps to 'u' after users
      const auto aliasUsePos = symSql.find("u.id");
      const auto aliasSym = inspectSqlSymbol(Dialect::PostgreSQL, symSql, *symComp, &cat, ctx, aliasUsePos);
      check(aliasSym.kind == SqlSymbolKind::Alias && aliasSym.canJumpToDefinition &&
                aliasSym.definitionRange.begin == symSql.find("u)"),
            "Alias inspection must jump to alias declaration");

      // Inspect Column u.id and Function COALESCE and Table users
      const auto colSym = inspectSqlSymbol(Dialect::PostgreSQL, symSql, *symComp, &cat, ctx, symSql.find("id FROM"));
      check(colSym.kind == SqlSymbolKind::Column && colSym.detail.find("PK") != std::string::npos,
            "Column inspection must include PK marker");
      const auto tblSym = inspectSqlSymbol(Dialect::PostgreSQL, symSql, *symComp, &cat, ctx, symSql.find("users u"));
      check(tblSym.kind == SqlSymbolKind::Table && tblSym.qualifiedName == "users",
            "Table inspection must identify table");
      const auto fnSym = inspectSqlSymbol(Dialect::PostgreSQL, symSql, *symComp, &cat, ctx, symSql.find("COALESCE"));
      check(fnSym.kind == SqlSymbolKind::Function && fnSym.name == "COALESCE",
            "Function inspection must identify function");

      const auto cteOcc = collectSymbolOccurrences(Dialect::PostgreSQL, symSql, *symComp, cteUsePos);
      check(cteOcc.size() >= 2, "CTE occurrences must find both declaration and usage");
      const auto aliasOcc = collectSymbolOccurrences(Dialect::PostgreSQL, symSql, *symComp, aliasUsePos);
      check(aliasOcc.size() >= 2, "Alias occurrences must find both declaration and qualifier usage");

      // Quick-Fix 1: Did-you-mean column
      const std::string typoSql = "SELECT usernam FROM users";
      const auto typoComp = compile(Dialect::PostgreSQL, typoSql, {}, &cat, ctx);
      const auto typoFixes = computeSqlQuickFixes(Dialect::PostgreSQL, typoSql, *typoComp, &cat, ctx);
      check(!typoFixes.empty() && typoFixes.front().id == "fix.did_you_mean",
            "Did-you-mean quick fix should trigger for 'usernam'");
      const auto fixedTypoSql = applyEdits(typoSql, typoFixes.front().edits);
      const auto recheckTypo = compile(Dialect::PostgreSQL, fixedTypoSql, {}, &cat, ctx);
      check(recheckTypo && recheckTypo->ok(), "Did-you-mean quick fix result must compile");

      // Quick-Fix 2: Ambiguous column qualify
      const std::string ambSql = "SELECT id FROM users u JOIN orders o ON u.id = o.user_id";
      const auto ambComp = compile(Dialect::PostgreSQL, ambSql, {}, &cat, ctx);
      const auto ambFixes = computeSqlQuickFixes(Dialect::PostgreSQL, ambSql, *ambComp, &cat, ctx);
      check(ambFixes.size() >= 2 && ambFixes.front().id == "fix.qualify_column",
            "AmbiguousColumn quick fix must propose relation qualifiers");
      const auto recheckAmb = compile(Dialect::PostgreSQL, applyEdits(ambSql, ambFixes.front().edits), {}, &cat, ctx);
      check(recheckAmb && recheckAmb->ok(), "Qualify ambiguous column quick fix must compile");

      // Quick-Fix 3: SELECT * expand
      const std::string starSql = "SELECT * FROM users";
      const auto starComp = compile(Dialect::PostgreSQL, starSql, {}, &cat, ctx);
      const auto starFixes = computeSqlQuickFixes(Dialect::PostgreSQL, starSql, *starComp, &cat, ctx, starSql.find('*'));
      check(!starFixes.empty() && starFixes.front().id == "fix.expand_star",
            "SELECT * quick fix must expand explicit columns");
      const auto expandedSql = applyEdits(starSql, starFixes.front().edits);
      check(expandedSql == "SELECT id, username, is_active FROM users",
            "SELECT * expansion mismatch: " + expandedSql);

      // Quick-Fix 4: Missing GROUP BY column
      const std::string gbSql = "SELECT is_active, COUNT(*) FROM users";
      const auto gbComp = compile(Dialect::PostgreSQL, gbSql, {}, &cat, ctx);
      const auto gbFixes = computeSqlQuickFixes(Dialect::PostgreSQL, gbSql, *gbComp, &cat, ctx);
      check(!gbFixes.empty() && gbFixes.front().id == "fix.add_group_by",
            "Missing GROUP BY quick fix should trigger");
      const auto recheckGb = compile(Dialect::PostgreSQL, applyEdits(gbSql, gbFixes.front().edits), {}, &cat, ctx);
      check(recheckGb && recheckGb->ok(), "Added GROUP BY quick fix must compile cleanly");

      // Quick-Fix 5: Duplicate alias rename
      const std::string dupSql = "SELECT a.id FROM users a JOIN orders a ON a.id = a.user_id";
      const auto dupComp = compile(Dialect::PostgreSQL, dupSql, {}, &cat, ctx);
      const auto dupFixes = computeSqlQuickFixes(Dialect::PostgreSQL, dupSql, *dupComp, &cat, ctx);
      check(!dupFixes.empty() && dupFixes.front().id == "fix.rename_duplicate_alias",
            "DuplicateAlias quick fix must propose alias_2 rename");
      check(applyEdits(dupSql, dupFixes.front().edits).find("a_2") != std::string::npos,
            "Duplicate alias quick fix should insert a_2");
    }
    // IncrementalCompileCache + JSON arrow operator + generic StructuredSqlType::Row completion
    {
      IncrementalCompileCache cache(16, 1024 * 1024);
      const std::string q1 = "SELECT id, name FROM users";
      const std::string q2 = "SELECT id FROM orders";
      auto c1 = cache.compileStatement(Dialect::PostgreSQL, q1, {}, &c, {"app", "public"}, 1);
      auto c1Hit = cache.compileStatement(Dialect::PostgreSQL, q1, {}, &c, {"app", "public"}, 1);
      check(c1 == c1Hit && c1->ok(), "IncrementalCompileCache must return cached Compilation pointer on repeat");
      auto st = cache.stats();
      check(st.hits == 1 && st.misses == 1, "IncrementalCompileCache hit/miss counts mismatch");
      auto c2 = cache.compileStatement(Dialect::PostgreSQL, q2, {}, &c, {"app", "public"}, 1);
      check(c2 && c2->ok() && cache.stats().misses == 2, "Edited statement must compile fresh");
      cache.invalidateCatalog(2);
      check(cache.stats().entries == 0, "invalidateCatalog must evict old catalogTag entries");
      LanguageOptions cancelOpts;
      cancelOpts.shouldStop = [] { return true; };
      auto cCancelled = cache.compileStatement(Dialect::PostgreSQL, q1, cancelOpts, &c, {"app", "public"}, 2);
      check(cCancelled && cache.stats().entries == 0, "Cancelled compilation must not be cached");

      // Statement-level targeted dependency invalidation (invalidateObjects / invalidateSchema)
      cache.clear();
      const std::string qUsers = "SELECT id, name FROM users";
      const std::string qOrders = "SELECT id FROM orders";
      const std::string qSales = "SELECT id FROM sales.invoices";
      auto u1 = cache.compileStatement(Dialect::PostgreSQL, qUsers, {}, &c, {"app", "public"}, 10);
      auto o1 = cache.compileStatement(Dialect::PostgreSQL, qOrders, {}, &c, {"app", "public"}, 10);
      auto s1 = cache.compileStatement(Dialect::PostgreSQL, qSales, {}, &c, {"app", "public"}, 10);
      check(u1 && o1 && s1, "Targeted invalidation statements must compile");
      const auto depsUsers = extractStatementDependencies(*u1);
      check(depsUsers.tables.count("users") == 1 && depsUsers.tables.count("orders") == 0,
            "extractStatementDependencies must record referenced table without unrelated tables");
      const std::size_t evictedOrders = cache.invalidateObjects({"orders"});
      check(evictedOrders == 1 && cache.stats().targetedInvalidations == 1 && cache.stats().entries == 2,
            "invalidateObjects must evict only matching statements");
      auto u1Hit = cache.compileStatement(Dialect::PostgreSQL, qUsers, {}, &c, {"app", "public"}, 10);
      check(u1Hit == u1, "Unaffected cached statement must remain valid after invalidateObjects");
      const auto missesBeforeOrders = cache.stats().misses;
      auto o2 = cache.compileStatement(Dialect::PostgreSQL, qOrders, {}, &c, {"app", "public"}, 10);
      check(o2 && cache.stats().misses == missesBeforeOrders + 1,
            "Evicted orders statement must recompile after invalidateObjects");
      const std::size_t evictedSales = cache.invalidateSchema("sales");
      check(evictedSales == 1, "invalidateSchema must evict schema-qualified statement");
      auto u1AfterSchema = cache.compileStatement(Dialect::PostgreSQL, qUsers, {}, &c, {"app", "public"}, 10);
      check(u1AfterSchema == u1, "Public schema statement must survive sales schema invalidation");

      MemoryCatalog richCat;
      SqlType addrStruct{TypeFamily::Unknown, Nullability::Nullable};
      addrStruct.structured = std::make_shared<StructuredSqlType>(StructuredSqlType{
          StructuredTypeKind::Row,
          {"city", "postal_code"},
          {SqlType{TypeFamily::VarCharacter, Nullability::Nullable},
           SqlType{TypeFamily::VarCharacter, Nullability::Nullable}}});
      SqlType payloadStruct{TypeFamily::Unknown, Nullability::Nullable};
      payloadStruct.structured = std::make_shared<StructuredSqlType>(StructuredSqlType{
          StructuredTypeKind::Row,
          {"address", "user"},
          {addrStruct, SqlType{TypeFamily::VarCharacter, Nullability::Nullable}}});
      SqlType profileRow{TypeFamily::Unknown, Nullability::Nullable};
      profileRow.structured = std::make_shared<StructuredSqlType>(StructuredSqlType{
          StructuredTypeKind::Row,
          {"address", "display_name"},
          {addrStruct, SqlType{TypeFamily::VarCharacter, Nullability::Nullable}}});
      richCat.tables.push_back({
          "app", "public", "events",
          {{"id", ValueType::Integer},
           {"payload", ValueType::Unknown, std::make_shared<SqlType>(payloadStruct)},
           {"raw_json", ValueType::Unknown},
           {"profile", ValueType::Unknown, std::make_shared<SqlType>(profileRow)}},
          true, true});
      const NameResolutionContext pgCtx{"app", "public", Dialect::PostgreSQL};
      auto hasLabel = [](const CompletionResult &cr, const std::string &lbl) {
        return std::any_of(cr.items.begin(), cr.items.end(),
                           [&](const CompletionItem &it) { return it.label == lbl; });
      };

      // JSON structured top-level and nested key completion
      const std::string j1 = "SELECT payload-> FROM events";
      auto jr1 = completeSql(Dialect::PostgreSQL, j1, j1.find("->") + 2, &richCat, pgCtx);
      check(hasLabel(jr1, "address") && hasLabel(jr1, "user"),
            "Structured JSON -> must suggest top-level JSON keys");
      const auto addrItem = std::find_if(jr1.items.begin(), jr1.items.end(),
          [](const CompletionItem &it) { return it.label == "address"; });
      check(addrItem != jr1.items.end() && addrItem->insertText == "'address'",
            "JSON arrow completion insertText should quote key");

      const std::string j2 = "SELECT payload->'address'->>'c FROM events";
      auto jr2 = completeSql(Dialect::PostgreSQL, j2, j2.find("->>'c") + 5, &richCat, pgCtx);
      check(hasLabel(jr2, "city") && jr2.items.front().insertText == "'city'",
            "Nested JSON ->'address'->>'c must suggest 'city'");

      // Script-harvested JSON key completion on unstructured JSON column
      const std::string j3 = "SELECT raw_json-> FROM events WHERE raw_json->>'event_type' = 'click'";
      auto jr3 = completeSql(Dialect::PostgreSQL, j3, j3.find("->") + 2, &richCat, pgCtx);
      check(hasLabel(jr3, "event_type"),
            "JSON completion must also harvest keys referenced in the same script");

      // Generic StructuredSqlType::Row dotted nested field completion
      const std::string r1 = "SELECT e.profile.address. FROM events e";
      auto rr1 = completeSql(Dialect::PostgreSQL, r1, r1.find("address.") + 8, &richCat, pgCtx);
      check(hasLabel(rr1, "city") && hasLabel(rr1, "postal_code"),
            "Generic StructuredSqlType::Row dotted path must complete nested fields on PostgreSQL");

      // Phase 16A: Expected-token-driven keyword ranking in completion
      auto itemIndex = [](const CompletionResult &cr, const std::string &lbl) -> int {
        for (std::size_t i = 0; i < cr.items.size(); ++i) {
          if (cr.items[i].label == lbl)
            return static_cast<int>(i);
        }
        return -1;
      };
      const std::string ek1 = "SELECT id FROM events W";
      auto ekr1 = completeSql(Dialect::PostgreSQL, ek1, ek1.size(), &richCat, pgCtx);
      const int whereIdx = itemIndex(ekr1, "WHERE");
      const int whileIdx = itemIndex(ekr1, "WHILE");
      check(whereIdx >= 0 && (whileIdx < 0 || whereIdx < whileIdx),
            "Expected WHERE must rank ahead of static WHILE after FROM table");

      const std::string ek2 = "SELECT id FROM events ";
      CompletionOptions manualOpts;
      manualOpts.automatic = false;
      auto ekr2 = completeSql(Dialect::PostgreSQL, ek2, ek2.size(), &richCat, pgCtx, manualOpts);
      const int whereIdx2 = itemIndex(ekr2, "WHERE");
      const int createIdx2 = itemIndex(ekr2, "CREATE");
      check(whereIdx2 >= 0 && itemIndex(ekr2, "ORDER BY") >= 0 &&
                itemIndex(ekr2, "GROUP BY") >= 0 && itemIndex(ekr2, "LIMIT") >= 0,
            "Clause keywords must appear after FROM table");
      check(createIdx2 < 0 || whereIdx2 < createIdx2,
            "Expected clause keyword WHERE must outrank CREATE");

      const std::string ek3 = "SELECT id FROM events GROUP BY id H";
      auto ekr3 = completeSql(Dialect::PostgreSQL, ek3, ek3.size(), &richCat, pgCtx);
      check(itemIndex(ekr3, "HAVING") >= 0,
            "Expected HAVING must appear after GROUP BY key");
    }
    // Predicate operator and string LIKE '%%' / "%%" completion tests
    {
      MemoryCatalog likeCat;
      likeCat.tables.push_back({
          "app",
          "public",
          "customers",
          {{"customer_id", ValueType::Integer},
           {"full_name", ValueType::String},
           {"email", ValueType::String},
           {"city", ValueType::String},
           {"created_at", ValueType::Unknown, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp, Nullability::Nullable})}},
          true,
          true});
      likeCat.tables.push_back({
          "app",
          "public",
          "CUSTOMERS",
          {{"CUSTOMER_ID", ValueType::Integer},
           {"FULL_NAME", ValueType::String},
           {"EMAIL", ValueType::String},
           {"CITY", ValueType::String},
           {"CREATED_AT", ValueType::Unknown, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp, Nullability::Nullable})}},
          true,
          true});

      // 1. User scenario: cursor between EMAIL and '%a%' suggests LIKE (without extra '%%')
      const std::string q1 =
          "select CUSTOMER_ID, FULL_NAME, EMAIL, CITY, CREATED_AT from CUSTOMERS WHERE EMAIL   '%a%'";
      const auto pos1 = q1.find("EMAIL   ") + 7;
      const auto r1 = completeSql(Dialect::PostgreSQL, q1, pos1, &likeCat, {"app", "public", Dialect::PostgreSQL});
      const auto *likeBetween = find(r1, "LIKE", CompletionKind::Keyword);
      check(likeBetween && likeBetween->insertText == "LIKE" && !find(r1, "CUSTOMER_ID", CompletionKind::Column),
            "WHERE EMAIL | '%a%' must suggest LIKE keyword without duplicate '%%' or unrelated columns");

      // 1b. Partial prefix before existing literal: WHERE EMAIL li| '%a%'
      const std::string q1b = "SELECT EMAIL FROM CUSTOMERS WHERE EMAIL li '%a%'";
      const auto r1b = completeSql(Dialect::PostgreSQL, q1b, q1b.find("li ") + 2, &likeCat, {"app", "public", Dialect::PostgreSQL});
      const auto *likePrefixBetween = find(r1b, "LIKE", CompletionKind::Keyword);
      check(likePrefixBetween && likePrefixBetween->insertText == "LIKE",
            "WHERE EMAIL li| '%a%' must replace li with LIKE");

      // 2. String column with no trailing literal -> LIKE '%%' snippet with cursor between %%
      const std::string q2 = "SELECT CUSTOMER_ID, EMAIL FROM CUSTOMERS WHERE EMAIL ";
      const auto r2 = completeSql(Dialect::PostgreSQL, q2, q2.size(), &likeCat, {"app", "public", Dialect::PostgreSQL});
      const auto *likePg = find(r2, "LIKE", CompletionKind::Snippet);
      check(likePg && likePg->insertText == "LIKE '%%'" && likePg->cursor == 7,
            "PostgreSQL string column LIKE must expand to LIKE '%%' with cursor between %%");
      const auto *ilikePg = find(r2, "ILIKE", CompletionKind::Snippet);
      check(ilikePg && ilikePg->insertText == "ILIKE '%%'" && ilikePg->cursor == 8,
            "PostgreSQL string column ILIKE must expand to ILIKE '%%' with cursor between %%");

      // 3. Access & CouchbaseSql use double quotes "%%" for string literals
      const auto rAccess = completeSql(Dialect::Access, q2, q2.size(), &likeCat, {"app", "public", Dialect::Access});
      const auto *likeAccess = find(rAccess, "LIKE", CompletionKind::Snippet);
      check(likeAccess && likeAccess->insertText == "LIKE \"%%\"" && likeAccess->cursor == 7,
            "Access string column LIKE must expand to LIKE \"%%\" with cursor between %%");
      const auto rCouch = completeSql(Dialect::CouchbaseSql, q2, q2.size(), &likeCat, {"app", "public", Dialect::CouchbaseSql});
      const auto *likeCouch = find(rCouch, "LIKE", CompletionKind::Snippet);
      check(likeCouch && likeCouch->insertText == "LIKE \"%%\"" && likeCouch->cursor == 7,
            "CouchbaseSql string column LIKE must expand to LIKE \"%%\" with cursor between %%");

      // 4. Lowercase keywordCase respects casing in snippet
      CompletionOptions lowerOpts;
      lowerOpts.keywordCase = KeywordCase::Lower;
      const auto rLower = completeSql(Dialect::MySQL, q2, q2.size(), &likeCat, {"app", "public", Dialect::MySQL}, lowerOpts);
      const auto *likeLower = find(rLower, "LIKE", CompletionKind::Snippet);
      check(likeLower && likeLower->insertText == "like '%%'" && likeLower->cursor == 7 &&
                !find(rLower, "ILIKE", CompletionKind::Snippet),
            "MySQL lower keywordCase LIKE must expand to like '%%' and not offer ILIKE");

      // 5. Numeric column offers = / IN / BETWEEN before LIKE keyword without '%%'
      const std::string qInt = "SELECT * FROM CUSTOMERS WHERE CUSTOMER_ID ";
      const auto rInt = completeSql(Dialect::PostgreSQL, qInt, qInt.size(), &likeCat, {"app", "public", Dialect::PostgreSQL});
      check(!find(rInt, "LIKE", CompletionKind::Snippet) && find(rInt, "LIKE", CompletionKind::Keyword) &&
                find(rInt, "=", CompletionKind::Keyword) && !rInt.items.empty() && rInt.items.front().label == "=",
            "Integer column must prioritize = over LIKE and not append '%%'");

      // 6. String function RHS/LHS: WHERE LOWER(EMAIL) |
      const std::string qFn = "SELECT * FROM CUSTOMERS WHERE LOWER(EMAIL) ";
      const auto rFn = completeSql(Dialect::PostgreSQL, qFn, qFn.size(), &likeCat, {"app", "public", Dialect::PostgreSQL});
      const auto *likeFn = find(rFn, "LIKE", CompletionKind::Snippet);
      check(likeFn && likeFn->insertText == "LIKE '%%'" && likeFn->cursor == 7,
            "LOWER(EMAIL) must trigger string LIKE '%%' completion");

      // 7. Compound predicate AND / HAVING / UPDATE WHERE / CASE WHEN
      const std::string qCompound = "SELECT CITY, COUNT(*) FROM CUSTOMERS WHERE CUSTOMER_ID = 1 AND EMAIL ";
      const auto rComp = completeSql(Dialect::MySQL, qCompound, qCompound.size(), &likeCat, {"app", "public", Dialect::MySQL});
      check(find(rComp, "LIKE", CompletionKind::Snippet) != nullptr,
            "Compound AND string column must suggest LIKE '%%'");
      const std::string qNot = "UPDATE CUSTOMERS SET CITY = 'x' WHERE EMAIL NOT ";
      const auto rNot = completeSql(Dialect::PostgreSQL, qNot, qNot.size(), &likeCat, {"app", "public", Dialect::PostgreSQL});
      check(find(rNot, "LIKE", CompletionKind::Snippet) != nullptr && find(rNot, "IN", CompletionKind::Snippet) != nullptr,
            "UPDATE WHERE EMAIL NOT | must suggest LIKE '%%' and IN ()");
      const std::string qCase = "SELECT CASE WHEN EMAIL  FROM CUSTOMERS";
      const auto rCase = completeSql(Dialect::SQLite, qCase, qCase.find("EMAIL ") + 6, &likeCat, {"app", "public", Dialect::SQLite});
      check(find(rCase, "LIKE", CompletionKind::Snippet) != nullptr,
            "CASE WHEN EMAIL | must suggest LIKE '%%'");

      // 8. Completed predicate returns to AND / OR / ORDER BY, not predicate operators
      const std::string qDone = "SELECT * FROM CUSTOMERS WHERE EMAIL LIKE '%a%' ";
      const auto rDone = completeSql(Dialect::PostgreSQL, qDone, qDone.size(), &likeCat, {"app", "public", Dialect::PostgreSQL});
      check(find(rDone, "AND", CompletionKind::Keyword) && !find(rDone, "LIKE", CompletionKind::Snippet),
            "Completed LIKE predicate must suggest AND/OR instead of repeating LIKE");
    }
    // Smart fullwidth Chinese semicolon (；) conversion checks
    {
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM customers WHERE email LIKE '%a%'"),
            "complete SELECT statement must convert trailing fullwidth semicolon");
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM 用户表"),
            "SELECT with UTF-8 identifier must convert trailing fullwidth semicolon");
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT 1 /* 注释 */"),
            "SELECT with trailing block comment must convert trailing fullwidth semicolon");
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "-- 注释\nSELECT 1"),
            "SELECT preceded by line comment must convert trailing fullwidth semicolon");
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT 1;\nSELECT 2"),
            "second statement after semicolon must convert trailing fullwidth semicolon");
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM users WHERE name = '张三'"),
            "SELECT ending with closed string literal must convert");
      check(shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, R"(SELECT * FROM users WHERE name = '张三\')"),
            "PostgreSQL ordinary string literal ends at single-quote after backslash");
      check(shouldConvertFullwidthSemicolon(Dialect::MySQL, "CREATE PROCEDURE p() BEGIN SELECT 1"),
            "MySQL inner statement ending inside CREATE PROCEDURE block must convert");

      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM users WHERE name = '张三"),
            "unclosed string literal must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM users WHERE name = '张三''"),
            "escaped single quote inside string must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::MySQL, R"(SELECT * FROM users WHERE name = '张三\')"),
            "MySQL backslash-escaped quote keeps string open and must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, R"(SELECT * FROM users WHERE name = E'张三\')"),
            "PostgreSQL E-string backslash-escaped quote must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM customers WHERE email LIKE '%测试"),
            "cursor inside LIKE pattern string must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT 1 -- 注释"),
            "single-line comment must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::MySQL, "SELECT 1 # 注释"),
            "MySQL hash comment must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT 1 /* 注释"),
            "unclosed block comment must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, R"(SELECT "中文)"),
            "unclosed double-quoted identifier must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::MySQL, "SELECT `中文"),
            "unclosed backtick identifier must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::SQLServer, "SELECT [中文"),
            "unclosed bracket identifier must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT $$中文"),
            "unclosed dollar-quoted string must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, ""),
            "empty input must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "   \n  "),
            "whitespace-only input must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "-- 仅注释"),
            "comment-only input must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT 1;"),
            "immediately after existing semicolon must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM users WHERE"),
            "incomplete WHERE clause must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "SELECT * FROM (SELECT 1"),
            "unclosed parenthesis must keep fullwidth semicolon");
      check(!shouldConvertFullwidthSemicolon(Dialect::PostgreSQL, "待办：检查用户"),
            "free-form Chinese prose must keep fullwidth semicolon");

      // Generalized fullwidth punctuation conversion checks
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT a", "，") == ',',
            "comma after SQL projection column must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT COUNT", "（") == '(',
            "opening paren after SQL function must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT COUNT(*", "）") == ')',
            "closing paren with open paren must convert");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT 1", "）").has_value(),
            "unbalanced closing paren must not convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE a ", "＝") == '=',
            "fullwidth equals in WHERE must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE a !", "＝") == '=',
            "merged != comparison operator must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE a ", "＜") == '<',
            "fullwidth < must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE a <", "＞") == '>',
            "merged <> inequality must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT col", "：") == ':',
            "adjacent colon for :: cast must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT col:", "：") == ':',
            "second colon of :: cast must convert");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE id = ", "：") == ':',
            "colon after = for bind param must convert");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT '你好", "，").has_value(),
            "fullwidth comma inside string must stay fullwidth");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT 1 -- 注释", "，").has_value(),
            "fullwidth comma inside comment must stay fullwidth");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "待办：检查用户", "，").has_value(),
            "Chinese prose comma must stay fullwidth");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "待办：更新", "（").has_value(),
            "Chinese prose paren must stay fullwidth");
    }
    // Pasted fullwidth punctuation Quick Fix checks
    {
      const std::string pasted =
          "SELECT a， b FROM t WHERE name ＝ ‘你好，世界’ AND tag = '保持，；原样' -- 注释，；\n；";
      auto comp = compile(Dialect::PostgreSQL, pasted, {}, nullptr, {});
      check(comp != nullptr, "compile pasted SQL failed");
      const auto fixes = computeSqlQuickFixes(Dialect::PostgreSQL, pasted, *comp, nullptr, {});
      const auto it = std::find_if(fixes.begin(), fixes.end(), [](const QuickFix &f) {
        return f.id == "fix.replace_fullwidth_punctuation";
      });
      check(it != fixes.end(), "missing fix.replace_fullwidth_punctuation quick fix");
      std::string patched = pasted;
      auto edits = it->edits;
      std::sort(edits.begin(), edits.end(), [](const TextEdit &a, const TextEdit &b) {
        return a.range.begin > b.range.begin;
      });
      for (const auto &e : edits)
        patched.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
      check(patched == "SELECT a, b FROM t WHERE name = '你好，世界' AND tag = '保持，；原样' -- 注释，；\n;",
            "Quick Fix must convert code punctuation and curved quotes while keeping inner string/comment punctuation");
    }
    // LIKE RHS '%%' completion and Temporal / Boolean / JSON predicate priority checks
    {
      MemoryCatalog typedCat;
      SqlType jsonbType;
      jsonbType.opaqueName = {"pg_catalog", "jsonb"};
      typedCat.tables.push_back({
          "app",
          "public",
          "events",
          {{"id", ValueType::Integer},
           {"email", ValueType::String},
           {"created_at", ValueType::Unknown, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp, Nullability::Nullable})},
           {"birth_date", ValueType::Unknown, std::make_shared<SqlType>(SqlType{TypeFamily::Date, Nullability::Nullable})},
           {"is_active", ValueType::Boolean},
           {"payload", ValueType::Unknown, std::make_shared<SqlType>(jsonbType)}},
          true,
          true});

      // 1. Typing 'LIKE ' (space after manually typed LIKE) triggers '%%' / "%%" snippet
      const std::string qLikePg = "SELECT * FROM events WHERE email LIKE ";
      const auto rLikePg = completeSql(Dialect::PostgreSQL, qLikePg, qLikePg.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      const auto *rhsPg = find(rLikePg, "'%%'", CompletionKind::Snippet);
      check(rhsPg && rhsPg->insertText == "'%%'" && rhsPg->cursor == 2,
            "PostgreSQL LIKE | must suggest '%%' snippet with cursor between %%");

      const std::string qLikeAcc = "SELECT * FROM events WHERE email LIKE ";
      const auto rLikeAcc = completeSql(Dialect::Access, qLikeAcc, qLikeAcc.size(), &typedCat, {"app", "public", Dialect::Access});
      const auto *rhsAcc = find(rLikeAcc, "\"%%\"", CompletionKind::Snippet);
      check(rhsAcc && rhsAcc->insertText == "\"%%\"" && rhsAcc->cursor == 2,
            "Access LIKE | must suggest \"%%\" snippet with cursor between %%");

      const std::string qLikeExisting = "SELECT * FROM events WHERE email LIKE '%a%'";
      const auto rLikeExisting = completeSql(Dialect::PostgreSQL, qLikeExisting, qLikeExisting.find("LIKE ") + 5,
                                             &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!find(rLikeExisting, "'%%'", CompletionKind::Snippet),
            "LIKE | '%a%' must not suggest duplicate '%%'");

      // 2. Temporal column prioritizes >=, <=, BETWEEN and offers >= CURRENT_DATE / CURRENT_TIMESTAMP
      const std::string qTs = "SELECT * FROM events WHERE created_at ";
      const auto rTs = completeSql(Dialect::PostgreSQL, qTs, qTs.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!rTs.items.empty() && rTs.items.front().label == ">=" &&
                find(rTs, ">= CURRENT_TIMESTAMP", CompletionKind::Snippet) != nullptr &&
                find(rTs, "BETWEEN", CompletionKind::Snippet) != nullptr,
            "Timestamp column must prioritize >= and offer >= CURRENT_TIMESTAMP and BETWEEN");

      const std::string qDt = "SELECT * FROM events WHERE birth_date ";
      const auto rDt = completeSql(Dialect::PostgreSQL, qDt, qDt.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(find(rDt, ">= CURRENT_DATE", CompletionKind::Snippet) != nullptr,
            "Date column must offer >= CURRENT_DATE");

      // 3. Boolean column prioritizes IS TRUE / IS FALSE / IS NULL
      const std::string qBool = "SELECT * FROM events WHERE is_active ";
      const auto rBool = completeSql(Dialect::PostgreSQL, qBool, qBool.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!rBool.items.empty() && rBool.items.front().label == "IS TRUE" &&
                find(rBool, "IS FALSE", CompletionKind::Keyword) != nullptr,
            "Boolean column must prioritize IS TRUE and IS FALSE");

      // 4. PostgreSQL JSONB column prioritizes ->>, ->, @>, ?
      const std::string qJson = "SELECT * FROM events WHERE payload ";
      const auto rJson = completeSql(Dialect::PostgreSQL, qJson, qJson.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!rJson.items.empty() && rJson.items.front().label == "->>" &&
                find(rJson, "->", CompletionKind::Keyword) != nullptr &&
                find(rJson, "@>", CompletionKind::Keyword) != nullptr &&
                find(rJson, "?", CompletionKind::Keyword) != nullptr,
            "PostgreSQL JSONB column must prioritize ->>, ->, @>, ?");

      // 5. UPDATE SET right-hand value type hint (boolean column)
      const std::string qUpd = "UPDATE events SET is_active = ";
      const auto rUpd = completeSql(Dialect::PostgreSQL, qUpd, qUpd.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(find(rUpd, "TRUE", CompletionKind::Keyword) != nullptr &&
                find(rUpd, "FALSE", CompletionKind::Keyword) != nullptr,
            "UPDATE SET boolean_col = | must suggest TRUE/FALSE");

      // 6. INSERT VALUES signature help (explicit columns, multi-row, and implicit table columns)
      const std::string sIns1 = "INSERT INTO events (email, is_active) VALUES ('a', ";
      const auto sh1 = sqlSignatureHelp(Dialect::PostgreSQL, sIns1, sIns1.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!sh1.signatures.empty() && sh1.activeParameter == 1 &&
                sh1.signatures.front().parameters.size() == 2 &&
                sh1.signatures.front().parameters[1].label == "is_active",
            "INSERT INTO ... (email, is_active) VALUES ('a', |) must highlight parameter 1 (is_active)");

      const std::string sInsMulti = "INSERT INTO events (id, email) VALUES (1, 'a'), (2, ";
      const auto shMulti = sqlSignatureHelp(Dialect::PostgreSQL, sInsMulti, sInsMulti.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!shMulti.signatures.empty() && shMulti.activeParameter == 1 &&
                shMulti.signatures.front().parameters[1].label == "email",
            "Multi-row INSERT VALUES (...), (2, |) must track active parameter");

      const std::string sInsAll = "INSERT INTO events VALUES (";
      const auto shAll = sqlSignatureHelp(Dialect::PostgreSQL, sInsAll, sInsAll.size(), &typedCat, {"app", "public", Dialect::PostgreSQL});
      check(!shAll.signatures.empty() && shAll.activeParameter == 0 &&
                shAll.signatures.front().parameters.size() == 6 &&
                shAll.signatures.front().parameters.front().label == "id",
            "Column-list-less INSERT VALUES (|) must list all catalog table columns");
    }
    // Phase 19A/19C: Curved quotes, opaque token guard, and AST structural selection
    {
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE name = ", "‘") == '\'',
            "opening curved single quote after = must convert to '");
      check(convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE name = '你好", "’") == '\'',
            "closing curved single quote for open string must convert to '");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT * FROM t WHERE name = '他说：“你好", "”").has_value(),
            "curved double quote inside single-quoted string must remain fullwidth");
      check(!convertFullwidthSqlPunctuation(Dialect::PostgreSQL, "SELECT 1 -- 注释", "‘").has_value(),
            "curved quote inside SQL comment must remain fullwidth");

      check(isInsideSqlOpaqueToken(Dialect::PostgreSQL, "SELECT '你好"),
            "open single-quoted string must report opaque token");
      check(isInsideSqlOpaqueToken(Dialect::PostgreSQL, "SELECT 1 -- 注释"),
            "line comment must report opaque token");
      check(isInsideSqlOpaqueToken(Dialect::PostgreSQL, "SELECT /* comment"),
            "block comment must report opaque token");
      check(!isInsideSqlOpaqueToken(Dialect::PostgreSQL, "SELECT '你好' AND "),
            "SQL code after closed string must not report opaque token");

      const std::string astSql = "SELECT id, email FROM events WHERE email LIKE '%测试%' AND id = 1;";
      const std::size_t emailPos = astSql.find("LIKE") - 2; // inside trailing part of WHERE email
      const auto chain = computeAstSelectionChain(Dialect::PostgreSQL, astSql, {emailPos, emailPos});
      check(!chain.empty(), "AST selection chain must not be empty");
      auto sliceStr = [&](SourceRange sr) { return astSql.substr(sr.begin, sr.end - sr.begin); };
      bool sawEmail = false, sawLike = false, sawAnd = false, sawStmt = false;
      for (const auto &sr : chain) {
        const auto s = sliceStr(sr);
        if (s == "email") sawEmail = true;
        if (s == "email LIKE '%测试%'") sawLike = true;
        if (s == "email LIKE '%测试%' AND id = 1") sawAnd = true;
        if (s == astSql) sawStmt = true;
      }
      check(sawEmail && sawLike && sawAnd && sawStmt,
            "AST selection chain must expand email -> LIKE expr -> AND expr -> full statement");
    }
    // Phase 20B: AST refactoring quick fixes (extract subquery to CTE, IN/NOT IN -> OR/AND)
    {
      auto applyQuickFix = [](std::string sql, const std::vector<TextEdit> &edits) {
        auto sorted = edits;
        std::sort(sorted.begin(), sorted.end(), [](const TextEdit &a, const TextEdit &b) {
          return a.range.begin != b.range.begin ? a.range.begin > b.range.begin : a.range.end > b.range.end;
        });
        for (const auto &e : sorted)
          sql.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
        return sql;
      };

      const std::string subSql = "SELECT s.id FROM (SELECT id FROM users WHERE id > 0) AS s";
      auto subComp = compile(pg, subSql, {}, &c, {"app", "public", pg});
      check(subComp && subComp->ok(), "subquery refactoring input failed to compile");
      const auto subFixes = computeSqlQuickFixes(pg, subSql, *subComp, &c, {"app", "public", pg},
                                                 subSql.find("FROM users"));
      const auto subIt = std::find_if(subFixes.begin(), subFixes.end(), [](const QuickFix &f) {
        return f.id == "fix.extract_subquery_to_cte";
      });
      check(subIt != subFixes.end(), "missing fix.extract_subquery_to_cte");
      const std::string subOut = applyQuickFix(subSql, subIt->edits);
      const auto subRecomp = compile(pg, subOut, {}, &c, {"app", "public", pg});
      check(subRecomp && subRecomp->ok() && subOut.find("WITH s AS (") == 0,
            "extracted CTE query must compile cleanly, got: " + subOut);

      const std::string withSubSql =
          "WITH base AS (SELECT id FROM users) SELECT s.id FROM (SELECT id FROM base) s";
      auto withSubComp = compile(pg, withSubSql, {}, &c, {"app", "public", pg});
      check(withSubComp && withSubComp->ok(), "WITH+subquery refactoring input failed");
      const auto withSubFixes = computeSqlQuickFixes(pg, withSubSql, *withSubComp, &c, {"app", "public", pg},
                                                     withSubSql.find("FROM base"));
      const auto withSubIt = std::find_if(withSubFixes.begin(), withSubFixes.end(), [](const QuickFix &f) {
        return f.id == "fix.extract_subquery_to_cte";
      });
      check(withSubIt != withSubFixes.end(), "missing fix.extract_subquery_to_cte inside WITH query");
      const std::string withSubOut = applyQuickFix(withSubSql, withSubIt->edits);
      const auto withSubRecomp = compile(pg, withSubOut, {}, &c, {"app", "public", pg});
      check(withSubRecomp && withSubRecomp->ok(), "appended CTE query must compile, got: " + withSubOut);

      const std::string inSql = "SELECT id FROM users WHERE id IN (1, 2, 3)";
      auto inComp = compile(pg, inSql, {}, &c, {"app", "public", pg});
      const auto inFixes = computeSqlQuickFixes(pg, inSql, *inComp, &c, {"app", "public", pg},
                                                inSql.find("IN"));
      const auto inIt = std::find_if(inFixes.begin(), inFixes.end(), [](const QuickFix &f) {
        return f.id == "fix.in_list_to_or_chain";
      });
      check(inIt != inFixes.end(), "missing fix.in_list_to_or_chain");
      const std::string inOut = applyQuickFix(inSql, inIt->edits);
      check(inOut == "SELECT id FROM users WHERE (id = 1 OR id = 2 OR id = 3)",
            "IN -> OR rewrite mismatch: " + inOut);

      const std::string notInSql = "SELECT id FROM users WHERE id NOT IN (4, 5)";
      auto notInComp = compile(pg, notInSql, {}, &c, {"app", "public", pg});
      const auto notInFixes = computeSqlQuickFixes(pg, notInSql, *notInComp, &c, {"app", "public", pg},
                                                   notInSql.find("NOT IN"));
      const auto notInIt = std::find_if(notInFixes.begin(), notInFixes.end(), [](const QuickFix &f) {
        return f.id == "fix.in_list_to_or_chain";
      });
      check(notInIt != notInFixes.end(), "missing fix.in_list_to_or_chain for NOT IN");
      const std::string notInOut = applyQuickFix(notInSql, notInIt->edits);
      check(notInOut == "SELECT id FROM users WHERE (id <> 4 AND id <> 5)",
            "NOT IN -> AND rewrite mismatch: " + notInOut);
    }
    // Phase 22A & 22B: Procedural block variables/cursors + DuckDB/ClickHouse/Dameng/SQL:2023 depth
    {
      // PL/pgSQL DECLARE variable completion
      const std::string pgProc =
          "CREATE FUNCTION f() RETURNS TEXT LANGUAGE plpgsql AS $$ DECLARE v_email TEXT; BEGIN RETURN v_; END $$;";
      const auto rPgProc = completeSql(Dialect::PostgreSQL, pgProc, pgProc.find("RETURN v_") + 9,
                                       &c, {"app", "public", Dialect::PostgreSQL});
      expect(rPgProc, "v_email", CompletionKind::Variable);

      // Oracle PL/SQL local variable & FOR rec IN (...) cursor field completion
      const std::string oraBlock = "DECLARE v_total NUMBER; BEGIN SELECT v_ INTO v_total FROM dual; END;";
      const auto rOraVar = completeSql(Dialect::Oracle, oraBlock, oraBlock.find("SELECT v_") + 9,
                                       &c, {"APP", "PUBLIC", Dialect::Oracle});
      expect(rOraVar, "V_TOTAL", CompletionKind::Variable);

      MemoryCatalog oraCat;
      oraCat.tables.push_back({"APP", "PUBLIC", "USERS",
                               {{"ID", ValueType::Integer}, {"NAME", ValueType::String}}, true, true});
      const std::string oraCursor =
          "DECLARE v_out VARCHAR2(100); BEGIN FOR rec IN (SELECT id, name FROM users) LOOP v_out := rec.; END LOOP; END;";
      const auto rOraCur = completeSql(Dialect::Oracle, oraCursor, oraCursor.find("rec.") + 4,
                                       &oraCat, {"APP", "PUBLIC", Dialect::Oracle});
      expect(rOraCur, "NAME", CompletionKind::Column);

      // T-SQL local variable completion
      const std::string tsSql = "DECLARE @cnt INT; SELECT @c";
      expect(completeSql(Dialect::SQLServer, tsSql, tsSql.size(), &c, {"app", "dbo", Dialect::SQLServer}),
             "@cnt", CompletionKind::Variable);

      // MySQL stored procedure DECLARE variable completion
      const std::string myProc = "CREATE PROCEDURE p() BEGIN DECLARE v_cnt INT; SELECT v_; END";
      expect(completeSql(Dialect::MySQL, myProc, myProc.find("SELECT v_") + 9, &c, {"app", "public", Dialect::MySQL}),
             "v_cnt", CompletionKind::Variable);

      // DuckDB FROM-first column & LIKE '%%' completion
      CompletionOptions duckOpts;
      duckOpts.language.extension = SqlExtension::DuckDb;
      const std::string duckSel = "FROM users SELECT ";
      expect(completeSql(Dialect::PostgreSQL, duckSel, duckSel.size(), &c, {"app", "public", Dialect::PostgreSQL}, duckOpts),
             "name", CompletionKind::Column);
      const std::string duckWhere = "FROM users WHERE name ";
      const auto rDuckWhere = completeSql(Dialect::PostgreSQL, duckWhere, duckWhere.size(),
                                          &c, {"app", "public", Dialect::PostgreSQL}, duckOpts);
      const auto *duckLike = find(rDuckWhere, "LIKE", CompletionKind::Snippet);
      check(duckLike && duckLike->insertText == "LIKE '%%'" && duckLike->cursor == 7,
            "DuckDB FROM-first WHERE string col must suggest LIKE '%%'");

      // ClickHouse PREWHERE string column LIKE '%%' completion
      CompletionOptions chOpts;
      chOpts.language.extension = SqlExtension::ClickHouse;
      const std::string chPrewhere = "SELECT * FROM users PREWHERE name ";
      const auto rChPre = completeSql(Dialect::MySQL, chPrewhere, chPrewhere.size(),
                                      &c, {"app", "public", Dialect::MySQL}, chOpts);
      const auto *chLike = find(rChPre, "LIKE", CompletionKind::Snippet);
      check(chLike && chLike->insertText == "LIKE '%%'" && chLike->cursor == 7,
            "ClickHouse PREWHERE string column must suggest LIKE '%%'");

      // Dameng hierarchy predicate LIKE '%%' completion
      CompletionOptions dmOpts;
      dmOpts.language.extension = SqlExtension::Dameng;
      const std::string dmStart = "SELECT * FROM users START WITH name ";
      const auto rDmStart = completeSql(Dialect::Oracle, dmStart, dmStart.size(),
                                        &oraCat, {"APP", "PUBLIC", Dialect::Oracle}, dmOpts);
      check(find(rDmStart, "LIKE", CompletionKind::Snippet) != nullptr,
            "Dameng START WITH string column must suggest LIKE '%%'");

      // SQL:2023 JSON function completion across dialects
      for (Dialect jd : {Dialect::PostgreSQL, Dialect::Oracle, Dialect::MySQL, Dialect::SQLServer}) {
        const std::string jSql = "SELECT JSON_VA";
        const auto rJ = completeSql(jd, jSql, jSql.size(), &c, {"app", "public", jd});
        check(find(rJ, "JSON_VALUE", CompletionKind::Function) != nullptr,
              "SQL:2023 JSON_VALUE function completion must be available");
      }
    }
    // Phase 24: CompletionProvider pipeline trace & Dameng additive tail probe separation
    {
      MemoryCatalog dmCat;
      dmCat.tables.push_back({"APP", "PUBLIC", "USERS",
                              {{"ID", ValueType::Integer}, {"NAME", ValueType::String}}, true, true});
      CompletionOptions dmTraceOpts;
      dmTraceOpts.language.extension = SqlExtension::Dameng;
      dmTraceOpts.enableTrace = true;

      for (const std::string sql : {"SELECT * FROM users WHERE name ",
                                    "SELECT * FROM users START WITH name "}) {
        const auto rDmPred = completeSql(Dialect::Oracle, sql, sql.size(), &dmCat,
                                         {"APP", "PUBLIC", Dialect::Oracle}, dmTraceOpts);
        const auto *dmLike = find(rDmPred, "LIKE", CompletionKind::Snippet);
        check(dmLike && dmLike->insertText == "LIKE '%%'" && dmLike->cursor == 7,
              "Dameng predicate site must suggest LIKE '%%' via pipeline");
        check(!rDmPred.providerTrace.empty() &&
                  rDmPred.providerTrace.back().providerId == "predicate_operator" &&
                  rDmPred.providerTrace.back().claimed,
              "Dameng predicate site trace must show predicate_operator claimed");
      }

      const std::string dmTailSql = "SELECT * FROM users WHERE id = 1 ";
      const auto rDmTail = completeSql(Dialect::Oracle, dmTailSql, dmTailSql.size(), &dmCat,
                                       {"APP", "PUBLIC", Dialect::Oracle}, dmTraceOpts);
      check(find(rDmTail, "FOR READ ONLY", CompletionKind::Keyword) != nullptr &&
                find(rDmTail, "FOR UPDATE", CompletionKind::Keyword) != nullptr,
            "Dameng completed predicate tail must retain FOR READ ONLY / FOR UPDATE additive hints");

      CompletionOptions pgTraceOpts;
      pgTraceOpts.enableTrace = true;
      const std::string pgTailSql = "SELECT * FROM users ";
      const auto rPgTail = completeSql(Dialect::PostgreSQL, pgTailSql, pgTailSql.size(), &c,
                                       {"app", "public", Dialect::PostgreSQL}, pgTraceOpts);
      check(find(rPgTail, "FOR", CompletionKind::Keyword) != nullptr ||
                find(rPgTail, "WHERE", CompletionKind::Keyword) != nullptr ||
                !rPgTail.items.empty(),
            "PostgreSQL query tail completion must work");
      check(!rPgTail.providerTrace.empty() &&
                rPgTail.providerTrace.back().providerId == "select_continuation" &&
                rPgTail.providerTrace.back().claimed,
            "PostgreSQL query tail trace must show select_continuation claimed");
    }
    // ORDER BY / GROUP BY SELECT projection completion (including Dameng TOP inside procedures)
    {
      MemoryCatalog dmProcCat;
      CompletionOptions dmOpts;
      dmOpts.language.extension = SqlExtension::Dameng;
      const std::string dmProcSql =
          "CREATE OR REPLACE PROCEDURE \"sales_migrated\".\"usp_top_customers\" (\n"
          "  p_top IN INT DEFAULT 5\n"
          ")\n"
          "AS\n"
          "BEGIN\n"
          "  SELECT TOP P_TOP order_count, lifetime_total\n"
          "  FROM \"sales_migrated\".v_customer_orders\n"
          "  ORDER BY li";
      const auto rDmOrd = completeSql(Dialect::Oracle, dmProcSql, dmProcSql.size(), &dmProcCat,
                                      {"", "sales_migrated", Dialect::Oracle}, dmOpts);
      check(find(rDmOrd, "lifetime_total", CompletionKind::Column) != nullptr,
            "Dameng procedure ORDER BY must suggest SELECT projection lifetime_total");

      const std::string pgAliasSql =
          "SELECT customer_id, amount * 2 AS total_amount FROM unknown_tbl ORDER BY tot";
      const auto rPgAlias = completeSql(Dialect::PostgreSQL, pgAliasSql, pgAliasSql.size(), &c,
                                        {"app", "public", Dialect::PostgreSQL});
      check(find(rPgAlias, "total_amount", CompletionKind::Column) != nullptr,
            "ORDER BY must suggest SELECT projection alias total_amount");
    }
    // Phase 55: ScopeResolver procedural parameters, ExpectedType ranking, and FK join hints
    {
      MemoryCatalog typedCat;
      TableDefinition accounts;
      accounts.database = "app";
      accounts.schema = "public";
      accounts.name = "accounts";
      accounts.primaryKeyKnown = true;
      accounts.primaryKey = {"account_id"};
      accounts.columns = {
          {"account_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
          {"account_name", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::String})},
          {"opened_at", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp})},
          {"closed_at", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp})},
      };
      typedCat.tables.push_back(accounts);

      TableDefinition ledger;
      ledger.database = "app";
      ledger.schema = "public";
      ledger.name = "ledger";
      ledger.primaryKeyKnown = true;
      ledger.primaryKey = {"entry_id"};
      ledger.columns = {
          {"entry_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
          {"account_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
          {"posted_at", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp})},
      };
      ledger.foreignKeys.push_back({"fk_ledger_account", {"account_id"}, "", "public", "accounts", {"account_id"}});
      typedCat.tables.push_back(ledger);

      const auto rType = complete(Dialect::PostgreSQL, "SELECT * FROM accounts a WHERE a.opened_at = |", &typedCat);
      const auto *closedAt = find(rType, "closed_at", CompletionKind::Column);
      const auto *accName = find(rType, "account_name", CompletionKind::Column);
      check(closedAt && accName && closedAt->priority > accName->priority,
            "ExpectedType Timestamp must boost closed_at priority over account_name");

      const auto rJoin = complete(Dialect::PostgreSQL,
                                  "SELECT l.entry_id FROM ledger l JOIN accounts a ON |", &typedCat);
      check(find(rJoin, "l.account_id = a.account_id", CompletionKind::Snippet) != nullptr,
            "FK join condition completion must suggest l.account_id = a.account_id");
    }
    // Statement terminator completion (';' or dialect-specific delimiter)
    {
      const auto expectOnlyTerm = [&](Dialect d, const std::string &marked,
                                      const std::string &label, const std::string &insert,
                                      const char *why) {
        const auto pos = marked.find('|');
        check(pos != std::string::npos, "missing caret marker");
        std::string sql = marked;
        sql.erase(pos, 1);
        const auto res = completeSql(d, sql, pos, &c);
        check(res.items.size() == 1 && res.items.front().label == label &&
                  res.items.front().insertText == insert,
              std::string(why) + " (got " + std::to_string(res.items.size()) +
                  (res.items.empty() ? "" : (": " + res.items.front().label)) + ")");
      };
      const auto expectNoTerm = [&](Dialect d, const std::string &marked, const char *why) {
        const auto pos = marked.find('|');
        check(pos != std::string::npos, "missing caret marker");
        std::string sql = marked;
        sql.erase(pos, 1);
        const auto res = completeSql(d, sql, pos, &c);
        const bool hasTerm = std::any_of(res.items.begin(), res.items.end(), [](const auto &it) {
          return it.detail == "statement terminator" || it.detail == "delimiter" ||
                 it.detail == "block terminator";
        });
        check(!hasTerm, std::string(why));
      };

      expectOnlyTerm(Dialect::MySQL, "SHOW CREATE TABLE users |", ";", ";",
                     "MySQL complete SHOW CREATE TABLE should suggest ;");
      expectOnlyTerm(Dialect::MySQL,
                     "DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 1; END |",
                     "$$", "$$", "MySQL DELIMITER $$ procedure end should suggest $$");
      expectOnlyTerm(Dialect::MySQL,
                     "DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 1; END $|",
                     "$$", "$$", "MySQL partial delimiter prefix should complete to $$");
      expectOnlyTerm(Dialect::MySQL,
                     "DELIMITER $$\nCREATE PROCEDURE p() BEGIN BEGIN SELECT 1; END |",
                     ";", ";", "MySQL inside BEGIN...END under DELIMITER $$ should suggest ;");
      expectOnlyTerm(Dialect::Oracle,
                     "CREATE OR REPLACE PROCEDURE p IS BEGIN NULL; END; |",
                     "/", "\n/", "Oracle PL/SQL block on same line should suggest \\n/");
      expectOnlyTerm(Dialect::Oracle,
                     "CREATE OR REPLACE PROCEDURE p IS BEGIN NULL; END;\n|",
                     "/", "/", "Oracle PL/SQL block on new line should suggest /");
      expectOnlyTerm(Dialect::Firebird,
                     "SET TERM ^ ;\nCREATE PROCEDURE p AS BEGIN END |",
                     "^", "^", "Firebird SET TERM ^ should suggest ^");
      expectNoTerm(Dialect::MySQL, "SHOW CREATE TABLE users |;",
                   "already terminated statement must not suggest duplicate ;");
      expectNoTerm(Dialect::MySQL, "SHOW FULL CREATE TABLE |",
                   "incomplete SHOW FULL CREATE TABLE must not suggest ;");
      expectNoTerm(Dialect::MySQL, "SHOW CREATE DATABASE NOT |",
                   "incomplete SHOW CREATE DATABASE NOT must not suggest ;");
      expectNoTerm(Dialect::MySQL, "UPDATE t SET |",
                   "incomplete UPDATE SET must not suggest ;");
      expectNoTerm(Dialect::MySQL, "SHOW CREATE TABLE unknown_tbl|",
                   "must not overwrite an identifier with ;");
    }
    {
      // Oracle/Dameng trigger with spaced ': new.col' / ': old.col' followed by SELECT * FROM
      MemoryCatalog trigCatalog;
      trigCatalog.tables.push_back({"", "MONDATA", "AA_AEST", {{"UPDATE_TIME", ValueType::String}, {"ID", ValueType::Integer}}});
      trigCatalog.tables.push_back({"", "MONDATA", "ORDERS", {{"ID", ValueType::Integer}}});
      NameResolutionContext trigNames;
      trigNames.schema = "MONDATA";
      const std::string triggerRepro =
          "CREATE OR REPLACE TRIGGER \"MONDATA\".\"TRI_AA_AEST\" before INSERT OR UPDATE ON AA_AEST FOR EACH ROW\n"
          "BEGIN\n"
          "    IF inserting THEN\n"
          "        : new.update_time := sysdate;\n"
          "    ELSIF updating THEN\n"
          "        : new.update_time := sysdate;\n"
          "    END IF;\n"
          "END;\n"
          "\n"
          "SELECT * FROM ";
      for (const SqlExtension ext : {SqlExtension::None, SqlExtension::Dameng}) {
        CompletionOptions trigOpts;
        trigOpts.language.extension = ext;
        const auto res = completeSql(Dialect::Oracle, triggerRepro, triggerRepro.size(), &trigCatalog, trigNames, trigOpts);
        const bool hasAaAest = std::any_of(res.items.begin(), res.items.end(), [](const CompletionItem &item) {
          return item.kind == CompletionKind::Table && item.label == "AA_AEST";
        });
        const bool hasOrders = std::any_of(res.items.begin(), res.items.end(), [](const CompletionItem &item) {
          return item.kind == CompletionKind::Table && item.label == "ORDERS";
        });
        check(hasAaAest && hasOrders, "SELECT * FROM after Oracle/Dameng trigger with ': new.col' must suggest catalog tables");

        // Verify spaced ': new.col' and ': old.col' parse cleanly in LHS and RHS.
        const std::string rhsTrigger =
            "CREATE OR REPLACE TRIGGER \"MONDATA\".\"TRI_AA_AEST\" BEFORE INSERT OR UPDATE ON AA_AEST FOR EACH ROW\n"
            "BEGIN\n"
            "    IF 1 = 1 THEN\n"
            "        : new.update_time := : old.update_time;\n"
            "    END IF;\n"
            "END;\n";
        LanguageOptions lang;
        lang.extension = ext;
        const auto parsed = compileRoutine(Dialect::Oracle, rhsTrigger, lang, &trigCatalog, trigNames);
        check(parsed.diagnostics.empty(), "Oracle/Dameng trigger with spaced ': new.col' and ': old.col' must parse without diagnostics");
      }

      // Completion recovery after a genuinely broken preceding PL/SQL block.
      const std::string brokenTriggerScript =
          "CREATE OR REPLACE TRIGGER \"MONDATA\".\"TRI_BROKEN\" BEFORE INSERT ON AA_AEST FOR EACH ROW\n"
          "BEGIN\n"
          "    broken_syntax 123 456 ;\n"
          "END;\n"
          "\n"
          "SELECT * FROM ";
      const auto brokenRes = completeSql(Dialect::Oracle, brokenTriggerScript, brokenTriggerScript.size(), &trigCatalog, trigNames);
      const bool hasTableAfterBroken = std::any_of(brokenRes.items.begin(), brokenRes.items.end(), [](const CompletionItem &item) {
        return item.kind == CompletionKind::Table && item.label == "ORDERS";
      });
      check(hasTableAfterBroken, "SELECT * FROM after broken PL/SQL trigger block must still suggest catalog tables");

      // Cross-relational recovery: SQLite, DB2, OceanBase-MySQL, and TiDB broken preceding triggers.
      MemoryCatalog relCat;
      relCat.tables.push_back({"app", "", "orders", {{"id", ValueType::Integer}}});
      relCat.tables.push_back({"", "MONDATA", "ORDERS", {{"ID", ValueType::Integer}}});
      struct RelCase { Dialect d; const char *db; const char *schema; const char *tbl; const char *sql; const char *msg; };
      const RelCase relCases[] = {
          {Dialect::SQLite, "app", "", "orders",
           "CREATE TRIGGER tr1 AFTER INSERT ON orders\nBEGIN\n  broken_x 1 2;\nEND;\n\nSELECT * FROM ",
           "SQLite broken trigger recovery"},
          {Dialect::Db2, "", "MONDATA", "ORDERS",
           "CREATE TRIGGER tr1 BEFORE INSERT ON ORDERS FOR EACH ROW\nBEGIN ATOMIC\n  broken_x 1 2;\nEND;\n\nSELECT * FROM ",
           "DB2 broken trigger recovery"},
          {Dialect::OceanBase, "app", "", "orders",
           "CREATE TRIGGER tr1 BEFORE INSERT ON orders FOR EACH ROW\nBEGIN\n  broken_x 1 2;\nEND;\n\nSELECT * FROM ",
           "OceanBase-MySQL broken trigger recovery"},
          {Dialect::TiDB, "app", "", "orders",
           "CREATE TRIGGER tr1 BEFORE INSERT ON orders FOR EACH ROW\nBEGIN\n  broken_x 1 2;\nEND;\n\nSELECT * FROM ",
           "TiDB broken trigger recovery"},
      };
      for (const auto &rc : relCases) {
        NameResolutionContext rn;
        rn.database = rc.db;
        rn.schema = rc.schema;
        rn.dialect = rc.d;
        const std::string s = rc.sql;
        const auto rr = completeSql(rc.d, s, s.size(), &relCat, rn);
        const bool ok = std::any_of(rr.items.begin(), rr.items.end(), [&](const CompletionItem &item) {
          return item.kind == CompletionKind::Table && item.label == rc.tbl;
        });
        check(ok, rc.msg);
      }
    }
    CompletionOptions o;
    o.language.shouldStop = [] { return true; };
    auto r = completeSql(pg, "SELECT x", 8, &c, {}, o);
    check(r.items.empty() && !r.diagnostics.empty(), "cancellation ignored");
    std::cout << "PASS contextual completion: catalog, aliases, scopes, CTEs, "
                 "routines, templates, Unicode, opaque text\n";
}
