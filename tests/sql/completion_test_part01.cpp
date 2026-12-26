#include "quesail/sql/compiler/compiler.hpp"
#include "completion_test_common.hpp"

void postgresRoutineAttributeCompletion() {
  const auto at = [](const std::string &text) { return complete(Dialect::PostgreSQL, text); };
  const auto procedure = at("CREATE PROCEDURE p() |");
  expect(procedure, "SECURITY", CompletionKind::Keyword);
  for (const auto *name : {"IMMUTABLE", "STABLE", "VOLATILE", "STRICT"})
    check(!find(procedure, name, CompletionKind::Keyword), "procedure suggested function attributes");
  const auto language = at("CREATE PROCEDURE p() LANGUAGE |");
  expect(language, "SQL", CompletionKind::Keyword);
  expect(language, "plpgsql", CompletionKind::Keyword);
  const auto security = at("CREATE PROCEDURE p() SECURITY |");
  expect(security, "INVOKER", CompletionKind::Keyword);
  expect(security, "DEFINER", CompletionKind::Keyword);
  const auto function = at("CREATE FUNCTION f() RETURNS integer VOLATILE SECURITY INVOKER LANGUAGE sql |");
  expect(function, "AS", CompletionKind::Keyword);
  expect(function, "STRICT", CompletionKind::Keyword);
  for (const auto *name : {"IMMUTABLE", "STABLE", "VOLATILE", "LANGUAGE", "SECURITY"})
    check(!find(function, name, CompletionKind::Keyword), "routine suggested a conflicting attribute");
  const auto trailing = at("CREATE PROCEDURE p() AS $$ BEGIN NULL; END $$ LAN|;");
  expect(trailing, "LANGUAGE", CompletionKind::Keyword);
  check(!find(trailing, "AS", CompletionKind::Keyword), "repeated AS after the procedure body");
  const auto securityTail = at("CREATE PROCEDURE p() LANGUAGE plpgsql AS $b$ BEGIN NULL; END; $b$ /* ; */ SE|; SELECT 5");
  expect(securityTail, "SECURITY", CompletionKind::Keyword);
  check(!find(securityTail, "SELECT", CompletionKind::Keyword), "procedure suffix became a new query");
  const auto sqlBody = at("SELECT 4; CREATE FUNCTION f() RETURNS int LANGUAGE sql AS $$ SELECT 1 $$ |");
  expect(sqlBody, "IMMUTABLE", CompletionKind::Keyword);
  for (const auto *name : {"LANGUAGE", "AS", "SELECT"})
    check(!find(sqlBody, name, CompletionKind::Keyword), "lost SQL function suffix context");
  expect(at("CREATE FUNCTION f() RETURNS int LANGUAGE sql AS $$ SELECT 1 $$; SEL|"),
         "SELECT", CompletionKind::Keyword);
  for (const auto *sql : {"DO LANGUAGE |", "DO $$ BEGIN NULL; END; $$ LANGUAGE |"}) {
    const auto block = at(sql);
    expect(block, "plpgsql", CompletionKind::Keyword);
    check(!find(block, "SQL", CompletionKind::Keyword), "suggested SQL for an anonymous block");
  }
}

void quotedExpressionCompletion() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::PostgreSQL,
                             Dialect::Oracle, Dialect::SQLite, Dialect::SQLServer}) {
    const std::string quotes = dialect == Dialect::SQLServer ? "[]" : isMySqlDialect(dialect) ? "``" : "\"\"";
    const auto wrap = [&](std::string name) { return quotes.front() + name + quotes.back(); };
    const auto table = dialect == Dialect::Oracle ? "USERS" : "users";
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "public", table, {{"sum_total", ValueType::Decimal}}});
    catalog.routines.push_back({"app", "public", "calculate", 1, 2, false, false});
    const auto at = [&](const std::string &sql) { return complete(dialect, sql, &catalog); };
    const auto query = "SELECT " + wrap("su|") + " FROM users";
    const auto suggestions = at(query);
    const auto *column = find(suggestions, "sum_total", CompletionKind::Column);
    check(column && column->insertText == wrap("sum_total"), "quoted column lost its delimiters: " + query);
    auto applied = query;
    applied.erase(applied.find('|'), 1);
    applied.replace(column->replacement.begin, column->replacement.end - column->replacement.begin, column->insertText);
    check(applied == "SELECT " + wrap("sum_total") + " FROM users", "quoted replacement consumed its tail");
    check(compile(dialect, applied, {}, &catalog, {"app", "public", dialect})->ok(),
          "quoted column failed to bind after insertion: " + applied);
    check(!find(suggestions, "SUM", CompletionKind::Function), "bare aggregate offered inside a quoted identifier");
    check(!find(at("SELECT " + wrap("localt|")), "LOCALTIME", CompletionKind::Function),
          "value keyword offered inside a quoted identifier");
    expect(at("SELECT su| FROM users"), "SUM", CompletionKind::Function);
    const auto calls = at("SELECT " + wrap("cal|") + "(1)");
    const auto *call = find(calls, dialect == Dialect::SQLServer ? "public.calculate" : "calculate", CompletionKind::Function);
    check(call && call->insertText.find(wrap("calculate")) != std::string::npos &&
              call->insertText.find('(') == std::string::npos, "quoted routine lost quotes or duplicated parentheses");
  }
}

void explicitAliasColumnCompletion() {
  auto catalog = fixture();
  const auto verify = [&](Dialect dialect, std::string sql, const std::string &label, const std::string &insert,
                          bool enabled = true) {
    CompletionOptions options;
    options.qualifyColumnsWithAlias = enabled;
    const auto at = sql.find('|');
    sql.erase(at, 1);
    NameResolutionContext names{"app", "public", dialect};
    const auto result = completeSql(dialect, sql, at, &catalog, names, options);
    const auto *item = find(result, label, CompletionKind::Column);
    check(item && item->insertText == insert && item->cursor == insert.size(),
          "unexpected qualified completion for " + sql + ", expected " + insert);
    sql.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(compile(dialect, sql, {}, &catalog, names)->ok(), "completed SQL did not bind: " + sql);
  };
  for (const auto d : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::SQLite, Dialect::SQLServer}) {
    verify(d, "SELECT na| FROM users u", "name", "name", false);
    verify(d, "SELECT na|me FROM users u", "u.name", "u.name");
    verify(d, "SELECT u.na| FROM users u", "name", "name");
    verify(d, "SELECT na| FROM users", "name", "name");
    verify(d, "SELECT na| FROM (SELECT name FROM users) d", "d.name", "d.name");
    verify(d, "SELECT na| FROM users u JOIN orders o ON u.id=o.user_id", "u.name", "u.name");
    verify(d, "SELECT id| FROM users u JOIN orders o ON u.id=o.user_id", "o.id", "o.id");
    verify(d, "SELECT u.id FROM users u WHERE na| = 'x'", "u.name", "u.name");
    verify(d, "INSERT INTO users(na|) VALUES ('x')", "name", "name");
  }
  constexpr auto pg = Dialect::PostgreSQL;
  verify(pg, "SELECT id| FROM users u JOIN orders o USING (id)", "id", "id");
  verify(pg, "UPDATE users u SET na| = 'x'", "name", "name");
  verify(pg, "WITH t AS (SELECT name FROM users) SELECT na| FROM t AS x", "x.name", "x.name");
  verify(pg, "SELECT di| FROM users AS \"Order Line\"", "Order Line.DisplayName", "\"Order Line\".\"DisplayName\"");
  verify(pg, "SELECT \"Di|splayName\" FROM users u", "u.DisplayName", "u.\"DisplayName\"");
  verify(pg, "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE na| = 'x')",
         "u.name", "u.name");
  verify(Dialect::MySQL, "SELECT na| FROM users AS `order`", "order.name", "`order`.name");
}

void catalogIdentifierDelimiters() {
  const auto verify = [](Dialect dialect, SqlExtension extension, const std::string &schema,
                         const std::string &table, const std::string &sql, CompletionKind kind,
                         const std::string &name, const std::string &expected) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", schema, table, {{"数量"}, {"item$code"}, {"price"},
                              {"STOCK_NO"}, {"ItemName"}, {"LEVEL"}}, true, true});
    CompletionOptions options;
    options.language.extension = extension;
    auto query = sql;
    const auto cursor = query.find('|');
    query.erase(cursor, 1);
    const auto result = completeSql(dialect, query, cursor, &catalog, {"app", schema, dialect}, options);
    const auto *item = find(result, name, kind);
    check(item && item->insertText == expected, sql + " expected " + expected +
          ", got " + (item ? item->insertText : "(missing)"));
  };
  const auto dm = [&](const std::string &sql, const std::string &column, const std::string &expected) {
    verify(Dialect::Oracle, SqlExtension::Dameng, "APP", "STOCK", sql, CompletionKind::Column, column, expected);
  };
  dm("SELECT s.st| FROM stock s", "STOCK_NO", "STOCK_NO");
  dm("SELECT s.It| FROM StOcK s", "ItemName", "\"ItemName\"");
  dm("SELECT s.LE| FROM STOCK s", "LEVEL", "\"LEVEL\"");
  verify(Dialect::Oracle, SqlExtension::Dameng, "APP", "STOCK", "SELECT * FROM sto|",
         CompletionKind::Table, "STOCK", "STOCK");
  verify(Dialect::Oracle, SqlExtension::Dameng, "APP", "StockItems", "SELECT * FROM STO|",
         CompletionKind::Table, "StockItems", "\"StockItems\"");
  const auto ch = [&](const std::string &sql, const std::string &name, const std::string &expected) {
    verify(Dialect::MySQL, SqlExtension::ClickHouse, "public", "订单", sql,
           CompletionKind::Column, name, expected);
  };
  ch("SELECT o.数| FROM `订单` o", "数量", "`数量`");
  ch("SELECT o.it| FROM `订单` o", "item$code", "`item$code`");
  ch("SELECT o.pr| FROM `订单` o", "price", "price");
  verify(Dialect::MySQL, SqlExtension::ClickHouse, "public", "订单", "SELECT * FROM 订|",
         CompletionKind::Table, "订单", "`订单`");
  verify(Dialect::MySQL, SqlExtension::None, "public", "订单", "SELECT * FROM 订|",
         CompletionKind::Table, "订单", "订单");
}

void clickHouseLambdaCompletion() {
  CompletionOptions options;
  options.language.extension = SqlExtension::ClickHouse;
  const auto catalog = fixture();
  const auto at = [&](std::string text) {
    lastCompletionInput = text;
    const auto cursor = text.find('|');
    text.erase(cursor, 1);
    return completeSql(Dialect::MySQL, text, cursor, &catalog, {"app", "public", Dialect::MySQL}, options);
  };
  expect(at("SELECT arrayM|"), "arrayMap", CompletionKind::Function);
  const auto call = at("SELECT arrayF|((x, y) -> x > y, a, b)");
  const auto *function = find(call, "arrayFilter", CompletionKind::Function);
  check(function && function->insertText == "arrayFilter", "duplicated ClickHouse array argument list");
  expect(at("SELECT arrayMap(item -> it|, [1,2])"), "item", CompletionKind::Variable);
  expect(at("SELECT arrayMap((x, amount) -> am| + x, [1], [2])"), "amount", CompletionKind::Variable);
  expect(at("SELECT arrayMap(x -> x + id|, [1]) FROM users"), "id", CompletionKind::Column);
  const auto nested = at("SELECT arrayMap(outer_value -> arrayFilter(inner_value -> |, [2]), [1])");
  expect(nested, "outer_value", CompletionKind::Variable);
  expect(nested, "inner_value", CompletionKind::Variable);
  for (const auto *text : {"SELECT arrayMap(item -> item, it|)", "SELECT arrayMap(item -> item, [1]), it|"})
    check(!find(at(text), "item", CompletionKind::Variable), "ClickHouse lambda parameter escaped its body");
  check(!find(complete(Dialect::MySQL, "SELECT arrayM|"), "arrayMap", CompletionKind::Function),
        "ClickHouse function suggested to MySQL");
}

void clickHouseWithCompletion() {
  const auto completeCH = [](std::string text) {
    CompletionOptions options;
    options.language.extension = SqlExtension::ClickHouse;
    const auto at = text.find('|');
    text.erase(at, 1);
    return completeSql(Dialect::MySQL, text, at, nullptr, {}, options);
  };
  for (const auto *text : {"WITH 1 AS threshold SELECT thre|",
                           "WITH 1 AS threshold SELECT * FROM events WHERE id>thre|",
                           "WITH 1 AS threshold, t AS (SELECT thre| AS c) SELECT c FROM t",
                           "WITH 1 AS threshold SELECT * FROM events e WHERE e.id > (SELECT thre|)"}) {
    const auto result = completeCH(text);
    const auto *alias = find(result, "threshold", CompletionKind::Column);
    check(alias && alias->insertText == "threshold", std::string("missing scalar WITH alias: ") + text);
  }
  for (const auto *text : {"WITH 1 AS threshold SELECT e.thre| FROM events e",
                           "WITH 1 AS threshold SELECT * FROM thre|",
                           "WITH t AS (WITH 1 AS threshold SELECT threshold AS c) SELECT thre| FROM t",
                           "WITH thre| AS earlier, 1 AS threshold SELECT earlier"}) {
    const auto result = completeCH(text);
    check(!find(result, "threshold", CompletionKind::Column) &&
          !find(result, "threshold", CompletionKind::Table), std::string("leaked scalar WITH alias: ") + text);
  }
  const auto result = completeCH("SELECT * FROM mer|");
  const auto *item = find(result, "merge", CompletionKind::Function);
  check(item && item->insertText == "merge('')" && item->cursor == 7, "missing ClickHouse merge source");
  const auto call = completeCH("SELECT * FROM mer|('db', 'pattern')");
  const auto *existing = find(call, "merge", CompletionKind::Function);
  check(existing && existing->insertText == "merge", "duplicated merge arguments");
  for (const auto *text : {"UPDATE mer| SET x = 1", "UPDATE mer|", "DELETE FROM mer|",
                           "INSERT INTO mer| VALUES (1)", "SELECT * FROM db.mer|"})
    check(!find(completeCH(text), "merge", CompletionKind::Function),
          std::string("merge offered outside an unqualified row source: ") + text);
  check(!find(complete(Dialect::MySQL, "SELECT * FROM mer|"), "merge", CompletionKind::Function),
        "ClickHouse merge leaked into MySQL");
}

void sqlServerModuleOwnerEdits() {
  MemoryCatalog catalog;
  for (const auto *db : {"app", "archive"}) {
    catalog.routines.push_back({db, "finance", "save_tax", 1, 1, true, false});
    catalog.routines.push_back({db, "finance", "tax_amount", 1, 1, false, false});
  }
  catalog.objects.push_back({CatalogObjectKind::Database, "", "", "archive"});
  catalog.routines.push_back({"app", "finance", "local_tax", 1, 1, true, false});
  catalog.routines.push_back({"app", "finance", "tax_rows", 1, 1, false, false});
  catalog.routines.back().kind = RoutineKind::TableFunction;
  constexpr auto ms = Dialect::SQLServer;
  const auto apply = [&](std::string text, const char *expected, bool database = false) {
    const auto result = complete(ms, text, &catalog, "dbo");
    const auto *owner = find(result, database ? "archive" : "finance",
                            database ? CompletionKind::Database : CompletionKind::Schema);
    check(owner && owner->cursor == owner->insertText.size(), "missing EXEC owner for " + text);
    text.erase(text.find('|'), 1);
    text.replace(owner->replacement.begin, owner->replacement.end - owner->replacement.begin, owner->insertText);
    check(text == expected, "SQL Server owner damaged the module call: " + text);
  };
  apply("EXEC fin|.save_tax 2", "EXEC finance.save_tax 2");
  apply("EXECUTE @r = fin|.tax_amount 2", "EXECUTE @r = finance.tax_amount 2");
  apply("EXEC [fin|ance] /*keep*/ .save_tax @p=2", "EXEC [finance] /*keep*/ .save_tax @p=2");
  apply("EXEC ar|..save_tax 2", "EXEC archive..save_tax 2", true);
  apply("EXECUTE @v = [ar|chive].finance.save_tax 2", "EXECUTE @v = [archive].finance.save_tax 2", true);
  apply("EXECUTE @v = archive.[fin|ance].save_tax 2", "EXECUTE @v = archive.[finance].save_tax 2");
  apply("SELECT ar|.finance.tax_amount(2)", "SELECT archive.finance.tax_amount(2)", true);
  apply("SELECT archive.fin|.tax_amount(2)", "SELECT archive.finance.tax_amount(2)");
  check(!find(complete(ms, "EXEC archive.fin|.local_tax 2", &catalog, "dbo"), "finance", CompletionKind::Schema),
        "remote EXEC used an unrelated local procedure");
  check(!find(complete(ms, "EXEC fin|.tax_rows 2", &catalog, "dbo"), "finance", CompletionKind::Schema),
        "EXEC treated a table function as a scalar function");
  expect(complete(ms, "EXEC finance.sa| 2", &catalog, "dbo"), "save_tax", CompletionKind::Procedure);
}

void schemaCallQualifierEdits() {
  MemoryCatalog catalog;
  catalog.objects.push_back({CatalogObjectKind::Database, "", "", "finance"});
  catalog.routines.push_back({"app", "finance", "tax_amount", 1, 1, false, false});
  catalog.routines.push_back({"app", "finance", "save_tax", 1, 1, true, false});
  catalog.routines.push_back({"finance", "finance", "tax_amount", 1, 1, false, false});
  catalog.routines.push_back({"finance", "finance", "save_tax", 1, 1, true, false});
  for (auto dialect : {Dialect::PostgreSQL, Dialect::SQLServer, Dialect::MySQL, Dialect::MariaDB}) {
    const auto kind = dialect == Dialect::SQLServer || dialect == Dialect::PostgreSQL
                          ? CompletionKind::Schema : CompletionKind::Database;
    const auto apply = [&](std::string text, const char *expected) {
      const auto result = complete(dialect, text, &catalog);
      const auto *owner = find(result, "finance", kind);
      check(owner && owner->insertText == "finance", "missing routine namespace in " + text);
      text.erase(text.find('|'), 1);
      text.replace(owner->replacement.begin, owner->replacement.end - owner->replacement.begin, owner->insertText);
      check(text == expected, "duplicated routine call: " + text);
    };
    apply("SELECT fin|ance.tax_amount(2)", "SELECT finance.tax_amount(2)");
    apply("SELECT fin| /*keep*/ .tax_amount(2)", "SELECT finance /*keep*/ .tax_amount(2)");
    if (dialect != Dialect::SQLServer)
      apply("CALL fin|.save_tax(2)", "CALL finance.save_tax(2)");
    expect(complete(dialect, "SELECT finance.ta|(2)", &catalog), "tax_amount", CompletionKind::Function);
  }
}

void oracleCallQualifierEdits() {
  MemoryCatalog catalog;
  for (const auto *schema : {"PUBLIC", "OTHER"}) {
    for (bool procedure : {true, false}) {
      catalog.routines.push_back({"app", schema, procedure ? "SAVE_AMOUNT" : "PARSE_AMOUNT", 1, 1, procedure, false});
      catalog.routines.back().packageName = "ORDER_API";
    }
  }
  catalog.routines.push_back({"app", "OTHER", "TAX_AMOUNT", 1, 1, false, false});
  catalog.routines.push_back({"app", "OTHER", "Read", 1, 1, false, false});
  catalog.routines.back().packageName = "Tax API";
  constexpr auto ora = Dialect::Oracle;
  constexpr auto pkg = CompletionKind::Package;
  constexpr auto schema = CompletionKind::Schema;
  const auto apply = [&](std::string text, const char *label, CompletionKind kind, const char *expected) {
    const auto hints = complete(ora, text, &catalog, "PUBLIC");
    const auto *choice = find(hints, label, kind);
    check(choice && choice->cursor == choice->insertText.size(), "missing Oracle owner for " + text);
    check(std::all_of(hints.items.begin(), hints.items.end(), [](const auto &item) {
      return item.kind == CompletionKind::Package || item.kind == CompletionKind::Schema;
    }), "offered a whole call before an existing member");
    text.erase(text.find('|'), 1);
    text.replace(choice->replacement.begin, choice->replacement.end - choice->replacement.begin, choice->insertText);
    check(text == expected, "Oracle call suffix was overwritten: " + text);
  };
  apply("SELECT or|der_api.parse_amount(2) FROM DUAL", "ORDER_API", pkg,
        "SELECT ORDER_API.parse_amount(2) FROM DUAL");
  apply("SELECT ord| /* 😀 */ .parse_amount(2) FROM DUAL", "OTHER.ORDER_API", pkg,
        "SELECT OTHER.ORDER_API /* 😀 */ .parse_amount(2) FROM DUAL");
  apply("SELECT OTHER.\"ord|\".parse_amount(2) FROM DUAL", "ORDER_API", pkg,
        "SELECT OTHER.\"ORDER_API\".parse_amount(2) FROM DUAL");
  apply("SELECT oth|.ORDER_API.parse_amount(2) FROM DUAL", "OTHER", schema,
        "SELECT OTHER.ORDER_API.parse_amount(2) FROM DUAL");
  apply("SELECT oth|.tax_amount(2) FROM DUAL", "OTHER", schema,
        "SELECT OTHER.tax_amount(2) FROM DUAL");
  apply("SELECT OTHER.\"Ta|\".\"Read\"(1) FROM DUAL", "Tax API", pkg,
        "SELECT OTHER.\"Tax API\".\"Read\"(1) FROM DUAL");
  apply("BEGIN oth|.ORDER_API.save_amount(2); END;", "OTHER", schema,
        "BEGIN OTHER.ORDER_API.save_amount(2); END;");
  apply("BEGIN OTHER.ord|.save_amount(2); END;", "ORDER_API", pkg,
        "BEGIN OTHER.ORDER_API.save_amount(2); END;");
  for (const auto *sql : {"SELECT ord|.save_amount(2) FROM DUAL", "BEGIN ord|.parse_amount(2); END;",
                           "SELECT oth|.wrong_api.parse_amount(2) FROM DUAL",
                           "SELECT OTHER.\"Ta|\".read(1) FROM DUAL"})
    check(complete(ora, sql, &catalog, "PUBLIC").items.empty(), "suggested a nonmatching call owner");
}

void incompleteUpdateTargets() {
  auto catalog = fixture();
  constexpr auto column = CompletionKind::Column;
  constexpr auto tsql = Dialect::SQLServer;
  const std::string from = " FROM [public].users AS u JOIN [public].orders o ON o.user_id=u.id";
  for (const auto &tail : {"|", "n| /*keep*/", "| OUTPUT inserted.id"}) {
    const auto site = complete(tsql, "UPDATE u SET id=o.user_id, " + std::string(tail) + from, &catalog);
    expect(site, "name", column);
    check(site.parsedScope && !find(site, "id", column) && !find(site, "user_id", column) &&
              !find(site, "amount", column), "incomplete SET suggested assigned or joined columns");
  }
  const std::string text = "UPDATE u SET id=1, [na|] /*keep*/" + from;
  const auto result = complete(tsql, text, &catalog);
  const auto *name = find(result, "name", column);
  check(name && name->insertText == "[name]", "incomplete SET lost identifier delimiters");
  auto edited = text;
  edited.erase(edited.find('|'), 1);
  edited.replace(name->replacement.begin, name->replacement.end - name->replacement.begin, name->insertText);
  check(edited == "UPDATE u SET id=1, [name] /*keep*/" + from && !compile(tsql, edited)->syntaxValid,
        "assignment repair leaked into insertion or execution");
  for (const auto dialect : {tsql, Dialect::PostgreSQL, Dialect::SQLite, Dialect::MySQL}) {
    const auto middle = complete(dialect, "UPDATE users SET id=1, | /*keep*/, name='x' WHERE id=1", &catalog);
    expect(middle, "DisplayName", column);
    check(!find(middle, "id", column) && !find(middle, "name", column),
          "incomplete SET repeated a preceding or following assignment");
  }
  const auto returning = complete(Dialect::PostgreSQL, "UPDATE users SET id=1, | RETURNING id", &catalog);
  check(returning.parsedScope, "RETURNING lost the incomplete UPDATE scope");
  expect(returning, "name", column);
}

void joinedUpdateTargets() {
  auto catalog = fixture();
  constexpr auto column = CompletionKind::Column;
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB}) {
    const auto suggest = [&](const std::string &s) { return complete(dialect, s, &catalog); };
    const std::string update = "UPDATE users u JOIN orders o ON o.user_id=u.id SET ";
    const auto first = suggest(update + "|");
    check(first.parsedScope, "joined UPDATE lost its target scope");
    expect(first, "u.id", column);
    expect(first, "o.id", column);
    expect(first, "name", column);
    expect(first, "amount", column);
    const auto *alias = find(first, "o", CompletionKind::Alias);
    check(alias && alias->insertText == "o.", "SET target alias did not include its separator");
    for (const auto &item : first.items)
      check(item.kind == column || item.kind == CompletionKind::Alias, "expression offered as a write target");
    for (const auto *tail : {"u.id=1, |", "|, u.id=2 WHERE o.id=5", "u.id=1, | = 5"}) {
      const auto next = suggest(update + tail);
      expect(next, "o.id", column);
      check(!find(next, "u.id", column) && !find(next, "id", column),
            "assigned field hid its sibling or lost the qualifier");
    }
    const auto qualified = suggest(update + "u.id=1, u.| WHERE o.id=5");
    expect(qualified, "name", column);
    check(!find(qualified, "id", column) && !find(qualified, "amount", column), "qualified SET scope leaked");
    expect(suggest(update + "u.id=1, o.|"), "id", column);
    expect(suggest(update + "u.id=1, o.amount=u.|"), "id", column);
    expect(suggest(update + "u.id=1 WHERE u.|"), "id", column);
    const auto self = suggest("UPDATE users u JOIN users s ON s.id=u.id SET s.id=u.id, |");
    expect(self, "u.id", column);
    check(!find(self, "s.id", column), "self-join targets conflated two aliases");
    const std::string derived = "UPDATE users u JOIN (SELECT amount,id FROM orders) o ON o.id=u.id SET ";
    const auto writable = suggest(derived + "|");
    check(!find(writable, "amount", column) && !find(writable, "o", CompletionKind::Alias),
          "derived relation suggested as a write target");
    expect(suggest(derived + "u.id=o.|"), "amount", column);
    const auto pair = suggest("UPDATE users u, orders o SET u.id=1, u.|");
    expect(pair, "name", column);
    check(!find(pair, "id", column), "assigned id reappeared after comma join");
    const auto text = update + "u.`na|` /* keep */ = 'a' WHERE o.id=5";
    const auto quoted = suggest(text);
    const auto *name = find(quoted, "name", column);
    check(name && name->insertText == "`name`", "quoted SET target lost delimiters");
    auto applied = text;
    applied.erase(applied.find('|'), 1);
    applied.replace(name->replacement.begin, name->replacement.end-name->replacement.begin, name->insertText);
    check(applied == update + "u.`name` /* keep */ = 'a' WHERE o.id=5" &&
          compile(dialect, applied, {}, &catalog, {"app", "public", dialect})->ok(), "joined update failed after insertion");
    check(!compile(dialect, update + "u.name WHERE o.id=5")->syntaxValid, "completion repair reached execution");
  }
}

void showCreateTargets() {
  auto catalog = fixture();
  catalog.tables.push_back({"app", "public", "user_view", {}, true, true, ObjectKind::View});
  catalog.tables.push_back({"archive", "archive", "order_item", {}});
  catalog.objects.push_back({CatalogObjectKind::Database, "", "", "archive"});
  catalog.objects.push_back({CatalogObjectKind::Event, "archive", "archive", "rotate_logs"});
  catalog.objects.push_back({CatalogObjectKind::Trigger, "archive", "archive", "on_order"});
  catalog.objects.push_back({CatalogObjectKind::Sequence, "archive", "archive", "order_seq"});
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB}) {
    const auto at = [&](const std::string &text) { return complete(dialect, text, &catalog); };
    const auto tables = at("SHOW CREATE TABLE |");
    expect(tables, "users", CompletionKind::Table);
    expect(tables, "user_view", CompletionKind::View);
    for (const auto &item : tables.items)
      check(item.kind != CompletionKind::Keyword && item.kind != CompletionKind::Snippet,
            "SHOW CREATE TABLE suggested unrelated SQL: " + item.label);
    const auto remote = at("SHOW CREATE TABLE /*库*/ archive./*名*/ord|");
    expect(remote, "order_item", CompletionKind::Table);
    check(!find(remote, "orders", CompletionKind::Table), "SHOW CREATE TABLE mixed databases");
    const auto owner = at("SHOW CREATE TABLE arc|.order_item");
    const auto *db = find(owner, "archive", CompletionKind::Database);
    check(db && db->insertText == "archive", "SHOW CREATE duplicated the separator");
    std::string sql = "SHOW CREATE TABLE `app`.`us|ers`; SELECT 2;";
    const auto quoted = at(sql);
    const auto *item = find(quoted, "users", CompletionKind::Table);
    check(item, "missing quoted SHOW CREATE target");
    sql.erase(sql.find('|'), 1);
    sql.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(sql == "SHOW CREATE TABLE `app`.`users`; SELECT 2;", "SHOW CREATE replaced adjacent SQL");
    expect(at("SHOW CREATE DATABASE |"), "IF NOT EXISTS", CompletionKind::Keyword);
    expect(at("SHOW CREATE SCHEMA IF |"), "NOT EXISTS", CompletionKind::Keyword);
    expect(at("SHOW CREATE DATABASE IF NOT |"), "EXISTS", CompletionKind::Keyword);
    expect(at("SHOW CREATE DATABASE IF NOT EXISTS |"), "archive", CompletionKind::Database);
    for (const auto *text : {"SHOW FULL CREATE TABLE |", "SHOW CREATE TABLE app.users.|",
                             "SHOW CREATE DATABASE archive.|", "SHOW CREATE DATABASE NOT |"})
      check(at(text).items.empty(), std::string("unexpected candidates for ") + text);
    for (const auto *text : {"SHOW CREATE TABLE users |", "SHOW CREATE VIEW app.user_view |",
                             "SHOW CREATE SCHEMA IF NOT EXISTS archive |"}) {
      const auto r = at(text);
      check(r.items.size() == 1 && r.items.front().label == ";" && r.items.front().kind == CompletionKind::Keyword,
            std::string("expected only terminator candidate for ") + text);
    }
    for (const auto *text : {"SHOW CREATE FUNCTION calculate |", "SHOW CREATE PROCEDURE process_order |",
                             "SHOW CREATE EVENT archive.rotate_logs |", "SHOW CREATE TRIGGER archive.on_order |"}) {
      const auto r = at(text);
      if (dialect == Dialect::TiDB)
        check(r.items.empty(), std::string("unexpected candidates for TiDB ") + text);
      else
        check(r.items.size() == 1 && r.items.front().label == ";" && r.items.front().kind == CompletionKind::Keyword,
              std::string("expected only terminator candidate for ") + text);
    }
    {
      const auto r = at("SHOW CREATE SEQUENCE archive.order_seq |");
      if (dialect == Dialect::MariaDB)
        check(r.items.size() == 1 && r.items.front().label == ";" && r.items.front().kind == CompletionKind::Keyword,
              "expected only terminator candidate for MariaDB SHOW CREATE SEQUENCE");
      else
        check(r.items.empty(), "unexpected candidates for SHOW CREATE SEQUENCE");
    }
    if (dialect == Dialect::TiDB) {
      for (const auto *text : {"SHOW CREATE FUNCTION |", "SHOW CREATE PROCEDURE |",
                               "SHOW CREATE EVENT archive.|", "SHOW CREATE TRIGGER archive.|"})
        check(at(text).items.empty(), std::string("unsupported TiDB target: ") + text);
    } else {
      expect(at("SHOW CREATE TRIGGER archive.|"), "on_order", CompletionKind::Trigger);
      expect(at("SHOW CREATE EVENT archive.|"), "rotate_logs", CompletionKind::Event);
    }
    if (dialect == Dialect::MariaDB)
      expect(at("SHOW CREATE SEQUENCE archive.|"), "order_seq", CompletionKind::Sequence);
  }
}

void expressionQualifierEdits() {
  for (auto dialect : {Dialect::Oracle, Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB,
                       Dialect::PostgreSQL, Dialect::SQLite, Dialect::SQLServer}) {
    MemoryCatalog catalog;
    auto name = [&](const char *s) { return canonicalIdentifier(dialect, s, false); };
    catalog.tables.push_back({"app", "public", name("employees"),
                              {{name("id")}, {name("staff")}, {name("staff_id")}, {name("status")}}});
    const auto edit = [&](std::string text, const std::string &alias, const std::string &insert) {
      auto at = text.find('|');
      text.erase(at, 1);
      const NameResolutionContext names{"app", "public", dialect};
      for (auto limit : {1u, 50u}) {
        CompletionOptions options;
        options.maxItems = limit;
        const auto r = completeSql(dialect, text, at, &catalog, names, options);
        check(!r.items.empty(), "no source qualifier in " + text);
        for (const auto &i : r.items)
          check(i.kind == CompletionKind::Alias, "non-alias before existing dot in " + text + ": " + i.label);
        const auto &item = r.items.front();
        check(item.label == alias && item.insertText == insert, "wrong qualifier in " + text + ": " + item.insertText);
        auto sql = text;
        sql.replace(item.replacement.begin, item.replacement.end - item.replacement.begin, item.insertText);
        check(compile(dialect, sql, {}, &catalog, names)->ok(), "edited qualifier did not bind: " + sql);
      }
    };
    for (const auto *sql : {"SELECT sta|.id FROM employees staff",
                            "SELECT sta|ff /* keep */ .id FROM employees staff JOIN employees e ON e.id=staff.id",
                            "SELECT * FROM employees staff WHERE sta|.id=1",
                            "SELECT * FROM employees staff ORDER BY sta|.id"})
      edit(sql, name("staff"), name("staff"));
    expect(complete(dialect, "SELECT sta| FROM employees staff", &catalog), name("status"), CompletionKind::Column);
    if (dialect == Dialect::Oracle || dialect == Dialect::PostgreSQL) {
      edit("SELECT \"St|aff\".id FROM employees \"Staff\"", "Staff", "\"Staff\"");
      edit("SELECT st|.id FROM employees \"Staff\"", "Staff", "\"Staff\"");
    }
  }
  MemoryCatalog oracle;
  oracle.tables.push_back({"app", "APP", "EMP", {{"NAME"}, {"User's name"}, {"First\"Name"}}});
  oracle.tables.push_back({"app", "ARCHIVE", "EMP", {{"OLD_NAME"}}});
  constexpr auto dialect = Dialect::Oracle;
  const NameResolutionContext names{"app", "APP", dialect};
  for (auto extension : {SqlExtension::None, SqlExtension::OceanBaseOracle, SqlExtension::Dameng}) {
    CompletionOptions options;
    options.language.extension = extension;
    auto at = [&](std::string text) {
      auto pos = text.find('|');
      text.erase(pos, 1);
      return completeSql(dialect, text, pos, &oracle, names, options);
    };
    const auto qualifier = at("SELECT e|.name FROM emp e");
    check(qualifier.items.size() == 1 && qualifier.items.front().insertText == "E",
          "Oracle qualifier was quoted or mixed with columns");
    const auto remote = at("SELECT a.| FROM ARCHIVE.EMP a");
    expect(remote, "OLD_NAME", CompletionKind::Column);
    check(!find(remote, "NAME", CompletionKind::Column), "Oracle mixed schemas");
    const auto result = at("SELECT e.| FROM APP.emp e");
    for (const auto &field : {"NAME", "User's name", "First\"Name"}) {
      const auto *item = find(result, field, CompletionKind::Column);
      check(item && !item->insertText.empty() && item->insertText.front() != '\'' &&
                compile(dialect, "SELECT e." + item->insertText + " FROM APP.emp e",
                        options.language, &oracle, names)->ok(),
            std::string("Oracle column lost its identifier spelling: ") + field);
    }
  }
}

void bindingCaseCompletion() {
  for (auto dialect : {Dialect::PostgreSQL, Dialect::Oracle}) {
    MemoryCatalog catalog;
    const NameResolutionContext names{"app", "public", dialect};
    for (const auto *table : {"EMP", "Emp", "emp"})
      catalog.tables.push_back({"app", "public", table, {{"NAME"}, {"Name"}, {"name"}}});
    for (unsigned limit : {1u, 50u}) {
      CompletionOptions options;
      options.maxItems = options.maxCatalogEntries = limit;
      const auto accept = [&](std::string sql, const std::string &label, CompletionKind kind) {
        const auto cursor = sql.find('|');
        sql.erase(cursor, 1);
        const auto r = completeSql(dialect, sql, cursor, &catalog, names, options);
        check(!r.items.empty() && r.items.front().label == label && r.items.front().kind == kind,
              "wrong binding case for " + sql + ", wanted " + label);
        const auto &item = r.items.front();
        sql.replace(item.replacement.begin, item.replacement.end - item.replacement.begin, item.insertText);
        const auto result = compile(dialect, sql, options.language, &catalog, names);
        check(result->ok() && !result->model.empty(), "failed to bind " + sql);
        const auto &query = result->model.front();
        if (kind == CompletionKind::Table) {
          check(query.tables.front().name.back() == label, "changed table in " + sql);
        } else {
          const auto &expr = query.expressions.at(query.projections.front().expression);
          check(expr.binding && expr.binding->column == (label == "NAME" ? 0u : label == "Name" ? 1u : 2u),
                "bound a different case-only column: " + sql);
        }
      };
      constexpr auto col = CompletionKind::Column;
      const auto native = canonicalIdentifier(dialect, "name", false);
      accept("SELECT e.Name| FROM emp e", native, col);
      accept("SELECT e.na| FROM emp e", native, col);
      accept("SELECT e.\"name|\" FROM emp e", "name", col);
      accept("SELECT \"Na|me\" FROM emp e", "Name", col);
      accept("SELECT * FROM Emp|", canonicalIdentifier(dialect, "emp", false), CompletionKind::Table);
      accept("SELECT * FROM \"emp|\"", "emp", CompletionKind::Table);
      accept("SELECT * FROM \"Em|p\"", "Emp", CompletionKind::Table);
    }
  }
}

void unfinishedPredicateCteScopes() {
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer, Dialect::Oracle, Dialect::SQLite}) {
    const auto name = [&](std::string s) { return canonicalIdentifier(dialect, std::move(s), false); };
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "public", name("employees"), {{name("id")}, {name("status")}}});
    catalog.tables.push_back({"app", "public", name("last_cte"), {{name("hidden")}}});
    std::string inner = "SELECT id AS emp_id FROM employees";
    for (int depth = 0; depth < 8; ++depth) {
      const auto alias = "layer" + std::to_string(depth);
      inner = "WITH " + alias + " AS (" + inner + ") SELECT a.* FROM " + alias + " a";
    }
    const auto head = "WITH last_cte AS (" + inner + ") SELECT b.| FROM last_cte b WHERE b.emp_id ";
    for (const auto *suffix : {"IN (", "IN ( /* x */ )", "NOT IN (1, ", "NOT IN (1, -- x\n)",
                               "IS ", "IS NOT ", "LIKE ", "LIKE (", "IN (SELECT id FROM employees WHERE id IN ())",
                               "IN ", "NOT IN ", "BETWEEN ", "NOT BETWEEN ", "BETWEEN 1 ", "BETWEEN 'x' ",
                               "= (", "!= (", "BETWEEN 1 AND ("}) {
      const auto result = complete(dialect, head + suffix, &catalog);
      expect(result, name("emp_id"), CompletionKind::Column);
      check(!find(result, name("hidden"), CompletionKind::Column) &&
                !find(result, name("status"), CompletionKind::Column),
            "recovered completion leaked base-table columns");
      check(result.replacement.begin == head.find('|') && result.replacement.end == head.find('|'),
            "tail recovery changed the original replacement range");
    }
    if (dialect == Dialect::PostgreSQL) {
      for (const auto *suffix : {"ILIKE ", "NOT ILIKE ", "IS DISTINCT FROM ", "IS NOT DISTINCT FROM "})
        expect(complete(dialect, head + suffix, &catalog), name("emp_id"), CompletionKind::Column);
    }
    if (dialect == Dialect::MySQL) {
      for (const auto *suffix : {"REGEXP ", "RLIKE ", "<=> "})
        expect(complete(dialect, head + suffix, &catalog), name("emp_id"), CompletionKind::Column);
    }
    auto unfinished = head + "IN (";
    unfinished.replace(unfinished.find('|'), 1, "emp_id");
    check(!compile(dialect, unfinished, {}, &catalog, {"app", "public", dialect})->syntaxValid,
          "editor repair leaked into compilation");
  }
}

void spannerTableCompletions() {
  constexpr auto keyword = CompletionKind::Keyword;
  constexpr auto column = CompletionKind::Column;
  for (bool pg : {false, true}) {
    const auto dialect = pg ? Dialect::PostgreSQL : Dialect::GoogleSql;
    const auto profile = pg ? SqlExtension::SpannerPostgres : SqlExtension::Spanner;
    const NameResolutionContext names{"app", pg ? "public" : "", dialect};
    CompletionOptions options;
    options.language.extension = profile;
    MemoryCatalog catalog;
    const auto typed = [&](std::string name, const char *type) {
      const auto resolved = catalogTypeFromText({dialect, profile}, type);
      check(resolved.has_value(), std::string("missing Spanner test type ") + type);
      return ColumnDefinition{std::move(name), valueCategory(*resolved), std::make_shared<const SqlType>(*resolved)};
    };
    catalog.tables.push_back({"app", names.schema, "parent_t", {typed("id", pg ? "BIGINT" : "INT64")}});
    catalog.tables.push_back({"app", names.schema, "orders",
                              {typed("id", pg ? "BIGINT" : "INT64"), typed("created_at", pg ? "TIMESTAMPTZ" : "TIMESTAMP")}});
    const auto at = [&](const std::string &sql) {
      lastCompletionInput = sql;
      return completeSql(dialect, sql, sql.size(), &catalog, names, options);
    };
    const std::string table = pg ? "CREATE TABLE child (id BIGINT PRIMARY KEY, ts TIMESTAMPTZ) " :
                                   "CREATE TABLE child (id INT64, ts TIMESTAMP) PRIMARY KEY (id) ";
    const auto start = table + (pg ? "" : ", ");
    const auto interleave = start + "INTERLEAVE ";
    const auto parent = interleave + "IN PARENT parent_t ";
    expect(at(start), "INTERLEAVE IN", keyword);
    expect(at(interleave), "IN", keyword);
    const auto sources = at(interleave + "IN ");
    expect(sources, "PARENT", keyword);
    expect(sources, "parent_t", CompletionKind::Table);
    expect(at(interleave + "IN PARENT "), "parent_t", CompletionKind::Table);
    expect(at(parent), "ON DELETE", keyword);
    check(!find(at(interleave + "IN parent_t "), "ON DELETE", keyword), "ON DELETE without PARENT");
    expect(at(parent + "ON "), "DELETE", keyword);
    expect(at(parent + "ON DELETE "), "CASCADE", keyword);
    expect(at(parent + "ON DELETE "), "NO ACTION", keyword);
    expect(at(parent + "ON DELETE NO "), "ACTION", keyword);
    const auto after = at(parent + "ON DELETE CASCADE " + (pg ? "" : ", "));
    expect(after, pg ? "TTL INTERVAL" : "ROW DELETION POLICY", keyword);
    check(!find(after, "INTERLEAVE IN", keyword), "duplicate table interleaving");
    std::string alter = "ALTER TABLE orders ";
    const std::string clause = pg ? "TTL" : "ROW DELETION POLICY";
    const auto add = "ADD " + clause, replace = (pg ? "ALTER " : "REPLACE ") + clause;
    const auto drop = "DROP " + clause;
    for (auto choice : {add, replace, drop}) expect(at(alter), choice, keyword);
    expect(at(alter + "ADD "), clause, keyword);
    if (pg) {
      expect(at(table + "TTL "), "INTERVAL", keyword);
      expect(at(alter + "ADD TTL INTERVAL '2 days' "), "ON", keyword);
      expect(at("CREATE INDEX ix ON orders (id) "), "INTERLEAVE IN", keyword);
      expect(at("CREATE INDEX ix ON orders (id) INTERLEAVE "), "IN", keyword);
      check(!find(at(alter), "RENAME COLUMN", keyword), "unsupported Spanner rename");
    } else {
      expect(at(start + "ROW "), "DELETION POLICY", keyword);
      expect(at(alter + "REPLACE ROW DELETION "), "POLICY", keyword);
      expect(at(start + "ROW DELETION POLICY ("), "OLDER_THAN", keyword);
      expect(at(start + "ROW DELETION POLICY (OLDER_THAN(ts, "), "INTERVAL", keyword);
      expect(at(start + "ROW DELETION POLICY (OLDER_THAN(ts, INTERVAL 7 "), "DAY", keyword);
      check(!find(at(table), "PRIMARY KEY", keyword), "duplicate Spanner primary key");
      check(!find(at("CREATE TABLE t(id INT64 PRIMARY KEY) "), "PRIMARY KEY", keyword),
            "duplicate inline Spanner primary key");
      expect(at("CREATE TABLE t(id INT64) "), "PRIMARY KEY", keyword);
    }
    const std::string policy = pg ? "TTL INTERVAL '1 day' ON " : "ROW DELETION POLICY (OLDER_THAN(";
    const auto inlineFields = at(start + policy);
    expect(inlineFields, "ts", column);
    check(!find(inlineFields, "id", column), "offered integer in CREATE retention policy");
    const auto *ts = find(inlineFields, "ts", column);
    const auto sql = start + policy + ts->insertText + (pg ? "" : ", INTERVAL 1 DAY))");
    check(compile(dialect, sql, options.language, &catalog, names)->ok(), "unusable TTL completion: " + sql);
    const auto catalogFields = at(alter + "ADD " + policy);
    expect(catalogFields, "created_at", column);
    check(!find(catalogFields, "id", column), "offered integer in ALTER retention policy");
    catalog.tables.back().spannerTtlColumn = "";
    expect(at(alter), add, keyword);
    check(!find(at(alter), replace, keyword) && !find(at(alter + "DROP "), clause, keyword),
          "Spanner suggested changing an absent policy");
    catalog.tables.back().spannerTtlColumn = "created_at";
    expect(at(alter), drop, keyword);
    expect(at(alter), replace, keyword);
    check(!find(at(alter + "ADD "), clause, keyword), "duplicate Spanner retention policy");
    options.language.extension = SqlExtension::None;
    check(!find(at(alter), add, keyword) && !find(at(alter), drop, keyword) &&
              !find(at(start), "INTERLEAVE IN", keyword), "Spanner options leaked into base dialect");
  }
}

void olapViewNameCompletion() {
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "mv_daily", {}, true, true, ObjectKind::MaterializedView});
  catalog.tables.push_back({"app", "", "mv_plain", {}, true, true, ObjectKind::View});
  catalog.tables.push_back({"other", "", "mv_remote", {}, true, true, ObjectKind::MaterializedView});
  constexpr auto dialect = Dialect::MySQL;
  constexpr auto view = CompletionKind::MaterializedView;
  for (const auto extension : {SqlExtension::Doris, SqlExtension::SelectDb, SqlExtension::StarRocks}) {
    const auto at = [&](std::string text) {
      lastCompletionInput = text;
      const auto cursor = text.find('|');
      text.erase(cursor, 1);
      CompletionOptions options;
      options.language.extension = extension;
      return completeSql(dialect, text, cursor, &catalog, {"app", "", dialect}, options);
    };
    if (extension == SqlExtension::StarRocks) {
      constexpr auto keyword = CompletionKind::Keyword;
      expect(at("CREATE MAT|"), "MATERIALIZED VIEW", keyword);
      expect(at("CREATE MATERIALIZED |"), "VIEW", keyword);
      const std::string head = "CREATE MATERIALIZED VIEW app.mv_new ";
      expect(at(head + "PAR|"), "PARTITION BY", keyword);
      expect(at(head + "DISTRIBUTED BY |"), "RANDOM", keyword);
      expect(at(head + "DISTRIBUTED BY |"), "HASH", keyword);
      expect(at(head + "PARTITION BY sold_at REFRESH |"), "ASYNC", keyword);
      expect(at(head + "REFRESH DEFERRED |"), "MANUAL", keyword);
      expect(at(head + "REFRESH ASYNC AS |"), "SELECT", keyword);
      check(!find(at(head + "REFRESH MANUAL |"), "REFRESH", keyword),
            "repeated refresh clause in view options");
    } else {
      check(!find(at("CREATE MAT|"), "MATERIALIZED VIEW", CompletionKind::Keyword),
            "StarRocks create syntax leaked into another dialect");
    }
    expect(at("DROP MAT|"), "MATERIALIZED VIEW", CompletionKind::Keyword);
    expect(at("DROP MATERIALIZED |"), "VIEW", CompletionKind::Keyword);
    const auto guarded = at("DROP MATERIALIZED VIEW |");
    expect(guarded, "IF EXISTS", CompletionKind::Keyword);
    expect(guarded, "mv_daily", view);
    expect(at("DROP MATERIALIZED VIEW IF |"), "EXISTS", CompletionKind::Keyword);
    expect(at("DROP MATERIALIZED VIEW IF EXISTS app.mv|"), "mv_daily", view);
    expect(at("SHOW CREATE MAT|"), "MATERIALIZED VIEW", CompletionKind::Keyword);
    expect(at("SHOW CREATE MATERIALIZED |"), "VIEW", CompletionKind::Keyword);
    for (const auto *head : {"SHOW CREATE MATERIALIZED VIEW ", "DROP MATERIALIZED VIEW ",
                             "DROP MATERIALIZED VIEW IF EXISTS "}) {
      check(!find(at(std::string(head) + "app.mv_daily |"), "mv_daily", view),
            "completed target offered a second materialized view");
      check(!find(complete(dialect, std::string(head) + "app.mv|", &catalog, ""), "mv_daily", view),
            "analytical target leaked into native MySQL");
    }
    const auto local = at("SHOW CREATE MATERIALIZED VIEW mv|");
    expect(local, "mv_daily", view);
    check(!find(local, "mv_plain", CompletionKind::View) && !find(local, "mv_remote", view),
          "SHOW CREATE MATERIALIZED VIEW mixed relation kinds or databases");
    const std::string text = "SHOW CREATE MATERIALIZED VIEW `app`.`mv_d|raft`;";
    const auto quoted = at(text);
    expect(quoted, "mv_daily", view);
    const auto &item = *find(quoted, "mv_daily", view);
    auto edited = text;
    edited.erase(edited.find('|'), 1);
    edited.replace(item.replacement.begin, item.replacement.end - item.replacement.begin, item.insertText);
    check(edited == "SHOW CREATE MATERIALIZED VIEW `app`.`mv_daily`;", "broken quoted MV replacement: " + edited);
    expect(at("SHOW CREATE MATERIALIZED VIEW other.mv|"), "mv_remote", view);
    check(!find(at("SHOW FULL CREATE MAT|"), "MATERIALIZED VIEW", CompletionKind::Keyword),
          "invalid FULL modifier offered an MV");
  }
  check(!find(complete(dialect, "SHOW CREATE MAT|"), "MATERIALIZED VIEW", CompletionKind::Keyword),
        "analytical SHOW CREATE leaked into MySQL");
}

void recursiveMemberCompletion() {
  auto catalog = fixture();
  constexpr auto table = CompletionKind::Table;
  for (const auto d : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::PostgreSQL,
                       Dialect::SQLServer, Dialect::Oracle, Dialect::SQLite}) {
    const bool explicitOnly = d != Dialect::SQLServer && d != Dialect::Oracle && d != Dialect::SQLite;
    const std::string prefix = explicitOnly ? "WITH RECURSIVE " : "WITH ";
    const auto name = canonicalIdentifier(d, "seeds", false);
    const auto col = canonicalIdentifier(d, "step_no", false);
    const std::string body = "seeds(step_no) AS (SELECT 1" +
        std::string(d == Dialect::Oracle ? " FROM dual" : "") + " UNION ALL SELECT ";
    for (const auto *tail : {"", ") SELECT * FROM seeds"}) {
      const auto text = prefix + body + "step_no+1 FROM se|eds s" + tail;
      const auto result = complete(d, text, &catalog);
      expect(result, name, table);
      const auto &item = *find(result, name, table);
      check(item.replacement.begin == text.find("se|eds") && item.replacement.end == item.replacement.begin + 5,
            "recursive CTE name replacement split the identifier");
      expect(complete(d, prefix + body + "s.| FROM seeds s" + tail, &catalog), col, CompletionKind::Column);
    }
    for (const auto *arm : {"1 FROM public.see|", "1 FROM (SELECT * FROM see|) nested",
                            "1 FROM seeds s JOIN see| t ON 1=1"})
      check(!find(complete(d, prefix + body + arm + ") SELECT * FROM seeds", &catalog), name, table),
            "recursive CTE leaked into an invalid source");
    check(!find(complete(d, prefix + "seeds(step_no) AS (SELECT 1 FROM see| UNION ALL SELECT 2) SELECT 1",
                         &catalog), name, table), "recursive CTE leaked into the anchor");
    if (explicitOnly)
      check(!find(complete(d, "WITH " + body + "1 FROM see|) SELECT * FROM seeds", &catalog), name, table),
            "plain WITH enabled explicit recursion");
  }
}

void statementSnippetBoundaries() {
  auto catalog = fixture();
  catalog.routines.push_back({"app", "public", "sf", 0, 0, false, false});
  constexpr auto snippet = CompletionKind::Snippet;
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer,
                             Dialect::Oracle, Dialect::SQLite}) {
    const std::string sql = "/* 查询😀 */ sF|; SELECT 2";
    const auto result = complete(dialect, sql, &catalog);
    const auto *item = find(result, "SELECT * FROM", snippet);
    check(item && item == &result.items.front(), "sf did not prioritize the query template");
    check(item->insertText.substr(item->cursor, item->selection) == "table_name",
          "sf did not select the table placeholder");
    auto edited = sql;
    edited.erase(sql.find('|'), 1);
    edited.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(edited == "/* 查询😀 */ SELECT * FROM table_name; SELECT 2", "sf changed the surrounding SQL");
    for (const auto *query : {"s|", "sf|x", "sf| FROM users", "SELECT sf| FROM users",
                              "SELECT * FROM sf|", "SELECT u.sf| FROM users u", "-- sf|", "SELECT 'sf|'"})
      check(!find(complete(dialect, query, &catalog), "SELECT * FROM", snippet),
            "sf expanded outside a statement boundary");
    CompletionOptions options;
    options.snippets = false;
    check(!find(completeSql(dialect, "sf", 2, &catalog, {"app", "public", dialect}, options),
                "SELECT * FROM", snippet), "disabled snippets still expanded sf");
  }
}

void identifierInitials() {
  std::vector<std::size_t> positions;
  check(matchIdentifierInitials("unitIdentifier", "UI", &positions) != InitialsMatch::None &&
        positions == std::vector<std::size_t>{0, 4}, "matched inside the first word");
  check(matchIdentifierInitials("HTTPClient", "HC", &positions) != InitialsMatch::None &&
        positions == std::vector<std::size_t>{0, 4}, "lost acronym boundary");
  check(matchIdentifierInitials("user_id", "UID", &positions) != InitialsMatch::None &&
        positions == std::vector<std::size_t>{0, 5, 6}, "lost final word prefix");
  check(matchIdentifierInitials("业务_id", "业务I") == InitialsMatch::None,
        "ASCII initials matched a partial Unicode character");
  check(matchIdentifierInitials("uuid", "UID") == InitialsMatch::None &&
        matchIdentifierInitials("audit_id", "UI") == InitialsMatch::None,
        "substring mistaken for initials");
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer, Dialect::Oracle}) {
    MemoryCatalog catalog;
    const auto schema = dialect == Dialect::Oracle ? "APP" : "public";
    const auto table = canonicalIdentifier(dialect, "events", false);
    catalog.tables.push_back({"app", schema, table, {{"audit_id"}, {"uuid"}, {"user_id"},
                                                    {"unitIdentifier"}, {"ui_label"}, {"ui"}}});
    const auto result = complete(dialect, "SELECT e.ui| FROM events e", &catalog, schema);
    const auto *mixed = find(result, "unitIdentifier", CompletionKind::Column);
    const auto quoted = dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle;
    check(mixed && mixed->insertText == (quoted ? "\"unitIdentifier\"" : "unitIdentifier"),
          "initials completion lost identifier spelling or quoting");
    const auto score = [&](const char *label) {
      const auto *item = find(result, label, CompletionKind::Column);
      check(item, std::string("missing ranked column ") + label);
      return item->priority;
    };
    check(score("ui") > score("ui_label") && score("ui_label") > score("user_id") &&
          score("unitIdentifier") > score("uuid") && score("user_id") > score("uuid") &&
          score("uuid") > score("audit_id"), "identifier initials ranked outside their match tier");
    const auto ranked = complete(dialect, "SELECT e.u_id| FROM events e", &catalog, schema);
    check(!ranked.items.empty() && ranked.items.front().label == "user_id",
          "substring outranked an underscored abbreviation");
  }
}

void groupingExpansion() {
  const auto catalog = fixture();
  const auto pg = Dialect::PostgreSQL;
  const auto snippet = CompletionKind::Snippet;
  const auto label = "按所选字段分组";
  for (auto dialect : {pg, Dialect::MySQL, Dialect::SQLServer, Dialect::SQLite, Dialect::Oracle}) {
    auto tables = catalog;
    const std::string schema = dialect == Dialect::Oracle ? "PUBLIC" : "public";
    if (dialect == Dialect::Oracle) {
      tables.tables = {{"app", schema, "USERS", {{"ID", ValueType::Integer}, {"NAME", ValueType::String}}, true, true}};
    }
    const std::string sql = "SELECT u.id AS code, u.name, id AS again, COUNT(*) AS total "
                            "FROM users u GROUP BY |ORDER BY u.name";
    const auto result = complete(dialect, sql, &tables, schema);
    const auto *item = find(result, label, snippet);
    const auto pos = sql.find('|');
    check(item && item->replacement.begin == pos && item->replacement.end == pos,
          "grouping snippet replaced the next clause");
    check(item->insertText == (dialect == Dialect::Oracle ? "U.ID, U.NAME " : "u.id, u.name "),
          "grouping used output aliases, aggregates or duplicate inputs");
    auto edited = sql;
    edited.replace(pos, 1, item->insertText);
    check(compile(dialect, edited, {}, &tables, {"app", schema, dialect})->ok(),
          "accepted grouping snippet did not compile");
  }
  const auto exact = [&](const char *sql, const char *keys) {
    const auto result = complete(pg, sql, &catalog);
    const auto *item = find(result, label, snippet);
    check(item && item->insertText == keys, "incorrect grouping keys for " + lastCompletionInput);
  };
  exact("SELECT u.\"DisplayName\", u.id FROM users u GROUP BY |;", "u.\"DisplayName\", u.id");
  exact("WITH x AS (SELECT id, name FROM users) SELECT id, name FROM x GROUP BY |", "id, name");
  exact("SELECT u.id FROM users u WHERE EXISTS (SELECT o.id, o.amount FROM orders o GROUP BY |)", "o.id, o.amount");
  for (const auto *sql : {"SELECT u.id, COUNT(*) FROM users u GROUP BY |",
                          "SELECT *, COUNT(*) FROM users GROUP BY |",
                          "SELECT name, id, lower(name) FROM users GROUP BY |",
                          "SELECT name, id, COUNT(*) OVER () FROM users GROUP BY |",
                          "SELECT name, id FROM users GROUP BY |, id",
                          "SELECT name, id FROM users GROUP BY id, |",
                          "SELECT name, id FROM users GROUP BY (|)",
                          "SELECT name, id FROM users ORDER BY |",
                          "SELECT name, unknown_field FROM users GROUP BY |",
                          "SELECT u.id FROM users u WHERE EXISTS (SELECT o.id, u.name FROM orders o GROUP BY |)"})
    check(!find(complete(pg, sql, &catalog), label, snippet), std::string("unsafe grouping after ") + sql);
  CompletionOptions options;
  options.snippets = false;
  const std::string query = "SELECT name, id FROM users GROUP BY ";
  check(!find(completeSql(pg, query, query.size(), &catalog, {"app", "public", pg}, options), label, snippet),
        "disabled grouping snippet was offered");
}

void derivedColumnComments() {
  auto catalog = fixture();
  catalog.tables.front().columns[1].comment = "客户名称";
  catalog.tables[1].columns.front().comment = "订单编号";
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer, Dialect::SQLite}) {
    const auto verify = [&](const std::string &sql, const char *name, const char *comment) {
      const auto result = complete(dialect, sql, &catalog);
      const auto *item = find(result, name, CompletionKind::Column);
      check(item && item->comment == comment && item->insertText == name, "incorrect derived comment: " + sql);
    };
    verify("WITH t AS (SELECT name FROM users) SELECT t.| FROM t", "name", "客户名称");
    verify("WITH t(nick) AS (SELECT name FROM users) SELECT t.| FROM t", "nick", "客户名称");
    verify("WITH t AS (SELECT name FROM users), u AS (SELECT * FROM t) SELECT u.| FROM u", "name", "客户名称");
    verify("SELECT t.| FROM (SELECT name AS nick FROM users) t", "nick", "客户名称");
    verify("SELECT t.| FROM (SELECT u.* FROM users u) t", "name", "客户名称");
    const auto joined = "SELECT t.| FROM (SELECT u.name AS nick, o.id AS code FROM users u JOIN orders o ON o.user_id=u.id) t";
    verify(joined, "code", "订单编号");
    verify(joined, "nick", "客户名称");
    verify("SELECT t.| FROM (SELECT upper(name) AS name FROM users) t", "name", "");
    verify("WITH t AS (SELECT name FROM users UNION ALL SELECT name FROM users) SELECT t.| FROM t", "name", "");
  }
  // Large catalog strings should not crowd out the remaining column names.
  catalog.tables.front().columns[1].comment.assign(2048, 'x');
  CompletionOptions options;
  options.language.limits.sourceBytes = 1024;
  const std::string sql = "WITH t AS (SELECT name FROM users) SELECT t. FROM t";
  const auto result = completeSql(Dialect::PostgreSQL, sql, sql.find(" FROM t"), &catalog,
                                  {"app", "public", Dialect::PostgreSQL}, options);
  const auto *item = find(result, "name", CompletionKind::Column);
  check(item && item->comment.empty(), "unbounded metadata in derived comment");
}

void projectionExpansion() {
  auto catalog = fixture();
  auto &users = catalog.tables.front();
  users.columns.push_back({"order", ValueType::String});
  users.columns.push_back({"private_id", ValueType::Integer});
  users.columns.back().hidden = true;
  const auto pg = Dialect::PostgreSQL;
  const auto expand = [&](Dialect dialect, std::string marked, const std::string &expected,
                          bool trailingSpace = false) {
    const auto result = complete(dialect, marked, &catalog, dialect == Dialect::Oracle ? "PUBLIC" : "public");
    const auto *item = find(result, "展开全部字段", CompletionKind::Snippet);
    check(item && item->cursor + std::size_t(trailingSpace) == item->insertText.size(),
          "no projection expansion for " + marked);
    marked.erase(marked.find('|'), 1);
    marked.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(marked == expected, "wrong expanded projection: " + marked);
  };
  expand(pg, "/* 查询😀 */ SELECT DISTINCT *| /* keep */ FROM users;",
         "/* 查询😀 */ SELECT DISTINCT id, name, \"DisplayName\", \"order\" /* keep */ FROM users;");
  expand(pg, "SELECT \"u\".|* FROM users \"u\" JOIN orders o ON o.id=\"u\".id",
         "SELECT \"u\".id, \"u\".name, \"u\".\"DisplayName\", \"u\".\"order\" FROM users \"u\" JOIN orders o ON o.id=\"u\".id");
  expand(pg, "WITH u(k, v) AS (SELECT id, name FROM users) SELECT *| FROM u",
         "WITH u(k, v) AS (SELECT id, name FROM users) SELECT k, v FROM u");
  expand(pg, "SELECT * FROM users u WHERE EXISTS (SELECT u.*| FROM orders u)",
         "SELECT * FROM users u WHERE EXISTS (SELECT u.id, u.user_id, u.amount FROM orders u)");
  expand(Dialect::SQLServer, "SELECT ALL | FROM users", "SELECT ALL id, name, DisplayName, [order] FROM users");
  expand(Dialect::SQLite, "SELECT |* FROM users", "SELECT id, name, DisplayName, \"order\" FROM users");
  expand(Dialect::MySQL, "SELECT u.| FROM users u", "SELECT u.id, u.name, u.DisplayName, u.`order` FROM users u");
  expand(pg, "SELECT (SELECT 1),o.*|, 2 FROM orders o",
         "SELECT (SELECT 1),o.id, o.user_id, o.amount, 2 FROM orders o");
  expand(pg, "SELECT /* 查询😀 */ u.*| /* keep */, o.* FROM users u JOIN orders o ON u.id=o.user_id",
         "SELECT /* 查询😀 */ u.id, u.name, u.\"DisplayName\", u.\"order\" /* keep */, o.* FROM users u JOIN orders o ON u.id=o.user_id");
  expand(pg, "SELECT 1; SELECT u.*, o.|* FROM users u JOIN orders o ON u.id=o.user_id",
         "SELECT 1; SELECT u.*, o.id, o.user_id, o.amount FROM users u JOIN orders o ON u.id=o.user_id");
  expand(Dialect::MySQL, "SELECT 1,o.|,3 FROM orders o", "SELECT 1,o.id, o.user_id, o.amount,3 FROM orders o");
  expand(Dialect::SQLServer, "SELECT TOP (5) o.*| FROM orders o", "SELECT TOP (5) o.id, o.user_id, o.amount FROM orders o");
  expand(Dialect::SQLite, "SELECT 1,|*,2 FROM orders", "SELECT 1,id, user_id, amount,2 FROM orders");
  expand(pg, "SELECT id, u.*|FROM users u",
         "SELECT id, u.id, u.name, u.\"DisplayName\", u.\"order\" FROM users u", true);
  expand(pg, "SELECT public.users.*| FROM users",
         "SELECT public.users.id, public.users.name, public.users.\"DisplayName\", public.users.\"order\" FROM users");
  expand(Dialect::SQLServer, "SELECT [app].[public].[users].|* FROM [app].[public].[users]",
         "SELECT [app].[public].[users].id, [app].[public].[users].name, [app].[public].[users].DisplayName, "
         "[app].[public].[users].[order] FROM [app].[public].[users]");
  expand(Dialect::MySQL, "SELECT `app`.users.*| FROM app.users",
         "SELECT `app`.users.id, `app`.users.name, `app`.users.DisplayName, `app`.users.`order` FROM app.users");
  const auto absent = [&](const char *sql) {
    check(!find(complete(pg, sql, &catalog), "展开全部字段", CompletionKind::Snippet),
          std::string("unsafe projection expansion for ") + sql);
  };
  for (const auto *sql : {"SELECT *| FROM users JOIN orders USING(id)", "SELECT |id FROM users",
                          "SELECT u.*| FROM users u JOIN orders u ON u.id = u.id",
                          "SELECT * FROM users WHERE |", "SELECT | FROM missing", "SELECT COUNT(*|) FROM users",
                          "SELECT id *| FROM users", "SELECT *| FROM (SELECT id, id FROM users) q"})
    absent(sql);
  for (std::string sql : {"SELECT COUNT(*|) FROM users", "SELECT id *| FROM users", "SELECT *| + 1 FROM users",
                          "SELECT 1, u.id *|, 3 FROM users u", "SELECT COALESCE(1, u.*|, 3) FROM users u",
                          "SELECT id FROM users u ORDER BY id,u.|*,name",
                          "SELECT id FROM users u WHERE id IN (1,u.*|,2)",
                          "SELECT __nvd_completion__, COALESCE(1, *|, 3) FROM users"}) {
    const auto at = sql.find('|');
    const auto result = complete(pg, sql, &catalog);
    check(result.replacement.begin == at && result.replacement.end == at, "non-projection star consumed: " + sql);
    check(!find(result, "展开全部字段", CompletionKind::Snippet), "non-projection star expanded: " + sql);
  }
  CompletionOptions options;
  options.maxCatalogEntries = 2;
  check(!find(completeSql(pg, "SELECT * FROM users", 8, &catalog, {"app", "public", pg}, options),
              "展开全部字段", CompletionKind::Snippet), "expanded only a prefix of the columns");
  options.maxCatalogEntries = 128;
  options.snippets = false;
  check(!find(completeSql(pg, "SELECT * FROM users", 8, &catalog, {"app", "public", pg}, options),
              "展开全部字段", CompletionKind::Snippet), "disabled snippets still expanded the projection");
  struct StaleCatalog final : CatalogSnapshot {
    MemoryCatalog data = fixture();
    bool current() const override { return false; }
    std::optional<TableDefinition> findTable(const NameResolutionContext &context,
                                             const std::vector<std::string> &name) const override {
      return data.findTable(context, name);
    }
  } stale;
  check(!find(complete(pg, "SELECT *| FROM users", &stale), "展开全部字段", CompletionKind::Snippet),
        "expanded a stale catalog");
  users.complete = false;
  absent("SELECT *| FROM users");
  users.complete = true;
  absent("SELECT public.users.*| FROM public.users users");
  absent("SELECT other.users.*| FROM public.users");
  users.schema = "PUBLIC";
  users.name = "USERS";
  users.columns = {{"ID", ValueType::Integer}, {"ORDER", ValueType::String}, {"a\"b", ValueType::String}};
  expand(Dialect::Oracle, "SELECT u.*| FROM users u", "SELECT u.ID, u.\"ORDER\", u.\"a\"\"b\" FROM users u");
  catalog = fixture();
  catalog.tables.push_back({"app", "archive space", "users",
                            {{"id", ValueType::Integer}, {"label", ValueType::String}}});
  expand(pg, "SELECT \"archive space\" /* keep */.users.*| FROM users JOIN \"archive space\".users ON 1=1",
         "SELECT \"archive space\" /* keep */.users.id, \"archive space\".users.label "
         "FROM users JOIN \"archive space\".users ON 1=1");
  absent("SELECT users.*| FROM users JOIN \"archive space\".users ON 1=1");
}

void sqlServerDeclarationCompletion() {
  const auto ms = Dialect::SQLServer;
  auto catalog = fixture();
  const auto at = [&](std::string sql, CompletionOptions options = {}) {
    lastCompletionInput = sql;
    auto pos = sql.find('|');
    sql.erase(pos, 1);
    return completeSql(ms, sql, pos, &catalog, {"app", "public", ms}, options);
  };
  for (const auto *sql : {"dec|", "SELECT 1;\nGO\n/* 声明😀 */ decl|", "BEGIN\ndec|\nEND",
                          "CREATE PROCEDURE p AS BEGIN dec| END", "DECLARE @a INT; decl|"})
    expect(at(sql), "DECLARE", CompletionKind::Keyword);
  for (const auto *sql : {"DECLARE @name nv|", "DECLARE @id INT, @name AS nv|",
                          "CREATE PROCEDURE p @name nv| AS SELECT 1",
                          "CREATE FUNCTION f(@id int) RETURNS nv| AS BEGIN RETURN '' END",
                          "CREATE PROCEDURE p AS BEGIN DECLARE @name AS nv| END",
                          "CREATE PROCEDURE p AS BEGIN DECLARE @id int, @s nv|",
                          "CREATE PROCEDURE p AS BEGIN DECLARE @id int, @s AS nv| END"}) {
    const auto choices = at(sql);
    expect(choices, "NVARCHAR", CompletionKind::Type);
    check(!find(choices, "CONVERT", CompletionKind::Function), "type slot offered a function");
  }
  expect(at("CREATE FUNCTION f(@p de|) RETURNS INT AS BEGIN RETURN 1 END"),
         "DECIMAL", CompletionKind::Type);
  const auto blank = at("DECLARE @total INT; DECLARE |;");
  for (const auto *label : {"@name INT", "@rows TABLE"}) {
    const auto *item = find(blank, label, CompletionKind::Snippet);
    check(item && item->cursor == 1 && item->selection == 4 &&
          item->replacement.begin == item->replacement.end, "bad T-SQL declaration placeholder");
    const auto statement = "DECLARE " + item->insertText + ";";
    check(compile(ms, statement)->ok(), "declaration template cannot be compiled: " + statement);
  }
  check(blank.items.size() == 2, "declaration offered unrelated expressions");
  CompletionOptions noTemplates;
  noTemplates.snippets = false;
  check(at("DECLARE |", noTemplates).items.empty(), "disabled declaration templates");
  CompletionOptions list;
  list.columnListOnly = true;
  check(at("DECLARE |", list).items.empty(), "punctuation request offered a declaration");
  CompletionOptions lower;
  lower.keywordCase = KeywordCase::Lower;
  lower.maxItems = 1;
  auto one = at("DECLARE |", lower);
  check(one.items.size() == 1 && one.items.front().insertText == "@name int",
        "declaration ignored casing or item limit");
  for (const auto *sql : {"DECLARE |@n INT", "DECLARE @|", "DECLARE @total INT; DECLARE @to|",
                          "DECLARE @total INT, @to|", "DECLARE @total INT; DECLARE @to| TABLE (id int)",
                          "CREATE PROCEDURE p @total int AS BEGIN DECLARE @to| INT END"}) {
    auto result = at(sql);
    check(result.items.empty() && result.suppressed, std::string("suggested a new binding to itself: ") + sql);
  }
  const auto assignment = at("DECLARE @total INT; SET @total = @|");
  expect(assignment, "@total", CompletionKind::Variable);
  check(std::none_of(assignment.items.begin(), assignment.items.end(), [](const auto &item) {
          return item.kind == CompletionKind::Function;
        }), "function replaced a variable reference");
  expect(at("DECLARE @total INT; DECLARE @copy INT = @to|"), "@total", CompletionKind::Variable);
  check(!find(at("DECLARE @total INT;\nGO\nDECLARE @copy INT = @to|"), "@total", CompletionKind::Variable),
        "declaration initializer leaked across GO");
  expect(at("DECLARE @rows TABLE (id INT); SELECT * FROM @ro|"), "@rows", CompletionKind::Table);
}

void sqlServerConversionCompletion() {
  constexpr auto ms = Dialect::SQLServer;
  auto catalog = fixture();
  catalog.tables.front().columns.push_back({"varchar_name", ValueType::String});
  const auto at = [&](const std::string &text) { return complete(ms, text, &catalog); };
  for (const auto *input : {"SELECT CONVERT(var|,name) FROM users", "SELECT TRY_CAST(name AS va|) FROM users",
                            "SELECT CONVERT(var|", "SELECT TRY_CONVERT(var|) FROM users",
                            "SELECT CONVERT(datetime,CONVERT(var|,name),120) FROM users",
                            "SELECT * FROM users WHERE TRY_CONVERT(var|,name) IS NULL"}) {
    const auto result = at(input);
    expect(result, "VARCHAR", CompletionKind::Type);
    check(!find(result, "varchar_name", CompletionKind::Column), "a column leaked into the target type");
  }
  const std::string marked = "/* 日期😀 */ SELECT TRY_CONVERT(/* type */ nv|archar(30),name) FROM users";
  const auto typed = at(marked);
  const auto *type = find(typed, "NVARCHAR", CompletionKind::Type);
  check(type && type->replacement.begin == marked.find("nv|") &&
        type->replacement.end == marked.find("(30)") - 1 && type->insertText == "NVARCHAR",
        "replacing the type consumed its width, comment or following argument");
  CompletionOptions punctuated;
  punctuated.columnListOnly = true;
  const std::string opening = "SELECT CONVERT(";
  const auto types = completeSql(ms, opening, opening.size(), &catalog, {"app", "public", ms}, punctuated);
  for (const auto *target : {"INT", "NVARCHAR", "DECIMAL", "DATETIME", "DATETIMEOFFSET", "VARBINARY"})
    expect(types, target, CompletionKind::Type);
  for (const auto *input : {"SELECT CONVERT(VARCHAR(20), na|) FROM users",
                            "SELECT TRY_CONVERT(decimal(9,2),u.na|) FROM users u",
                            "SELECT TRY_CAST(na| AS int) FROM users", "SELECT CONVERT(datetime,name,na|) FROM users"}) {
    const auto result = at(input);
    expect(result, "name", CompletionKind::Column);
    check(!find(result, "NCHAR", CompletionKind::Type), "target type leaked into value or style expression");
  }
  for (const auto *input : {"SELECT dbo.convert(va|) FROM users", "SELECT [convert](va|) FROM users"}) {
    const auto ordinary = at(input);
    expect(ordinary, "varchar_name", CompletionKind::Column);
    check(!find(ordinary, "VARCHAR", CompletionKind::Type), "ordinary function treated as built-in CONVERT");
  }
  for (const std::string name : {"CONVERT", "TRY_CONVERT", "TRY_CAST"}) {
    const auto result = at("SELECT " + name + (name == "TRY_CAST" ? "|(name AS int)" : "|(int,name)") + " FROM users");
    const auto *item = find(result, name, CompletionKind::Function);
    const auto signature = name == "TRY_CAST" ? "(expression AS data_type)" : "(data_type, expression [, style])";
    check(item && item->detail == name + signature && item->insertText == name,
          "incorrect SQL Server signature or duplicate parentheses");
  }
}

void sqlServerPhysicalTemporaryNames() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  const auto add = [&](const std::string &name) {
    catalog.tables.push_back({"tempdb", "dbo", name, {{"cached", ValueType::Integer}}, true, true});
  };
  const auto physical = "#stage" + std::string(110, '_') + "00000000AF20";
  add(physical);
  add("#stage" + std::string(110, '_') + "00000000AF21");
  const auto exact = "#" + std::string(113, 'a') + "表_";
  const auto global = "##" + std::string(120, 'b');
  add(exact);
  add(global);
  add("##team");
  const auto at = [&](std::string text, std::size_t limit = 4096) {
    const auto pos = text.find('|');
    text.erase(pos, 1);
    CompletionOptions options;
    options.maxCatalogEntries = limit;
    return completeSql(dialect, text, pos, &catalog, {"tempdb", "dbo", dialect}, options);
  };
  for (const auto *text : {"SELECT * FROM |", "SELECT * FROM #|", "SELECT * FROM tempdb.dbo.[#|]",
                           "DROP TABLE #|"}) {
    const auto result = at(text);
    for (const auto &item : result.items)
      check(item.label.find("00000000AF2") == std::string::npos &&
            item.insertText.find("00000000AF2") == std::string::npos,
            "SQL Server physical temp table name escaped the catalog");
    check(!find(result, "#stage", CompletionKind::Table), "guessed a local name from another session");
  }
  expect(at("SELECT * FROM |", 1), exact, CompletionKind::Table);
  expect(at("SELECT * FROM ##|"), global, CompletionKind::Table);
  const auto local = at("CREATE TABLE #stage_(sku int); SELECT * FROM #sta|");
  expect(local, "#stage_", CompletionKind::Table);
  check(!find(local, physical, CompletionKind::Table), "physical duplicate shadowed a local declaration");
  const auto remote = complete(dialect, "SELECT * FROM tempdb..##te|", &catalog, "dbo");
  const auto *team = find(remote, "##team", CompletionKind::Table);
  check(team && team->insertText == "##team" && team->replacement.begin == std::string("SELECT * FROM tempdb..").size(),
        "cached global temporary table replaced an existing separator");
}

void mySqlConversionCompletion() {
  constexpr auto my = Dialect::MySQL;
  auto catalog = fixture();
  expect(complete(my, "SELECT CONV|"), "CONVERT", CompletionKind::Function);
  expect(complete(my, "SELECT CONVERT(u.na|) FROM users u", &catalog), "name", CompletionKind::Column);
  expect(complete(my, "SELECT CONVERT(COALESCE(1,0), uns|)"), "UNSIGNED", CompletionKind::Type);
  expect(complete(my, "SELECT CONVERT(1 US|)"), "USING", CompletionKind::Keyword);
  const std::string sql = "SELECT CONVERT('中文' USING utf|) AS label";
  const auto charsets = complete(my, sql);
  const auto *utf = find(charsets, "utf8mb4", CompletionKind::Keyword);
  check(utf && utf->replacement.begin == sql.find("utf") && utf->replacement.end == sql.find('|'),
        "charset must replace only the prefix after USING");
  auto applied = sql;
  applied.replace(utf->replacement.begin, utf->replacement.end - utf->replacement.begin + 1, utf->insertText);
  check(compile(my, applied)->ok(), "selected charset must recompile");
  expect(complete(my, "SELECT CAST(1 AS CHAR(8) CHARACTER SET lati|)"), "latin1", CompletionKind::Keyword);
  check(!find(complete(my, "SELECT app.CONVERT(1, uns|)"), "UNSIGNED", CompletionKind::Type),
        "qualified routines have ordinary expression arguments");
  check(!find(complete(my, "SELECT CONVERT(1, DECIMAL(10, |))"), "UNSIGNED", CompletionKind::Type),
        "precision arguments are not new type positions");
}

void interSystemsPredicateCompletion() {
  auto catalog = fixture();
  for (auto dialect : {Dialect::Iris, Dialect::Cache}) {
    const auto at = [&](const std::string &sql) { return complete(dialect, sql, &catalog); };
    for (const auto *sql : {"SELECT %| id FROM users", "SELECT %no| id FROM users"})
      expect(at(sql), "%NOLOCK", CompletionKind::Keyword);
    check(!find(at("SELECT DISTINCT %no| id FROM users"), "%NOLOCK", CompletionKind::Keyword),
          "%NOLOCK after DISTINCT");
    for (const auto *sql : {"SELECT * FROM users WHERE name %|",
                            "SELECT * FROM users WHERE name %st|",
                            "SELECT CASE WHEN name %st| FROM users"})
      expect(at(sql), "%STARTSWITH", CompletionKind::Keyword);
    std::string input = "/* 测试😀 */ SELECT id FROM users WHERE name %st|artswith 'a;z'";
    const auto suggestions = at(input);
    const auto *op = find(suggestions, "%STARTSWITH", CompletionKind::Keyword);
    check(op && op->replacement.begin == input.find('%'), "operator completion left a second percent");
    input.erase(input.find('|'), 1);
    input.replace(op->replacement.begin, op->replacement.end - op->replacement.begin, op->insertText);
    check(input == "/* 测试😀 */ SELECT id FROM users WHERE name %STARTSWITH 'a;z'",
          "operator completion changed surrounding tokens");
    for (std::string predicate : {"[", "%STARTSWITH"}) {
      const auto left = "SELECT CASE WHEN name " + predicate + " ";
      const auto rhs = at(left + "| FROM users");
      expect(rhs, "name", CompletionKind::Column);
      check(!find(rhs, "THEN", CompletionKind::Keyword), "incomplete predicate offered THEN");
      const auto then = at(left + "'x' | FROM users");
      check(!then.items.empty() && then.items.front().label == "THEN", "lost CASE condition scope");
      expect(at(left + "'x' THEN id | FROM users"), "ELSE", CompletionKind::Keyword);
      expect(at(left + "'x' THEN id ELSE 0 | FROM users"), "END", CompletionKind::Keyword);
      const auto continuation = at("SELECT id FROM users WHERE name " + predicate + " 'x' |");
      expect(continuation, "AND", CompletionKind::Keyword);
      expect(continuation, "OR", CompletionKind::Keyword);
      check(!find(continuation, "name", CompletionKind::Column), "predicate offered a free column");
    }
    expect(at("SELECT CASE WHEN name [ 'x' THEN CASE WHEN id=1 THEN 2 END | FROM users"),
           "ELSE", CompletionKind::Keyword);
    expect(at("SELECT id FROM users WHERE name [ 'a;😀'; SELECT u.n| FROM users u"),
           "name", CompletionKind::Column);
    check(!find(at("SELECT CASE WHEN name [ 'x' th| THEN 1 END FROM users"),
                "THEN", CompletionKind::Keyword), "duplicated following THEN");
  }
  check(!find(complete(Dialect::PostgreSQL, "SELECT %no| FROM users", &catalog), "%NOLOCK",
              CompletionKind::Keyword), "InterSystems modifier leaked into PostgreSQL");
}

void automaticAliasCompletion() {
  auto catalog = fixture();
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer,
                       Dialect::Oracle, Dialect::SQLite}) {
    const auto at = [&](std::string sql, bool automatic = true) {
      lastCompletionInput = sql;
      const auto pos = sql.find('|');
      sql.erase(pos, 1);
      CompletionOptions options;
      options.automatic = automatic;
      return completeSql(dialect, sql, pos, &catalog, {"app", "public", dialect}, options);
    };
    for (const auto *sql : {"SELECT id a| FROM users", "SELECT id abc| FROM users",
                            "SELECT SUM(id) a| FROM users", "SELECT 1, 2 a|",
                            "SELECT * FROM users a|", "SELECT * FROM users u, orders a|",
                            "SELECT * FROM users u JOIN orders a|",
                            "SELECT * FROM users u JOIN orders a| ON u.id=a.user_id",
                            "SELECT * FROM (SELECT id FROM users) a|",
                            "WITH q AS (SELECT id FROM users) SELECT * FROM q a|",
                            "SELECT 1 FROM orders WHERE EXISTS (SELECT id FROM users a|)",
                            "/* 注释😀 */ SELECT id /* name */ a| FROM users",
                            "SELECT id wh|ole FROM users", "SELECT id FROM users wh|ole",
                            "SELECT id AS a| FROM users"}) {
      const auto result = at(sql);
      check(result.suppressed && result.items.empty() && result.diagnostics.empty(),
            std::string("automatic completion interrupted an alias: ") + sql);
    }
    expect(at("SELECT id fr|"), "FROM", CompletionKind::Keyword);
    expect(at("SELECT id as|"), "AS", CompletionKind::Keyword);
    expect(at("SELECT * FROM users wh|"), "WHERE", CompletionKind::Keyword);
    expect(at("SELECT * FROM users jo|"), "JOIN", CompletionKind::Keyword);
    expect(at("SELECT * FROM users u JOIN orders on|"), "ON", CompletionKind::Keyword);
    expect(at("SELECT id a| FROM users", false), "AS", CompletionKind::Keyword);
    expect(at("SELECT id f|", false), "FROM", CompletionKind::Keyword);
    expect(at("SELECT id |"), "FROM", CompletionKind::Keyword);
    if (dialect != Dialect::Oracle) {
      expect(at("SELECT id, n| FROM users"), "name", CompletionKind::Column);
      expect(at("SELECT id + i| FROM users"), "id", CompletionKind::Column);
      expect(at("SELECT a.n| FROM users a"), "name", CompletionKind::Column);
      expect(at("SELECT * FROM users a WHERE n|"), "name", CompletionKind::Column);
      expect(at("SELECT * FROM u|"), "users", CompletionKind::Table);
    }
  }
}

void replacementAndAliasSites() {
  auto catalog = fixture();
  const auto pg = Dialect::PostgreSQL;
  const auto mysql = Dialect::MySQL;
  const auto sqlServer = Dialect::SQLServer;
  const auto accept = [&](Dialect dialect, std::string marked, const char *label, CompletionKind kind,
                          const std::string &expected) {
    const auto candidates = complete(dialect, marked, &catalog);
    const auto *item = find(candidates, label, kind);
    check(item != nullptr, "missing candidate in " + marked);
    const auto at = marked.find('|');
    marked.erase(at, 1);
    const auto range = item->replacement;
    check(range.begin <= at && at <= range.end && range.end <= marked.size(), "invalid completion offsets");
    marked.replace(range.begin, range.end - range.begin, item->insertText);
    check(marked == expected, "unexpected completion edit: " + marked);
  };
  accept(pg, "/* 订单😀 */ SELECT * FROM \"us| WHERE id=1; SELECT 2", "users", CompletionKind::Table,
         "/* 订单😀 */ SELECT * FROM \"users\" WHERE id=1; SELECT 2");
  for (const auto dialect : {pg, mysql, sqlServer, Dialect::SQLite}) {
    // Unfinished calls are balanced only in the analysis copy. Even with
    // comments and a glued FROM, the user's text keeps its original shape.
    accept(dialect, "SELECT COUNT(|FROM users", "name", CompletionKind::Column,
           "SELECT COUNT(name FROM users");
    accept(dialect, "SELECT COUNT(DISTINCT u.n| /* 当前列 */ FROM users u", "name",
           CompletionKind::Column, "SELECT COUNT(DISTINCT u.name /* 当前列 */ FROM users u");
    const auto nestedCalls = complete(dialect, "SELECT SUM(ABS(i| FROM users", &catalog);
    check(nestedCalls.parsedScope, "nested aggregate lost projection scope");
    expect(nestedCalls, "id", CompletionKind::Column);
    const auto local = complete(dialect,
        "SELECT (SELECT COUNT(u.| FROM users u) FROM orders u", &catalog);
    expect(local, "name", CompletionKind::Column);
    check(!find(local, "amount", CompletionKind::Column), "recovered call leaked a shadowed column");
    const auto other = complete(dialect, "SELECT COUNT(|; SELECT name FROM users", &catalog);
    check(!find(other, "name", CompletionKind::Column), "recovery borrowed the next statement");
    check(!compile(dialect, "SELECT COUNT(name FROM users")->syntaxValid,
          "completion recovery accepted malformed SQL for execution");
    accept(dialect, "/* 订单😀 */ SELECT |FROM users", "name", CompletionKind::Column,
           "/* 订单😀 */ SELECT name FROM users");
    accept(dialect, "SELECT u.|from users u", "name", CompletionKind::Column,
           "SELECT u.name from users u");
    accept(dialect, "UPDATE users SET |WHERE id=3", "name", CompletionKind::Column,
           "UPDATE users SET name WHERE id=3");
    accept(dialect, "SELECT * FROM |WHERE id=3", "users", CompletionKind::Table,
           "SELECT * FROM users WHERE id=3");
    accept(dialect, "SELECT * FROM users WHERE |ORDER /* 保留 */ BY id", "name", CompletionKind::Column,
           "SELECT * FROM users WHERE name ORDER /* 保留 */ BY id");
    accept(dialect, "SELECT |name FROM users", "id", CompletionKind::Column,
           "SELECT id FROM users");
    accept(dialect, "SELECT n|from FROM users", "name", CompletionKind::Column,
           "SELECT name FROM users");
    const std::string glued = "SELECT naFROM users";
    const auto cursor = glued.find("FROM");
    CompletionOptions typed;
    typed.recentInputBytes = 2;
    const auto choices = completeSql(dialect, glued, cursor, &catalog, {"app", "public", dialect}, typed);
    const auto *item = find(choices, "name", CompletionKind::Column);
    check(item && item->replacement.begin == cursor - 2 && item->replacement.end == cursor &&
          item->insertText == "name " && item->cursor == 4, "fresh prefix consumed the FROM clause");
    for (const auto *tail : {"IS NULL", "IS/*keep*/NOT NULL", "LIKE 'a%'", "NOT LIKE 'a%'",
                             "IN ('a')", "NOT IN ('b')", "BETWEEN 'a' AND 'b'", "NOT BETWEEN 'a' AND 'b'",
                             "AND id=1", "OR id=1"}) {
      const std::string prefix = "/* 用户😀 */ SELECT * FROM users WHERE ";
      const auto sql = prefix + "na" + tail;
      const auto at = prefix.size() + 2;
      const auto result = completeSql(dialect, sql, at, &catalog, {"app", "public", dialect}, typed);
      const auto *field = find(result, "name", CompletionKind::Column);
      check(field && field->replacement.begin == prefix.size() && field->replacement.end == at &&
                field->insertText == "name " && field->cursor == 4, "predicate lost after completion: " + sql);
    }
    accept(dialect, "SELECT * FROM users WHERE |IS NULL", "name", CompletionKind::Column,
           "SELECT * FROM users WHERE name IS NULL");
    for (std::string query : {"SELECT br|and FROM users", "SELECT * FROM br|and b",
                              "SELECT * FROM users WHERE br|and IN ('x')"}) {
      const auto at = query.find('|');
      query.erase(at, 1);
      const auto result = completeSql(dialect, query, at, &catalog, {"app", "public", dialect}, typed);
      check(result.replacement.end == at + 3, "identifier suffix split as predicate: " + query);
    }
    typed.recentInputBytes = 1;
    const auto partial = completeSql(dialect, glued, cursor, &catalog, {"app", "public", dialect}, typed);
    check(partial.replacement.end == cursor + 4, "split a word without a fresh complete prefix");
    {
      CompletionOptions five;
      five.recentInputBytes = 5;
      const std::string withSql = "explaWITH RECURSIVE months AS (SELECT 1) SELECT * FROM months";
      const auto withRes = completeSql(dialect, withSql, 5, &catalog, {"app", "public", dialect}, five);
      check(withRes.replacement.begin == 0 && withRes.replacement.end == 5,
            "expla|WITH replacement range swallowed WITH: " + withSql);
      if (dialect == pg || dialect == mysql) {
        const auto *expItem = find(withRes, "EXPLAIN", CompletionKind::Keyword);
        check(expItem && expItem->replacement.begin == 0 && expItem->replacement.end == 5 &&
                  expItem->insertText == "EXPLAIN " && expItem->cursor == 7,
              "expla|WITH swallowed WITH: " + withSql);
        std::string appliedWith = withSql;
        if (expItem)
          appliedWith.replace(expItem->replacement.begin,
                              expItem->replacement.end - expItem->replacement.begin, expItem->insertText);
        check(appliedWith == "EXPLAIN WITH RECURSIVE months AS (SELECT 1) SELECT * FROM months",
              "applied expla|WITH mismatch: " + appliedWith);
      }
      const std::string secondStmt = "SELECT 1;\nexplaWITH cte AS (SELECT 1) SELECT * FROM cte";
      const auto secondPos = secondStmt.find("WITH");
      const auto secondRes = completeSql(dialect, secondStmt, secondPos, &catalog, {"app", "public", dialect}, five);
      check(secondRes.replacement.begin == secondPos - 5 && secondRes.replacement.end == secondPos,
            "statement-after-semicolon expla|WITH replacement range swallowed WITH");
      if (dialect == pg || dialect == mysql) {
        const auto *expItem2 = find(secondRes, "EXPLAIN", CompletionKind::Keyword);
        check(expItem2 && expItem2->replacement.begin == secondPos - 5 && expItem2->replacement.end == secondPos &&
                  expItem2->insertText == "EXPLAIN ",
              "statement-after-semicolon expla|WITH swallowed WITH");
      }
      const std::string selSql = "explaSELECT * FROM users";
      const auto selRes = completeSql(dialect, selSql, 5, &catalog, {"app", "public", dialect}, five);
      check(selRes.replacement.begin == 0 && selRes.replacement.end == 5,
            "expla|SELECT replacement range swallowed SELECT");
      if (dialect == pg || dialect == mysql) {
        const auto *expSel = find(selRes, "EXPLAIN", CompletionKind::Keyword);
        check(expSel && expSel->replacement.begin == 0 && expSel->replacement.end == 5 &&
                  expSel->insertText == "EXPLAIN ",
              "expla|SELECT swallowed SELECT");
      }
      CompletionOptions four;
      four.recentInputBytes = 4;
      const std::string tempSql = "CREATE tempTABLE t (id INT)";
      const auto tempPos = tempSql.find("TABLE");
      const auto tempRes = completeSql(dialect, tempSql, tempPos, &catalog, {"app", "public", dialect}, four);
      check(tempRes.replacement.end == tempPos, "CREATE temp|TABLE swallowed TABLE");
      if (dialect == pg) {
        CompletionOptions three;
        three.recentInputBytes = 3;
        const std::string matSql = "CREATE matVIEW v AS SELECT 1";
        const auto matPos = matSql.find("VIEW");
        const auto matRes = completeSql(dialect, matSql, matPos, &catalog, {"app", "public", dialect}, three);
        check(matRes.replacement.end == matPos, "CREATE mat|VIEW swallowed VIEW");
      }
      CompletionOptions three;
      three.recentInputBytes = 3;
      const std::string unionSql = "SELECT 1 UNION allSELECT 2";
      const auto unionPos = unionSql.find("SELECT 2");
      const auto unionRes = completeSql(dialect, unionSql, unionPos, &catalog, {"app", "public", dialect}, three);
      check(unionRes.replacement.end == unionPos, "UNION all|SELECT swallowed SELECT");
      for (const auto &[sqlText, len] : std::vector<std::pair<std::string, std::size_t>>{
               {"SELECT mu|table FROM users", 2},
               {"SELECT pre|view FROM users", 3},
               {"SELECT desel|ect FROM users", 5}}) {
        std::string q = sqlText;
        const auto at = q.find('|');
        q.erase(at, 1);
        CompletionOptions negOpts;
        negOpts.recentInputBytes = len;
        const auto negRes = completeSql(dialect, q, at, &catalog, {"app", "public", dialect}, negOpts);
        check(negRes.replacement.end > at, "false clause split on identifier: " + sqlText);
      }
    }
    accept(dialect, "/* 金额😀 */ SELECT n|，id FROM users", "name", CompletionKind::Column,
           "/* 金额😀 */ SELECT name，id FROM users");
    accept(dialect, "SELECT id，n|ame FROM users", "name", CompletionKind::Column,
           "SELECT id，name FROM users");
    accept(dialect, "SELECT * FROM users WHERE n|ame＝'张三'", "name", CompletionKind::Column,
           "SELECT * FROM users WHERE name＝'张三'");
    check(complete(dialect, "SELECT 'n|，id' FROM users", &catalog).suppressed,
          "punctuation in a literal triggered completion");
  }
  accept(sqlServer, "SELECT * FROM users WHERE n|name=‘张三’", "name", CompletionKind::Column,
         "SELECT * FROM users WHERE name=‘张三’");
  accept(pg, "SELECT \"n|，id\" FROM users", "name", CompletionKind::Column,
         "SELECT \"name\" FROM users");
  accept(pg, "SELECT u.*| FROM users u", "name", CompletionKind::Column, "SELECT u.name FROM users u");
  accept(mysql, "SELECT |* FROM users", "name", CompletionKind::Column, "SELECT name FROM users");
  accept(sqlServer, "SELECT * FROM app..us| WHERE id=1", "users", CompletionKind::Table,
         "SELECT * FROM app..users WHERE id=1");
  accept(sqlServer, "SELECT * FROM [other]..[se|c] s WHERE 1=1", "public.secret", CompletionKind::Table,
         "SELECT * FROM [other].[public].[secret] s WHERE 1=1");
  const std::string stage = "SELECT id AS user_key, name INTO #stage FROM users; ";
  const auto columns = complete(sqlServer, stage + "SELECT s.| FROM #stage s", &catalog);
  expect(columns, "user_key", CompletionKind::Column);
  expect(columns, "name", CompletionKind::Column);
  check(!find(columns, "id", CompletionKind::Column), "SELECT INTO leaked an aliased source column");
  expect(complete(sqlServer, stage + "SELECT * FROM #sta|", &catalog), "#stage", CompletionKind::Table);
  accept(sqlServer, stage + "SELECT * FROM #| s WHERE 1=1", "#stage", CompletionKind::Table,
         stage + "SELECT * FROM #stage s WHERE 1=1");
  accept(sqlServer, "SELECT 1 AS n INTO ##shared_stage; SELECT * FROM ##|;", "##shared_stage",
         CompletionKind::Table, "SELECT 1 AS n INTO ##shared_stage; SELECT * FROM ##shared_stage;");
  check(complete(mysql, "SELECT 1 #|", &catalog).suppressed, "hash comment offered temporary tables");
  check(complete(sqlServer, stage + "SELECT 1 AS n INTO #sta|", &catalog).suppressed,
        "SELECT INTO suggested a table that already exists");
  check(complete(sqlServer, "SELECT id INTO [us| FROM users", &catalog).suppressed,
        "SELECT INTO treated a quoted destination as a source");
  expect(complete(sqlServer, stage + "INSERT INTO #stage (|", &catalog), "user_key", CompletionKind::Column);
  expect(complete(sqlServer, stage + "UPDATE #stage SET |", &catalog), "user_key", CompletionKind::Column);
  const auto replaced = complete(sqlServer, stage + "DROP TABLE #stage; SELECT id INTO #stage FROM users; "
                                 "SELECT t.| FROM #stage t", &catalog);
  expect(replaced, "id", CompletionKind::Column);
  check(!find(replaced, "user_key", CompletionKind::Column), "dropped SELECT INTO columns survived a redefinition");
  expect(complete(sqlServer, stage + "\nGO\nSELECT t.| FROM #stage t", &catalog), "user_key", CompletionKind::Column);
  expect(complete(sqlServer, "SELECT u.| INTO #copy FROM users u", &catalog), "name", CompletionKind::Column);
  check(!find(complete(sqlServer, "SELECT * FROM #sta|; " + stage, &catalog),
              "#stage", CompletionKind::Table), "future SELECT INTO destination leaked into completion");
  expect(complete(sqlServer, stage + "SELECT * FROM #stage t ORDER BY t.|", &catalog),
         "user_key", CompletionKind::Column);
  for (const auto dialect : {pg, mysql, sqlServer, Dialect::Oracle, Dialect::SQLite, Dialect::H2}) {
    auto scoped = fixture();
    for (auto &table : scoped.tables) {
      table.name = canonicalIdentifier(dialect, table.name, false);
      for (auto &column : table.columns)
        column.name = canonicalIdentifier(dialect, column.name, false);
    }
    const auto orders = canonicalIdentifier(dialect, "orders", false);
    for (const auto *query : {"SELECT * FROM users u ORDER BY u.|", "SELECT u.id FROM users u GROUP BY u.|",
                              "SELECT u.id FROM users u GROUP BY u.id HAVING u.|",
                              "SELECT * FROM users u ORDER BY ABS(u.|)",
                              "SELECT * FROM users u ORDER BY (SELECT MAX(o.id) FROM orders o), u.|",
                              "SELECT * FROM users u ORDER BY u.name, |",
                              "SELECT u.id FROM users u GROUP BY u.name, |"}) {
      const auto result = complete(dialect, query, &scoped);
      expect(result, canonicalIdentifier(dialect, "id", false), CompletionKind::Column);
      check(!find(result, orders, CompletionKind::Table), "table leaked into a grouped or ordered expression");
    }
    expect(complete(dialect, "SELECT * FROM users u, |", &scoped), orders, CompletionKind::Table);
  }
  for (const auto &name : {std::string("#stage"), std::string("##stage")}) {
    const auto setup = "CREATE TABLE " + name + "(sku int, qty int); ";
    const auto prelude = setup + "\nGO /* 下一批 */\n";
    const auto hash = name.substr(0, name.find('s'));
    accept(sqlServer, prelude + "SELECT * FROM tempdb.." + hash + "| WHERE qty>0", name.c_str(),
           CompletionKind::Table, prelude + "SELECT * FROM tempdb.." + name + " WHERE qty>0");
    accept(sqlServer, prelude + "SELECT * FROM [" + hash + "s| WHERE qty>0", name.c_str(),
           CompletionKind::Table, prelude + "SELECT * FROM [" + name + "] WHERE qty>0");
    if (hash == "##")
      accept(sqlServer, prelude + "SELECT * FROM #|#;", name.c_str(),
             CompletionKind::Table, prelude + "SELECT * FROM ##stage;");
    check(!checkSqlScript(sqlServer, prelude + "SELECT * FROM " + hash).ok(),
          "completion recovery made a bare hash executable");
    check(!find(complete(sqlServer, setup + "\nGO 3\nSELECT * FROM #|", &catalog),
                name, CompletionKind::Table), "unsupported GO count was silently recovered");
    for (const auto &scope : {"", "dbo.", "tempdb..", "TEMPDB..", "tempdb.dbo."}) {
      const auto target = std::string(scope) + name;
      expect(complete(sqlServer, setup + "SELECT s.| FROM " + target + " s", &catalog), "sku", CompletionKind::Column);
      expect(complete(sqlServer, setup + "UPDATE " + target + " SET |", &catalog), "qty", CompletionKind::Column);
      expect(complete(sqlServer, setup + "INSERT INTO " + target + " (|", &catalog), "sku", CompletionKind::Column);
      accept(sqlServer, setup + "SELECT * FROM " + target.substr(0, target.size()-2) + "|ge WHERE qty>0",
             name.c_str(), CompletionKind::Table, setup + "SELECT * FROM " + target + " WHERE qty>0");
    }
    accept(sqlServer, setup + "SELECT * FROM [tempdb]..[" + name + "|] s", name.c_str(), CompletionKind::Table,
           setup + "SELECT * FROM [tempdb]..[" + name + "] s");
    for (const auto *scope : {"other..", "other.dbo.", "tempdb.custom."}) {
      const auto result = complete(sqlServer, setup + "SELECT s.| FROM " + scope + name + " s", &catalog);
      check(!find(result, "sku", CompletionKind::Column), "unrelated namespace borrowed temporary columns");
      check(!find(complete(sqlServer, setup + "SELECT * FROM " + scope + "|", &catalog),
                  name, CompletionKind::Table), "unrelated database listed a temporary table");
    }
    for (const auto &schema : {"sales", ""}) {
      for (const auto &scope : {"", "tempdb..", "TEMPDB..", "tempdb.dbo."}) {
        const auto text = setup + "SELECT * FROM " + scope + "#";
        const auto result = completeSql(sqlServer, text, text.size(), &catalog, {"tempdb", schema, sqlServer});
        const auto *item = find(result, name, CompletionKind::Table);
        check(item && item->insertText == name && item->replacement.begin == text.size() - 1,
              "tempdb as the current database changed the spelling or replacement range of " + text);
      }
    }
    const auto dropped = setup + "DROP TABLE tempdb.dbo." + name + "; ";
    check(!find(complete(sqlServer, dropped + "SELECT * FROM #|", &catalog), name, CompletionKind::Table),
          "a dropped temporary table remained visible");
    auto stale = catalog;
    stale.tables.push_back({"app", "public", name, {{"stale_column", ValueType::Integer}}, true, true});
    check(!find(complete(sqlServer, dropped + "SELECT * FROM #|", &stale), name, CompletionKind::Table),
          "a stale cached name reappeared after DROP");
  }
  const auto remote = complete(sqlServer, "SELECT * FROM other..|", &catalog);
  expect(remote, "public.secret", CompletionKind::Table);
  check(!find(remote, "users", CompletionKind::Table), "current database leaked into remote candidates");
  check(!find(complete(sqlServer, "SELECT * FROM other../* keep */se|", &catalog),
              "public.secret", CompletionKind::Table), "remote completion would overwrite a comment");
  expect(complete(sqlServer, "SELECT u.| FROM app..users AS u", &catalog), "name", CompletionKind::Column);
  expect(complete(sqlServer, "UPDATE app..users SET |", &catalog), "name", CompletionKind::Column);
  expect(complete(sqlServer, "INSERT INTO app..users (|", &catalog), "id", CompletionKind::Column);
  check(!find(complete(sqlServer, "SELECT s.| FROM other..secret s", &catalog),
              "password", CompletionKind::Column), "borrowed current schema for a different database");
  accept(sqlServer, "SELECT * FROM [us|ers WHERE id=1", "users", CompletionKind::Table,
         "SELECT * FROM [users] WHERE id=1");
  accept(mysql, "SELECT COUNT(*) AS total FROM users HAVING ABS(`to|; SELECT 2", "total", CompletionKind::Column,
         "SELECT COUNT(*) AS total FROM users HAVING ABS(`total`; SELECT 2");
  accept(mysql, "SELECT * FROM `us|; SELECT 2", "users", CompletionKind::Table,
         "SELECT * FROM `users`; SELECT 2");
  accept(pg, "SELECT u.\"na| FROM users u WHERE id=1", "name", CompletionKind::Column,
         "SELECT u.\"name\" FROM users u WHERE id=1");
  accept(pg, "SELECT u.\"na|me\" FROM users u", "name", CompletionKind::Column,
         "SELECT u.\"name\" FROM users u");
  CompletionOptions afterOpen;
  afterOpen.columnListOnly = true;
  expect(completeSql(mysql, "SELECT COUNT( FROM users", 13, &catalog, {"app", "public", mysql}, afterOpen),
         "name", CompletionKind::Column);
  accept(pg, "SELECT TRIM(n| FROM name) FROM users", "name", CompletionKind::Column,
         "SELECT TRIM(name FROM name) FROM users");
  accept(pg, "SELECT u.n|ame FROM users u", "name", CompletionKind::Column,
         "SELECT u.name FROM users u");
  accept(pg, "SELECT u.|\"name\" FROM users u", "id", CompletionKind::Column,
         "SELECT u.\"id\" FROM users u");
  accept(pg, "SELECT * FROM \"us| WHERE id=1; SELECT \"next\"", "users", CompletionKind::Table,
         "SELECT * FROM \"users\" WHERE id=1; SELECT \"next\"");
  accept(sqlServer, "SELECT * FROM users WHERE n| = '张三'", "name", CompletionKind::Column,
         "SELECT * FROM users WHERE name = '张三'");
  accept(pg, "SELECT u.\"na|me with spaces\" FROM users u", "name", CompletionKind::Column,
         "SELECT u.\"name\" FROM users u");
  for (const auto dialect : {pg, mysql, sqlServer}) {
    expect(complete(dialect, "SELECT COUNT(|) FROM users", &catalog), "name", CompletionKind::Column);
    expect(complete(dialect, "SELECT | FROM users", &catalog), "id", CompletionKind::Column);
    expect(complete(dialect, "UPDATE users SET |", &catalog), "name", CompletionKind::Column);
    for (const auto *query : {"SELECT name AS | FROM users", "SELECT COUNT(*) AS na| FROM users",
                              "SELECT * FROM users AS |"}) {
      const auto names = complete(dialect, query, &catalog);
      check(!find(names, "name", CompletionKind::Column), std::string("alias is not a column reference: ") + query);
    }
  }
  expect(complete(mysql, "SHOW CREATE TABLE |", &catalog), "users", CompletionKind::Table);
}

void correlatedJoinTailCompletion() {
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer, Dialect::SQLite, Dialect::Oracle}) {
    auto catalog = fixture();
    if (dialect == Dialect::Oracle) {
      catalog.tables[0].name = "USERS";
      catalog.tables[1].name = "ORDERS";
    }
    const auto verify = [&](const std::string &tail, bool closed = true) {
      const auto sql = std::string("SELECT * FROM users u WHERE EXISTS (SELECT 1 FROM orders o "
                                   "JOIN users c ON o.user_id = u./* 字段 */na| WHERE c.id > 0 ") +
                       tail + (closed ? ") AND u.id > 0" : "");
      auto typed = sql;
      const auto caret = typed.find('|');
      typed.erase(caret, 1);
      const auto r = complete(dialect, sql, &catalog);
      const auto *name = find(r, "name", CompletionKind::Column);
      check(r.parsedScope && name && name->replacement.begin == caret - 2 &&
            name->replacement.end == caret, "lost correlated JOIN scope or prefix range: " + sql);
      check(name->insertText == (dialect == Dialect::Oracle ? "\"name\"" : "name"),
            "recovery changed the inserted field: " + name->insertText);
      typed.replace(name->replacement.begin, name->replacement.end - name->replacement.begin, name->insertText);
      check(!compile(dialect, typed)->syntaxValid, "completion repair leaked into SQL validation: " + typed);
    };
    for (const auto *tail : {"GROUP BY", "ORDER BY", "ORDER /* ) */ BY", "GROUP BY c.id,",
                             "ORDER BY (c.id + o.id), -- comment\n", "ORDER", "GROUP"})
      verify(tail);
    verify("ORDER BY -- 键", false);
    if (dialect == Dialect::SQLite || dialect == Dialect::MySQL || dialect == Dialect::PostgreSQL) {
      verify("LIMIT");
      verify("LIMIT 5 OFFSET");
    }
    if (dialect == Dialect::SQLServer || dialect == Dialect::Oracle) {
      verify("ORDER BY c.id OFFSET");
      verify("ORDER BY c.id OFFSET 1");
      verify("ORDER BY c.id OFFSET 1 ROWS FETCH NEXT");
      verify("ORDER BY c.id OFFSET 1 ROWS FETCH NEXT 3");
      verify("ORDER BY c.id OFFSET 1 ROWS FETCH NEXT 3 ROWS");
    }
    if (dialect == Dialect::PostgreSQL || dialect == Dialect::Oracle)
      verify("ORDER BY c.id NULLS");
    const auto cte = complete(dialect, "WITH owners AS (SELECT id, name FROM users) SELECT * FROM owners u "
        "WHERE EXISTS (SELECT 1 FROM orders o JOIN owners c ON o.user_id = u.| GROUP BY )", &catalog);
    expect(cte, dialect == Dialect::Oracle ? "NAME" : "name", CompletionKind::Column);
    check(!find(cte, "amount", CompletionKind::Column), "CTE inherited fields from a joined table");
    const auto shadow = complete(dialect, "SELECT * FROM users u WHERE EXISTS "
        "(SELECT 1 FROM orders u JOIN users c ON c.id=u.| ORDER BY )", &catalog);
    expect(shadow, "amount", CompletionKind::Column);
    check(!find(shadow, "name", CompletionKind::Column), "inner alias did not hide outer users");
    const auto sibling = complete(dialect, "SELECT * FROM users x WHERE EXISTS "
        "(SELECT 1 FROM orders o JOIN users c ON o.user_id = u.| ORDER BY ) "
        "AND EXISTS (SELECT 1 FROM users u)", &catalog);
    check(!find(sibling, "name", CompletionKind::Column), "later sibling leaked a table");
  }
}
