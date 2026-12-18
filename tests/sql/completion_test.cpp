#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_match.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/incremental.hpp"
#include <algorithm>
#include <cctype>
#include <iostream>
#include <stdexcept>
using namespace quesail::sql::compiler;
void check(bool b, const std::string &s) {
  if (!b)
    throw std::runtime_error(s);
}
MemoryCatalog fixture() {
  MemoryCatalog c;
  c.tables.push_back({"app",
                      "public",
                      "users",
                      {{"id", ValueType::Integer},
                       {"name", ValueType::String},
                       {"DisplayName", ValueType::String}},
                      true,
                      true});
  c.tables.push_back({"app",
                      "public",
                      "orders",
                      {{"id", ValueType::Integer},
                       {"user_id", ValueType::Integer},
                       {"amount", ValueType::Decimal}},
                      true,
                      true});
  c.tables.push_back({"other",
                      "public",
                      "secret",
                      {{"password", ValueType::String}},
                      true,
                      true});
  c.routines.push_back({"app", "public", "calculate", 1, 2, false, false});
  c.routines.push_back({"app", "public", "process_order", 1, 1, true, false});
  return c;
}
static std::string lastCompletionInput;
CompletionResult complete(Dialect d, std::string s,
                          const CatalogSnapshot *c = nullptr,
                          const std::string &schema = "public") {
  lastCompletionInput = s;
  auto at = s.find('|');
  check(at != std::string::npos, "missing test cursor");
  s.erase(at, 1);
  return completeSql(d, s, at, c, {"app", schema, d});
}
const CompletionItem *find(const CompletionResult &r, const std::string &label,
                           CompletionKind kind) {
  for (const auto &i : r.items)
    if (i.label == label && i.kind == kind)
      return &i;
  return nullptr;
}
void expect(const CompletionResult &r, const std::string &label,
            CompletionKind kind) {
  check(find(r, label, kind),
        "missing " + label + " after " + lastCompletionInput + "; " +
            (r.diagnostics.empty() ? "" : r.diagnostics.front().message));
}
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
    for (const auto *text : {"SHOW FULL CREATE TABLE |", "SHOW CREATE TABLE users |",
                             "SHOW CREATE TABLE app.users.|", "SHOW CREATE VIEW app.user_view |",
                             "SHOW CREATE FUNCTION calculate |", "SHOW CREATE PROCEDURE process_order |",
                             "SHOW CREATE EVENT archive.rotate_logs |", "SHOW CREATE TRIGGER archive.on_order |",
                             "SHOW CREATE SEQUENCE archive.order_seq |", "SHOW CREATE DATABASE archive.|",
                             "SHOW CREATE SCHEMA IF NOT EXISTS archive |", "SHOW CREATE DATABASE NOT |"})
      check(at(text).items.empty(), std::string("unexpected candidates for ") + text);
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

void incompleteQueryScopes() {
  auto catalog = fixture();
  check(!compile(Dialect::PostgreSQL, "SELECT u.id, FROM users u JOIN orders o ON u.id = o.id")->syntaxValid,
        "completion repair removed a comma from SQL validation");
  const auto pg = Dialect::PostgreSQL;
  const auto column = CompletionKind::Column;
  auto excludes = [&](const CompletionResult &r, const char *name) {
    check(!find(r, name, column), "unexpected column " + std::string(name) + " after " + lastCompletionInput);
  };
  for (auto d : {pg, Dialect::MySQL, Dialect::SQLServer, Dialect::SQLite}) {
    // An unfinished filter in a closed query before the caret must
    // not hide projected columns or expose the subquery's private aliases.
    for (const auto *tail : {"WHERE ", "WHERE u.id= /* ) */ ", "WHERE u.id!= -- keep\n",
                             "WHERE u.id>1 AND ", "WHERE u.id IN (SELECT o.id FROM orders o WHERE o.id=)"}) {
      const std::string child = std::string("(SELECT u.id,u.name FROM users u ") + tail + ")";
      const auto scope = "SELECT * FROM " + child + " a ";
      for (const auto &source : {scope + "WHERE a.n|ame", scope + "ORDER BY a.n|ame",
                                 scope + "JOIN orders o ON o.user_id=a.n|ame",
                                 "WITH p AS " + child + " SELECT * FROM p a WHERE a.n|ame"}) {
        const auto result = complete(d, "/* 订单😀 */ " + source, &catalog);
        check(result.parsedScope, "no derived scope after " + lastCompletionInput);
        expect(result, "name", column);
        const auto range = find(result, "name", column)->replacement;
        const auto pos = lastCompletionInput.find('|');
        check(range.begin == pos - 1 && range.end == pos + 3, "predicate changed replacement offsets");
      }
      excludes(complete(d, scope + "WHERE u.|", &catalog), "name");
      excludes(complete(d, scope + "WHERE o.|", &catalog), "amount");
      check(!compile(d, scope + "WHERE a.name IS NULL")->syntaxValid,
            "recovery leaked into ordinary validation");
    }
    // The two set operands have independent table namespaces, even
    // when a malformed predicate forces token-based scope recovery.
    for (const auto *op : {"UNION", "UNION ALL", "INTERSECT", "EXCEPT"}) {
      const auto tail = std::string(" FROM users u WHERE ") + op + " SELECT o.amount FROM orders o";
      excludes(complete(d, "SELECT o.|" + tail, &catalog), "amount");
      const auto left = complete(d, "SELECT * FROM (SELECT |" + tail + ") q", &catalog);
      expect(left, "name", column);
      excludes(left, "amount");
    }
    const std::string from = "SELECT u.id, /* 缺列😀 */ FROM users u JOIN orders o ON ";
    const std::string later = " JOIN users z ON z.id = u.id";
    excludes(complete(d, from + "z.|" + later, &catalog), "name");
    const auto right = complete(d, from + "o.|" + later, &catalog);
    check(right.parsedScope, "missing projection did not recover the join subtree");
    expect(right, "amount", column);
    excludes(right, "name");
    excludes(complete(d, "SELECT u.id, , FROM users u JOIN orders o ON z.|" + later, &catalog), "name");
    for (const std::string projection : {"SELECT u.id, ", "SELECT u.id, , "}) {
      const auto mixed = complete(d, projection + "FROM users u, orders o JOIN users z ON u.|", &catalog);
      if (d == Dialect::SQLite) expect(mixed, "name", column);
      else excludes(mixed, "name");
    }
    // Comments between source components must not hide the second
    // relation or leak the first, including in the token fallback.
    for (const std::string sql : {
             "SELECT u.id, FROM users u, /* FROM fake f */ orders o WHERE u.id=o.|",
             "SELECT u.id, FROM users u, /* FROM fake f */ orders o WHERE u.id=o.| AND =",
             "SELECT u.id, FROM users u, -- ) ; JOIN fake f\n orders /* note */ AS /* 别名 */ o WHERE o.|",
             "SELECT u.id, FROM users u JOIN /* left */ orders /* name */ o ON o.| = u.id"}) {
      const auto scope = complete(d, sql, &catalog);
      expect(scope, "amount", column);
      excludes(scope, "name");
      const auto &range = find(scope, "amount", column)->replacement;
      check(range.begin == sql.find('|') && range.begin == range.end, "comment shifted alias completion");
    }
    // A closed subquery can still contain an unfinished predicate when
    // editing its SELECT list. Resolve correlated names in the parsed copy.
    for (const auto *tail : {"WHERE )", "WHERE o.id < /* ) */ )", "WHERE (o.id=) )",
                             "WHERE o.id > 1 AND )", "WHERE o.id < 1 OR -- note\n)",
                             "GROUP BY o.id HAVING )", "JOIN users k ON )",
                             "WHERE o.id=) AND u.name IS NOT NULL; SELECT 2"}) {
      const auto source = std::string("SELECT * FROM users u WHERE EXISTS (SELECT u.| FROM orders o ") + tail;
      const auto result = complete(d, source, &catalog);
      expect(result, "name", column);
      excludes(result, "amount");
      const auto *item = find(result, "name", column);
      check(item->replacement.begin == source.find('|') && item->replacement.end == source.find('|') &&
            item->insertText == "name", "recovery leaked into the edit for " + source);
    }
    const auto inner = complete(d, "SELECT * FROM users u WHERE EXISTS (SELECT u.| FROM orders u WHERE )", &catalog);
    expect(inner, "amount", column);
    excludes(inner, "name");
    check(!compile(d, "SELECT * FROM users u WHERE EXISTS (SELECT u.name FROM orders o WHERE )")->syntaxValid,
          "incomplete predicate accepted outside completion");
    auto outer = complete(d, "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE u.|", &catalog);
    expect(outer, "name", column);
    excludes(outer, "amount");
    auto shadow = complete(d, "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders u WHERE u.|", &catalog);
    expect(shadow, "amount", column);
    excludes(shadow, "name");
  }
  for (const auto &sql : {
         "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE EXISTS (SELECT u.|",
         "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE u.| -- ) ;",
         "SELECT u.id FROM users u WHERE EXISTS (SELECT 1 FROM orders o WHERE u.|; SELECT 1",
         "SELECT u.id FROM users u JOIN LATERAL (SELECT u.| FROM orders o",
         "SELECT u.id FROM users u LEFT JOIN LATERAL (SELECT u.|",
         "SELECT u.id FROM users u JOIN LATERAL (SELECT u.| AS n FROM orders o WHERE ) x ON true",
         "WITH owners AS (SELECT name FROM users) SELECT x.| FROM owners x WHERE",
         "SELECT q.| FROM (SELECT id, name FROM users) q(key_id)"})
    expect(complete(pg, sql, &catalog), "name", column);
  expect(complete(Dialect::SQLServer, "SELECT u.id FROM users u CROSS APPLY (SELECT u.|", &catalog), "name", column);
  for (const auto &sql : {
         "SELECT u.id FROM users u JOIN (SELECT u.| FROM orders o",
         "SELECT u.id FROM users u JOIN (SELECT u.| AS n FROM orders o WHERE ) x ON true",
         "WITH q AS (SELECT u.| FROM orders o WHERE ) SELECT * FROM users u",
         "SELECT * FROM users u; SELECT 1 WHERE EXISTS (SELECT u.| FROM orders o WHERE )",
         "SELECT (SELECT u.| FROM orders o), (SELECT u.id FROM users u)",
         "WITH q AS (SELECT u.| FROM orders o) SELECT * FROM users u",
         "SELECT * FROM users u; SELECT u.| FROM orders o WHERE"})
    excludes(complete(pg, sql, &catalog), "name");
  expect(complete(Dialect::H2, "SELECT 1 WHERE 2 IS NOT dis|", &catalog), "DISTINCT FROM", CompletionKind::Keyword);
  expect(complete(Dialect::H2, "SELECT 1 WHERE 2 IS DISTINCT fr|", &catalog), "FROM", CompletionKind::Keyword);
  auto projection = complete(pg, "SELECT d.| FROM ((SELECT name AS \"OwnerName\" FROM users)) d", &catalog);
  expect(projection, "OwnerName", column);
  excludes(projection, "name");
  expect(complete(Dialect::MySQL, "ALTER TABLE users comm|", &catalog), "COMMENT", CompletionKind::Keyword);
  check(!find(complete(Dialect::SQLServer, "SELECT option(maxr|) FROM users", &catalog),
              "MAXRECURSION", CompletionKind::Keyword), "ordinary function call got query hints");
  expect(complete(Dialect::SQLServer, "SELECT id FROM users OPTION (maxr|", &catalog), "MAXRECURSION", CompletionKind::Keyword);
}
void truncatedCatalogPrefixes() {
  MemoryCatalog catalog;
  const auto addObjects = [&](const std::string &database, const std::string &name) {
    catalog.tables.push_back({database, "public", name, {}});
    catalog.routines.push_back({database, "public", name, 1, 1, false, false});
    catalog.routines.push_back({database, "public", name, 1, 1, true, false});
  };
  for (int i = 0; i < 30; ++i) addObjects("app", "events_orders_z_" + std::to_string(i));
  addObjects("other", "orders_z_hidden");
  addObjects("app", "orders_z_target");
  addObjects("app", "orders_z_more");
  addObjects("app", "orders_z");
  CompletionOptions options;
  options.maxCatalogEntries = 4;
  options.maxItems = 2;
  for (const auto &entry : {std::pair{"SELECT * FROM ", CompletionKind::Table},
                            std::pair{"SELECT ", CompletionKind::Function},
                            std::pair{"CALL ", CompletionKind::Procedure}}) {
    const auto dialect = Dialect::MySQL;
    const auto sql = std::string(entry.first) + "orders_z";
    const auto result = completeSql(dialect, sql, sql.size(), &catalog, {"app", "public", dialect}, options);
    check(result.truncated && result.items.size() == 2 &&
          result.items[0].label == "orders_z" && result.items[0].kind == entry.second &&
          result.items[1].label == "orders_z_more" && result.items[1].kind == entry.second,
          "truncated fuzzy catalog displaced exact or prefix candidates for " + sql);
  }
}

void fullTextColumnScopes() {
  constexpr auto column = CompletionKind::Column;
  MemoryCatalog catalog;
  TableDefinition docs{"app", "dbo", "docs", {{"doc_id", ValueType::Integer}}};
  for (int i = 0; i < 32; ++i) docs.columns.push_back({"tag_" + std::to_string(i), ValueType::Integer});
  docs.columns.push_back({"headline", ValueType::String});
  docs.columns.push_back({"body", ValueType::String});
  docs.columns.push_back({"attachment", ValueType::Binary});
  catalog.tables.push_back(docs);
  catalog.tables.push_back({"app", "dbo", "tags", {{"tag_id", ValueType::Integer}, {"caption", ValueType::String}}});
  CompletionOptions options;
  const auto request = [&](Dialect d, std::string sql) {
    lastCompletionInput = sql;
    const auto at = sql.find('|');
    sql.erase(at, 1);
    return completeSql(d, std::move(sql), at, &catalog, {"app", "dbo", d}, options);
  };
  constexpr auto ms = Dialect::SQLServer;
  constexpr auto my = Dialect::MySQL;
  const std::string sources = " FROM tags t JOIN docs d ON d.doc_id=t.tag_id";
  const auto contains = "SELECT *" + sources + " WHERE CONTAINS((headline, ";
  const std::string match = "SELECT MATCH(headline, ";
  const auto suffix = ") AGAINST ('q')" + sources;
  for (const auto limit : {4u, 128u}) {
    options.maxCatalogEntries = limit;
    expect(request(ms, "SELECT * FROM docs d WHERE CONTAINS(d.bo|"), "body", column);
    expect(request(ms, "SELECT * FROM docs d WHERE CONTAINS(PROPERTY(at|"), "attachment", column);
    expect(request(ms, "SELECT * FROM docs d WHERE FREETEXT(bo|"), "body", column);
    expect(request(my, "SELECT MATCH(bo|) AGAINST ('q') FROM docs"), "body", column);
    expect(request(ms, contains + "bo|"), "body", column);
    expect(request(my, match + "bo|" + suffix), "body", column);
    for (const auto *prefix : {"ca|", "t.ca|"}) {
      for (const auto &result : {request(ms, contains + prefix), request(my, match + prefix + suffix)})
        for (const auto &item : result.items)
          check(item.kind != column, "full-text list switched tables after unqualified column");
    }
    check(!find(request(ms, "SELECT * FROM docs d WHERE CONTAINS(d.tag_3|"), "tag_3", column),
          "wide search suggested a numeric column");
  }
  catalog.tables.back().columns.push_back({"headline", ValueType::String});
  for (const auto *first : {"headline", "unknown_alias.headline"}) {
    for (const auto &result : {request(ms, "SELECT *" + sources + " WHERE CONTAINS((" + first + ", |"),
                               request(my, std::string("SELECT MATCH(") + first + ", |" + suffix)})
      for (const auto &item : result.items)
        check(item.kind != column && item.kind != CompletionKind::Alias, "unresolved full-text list leaked a source");
  }
  expect(request(ms, "SELECT *" + sources + " WHERE CONTAINS((d.headline, bo|"), "body", column);
  catalog.tables.back().columns.pop_back();
  options.maxCatalogEntries = 4;
  options.language.limits.inferredColumns = 8;
  const auto bounded = request(ms, contains + "ca|");
  check(bounded.truncated && !find(bounded, "caption", column), "full-text owner scan ignored the safety limit");
}

void wideColumnPrefixes() {
  // Keep the result alive past both the temporary program and its catalog.
  // A small candidate budget must not hide a late column or lose its comment.
  const auto detached = [](std::string sql) {
    MemoryCatalog source;
    TableDefinition table{"app", "public", "docs", {}};
    for (int i = 0; i < 512; ++i) {
      ColumnDefinition column{"msg_col_" + std::to_string(i), ValueType::String};
      column.comment = std::string(400, 'x') + std::to_string(i);
      table.columns.push_back(std::move(column));
    }
    source.tables.push_back(std::move(table));
    CompletionOptions options;
    options.maxCatalogEntries = 4;
    options.maxItems = 4;
    const auto cursor = sql.find('|');
    sql.erase(cursor, 1);
    return completeSql(Dialect::PostgreSQL, sql, cursor, &source,
                       {"app", "public", Dialect::PostgreSQL}, options);
  };
  for (const auto *sql : {"SELECT d.msg_col_511| FROM docs d",
                          "SELECT d.msg_col_511| FROM (SELECT * FROM docs) d",
                          "SELECT d.msg_col_511| FROM docs d JOIN docs e ON d.msg_col_1=e.msg_col_2"}) {
    const auto result = detached(sql);
    const auto *item = find(result, "msg_col_511", CompletionKind::Column);
    check(result.items.size() <= 4 && item && item->insertText == "msg_col_511" &&
              item->comment == std::string(400, 'x') + "511", "wide column metadata lost");
  }

  MemoryCatalog catalog;
  TableDefinition first{"app", "public", "inventory", {{"item_ref", ValueType::Integer}}, true, true};
  for (int i = 0; i < 30; ++i)
    first.columns.push_back({"item_" + std::to_string(i), ValueType::Integer});
  first.columns.push_back({"batch_number", ValueType::Integer});
  first.columns.push_back({"item", ValueType::Integer});
  catalog.tables.push_back(first);
  catalog.tables.push_back({"app", "public", "products", {{"item_ref", ValueType::Integer}}, true, true});
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer}) {
    CompletionOptions options;
    options.maxCatalogEntries = 4;
    const auto request = [&](std::string sql) {
      lastCompletionInput = sql;
      const auto cursor = sql.find('|');
      sql.erase(cursor, 1);
      return completeSql(dialect, sql, cursor, &catalog, {"app", "public", dialect}, options);
    };
    constexpr auto column = CompletionKind::Column;
    for (const auto *sql : {"SELECT i.bat| FROM inventory i", "SELECT batchnumber| FROM inventory",
                            "UPDATE inventory SET batch|", "INSERT INTO inventory (batch|"})
      expect(request(sql), "batch_number", column);
    const auto exact = request("SELECT i.item| FROM inventory i");
    check(exact.truncated && !exact.items.empty() && exact.items.front().label == "item",
          "late exact column lost to prefixes");
    const auto joined = request("SELECT item_ref| FROM inventory i JOIN products p ON p.item_ref=i.item_ref");
    expect(joined, "i.item_ref", column);
    expect(joined, "p.item_ref", column);
    check(!find(joined, "item_ref", column), "ambiguous column inserted without qualifier");
    const auto capped = request("SELECT | FROM inventory i JOIN products p ON p.item_ref=i.item_ref");
    check(capped.truncated && !find(capped, "item_ref", column), "truncated join assumed a unique column");
    check(!find(request("SELECT p.bat| FROM inventory i JOIN products p ON p.item_ref=i.item_ref"),
                "batch_number", column), "column search ignored the qualifier");
    check(!find(request("UPDATE inventory SET batch_number=1, bat|"), "batch_number", column),
          "column search reused an assigned field");
    const auto aliases = fixture();
    for (const auto *sql : {"SELECT u| FROM users u JOIN orders o ON u.id=o.user_id",
                            "SELECT u| FROM orders o JOIN users u ON u.id=o.user_id"})
      expect(complete(dialect, sql, &aliases), "u.id", column);
    options.language.limits.inferredColumns = 8;
    check(!find(request("SELECT i.bat| FROM inventory i"), "batch_number", column),
          "typed column search exceeded the inspection budget");
  }
}

void incompleteCteScopes() {
  const auto catalog = fixture();
  constexpr auto column = CompletionKind::Column;
  const std::string first = "WITH base_rows AS (SELECT name AS contact FROM users), stage AS (";
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer, Dialect::Oracle, Dialect::SQLite}) {
    for (const auto *tail : {"SELECT x.| FROM base_rows x",
                             "SELECT x.| FROM base_rows x)",
                             "SELECT x.| FROM base_rows x),",
                             "SELECT x.| FROM base_rows x) SELECT * FROM",
                             "SELECT x.| FROM base_rows x) SELECT * FROM stage LEFT JOIN",
                             "SELECT x.| FROM base_rows x) SELECT * FROM stage ORDER BY",
                             "SELECT x.| FROM base_rows x), next_cte AS (SELECT * FROM",
                             "SELECT x.| FROM base_rows x), next_cte AS (SELECT * FROM orders x WHERE x.",
                             "SELECT x.| FROM base_rows x) /* ) */ SELECT , FROM stage; SELECT * FROM orders x",
                             "SELECT x.| FROM base_rows x WHERE ((",
                             "SELECT x.| FROM base_rows x WHERE x.contact >=",
                             "SELECT x.| FROM base_rows x WHERE x.contact =",
                             "SELECT * FROM base_rows x WHERE x.| -- end (",
                             "SELECT * FROM base_rows x WHERE x.|; SELECT * FROM orders x",
                             "SELECT * FROM base_rows x WHERE EXISTS (SELECT x.| FROM orders o"}) {
      const auto choices = complete(dialect, first + tail, &catalog);
      const auto label = canonicalIdentifier(dialect, "contact", false);
      expect(choices, label, column);
      check(!find(choices, canonicalIdentifier(dialect, "amount", false), column) &&
            !find(choices, canonicalIdentifier(dialect, "name", false), column),
            "CTE scope exposed a hidden field in " + lastCompletionInput);
    }
  }
  const auto pg = Dialect::PostgreSQL;
  check(!compile(pg, first + "SELECT x.contact FROM base_rows x")->syntaxValid,
        "completion recovery escaped into normal validation");
  expect(complete(pg, "SELECT 1; WITH s(\"My field\") AS (SELECT id FROM users), "
                      "t AS (SELECT a.| FROM s a)", &catalog), "My field", column);
  for (const auto *tail : {"WITH nested AS (SELECT x.| FROM base_rows x",
                           "SELECT x.| FROM base_rows x WHERE EXISTS (SELECT 1 FROM orders x WHERE"})
    expect(complete(pg, first + tail, &catalog), "contact", column);
  const auto inner = complete(pg, first + "WITH base_rows AS (SELECT amount FROM orders) SELECT x.| FROM base_rows x",
                              &catalog);
  expect(inner, "amount", column);
  check(!find(inner, "contact", column), "nested WITH did not shadow an outer CTE");
  expect(complete(pg, "SELECT * FROM (" + first + "SELECT x.| FROM base_rows x", &catalog), "contact", column);
  expect(complete(pg, "WITH RECURSIVE ids(k) AS (SELECT 1 UNION ALL SELECT i.| FROM ids i", &catalog), "k", column);
  // The last complete sibling can be referenced by an earlier recursive CTE.
  expect(complete(pg, "WITH RECURSIVE a AS (SELECT b.ret| FROM b), "
                      "b AS (SELECT 2 AS retained) SELECT * FROM"), "retained", column);
  expect(complete(pg, "WITH a AS (SELECT name AS customer FROM users), "
                      "b AS NOT MATERIALIZED (SELECT u.| FROM a u), c AS (", &catalog), "customer", column);
  const std::string marked = "SELECT 1; /* 备注 */ " + first +
      "SELECT x.con|t FROM base_rows x) SELECT * FROM -- 继续编辑\n; SELECT 3";
  const auto recovered = complete(pg, marked, &catalog);
  expect(recovered, "contact", column);
  const auto *suggestion = find(recovered, "contact", column);
  check(suggestion->replacement.begin == marked.find("con|t") &&
        suggestion->replacement.end == marked.find("con|t") + 4 && suggestion->insertText == "contact",
        "scope recovery changed the original replacement span");
  check(!compile(pg, first + "SELECT x.contact FROM base_rows x) SELECT * FROM")->syntaxValid,
        "incomplete main query incorrectly accepted after completion");
  const auto unrelated = complete(pg, "WITH a AS (SELECT name FROM users) SELECT x.| FROM orders x WHERE (",
                                  &catalog);
  expect(unrelated, "amount", column);
  check(!find(unrelated, "name", column), "unused CTE leaked into incomplete outer query");
}
void relationQualifierBoundaries() {
  auto catalog = fixture();
  catalog.tables.push_back({"app", "Log-zone", "Log People", {{"User-Name", ValueType::String}}});
  catalog.tables.push_back({"app", "archive", "local_only", {{"id", ValueType::Integer}}});
  catalog.objects.push_back({CatalogObjectKind::Database, "archive", {}, "archive", {}, {}});
  catalog.objects.push_back({CatalogObjectKind::Schema, "archive", "stage", "stage", {}, {}});
  catalog.objects.push_back({CatalogObjectKind::Schema, "app", "stage_local", "stage_local", {}, {}});
  const auto edit = [&](Dialect dialect, std::string marked, const char *label, CompletionKind kind,
                        const std::string &expected, SqlExtension extension = SqlExtension::None) {
    const auto at = marked.find('|');
    marked.erase(at, 1);
    CompletionOptions options;
    options.language.extension = extension;
    const auto result = completeSql(dialect, marked, at, &catalog, {"app", "public", dialect}, options);
    const auto *choice = find(result, label, kind);
    check(choice && choice->cursor == choice->insertText.size(), "missing qualifier for " + marked);
    marked.replace(choice->replacement.begin, choice->replacement.end - choice->replacement.begin, choice->insertText);
    check(marked == expected, "damaged qualifier edit: " + marked);
    return result;
  };
  constexpr auto schema = CompletionKind::Schema;
  constexpr auto db = CompletionKind::Database;
  constexpr auto pg = Dialect::PostgreSQL;
  for (const auto dialect : {pg, Dialect::SQLite, Dialect::Oracle}) {
    for (const auto *head : {"SELECT * FROM ", "UPDATE ", "INSERT INTO "}) {
      const auto result = edit(dialect, std::string(head) + "\"Lo|g-zone\" /* . */\n.\"Log People\"",
                               "Log-zone", schema, std::string(head) + "\"Log-zone\" /* . */\n.\"Log People\"");
      check(!find(result, "Log-zone.Log People", CompletionKind::Table), "offered a table in the owner slot");
    }
    edit(dialect, "SELECT * FROM Lo| /* . */", "Log-zone", schema, "SELECT * FROM \"Log-zone\". /* . */");
  }
  edit(Dialect::Oracle, "SELECT * FROM Lo|.\"Log People\"", "Log-zone", schema,
       "SELECT * FROM \"Log-zone\".\"Log People\"", SqlExtension::OceanBaseOracle);
  edit(pg, "DROP TABLE Lo|.\"Log People\"", "Log-zone", schema, "DROP TABLE \"Log-zone\".\"Log People\"");
  edit(pg, "SELECT * FROM pu|blic -- 保留\n.users; SELECT 2", "public", schema,
       "SELECT * FROM public -- 保留\n.users; SELECT 2");
  for (const auto dialect : {Dialect::SQLServer, Dialect::Trino}) {
    const auto owner = edit(dialect, "SELECT * FROM ar|.stage.old", "archive", db, "SELECT * FROM archive.stage.old");
    check(!find(owner, "archive", schema), "local schema offered as a database");
    const auto middle = edit(dialect, "SELECT * FROM archive.st| /* */ .old", "stage", schema,
                             "SELECT * FROM archive.stage /* */ .old");
    check(!find(middle, "stage_local", schema), "local schema leaked into another database");
    edit(dialect, "SELECT * FROM archive.st|", "stage", schema, "SELECT * FROM archive.stage.");
  }
  edit(Dialect::SQLServer, "SELECT * FROM [ar|chive]..old", "archive", db, "SELECT * FROM [archive]..old");
  edit(Dialect::MySQL, "SELECT * FROM `ar|chive` # .\n.orders", "archive", db,
       "SELECT * FROM `archive` # .\n.orders");
  edit(Dialect::MySQL, "CREATE TRIGGER tr BEFORE INSERT ON users FOR EACH ROW SET NE|.name='x';",
       "NEW", CompletionKind::Alias, "CREATE TRIGGER tr BEFORE INSERT ON users FOR EACH ROW SET NEW.name='x';");
  const std::string upsert = "INSERT INTO users SELECT * FROM users ON CONFLICT (id) DO UPDATE SET name=";
  edit(pg, upsert + "exc| /* . */ .name", "excluded", CompletionKind::Alias, upsert + "excluded /* . */ .name");
}
void catalogIdentifierRoundTrips() {
  // Accepted candidates must bind the actual field. Merely parsing is
  // insufficient: a bare CURRENT_DATE or $1 could have a different meaning.
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB,
                       Dialect::OceanBase, Dialect::Oracle, Dialect::SQLite, Dialect::SQLServer}) {
    MemoryCatalog catalog;
    TableDefinition table;
    table.database = "app";
    table.name = canonicalIdentifier(dialect, "events", false);
    for (const auto *word : {"current_date", "current_timestamp", "window", "constraint", "true",
                             "false", "current_schema", "analyse", "array", "natural", "lateral",
                             "level", "prior", "sysdate", "utc_timestamp", "source#id", "$1", "$first",
                             "interval", "quick", "#", "##", "#tmp", "##tmp", "#a#b",
                             "a$b", "_code", "plain_name", "Mixed Case", "a\"b", "a`b", "a]b"})
      table.columns.push_back({canonicalIdentifier(dialect, word, false), ValueType::Integer});
    catalog.tables.push_back(table);
    const NameResolutionContext context{"app", "", dialect};
    const std::string sql = "SELECT  FROM " + table.name + " WHERE 1=1";
    const auto choices = completeSql(dialect, sql, 7, &catalog, context);
    for (std::size_t i = 0; i < table.columns.size(); ++i) {
      const auto &label = table.columns[i].name;
      const auto *item = find(choices, label, CompletionKind::Column);
      check(item, "missing catalog column " + label);
      auto accepted = sql;
      accepted.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
      const auto parsed = compile(dialect, accepted, {}, &catalog, context);
      const auto message = "column completion changed meaning in " + std::to_string(int(dialect)) + ": " + accepted;
      check(parsed->ok() && parsed->model.size() == 1, message);
      const auto &query = parsed->model.front();
      check(query.where && query.projections.size() == 1, message);
      const auto &column = query.expressions.at(query.projections.front().expression);
      check(column.binding && column.binding->column == i, message);
      if (label == canonicalIdentifier(dialect, "plain_name", false) ||
          (dialect == Dialect::SQLServer && (label == "#tmp" || label == "##tmp")))
        check(item->insertText == label, "ordinary identifier unexpectedly quoted");
    }
  }
}
void highGoSchemaCompletions() {
  // The schema name is also a database name in this snapshot. A database
  // switch would silently suggest plausible but unrelated tables/columns.
  constexpr auto dialect = Dialect::MySQL;
  const NameResolutionContext context{"app", "sales", dialect};
  MemoryCatalog catalog;
  for (const std::string db : {"app", "archive"}) {
    for (const std::string schema : {"sales", "archive"}) {
      const auto key = db + "_" + schema;
      catalog.tables.push_back({db, schema, "orders",
                                {{"id", ValueType::Integer}, {key, ValueType::Integer}}, true, true});
      catalog.tables.push_back({db, schema, key, {{"id", ValueType::Integer}}, true, true});
      catalog.routines.push_back({db, schema, key + "_func", 0, 0, false, false});
      catalog.routines.push_back({db, schema, key + "_proc", 0, 0, true, false});
    }
  }
  catalog.objects.push_back({CatalogObjectKind::Schema, "app", "archive", "archive", {}, {}});
  catalog.objects.push_back({CatalogObjectKind::Database, "archive", {}, "archive", {}, {}});
  CompletionOptions options;
  options.language.extension = SqlExtension::HighGoMySql;
  const auto suggest = [&](std::string marked) {
    lastCompletionInput = marked;
    const auto at = marked.find('|');
    marked.erase(at, 1);
    const auto result = completeSql(dialect, marked, at, &catalog, context, options);
    for (const auto &item : result.items)
      check(item.label.find("archive_archive") == std::string::npos &&
            item.label.find("archive_sales") == std::string::npos,
            "HighGo completion changed database in " + marked);
    return result;
  };
  constexpr auto table = CompletionKind::Table;
  constexpr auto column = CompletionKind::Column;
  const auto owner = suggest("SELECT * FROM ar|.orders");
  expect(owner, "archive", CompletionKind::Schema);
  check(!find(owner, "archive", CompletionKind::Database), "HighGo suggested a database as a schema");
  expect(suggest("SELECT * FROM archive.|"), "app_archive", table);
  expect(suggest("SELECT * FROM sales.|"), "app_sales", table);
  expect(suggest("DROP TABLE archive.|"), "app_archive", table);
  expect(suggest("USE archive; SELECT * FROM |"), "sales.orders", table);
  expect(suggest("USE archive; SELECT o.| FROM orders o"), "app_archive", column);
  expect(suggest("UPDATE archive.orders SET |"), "app_archive", column);
  expect(suggest("INSERT INTO archive.orders (|) VALUES (1)"), "app_archive", column);
  expect(suggest("CALL archive.|"), "app_archive_proc", CompletionKind::Procedure);
  expect(suggest("SELECT archive.|()"), "app_archive_func", CompletionKind::Function);
  expect(suggest("CALL |"), "archive.app_archive_proc", CompletionKind::Procedure);
  const std::string join = " FROM orders JOIN archive.orders ON sales.orders.id=archive.orders.id";
  const auto columns = suggest("SELECT |" + join);
  for (const auto *label : {"sales.orders.id", "archive.orders.id", "app_sales", "app_archive"})
    expect(columns, label, column);
  check(!find(columns, "id", column), "HighGo suggested an ambiguous column");
  const auto parsed = compile(dialect, "SELECT sales.orders.id, archive.orders.id" + join,
                              options.language, &catalog, context);
  check(parsed->ok() && parsed->model.size() == 1, "HighGo same-name join failed");
  const auto &query = parsed->model.front();
  for (std::size_t i = 0; i < 2; ++i) {
    const auto &field = query.expressions.at(query.projections.at(i).expression);
    check(field.binding && field.binding->table == i, "HighGo cross-schema field resolved to the wrong table");
  }
  check(!compile(dialect, "SELECT 1 FROM orders JOIN sales.orders ON 1=1",
                 options.language, &catalog, context)->ok(), "HighGo duplicate local name accepted");
  // Ordinary MySQL still treats the first part as a database.
  expect(complete(dialect, "SELECT * FROM archive.|", &catalog, "sales"), "archive_sales", table);
}
void oracleCrossSchemaCompletion() {
  constexpr auto oracle = Dialect::Oracle;
  constexpr auto column = CompletionKind::Column;
  const NameResolutionContext names{"app", "APP", oracle};
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "EMPLOYEES", {{"ID"}, {"LOCAL_ONLY"}}});
  catalog.tables.push_back({"app", "HR", "EMPLOYEES", {{"ID"}, {"HR_ONLY"}}});
  catalog.tables.push_back({"app", "hr", "EMPLOYEES", {{"ID"}, {"QUOTED_ONLY"}}});
  const auto suggest = [&](const std::string &sql) { return complete(oracle, sql, &catalog, "APP"); };
  for (const auto &source : {std::string("employees"), std::string("app.employees")}) {
    const auto join = " FROM " + source + " JOIN hr.employees ON app.employees.id=hr.employees.id";
    const auto fields = suggest("SELECT |" + join);
    expect(fields, "APP.EMPLOYEES.ID", column);
    expect(fields, "HR.EMPLOYEES.ID", column);
    check(!find(fields, "ID", column) && !find(suggest("SELECT employees.|" + join), "ID", column),
          "same-name Oracle join offered an ambiguous column");
    const auto remote = suggest("SELECT hr.employees.|" + join);
    expect(remote, "HR_ONLY", column);
    check(!find(remote, "LOCAL_ONLY", column) && !find(remote, "QUOTED_ONLY", column),
          "Oracle schema qualifier leaked a sibling");
    const auto a = find(fields, "APP.EMPLOYEES.ID", column)->insertText;
    const auto b = find(fields, "HR.EMPLOYEES.ID", column)->insertText;
    const auto bound = compile(oracle, "SELECT " + a + ", " + b + join, {}, &catalog, names);
    check(bound->ok() && bound->model.size() == 1, "Oracle owner-qualified join failed to bind");
    const auto &query = bound->model.front();
    for (std::size_t i = 0; i < 2; ++i) {
      const auto &field = query.expressions.at(query.projections.at(i).expression);
      check(field.binding && field.binding->table == i, "Oracle cross-schema field bound to the wrong table");
    }
  }
  const auto mixed = suggest("SELECT | FROM hr.employees JOIN \"hr\".employees ON 1=1");
  const auto *lower = find(mixed, "hr.EMPLOYEES.ID", column);
  check(lower && lower->insertText == "\"hr\".EMPLOYEES.ID", "case-sensitive Oracle owner lost its quotes");
  const auto hidden = suggest("SELECT hr.employees.| FROM employees JOIN hr.employees h ON 1=1");
  check(!find(hidden, "HR_ONLY", column), "explicit alias exposed hidden Oracle table");
}

void sameNameJoinCompletions() {
  constexpr auto column = CompletionKind::Column;
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::SQLite, Dialect::MySQL, Dialect::MariaDB,
                             Dialect::TiDB, Dialect::OceanBase}) {
    const bool db = isMySqlDialect(dialect);
    const std::string here = db ? "app" : "public";
    auto catalog = fixture();
    catalog.tables.push_back({db ? "archive" : "app", db ? "public" : "archive", "users",
                              {{"id", ValueType::Integer}, {"external_key", ValueType::String}}});
    const auto suggest = [&](const std::string &sql) { return complete(dialect, sql, &catalog); };
    for (const auto &left : {std::string("users"), here + ".users"}) {
      const auto join = " FROM " + left + " JOIN archive.users ON " + here + ".users.id=archive.users.id";
      const auto all = suggest("SELECT |" + join);
      expect(all, "name", column);
      expect(all, "external_key", column);
      expect(all, here + ".users.id", column);
      expect(all, "archive.users.id", column);
      check(!find(all, "id", column) && !find(all, "users.id", column) && !find(all, "users", CompletionKind::Alias),
            "ambiguous short name in same-name join");
      expect(suggest("SELECT " + here + ".users.|" + join), "name", column);
      const auto remote = suggest("SELECT archive.users.|" + join);
      expect(remote, "external_key", column);
      check(!find(remote, "name", column), "qualified join fell back to the other source");
      const auto shortName = suggest("SELECT users.|" + join);
      check(!find(shortName, "id", column), "ambiguous short qualifier suggested a shared field");
      if (dialect == Dialect::PostgreSQL)
        check(!find(shortName, "name", column), "PostgreSQL resolved the field before the ambiguous table");
      else
        expect(shortName, "external_key", column);
      expect(suggest("SELECT * FROM " + left + " JOIN archive.users ON archive.users.|"), "external_key", column);
    }
    expect(suggest("SELECT b.| FROM users a JOIN archive.users b ON a.id=b.id"), "external_key", column);
    check(!find(suggest("SELECT archive.users.| FROM users a JOIN archive.users b ON a.id=b.id"), "id", column),
          "explicit alias exposed hidden table");
    if (dialect == Dialect::SQLite) {
      expect(suggest("SELECT users.| FROM users FULL JOIN archive.users USING(id)"), "id", column);
      expect(suggest("SELECT users.| FROM users NATURAL JOIN archive.users"), "id", column);
      check(!find(suggest("SELECT users.| FROM users JOIN archive.users USING(id) JOIN orders o ON 1=1"),
                  "amount", column), "qualified merged key exposed an unrelated source");
    }
    catalog.tables.back().complete = false;
    const std::string partial = " FROM users JOIN archive.users ON 1=1";
    expect(suggest("SELECT |" + partial), here + ".users.name", column);
    check(!find(suggest("SELECT users.|" + partial), "name", column), "incomplete sibling certified a short name");
    expect(suggest("SELECT " + here + ".users.|" + partial), "name", column);
    catalog.tables.back().complete = true;
    const std::string quote = db ? "`" : "\"";
    const auto owner = quote + "archive space" + quote;
    (db ? catalog.tables.back().database : catalog.tables.back().schema) = "archive space";
    const auto join = " FROM users JOIN " + owner + ".users ON 1=1";
    const auto quoted = suggest("SELECT |" + join);
    const auto *candidate = find(quoted, "archive space.users.id", column);
    check(candidate && candidate->insertText == owner + ".users.id", "namespace and table were quoted as one name");
    check(compile(dialect, "SELECT " + candidate->insertText + join, {}, &catalog, {"app", "public", dialect})->ok(),
          "qualified completion did not bind");
  }
}

void dashedRelationCompletion() {
  const auto pg = Dialect::PostgreSQL;
  auto catalog = fixture();
  catalog.tables.push_back({"app", "sales-region", "orders-items", {{"order-id", ValueType::Integer}}});
  catalog.tables.push_back({"app", "public", "sales-2027", {}});
  const auto verify = [&](std::string sql, const char *name, const char *expected, CompletionKind kind) {
    const auto result = complete(pg, sql, &catalog);
    const auto *item = find(result, name, kind);
    check(item != nullptr, "missing dashed path for " + sql);
    sql.erase(sql.find('|'), 1);
    sql.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(sql == expected, "incorrect edit of dashed name: " + sql);
  };
  constexpr auto table = CompletionKind::Table;
  verify("SELECT * FROM sales-re|", "sales-region", R"(SELECT * FROM "sales-region".)", CompletionKind::Schema);
  verify("SELECT * FROM sales-reg|.orders", "sales-region", R"(SELECT * FROM "sales-region".orders)", CompletionKind::Schema);
  verify("SELECT * FROM sales-2|", "sales-2027", R"(SELECT * FROM "sales-2027")", table);
  verify(R"(SELECT * FROM "sales-region".orders-it|)", "orders-items", R"(SELECT * FROM "sales-region"."orders-items")", table);
  verify("SELECT * FROM sales-region.o|rders-items WHERE true", "sales-region.orders-items",
         R"(SELECT * FROM "sales-region"."orders-items" WHERE true)", table);
  verify("SELECT * FROM users JOIN sales-region.or|", "sales-region.orders-items",
         R"(SELECT * FROM users JOIN "sales-region"."orders-items")", table);
  for (std::string sql : {"SELECT sales-re| FROM users", "SELECT trim('a' FROM sales-re|) FROM users",
                          "SELECT * FROM users WHERE id IS DISTINCT /* keep */ FROM sales-re|",
                          "SELECT * FROM sales-/* keep */re|", "SELECT * FROM sales - re|"}) {
    const auto result = complete(pg, sql, &catalog);
    check(result.replacement.begin == sql.find('|') - 2, "subtraction or trivia swallowed: " + sql);
  }
  check(!compile(pg, "SELECT * FROM sales-region.orders-items")->syntaxValid,
        "completion recovery changed the execution grammar");
}

void caseSensitiveRelationCompletion() {
  MemoryCatalog catalog;
  constexpr auto view = CompletionKind::View;
  constexpr auto column = CompletionKind::Column;
  catalog.tables.push_back({"app", "", "Sales", {{"capital_id", ValueType::Integer}}, true, true, ObjectKind::View});
  catalog.tables.push_back({"app", "", "sales", {{"lower_id", ValueType::Integer}}, true, true, ObjectKind::View});
  const auto test = [&](Dialect dialect, SqlExtension extension) {
    CompletionOptions options;
    options.language.extension = extension;
    const NameResolutionContext names{"app", "", dialect};
    const auto suggest = [&](std::string text) {
      lastCompletionInput = text;
      const auto cursor = text.find('|');
      text.erase(cursor, 1);
      return completeSql(dialect, text, cursor, &catalog, names, options);
    };
    for (const std::string sql : {"SELECT sales.| FROM Sales JOIN sales ON 1=1",
                                  "SELECT s.| FROM Sales S JOIN sales s ON 1=1",
                                  "SELECT `s`.| FROM Sales `S` JOIN sales `s` ON 1=1",
                                  "SELECT * FROM sales s WHERE EXISTS (SELECT s.| FROM Sales S)",
                                  "SELECT s.| FROM Sales S JOIN sales s ON "}) {
      const auto result = suggest(sql);
      expect(result, "lower_id", column);
      check(!find(result, "capital_id", column), "qualifier matched a case-only sibling: " + sql);
    }
    const auto upper = suggest("SELECT S.| FROM sales s JOIN Sales S ON 1=1");
    expect(upper, "capital_id", column);
    check(!find(upper, "lower_id", column), "case-sensitive qualifier used the first alias");
    const auto *capital = find(upper, "capital_id", column);
    check(compile(dialect, "SELECT S." + capital->insertText + " FROM sales s JOIN Sales S ON 1=1",
                  options.language, &catalog, names)->ok(), "case-sensitive suggestion did not bind");
    const auto *expand = find(upper, "展开全部字段", CompletionKind::Snippet);
    check(expand && expand->insertText == "capital_id", "projection expansion used the wrong alias");
    const auto partial = suggest("SHOW CREATE VIEW app.sa|");
    expect(partial, "Sales", view);
    expect(partial, "sales", view);
    check(partial.items.front().label == "sales", "exact spelling did not rank first");
    options.maxCatalogEntries = 1;
    options.maxItems = 1;
    for (const auto *text : {"SELECT * FROM sales|", "SHOW CREATE VIEW app.`sales|`"})
      expect(suggest(text), "sales", view);
  };
  for (const auto ext : {SqlExtension::StarRocks, SqlExtension::Doris, SqlExtension::SelectDb, SqlExtension::None})
    test(Dialect::MySQL, ext);
  test(Dialect::MariaDB, SqlExtension::None);
  test(Dialect::TiDB, SqlExtension::None);

  struct FoldedCatalog final : CatalogSnapshot {
    bool relationNameEquals(std::string_view a, std::string_view b) const override {
      return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
          [](unsigned char l, unsigned char r) { return std::tolower(l) == std::tolower(r); });
    }
    std::optional<TableDefinition> findTable(const NameResolutionContext &names,
                                             const std::vector<std::string> &path) const override {
      return fixture().findTable(names, path);
    }
  } folded;
  const auto inner = complete(Dialect::MySQL,
      "SELECT * FROM users s WHERE EXISTS (SELECT s.| FROM orders S)", &folded);
  expect(inner, "amount", column);
  check(!find(inner, "name", column), "case-insensitive catalog leaked a shadowed alias");
}

void caseAndDerivedScopes() {
  auto catalog = fixture();
  catalog.tables[0].columns[0].name = "Id";
  catalog.tables[1].columns[0].name = "ID";
  constexpr auto column = CompletionKind::Column;
  constexpr auto sqlite = Dialect::SQLite;
  for (const auto dialect : {sqlite, Dialect::Trino, Dialect::SparkSql, Dialect::GoogleSql,
                             Dialect::Teradata, Dialect::PostgreSQL}) {
    const auto request = [&](std::string sql) {
      lastCompletionInput = sql;
      const auto cursor = sql.find('|');
      sql.erase(cursor, 1);
      CompletionOptions options;
      if (dialect == Dialect::PostgreSQL) options.language.extension = SqlExtension::DuckDb;
      return completeSql(dialect, sql, cursor, &catalog, {"app", "public", dialect}, options);
    };
    const auto inner = request("SELECT * FROM users a WHERE EXISTS (SELECT a.| FROM orders A)");
    expect(inner, "amount", column);
    check(!find(inner, "name", column), "different case exposed a shadowed outer alias");
    const auto joined = request("SELECT | FROM users u JOIN orders o ON 1=1");
    expect(joined, "u.Id", column);
    expect(joined, "o.ID", column);
    check(!find(joined, "Id", column) && !find(joined, "ID", column),
          "case-only difference offered an ambiguous bare name");
  }
  const auto quoted = "SELECT * FROM users a WHERE EXISTS (SELECT a.| FROM orders \"A\")";
  expect(complete(sqlite, quoted, &catalog), "amount", column);
  const auto outer = "SELECT * FROM users a WHERE EXISTS (SELECT a.na| FROM orders A)";
  expect(complete(sqlite, outer, &catalog), "name", column);
  const auto closest = complete(sqlite, "SELECT * FROM users a WHERE EXISTS (SELECT a.i| FROM orders A)", &catalog);
  expect(closest, "ID", column);
  check(!find(closest, "Id", column), "outer spelling displaced the nearest SQLite column");
  auto incomplete = catalog;
  incomplete.tables[1].complete = false;
  check(!find(complete(sqlite, outer, &incomplete), "name", column),
        "unverified SQLite scope exposed an outer column");
  check(!find(complete(Dialect::PostgreSQL, outer, &catalog), "name", column),
        "SQLite qualified fallback affected PostgreSQL");
  const auto pg = complete(Dialect::PostgreSQL, quoted, &catalog);
  expect(pg, "name", column);
  check(!find(pg, "amount", column), "quoted PostgreSQL alias lost its case");
  for (const auto *sql : {"SELECT u.| FROM PUBLIC.USERS U", "SELECT u.| FROM users U GROUP BY",
                          "WITH data AS (SELECT name FROM users) SELECT D.| FROM DATA d",
                          "CREATE TABLE LocalRow (name TEXT); SELECT L.| FROM localrow l"})
    expect(complete(sqlite, sql, &catalog), "name", column);
  for (const auto *sql : {"UPDATE users SET ID=1, |", "INSERT INTO USERS(id, |"}) {
    const auto targets = complete(sqlite, sql, &catalog);
    expect(targets, "name", column);
    check(!find(targets, "Id", column), "assigned SQLite field offered with different capitalization");
  }
  const auto merged = complete(sqlite, "SELECT | FROM users u JOIN orders o USING (id)", &catalog);
  expect(merged, "Id", column);
  check(!find(merged, "ID", column), "both spellings offered for a single merged column");

  const auto base = fixture();
  for (auto dialect : {sqlite, Dialect::PostgreSQL}) {
    const auto suggest = [&](std::string sql) { return complete(dialect, std::move(sql), &base); };
    const auto derived = suggest("SELECT | FROM (SELECT name AS username FROM users)");
    expect(derived, "username", column);
    check(!find(derived, "name", column) && !find(derived, "users", CompletionKind::Alias),
          "anonymous derived table exposed its input");
    const auto both = suggest("SELECT | FROM (SELECT 1 AS one_key) CROSS JOIN (SELECT 2 AS two_key)");
    expect(both, "one_key", column);
    expect(both, "two_key", column);
    const auto duplicate = suggest("SELECT | FROM (SELECT id FROM users) JOIN orders o ON 1=1");
    expect(duplicate, "o.id", column);
    check(std::none_of(duplicate.items.begin(), duplicate.items.end(), [](const auto &item) {
      return item.label.empty() || item.label == "id" || item.label == ".id";
    }), "anonymous relation received an invalid qualifier");
    const auto correlated = suggest("SELECT (SELECT | FROM (SELECT id FROM users)) FROM orders o");
    expect(correlated, "id", column);
    expect(correlated, "o.id", column);
    expect(suggest("SELECT | FROM (SELECT id FROM users) JOIN orders o USING (id)"), "id", column);
    expect(suggest("WITH a AS (SELECT name FROM users) SELECT * FROM (SELECT name FROM a) WHERE |"),
           "name", column);
  }
  expect(complete(Dialect::Oracle, "SELECT | FROM (SELECT 1 AS item_key FROM dual)"), "ITEM_KEY", column);
  for (const auto dialect : {sqlite, Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer}) {
    for (const auto *sql : {"SELECT | FROM users u JOIN (SELECT id,amount FROM orders",
                            "SELECT | FROM users u CROSS JOIN (SELECT id,amount FROM orders)"}) {
      const auto result = complete(dialect, sql, &base);
      expect(result, "u.id", column);
      expect(result, "amount", column);
      check(!find(result, "id", column) && std::none_of(result.items.begin(), result.items.end(), [](const auto &item) {
        return item.insertText.find("qs_pending_") != std::string::npos;
      }), "completion exposed an invented qualifier");
    }
    const auto real = complete(dialect, "SELECT | FROM users qs_pending_1 JOIN (SELECT id FROM orders", &base);
    expect(real, "qs_pending_1.id", column);
    if (dialect == Dialect::MySQL || dialect == Dialect::SQLServer)
      check(!compile(dialect, "SELECT id FROM (SELECT id FROM users)")->syntaxValid,
            "completion made a required derived alias optional for execution");
  }
}

void mergedJoinReferences() {
  auto catalog = fixture();
  constexpr auto column = CompletionKind::Column;
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite}) {
    const auto suggest = [&](const std::string &sql) { return complete(dialect, sql, &catalog); };
    const auto merged = suggest("SELECT | FROM users u JOIN orders o USING (id)");
    expect(merged, "id", column);
    expect(merged, "u.id", column);
    expect(merged, "o.id", column);
    expect(suggest("SELECT | FROM users u NATURAL JOIN orders o"), "id", column);
    expect(suggest("SELECT * FROM users u JOIN orders o USING (id) WHERE i| > 1"), "id", column);
    expect(suggest("SELECT | FROM users u JOIN orders o USING (id) JOIN users x USING (id)"), "id", column);
    expect(suggest("SELECT | FROM users u JOIN (SELECT id FROM orders) o USING (id)"), "id", column);
    expect(suggest("SELECT o.| FROM users u JOIN orders o USING (id)"), "id", column);
    for (const auto sql : {"SELECT | FROM users u JOIN orders o ON u.id=o.id",
                           "SELECT | FROM users u JOIN orders o USING (id) JOIN users x ON u.id=x.id",
                           "SELECT | FROM users u JOIN orders o USING (id) CROSS JOIN missing x",
                           "SELECT * FROM users u JOIN orders o ON | JOIN users x USING (id)"}) {
      check(!find(suggest(sql), "id", column), "ambiguous join column suggested: " + std::string(sql));
    }
  }
  constexpr auto pg = Dialect::PostgreSQL;
  expect(complete(pg, "SELECT * FROM users u JOIN orders o USING (id) JOIN (SELECT 1 AS k) x "
                      "ON | JOIN users y ON y.id = u.id", &catalog), "id", column);
  const auto quoted = complete(pg, "SELECT | FROM users u JOIN users v USING (\"DisplayName\")", &catalog);
  const auto *mixed = find(quoted, "DisplayName", column);
  check(mixed && mixed->insertText == "\"DisplayName\"", "merged column lost case-sensitive spelling");
  expect(complete(Dialect::SQLite, "SELECT | FROM users u JOIN orders o USING (ID)", &catalog), "id", column);
  catalog.tables[0].complete = false;
  check(!find(complete(pg, "SELECT | FROM users u NATURAL JOIN orders o", &catalog), "id", column),
        "incomplete metadata inferred a merged column");
}
void outputNameDeclarations() {
  const auto catalog = fixture();
  const auto declaration = [&](Dialect dialect, std::string sql) {
    const auto result = complete(dialect, sql, &catalog);
    check(result.suppressed && result.items.empty(), "unexpected candidates at output declaration: " + sql);
  };
  for (auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLServer, Dialect::SQLite}) {
    declaration(dialect, "WITH | AS (SELECT name FROM users) SELECT 1");
    declaration(dialect, "WITH r (|) AS (SELECT name FROM users) SELECT * FROM r");
    declaration(dialect, "WITH r (first_col, sec|) AS (SELECT id, name FROM users) SELECT * FROM r");
    declaration(dialect, "WITH r (first_col, |");
    expect(complete(dialect, "WITH r (code) AS (SELECT name FROM users) SELECT x.| FROM r x", &catalog),
           "code", CompletionKind::Column);
  }
  constexpr auto pg = Dialect::PostgreSQL;
  declaration(pg, "WITH RECURSIVE r (id, |) AS (SELECT 1, 2) SELECT * FROM r");
  declaration(pg, "WITH r(k) AS (SELECT 1), s(|) AS (SELECT k FROM r) SELECT * FROM s");
  declaration(pg, "SELECT * FROM (SELECT id FROM users) AS t(\"co|\")");
  declaration(pg, "SELECT * FROM users AS u(|)");
  declaration(pg, "WITH recent AS (SELECT * FROM users) SELECT * FROM recent r(uid, |)");
  const auto renamed = complete(pg, "SELECT u.| FROM users AS u(uid, label)", &catalog);
  expect(renamed, "uid", CompletionKind::Column);
  expect(renamed, "label", CompletionKind::Column);
  expect(renamed, "DisplayName", CompletionKind::Column);
  check(!find(renamed, "id", CompletionKind::Column) && !find(renamed, "name", CompletionKind::Column),
        "relation alias leaked the original names");
  expect(complete(pg, "SELECT u.| FROM users u(uid)"), "uid", CompletionKind::Column);
  for (const auto *query : {"SELECT x.| FROM users x(name)",
                            "SELECT | FROM users x(name)",
                            "SELECT x.| FROM (SELECT id AS name, name FROM users) x",
                            "WITH r(name, name) AS (SELECT id, name FROM users) SELECT x.| FROM r x"}) {
    const auto choices = complete(pg, query, &catalog);
    check(!find(choices, "name", CompletionKind::Column) && !find(choices, "x.name", CompletionKind::Column),
          "ambiguous output label suggested in " + std::string(query));
  }
  expect(complete(pg, "SELECT | FROM users x(name) JOIN users y ON y.id=1", &catalog),
         "y.name", CompletionKind::Column);
  declaration(pg, "SELECT * FROM generate_series(1, 3) AS g(|)");
  declaration(pg, "SELECT * FROM generate_series(1, 3) WITH ORDINALITY AS g(v, |)");
  declaration(pg, "SELECT * FROM unnest(ARRAY[1, 2]) AS g(|)");
  declaration(pg, "SELECT * FROM (SELECT name FROM users) t(|");
  declaration(Dialect::SQLServer, "SELECT * FROM (VALUES (1, 2)) AS t(x, |)");
  declaration(Dialect::MySQL, "INSERT INTO users (id, name) VALUES (1, 'x') AS incoming (|, v) "
                              "ON DUPLICATE KEY UPDATE name = v");
  declaration(Dialect::Trino, "SELECT * FROM UNNEST(ARRAY[1, 2]) AS t(|)");
  declaration(Dialect::Trino, "SELECT u.* AS (|, label) FROM users u");
  declaration(Dialect::H2, "SELECT * FROM SYSTEM_RANGE(1, 2) AS r(|)");
  declaration(Dialect::H2, "SELECT * FROM UNNEST(ARRAY[1,2]) AS r(|)");
  declaration(Dialect::Derby, "SELECT * FROM TABLE(app.list_names(1)) AS o(|)");
  declaration(Dialect::Drill, "SELECT * FROM TABLE(dfs.tmp.`events.csv`()) AS t(|)");
  declaration(pg, "SELECT * FROM JSON_TABLE('{}', '$' COLUMNS(n FOR ORDINALITY)) AS t(|)");
  expect(complete(pg, "SELECT t.| FROM JSON_TABLE('{}', '$' COLUMNS(n FOR ORDINALITY)) AS t(ord)", &catalog),
         "ord", CompletionKind::Column);
  expect(complete(pg, "CREATE INDEX user_key ON users (i|)", &catalog), "id", CompletionKind::Column);
  expect(complete(pg, "WITH r(k) AS (SELECT 1), s(v) AS (SELECT | FROM r) SELECT * FROM s", &catalog),
         "k", CompletionKind::Column);
  expect(complete(pg, "SELECT x.| FROM generate_series(1, 3) AS x(num)", &catalog),
         "num", CompletionKind::Column);
  expect(complete(pg, "SELECT | FROM (SELECT name FROM users) AS x(label)", &catalog),
         "label", CompletionKind::Column);
}
void mysqlOutputAliasScopes() {
  const auto catalog = fixture();
  constexpr auto column = CompletionKind::Column;
  for (auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
    const auto suggest = [&](const std::string &sql) { return complete(dialect, sql, &catalog); };
    const std::string totals = "SELECT COUNT(*) AS visit_count FROM users ";
    for (const auto *tail : {"HAVING |", "HAVING vis| > 0", "HAVING COALESCE(vis|, 0)>0",
                             "HAVING ABS(vis|", "HAVING 1=1 AND (vis| -- trailing )",
                             "ORDER BY visit_count + ABS(vis|)"})
      expect(suggest(totals + tail), "visit_count", column);
    expect(suggest("SELECT id+1 AS bucket FROM users GROUP BY buc|"), "bucket", column);
    expect(suggest("SELECT LOWER(name) AS bucket FROM users GROUP BY name, UPPER(buc|)"), "bucket", column);
    expect(suggest("SELECT name AS bucket FROM users ORDER BY buc| + 1"), "bucket", column);
    const auto shadow = suggest("SELECT COUNT(*) AS id FROM users HAVING i|");
    const auto *output = find(shadow, "id", column);
    check(output && output->detail.find("SELECT output") != std::string::npos,
          "ungrouped input shadowed the projected alias");
    const auto grouped = suggest("SELECT COUNT(*) AS id FROM users GROUP BY id HAVING i|");
    const auto *input = find(grouped, "id", column);
    check(input && input->detail.find("SELECT output") == std::string::npos,
          "grouped input lost precedence in HAVING");
    for (const auto *tail : {"WHERE vis|", "GROUP BY vis|", "GROUP BY ABS(vis|)", "HAVING SUM(vis|)>1",
                             "HAVING users.vis|", "HAVING EXISTS (SELECT 1 FROM orders WHERE vis|>0)",
                             "ORDER BY ROW_NUMBER() OVER (ORDER BY vis|)"})
      check(!find(suggest(totals + tail), "visit_count", column), totals + tail);
    check(!find(suggest("SELECT COUNT(*) AS visit_count, SUM(id) AS VISIT_COUNT FROM users HAVING vis|"),
                "visit_count", column), "duplicate output alias suggested");
    check(!find(suggest("SELECT ROW_NUMBER() OVER (ORDER BY id) AS position_no FROM users HAVING pos|"),
                "position_no", column), "window alias leaked into HAVING");
  }
  const auto mysql = Dialect::MySQL;
  expect(complete(mysql, "WITH u AS (SELECT id FROM users) SELECT SUM(id) AS total FROM u HAVING ABS(tot|)>0",
                  &catalog), "total", column);
  expect(complete(mysql, "CREATE PROCEDURE p() BEGIN SELECT COUNT(*) AS total FROM users "
                         "HAVING COALESCE(tot|, 0)>0; END", &catalog), "total", column);
  for (const auto d : {Dialect::PostgreSQL, Dialect::SQLServer, Dialect::MySQL})
    expect(complete(d, "SELECT name FROM users u WHERE UPPER(u.na|", &catalog), "name", column);
  for (const auto d : {Dialect::PostgreSQL, Dialect::SQLServer})
    check(!find(complete(d, "SELECT COUNT(*) AS total FROM users HAVING ABS(tot|)", &catalog),
                "total", column), "MySQL HAVING scope leaked to another dialect");
}

void sqlServerRoutinePrefixes() {
  constexpr auto ms = Dialect::SQLServer;
  MemoryCatalog catalog;
  for (const std::string db : {"app", "archive"}) {
    catalog.objects.push_back({CatalogObjectKind::Database, "", "", db, "", ""});
    catalog.objects.push_back({CatalogObjectKind::Schema, db, "", "dbo", "", ""});
    catalog.routines.push_back({db, "dbo", db + "_save_tax", 1, 2, true, false});
    catalog.routines.push_back({db, "dbo", db + "_calc_tax", 1, 2, false, false});
  }
  const auto request = [&](const std::string &sql) { return complete(ms, sql, &catalog, "dbo"); };
  const auto apply = [&](std::string sql, CompletionKind kind, const char *label, const char *expected) {
    const auto r = request(sql);
    const auto item = find(r, label, kind);
    const auto caret = sql.find('|');
    sql.erase(caret, 1);
    check(item && item->replacement.begin <= caret && item->replacement.end >= caret &&
          item->replacement.end <= sql.size(), "missing module or invalid replacement: " + sql);
    sql.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(sql == expected, "wrong SQL Server module insertion: " + sql);
    if (sql.find("@rc") != std::string::npos) sql.insert(0, "DECLARE @rc INT; ");
    if (sql.back() != '.')
      check(compile(ms, sql, {}, &catalog, {"app", "dbo", ms})->ok(), "invalid accepted SQL: " + sql);
  };
  constexpr auto proc = CompletionKind::Procedure;
  constexpr auto fn = CompletionKind::Function;
  apply("EXEC ar|", CompletionKind::Database, "archive", "EXEC archive.");
  apply("EXEC @rc = [arc|]..archive_save_tax 3", CompletionKind::Database, "archive",
        "EXEC @rc = [archive]..archive_save_tax 3");
  apply("EXECUTE [archive].db|", CompletionKind::Schema, "dbo", "EXECUTE [archive].dbo.");
  apply("EXEC archive..ast| 2", proc, "dbo.archive_save_tax", "EXEC archive.[dbo].archive_save_tax 2");
  apply("EXEC @rc = [archive]..[ast|] @amount = 2", proc, "dbo.archive_save_tax",
        "EXEC @rc = [archive].[dbo].[archive_save_tax] @amount = 2");
  apply("EXECUTE archive..act| 1", fn, "dbo.archive_calc_tax", "EXECUTE archive.[dbo].archive_calc_tax 1");
  apply("SELECT archive..act|(3)", fn, "dbo.archive_calc_tax", "SELECT archive.[dbo].archive_calc_tax(3)");
  const auto expression = request("SELECT archive..ar|");
  const auto *scalar = find(expression, "dbo.archive_calc_tax", fn);
  check(scalar && scalar->insertText == "[dbo].archive_calc_tax()" &&
        scalar->cursor + 1 == scalar->insertText.size(), "scalar call lost argument position");
  check(!find(expression, "dbo.archive_save_tax", proc), "procedure leaked into scalar expression");
  check(!find(request("EXEC archive../* keep */ast|"), "dbo.archive_save_tax", proc),
        "owner expansion would erase a comment");
  check(!find(request("EXEC archive..app|"), "dbo.app_save_tax", proc), "module from another database");
  check(!find(request("SELECT * FROM archive..ar|"), "dbo.archive_calc_tax", fn),
        "scalar routine in table source");
}

void sqlServerDatabaseSelection() {
  constexpr auto ms = Dialect::SQLServer;
  MemoryCatalog catalog;
  for (const std::string db : {"app", "archive"}) {
    catalog.objects.push_back({CatalogObjectKind::Database, "", "", db, "", ""});
    catalog.tables.push_back({db, "dbo", "stock", {{db + "_qty", ValueType::Integer}}, true, true});
  }
  expect(complete(ms, "US|"), "USE", CompletionKind::Keyword);
  expect(complete(ms, "USE [arc|]", &catalog, "dbo"), "archive", CompletionKind::Database);
  for (const std::string prefix : {"USE archive; ", "USE [archive]\nGO\n", "USE archive\n",
                                   "USE archive; PRINT 1; "}) {
    const auto local = complete(ms, prefix + "SELECT s.| FROM dbo.stock s", &catalog, "dbo");
    expect(local, "archive_qty", CompletionKind::Column);
    check(!find(local, "app_qty", CompletionKind::Column), "USE leaked the previous database's fields");
  }
  expect(complete(ms, "USE archive; SELECT s.| FROM app.dbo.stock s", &catalog, "dbo"),
         "app_qty", CompletionKind::Column);
  expect(complete(ms, "USE archive; USE app; SELECT s.| FROM stock s", &catalog, "dbo"),
         "app_qty", CompletionKind::Column);
}
void sqlServerDeclaredVariableSpelling() {
  const auto edit = [](std::string marked, const std::string &name, CompletionKind kind) {
    const auto result = complete(Dialect::SQLServer, marked, nullptr, "dbo");
    const auto *item = find(result, kind == CompletionKind::Table ? name : name.substr(1), kind);
    const auto cursor = marked.find('|');
    marked.erase(cursor, 1);
    check(item && item->insertText == name && item->cursor == name.size() &&
          item->replacement.begin <= cursor && item->replacement.end >= cursor &&
          item->replacement.end <= marked.size() && marked[item->replacement.begin] == '@',
          "T-SQL declaration spelling changed in " + lastCompletionInput);
    marked.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(checkSqlScript(Dialect::SQLServer, marked).ok(), "T-SQL replacement damaged the query: " + marked);
  };
  constexpr auto scalar = CompletionKind::Variable;
  edit("CREATE PROC dbo.p @CustomerID INT AS BEGIN SELECT @cu|stomerid; END;", "@CustomerID", scalar);
  edit("ALTER PROC dbo.p @Status INT AS BEGIN RETURN @st|atus; END;", "@Status", scalar);
  edit("ALTER PROC dbo.p @Status INT AS PRINT @st|atus; RETURN @Status;\nGO -- split\nSELECT 1;",
       "@Status", scalar);
  edit("ALTER PROC dbo.p @Qty INT AS DECLARE @Counter int=@Qty; PRINT @co|; RETURN @Qty;",
       "@Counter", scalar);
  const auto nextProc = complete(Dialect::SQLServer,
      "CREATE PROC dbo.p @Qty INT AS PRINT @Qty;\nGO\nALTER PROC dbo.q @Counter INT AS PRINT @|;\nGO");
  expect(nextProc, "Counter", scalar);
  check(!find(nextProc, "Qty", scalar), "bare procedure parameter escaped across GO");
  edit("CREATE OR ALTER PROC dbo.p @Status INT AS BEGIN IF @Status>0 PRINT @st| ELSE PRINT 0; END;", "@Status", scalar);
  edit("DECLARE @Status INT=1; PRINT @st|;", "@Status", scalar);
  expect(complete(Dialect::SQLServer, "CREATE PROC dbo.p AS BEGIN PRI| END;"), "PRINT", CompletionKind::Keyword);
  check(!find(complete(Dialect::SQLServer, "CREATE FUNCTION dbo.f() RETURNS int AS BEGIN PRI|; RETURN 1; END;"),
              "PRINT", CompletionKind::Keyword), "PRINT offered in a scalar function");
  edit("CREATE PROC dbo.p AS BEGIN DECLARE /* @Fake */ @TaxRate INT; SELECT @ta|; END;", "@TaxRate", scalar);
  edit("CREATE PROC dbo.p AS BEGIN DECLARE @A INT, @OtherID INT; SELECT @ot|; END;", "@OtherID", scalar);
  edit("CREATE PROC dbo.p @@Custom INT AS BEGIN SELECT @@cu|; END;", "@@Custom", scalar);
  edit("SELECT 1;\nGO\nCREATE PROC dbo.p @中文ID INT AS BEGIN SELECT @中|; END;", "@中文ID", scalar);
  edit("CREATE FUNCTION dbo.f(@ItemID INT) RETURNS TABLE AS RETURN (SELECT @i| AS id);", "@ItemID", scalar);
  edit("CREATE PROC dbo.p @Lines dbo.LineList READONLY AS BEGIN SELECT * FROM @li|; END;", "@Lines",
       CompletionKind::Table);
  check(!find(complete(Dialect::SQLServer, "CREATE PROC dbo.p @ItemID INT AS BEGIN SELECT @@it|; END;"),
              "ItemID", scalar), "single-at parameter offered with a double-at prefix");
}

void completionCallBoundaries() {
  auto catalog = fixture();
  const auto edit = [&](Dialect d, std::string input, const std::string &label, const std::string &expected,
                        CompletionKind kind = CompletionKind::Function) {
    const auto candidates = complete(d, input, &catalog);
    const auto *item = find(candidates, label, kind);
    const auto cursor = input.find('|');
    input.erase(cursor, 1);
    check(item && item->replacement.begin <= cursor && cursor <= item->replacement.end &&
          item->replacement.end <= input.size(), "missing or invalid call edit: " + lastCompletionInput);
    input.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(input == expected, "unexpected call edit: " + input + " in " + std::string(dialectName(d)));
    const auto parens = item->insertText.find("()");
    check(item->cursor == (parens == std::string::npos ? item->insertText.size() : parens + 1), "call caret out of place");
  };
  const std::string prefix = "/* 金额😀 */ SELECT ";
  for (auto d : {Dialect::PostgreSQL, Dialect::SQLServer, Dialect::Oracle, Dialect::MySQL,
                 Dialect::SQLite, Dialect::H2, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase,
                 Dialect::Db2, Dialect::Trino, Dialect::Snowflake}) {
    for (const std::string gap : {"", " ", "\n", "\r\n", " /* 注释 ( */ ", " -- 保留\n", " /**/\n/* another */\t"})
      edit(d, prefix + "ab|s" + gap + "(3);", "ABS", prefix + "ABS" + gap + "(3);");
    for (const std::string rest : {" /* ( */ + (1)", "; SELECT (3)", " + '('", " /* ( */"})
      edit(d, prefix + "ab|" + rest, "ABS", prefix + "ABS()" + rest);
  }
  edit(Dialect::MySQL, "SELECT ab| # comment\n(3)", "ABS", "SELECT ABS # comment\n(3)");
  edit(Dialect::PostgreSQL, "SELECT ab| # mask\n(3)", "ABS", "SELECT ABS() # mask\n(3)");
  edit(Dialect::PostgreSQL, "SELECT ab| /* outer /* inner */ */ (3)", "ABS", "SELECT ABS /* outer /* inner */ */ (3)");
  edit(Dialect::PostgreSQL, "CALL proc| /* x */ (3)", "process_order", "CALL process_order /* x */ (3)",
       CompletionKind::Procedure);
  edit(Dialect::PostgreSQL, "SELECT * FROM unn|est -- x\n(a)", "unnest", "SELECT * FROM unnest -- x\n(a)");
  edit(Dialect::H2, "SELECT * FROM unn|est /* x */ (a)", "UNNEST", "SELECT * FROM UNNEST /* x */ (a)");
  edit(Dialect::Trino, "SELECT * FROM unn|est /* x */ (a)", "UNNEST", "SELECT * FROM UNNEST /* x */ (a)");

  constexpr auto ms = Dialect::SQLServer;
  for (const auto *schema : {"finance", "report]sales", "public"}) {
    RoutineDefinition function{std::string(schema) == "public" ? "app" : "other", schema, "stock_for", 1, 1};
    function.kind = RoutineKind::TableFunction;
    catalog.routines.push_back(function);
  }
  edit(ms, "SELECT * FROM app..sto|", "public.stock_for", "SELECT * FROM app.[public].stock_for()");
  edit(ms, "SELECT * FROM [other]..[stoc|k] /* x */ (3) s", "report]sales.stock_for",
       "SELECT * FROM [other].[report]]sales].[stock_for] /* x */ (3) s");
  edit(ms, "SELECT * FROM users u CROSS APPLY other..sto|(u.id) s", "finance.stock_for",
       "SELECT * FROM users u CROSS APPLY other.[finance].stock_for(u.id) s");
  check(!find(complete(ms, "SELECT * FROM other../*keep*/sto|", &catalog), "finance.stock_for",
              CompletionKind::Function), "TVF insertion would erase a comment");
  check(!find(complete(ms, "SELECT * FROM other..sto|", &catalog), "public.stock_for", CompletionKind::Function),
        "wrong database for omitted-schema TVF");
}

void sqlServerInlineTableFunctions() {
  constexpr auto d = Dialect::SQLServer;
  constexpr auto column = CompletionKind::Column;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "products", {{"id", ValueType::Integer}, {"price", ValueType::Decimal}}});
  auto old = std::make_shared<TableDefinition>();
  old->columns.push_back({"old_code", ValueType::Integer});
  RoutineDefinition function{"app", "dbo", "stock_for", 1, 1};
  function.kind = RoutineKind::TableFunction;
  function.tableResult = old;
  catalog.routines.push_back(function);
  const auto at = [&](const std::string &sql) { return complete(d, sql, &catalog, "dbo"); };
  const std::string head = "CREATE OR ALTER FUNCTION dbo.stock_for(@item_id INT) RETURNS ";
  expect(at(head + "TA|"), "TABLE", CompletionKind::Keyword);
  expect(at(head + "TABLE AS RE|"), "RETURN", CompletionKind::Keyword);
  expect(at(head + "TABLE WI|"), "WITH", CompletionKind::Keyword);
  expect(at(head + "TABLE WITH SC|"), "SCHEMABINDING", CompletionKind::Keyword);
  const auto another = at(head + "TABLE WITH SCHEMABINDING, |");
  expect(another, "ENCRYPTION", CompletionKind::Keyword);
  check(!find(another, "SCHEMABINDING", CompletionKind::Keyword), "repeated schema binding option");
  const auto bound = head + "TABLE WITH SCHEMABINDING AS RETURN (";
  expect(at(bound + "SELECT p.| FROM dbo.products p)"), "price", column);
  expect(at(bound + "SELECT p.id FROM dbo.products p WHERE p.id=@it|)"), "item_id", CompletionKind::Variable);
  expect(at(bound + "SELECT @item_id AS sku);\nGO\nSELECT f.| FROM dbo.stock_for(1) AS f"), "sku", column);
  const auto body = head + "TABLE AS RETURN (";
  expect(at(body + "SE|)"), "SELECT", CompletionKind::Keyword);
  expect(at(body + "SELECT p.| FROM dbo.products AS p)"), "price", column);
  expect(at(body + "SELECT p.i| FROM dbo.products p"), "id", column);
  expect(at(body + "SELECT id FROM dbo.pro|"), "products", CompletionKind::Table);
  expect(at(body + "SELECT id FROM dbo.products WHERE id=@it|)"), "item_id", CompletionKind::Variable);
  expect(at(body + "WITH t AS (SELECT @item_id AS code) SELECT t.| FROM t)"), "code", column);
  const auto script = body + "SELECT @item_id AS item_code);\nGO\n";
  for (const auto *query : {"SELECT s.| FROM dbo.stock_for(1) AS s",
                            "SELECT s.| FROM dbo.products p CROSS APPLY dbo.stock_for(p.id) s",
                            "SELECT * FROM dbo.products p OUTER APPLY dbo.stock_for(p.id) s WHERE s.|"}) {
    const auto result = at(script + query);
    expect(result, "item_code", column);
    check(!find(result, "old_code", column), "stale return shape shadowed an inline TVF");
  }
  const auto updated = at(script + body + "SELECT @item_id AS sku);\nGO\nSELECT s.| FROM dbo.stock_for(1) s");
  expect(updated, "sku", column);
  check(!find(updated, "item_code", column), "prior function signature leaked through ALTER");
  check(!find(at(script + "SELECT @it|"), "item_id", CompletionKind::Variable), "parameter escaped the function");
  const std::string drop = "DROP FUNCTION IF EXISTS dbo.stock_for;\nGO\n";
  for (const auto &prefix : {drop, script + drop}) {
    const auto after = at(prefix + "SELECT s.| FROM dbo.stock_for(1) s");
    check(!find(after, "item_code", column) && !find(after, "old_code", column) &&
          !find(at(prefix + "SELECT * FROM dbo.stock|"), "stock_for", CompletionKind::Function),
          "DROP FUNCTION resurrected a cached or earlier script definition");
  }
  expect(at(drop + script + "SELECT s.| FROM dbo.stock_for(1) s"), "item_code", column);
  expect(at(script + "DROP FUNCTION other.stock_for;\nGO\nSELECT s.| FROM dbo.stock_for(1) s"), "item_code", column);
  catalog.routines.push_back({"app", "dbo", "stock_proc", 0, 0, true, false});
  expect(at(drop + "EXEC dbo.stock|"), "stock_proc", CompletionKind::Procedure);
  check(!find(at("DROP PROCEDURE dbo.stock_proc;\nEXEC dbo.stock|"), "stock_proc", CompletionKind::Procedure),
        "dropped procedure still offered for execution");
  expect(at("SELECT s.| FROM dbo.stock_for(1) s"), "old_code", column);
}

void mysqlQuotedSessionVariables() {
  constexpr auto kind = CompletionKind::Variable;
  const std::string key = "@`search-key`";
  const auto edit = [&](Dialect dialect, std::string sql, const std::string &name, const std::string &expected,
                        CompletionOptions options = {}) {
    const auto at = sql.find('|');
    sql.erase(at, 1);
    const auto result = completeSql(dialect, sql, at, nullptr, {}, options);
    const auto *item = find(result, name, kind);
    check(item && item->replacement.begin <= at && at <= item->replacement.end &&
          item->replacement.end <= sql.size(), "invalid or absent user variable edit in " + sql);
    sql.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
    check(sql == expected && item->cursor == item->insertText.size(), "session variable changed its context: " + sql);
  };
  for (auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    const std::string start = "/* 订单😀 */ SET @'search-key' = 1; ";
    for (const std::string quote : {"`", "'", "\""}) {
      for (const auto &suffix : std::vector<std::string>{"", "rch", quote, "rch-key" + quote}) {
        const auto sql = start + "SELECT @" + quote + "sea|" + suffix + "; SELECT 2;";
        edit(dialect, sql, key, start + "SELECT " + key + "; SELECT 2;");
      }
      edit(dialect, start + "SELECT @" + quote + "|" + quote + " FROM users;", key,
           start + "SELECT " + key + " FROM users;");
    }
    edit(dialect, start + "SELECT @`sea| FROM `users`;", key, start + "SELECT " + key + " FROM `users`;");
    edit(dialect, start + "SELECT @'sea|, 'abc';", key, start + "SELECT " + key + ", 'abc';");
    edit(dialect, start + "SET @`sea| = 2;", key, start + "SET " + key + " = 2;");
    for (const auto *other : {"SELECT '@sea|'", "SELECT `@sea|`", "SELECT @|@session.sql_mode",
                              "SELECT @@sea|", "SELECT @`sea; SELECT sea|", "SELECT 1 -- @sea|",
                              "CREATE USER 'reader'@'sea|'", "ALTER USER reader@'sea|'", "CREATE USER 'reader'@|",
                              "DROP USER reader@'sea|'", "GRANT SELECT ON t TO 'reader'@'sea|'",
                              "CREATE DEFINER=`app`@`sea|` PROCEDURE p() SELECT 1"})
      check(!find(complete(dialect, start + other), key, kind),
            std::string("non-variable suggested a user variable in ") + other);
  }
  constexpr auto my = Dialect::MySQL;
  const std::string assignments = "SELECT 1,2,3,4 INTO @'search-key', @'se''arch', @`se``arch`, @'@search'; ";
  edit(my, assignments + "SELECT 3 INTO @'sea|';", key, assignments + "SELECT 3 INTO " + key + ";");
  edit(my, assignments + "SELECT @'se\\'a|';", "@`se'arch`", assignments + "SELECT @`se'arch`;");
  edit(my, assignments + "SELECT @`se``a|`;", "@`se``arch`", assignments + "SELECT @`se``arch`;");
  edit(my, assignments + "SELECT @'@se|';", "@`@search`", assignments + "SELECT @`@search`;");
  CompletionOptions options;
  options.language.mysqlAnsiQuotes = options.language.mysqlNoBackslashEscapes = true;
  edit(my, assignments + "SELECT @\"sea|\";", key, assignments + "SELECT " + key + ";", options);
  edit(my, assignments + "SELECT @'se''a|';", "@`se'arch`", assignments + "SELECT @`se'arch`;", options);
  check(!find(complete(my, "SELECT @`sea|`; " + assignments), key, kind), "future session variable leaked backwards");
  check(!checkSqlScript(my, assignments + "SELECT @`sea;").ok(), "completion changed execution validation");
}

void routineBlockEdits() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::OceanBase}) {
    for (const std::string eol : {"\r", "\n", "\r\n"}) {
      const auto head = "DELIMITER $$" + eol + "CREATE FUNCTION f_get_quantity(_id INT) RETURNS INT" + eol +
                        "BEGIN" + eol + "IF _id > 0 THEN" + eol + "RETURN 1;" + eol + "  ";
      const auto tail = eol + "END$$";
      const auto accept = [&](const std::string &typed, const std::string &expected) {
        auto sql = head + typed + tail;
        const auto result = complete(dialect, sql);
        const auto *item = find(result, "END IF;", CompletionKind::Keyword);
        check(item, "no END IF candidate around a comment: " + typed);
        sql.erase(sql.find('|'), 1);
        sql.replace(item->replacement.begin, item->replacement.end - item->replacement.begin, item->insertText);
        check(sql == head + expected + tail, "closing clause changed other text: " + sql);
      };
      accept("END /* 保留😀 */ I|;", "END /* 保留😀 */ IF;");
      accept("EN| /* note */ IF;", "END /* note */ IF;");
      if (!(dialect == Dialect::MySQL && eol == "\r")) {
        accept("END -- note" + eol + "  I|;", "END -- note" + eol + "  IF;");
        accept("END I| /* note */ ;", "END IF /* note */ ;");
        accept("END I| -- note" + eol + " ;", "END IF -- note" + eol + " ;");
      } else {
        accept("END I| /* note */ ;", "END IF /* note */ ;");
      }
      const auto result = complete(dialect, head + "IF|" + tail);
      const auto *item = find(result, "IF", CompletionKind::Snippet);
      check(item && item->insertText == "IF condition THEN" + eol + "    " + eol + "  END IF;" &&
                item->insertText.substr(item->cursor, item->selection) == "condition",
            "IF snippet lost indentation, line break or selection");
    }
  }
}

void mysqlRoutineCompletionScopes() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::OceanBase}) {
    for (const std::string eol : {"\r", "\n", "\r\n"}) {
      const auto start = "/* 开始😀 */" + eol + "DELIMITER @@" + eol +
                         "CREATE PROCEDURE p(IN p_order INT) BEGIN SELECT 'a@@b'; SELECT ";
      const auto end = "; END@@" + eol + "DELIMITER ;" + eol;
      const auto body = complete(dialect, start + "p_or|" + end + "SELECT 1;");
      expect(body, "p_order", CompletionKind::Variable);
      const auto *item = find(body, "p_order", CompletionKind::Variable);
      check(item->replacement.begin == start.size() && item->replacement.end == start.size() + 4,
            "client command shifted the parameter replacement");
      const auto afterBody = complete(dialect, start + "p_order" + end + "SELECT p_or|;");
      check(!find(afterBody, "p_order", CompletionKind::Variable), "parameter leaked beyond client delimiter");
    }
    for (bool mirrored : {false, true}) {
      MemoryCatalog catalog;
      for (std::string db : {"app", "archive"}) {
        const auto schema = mirrored ? db : "";
        catalog.tables.push_back({db, schema, "orders", {{"id", ValueType::Integer},
                                  {db + "_qty", ValueType::Integer}}, true, true});
        catalog.tables.push_back({db, schema, db + "_log", {{"id", ValueType::Integer}}, true, true});
        catalog.routines.push_back({db, schema, db + "_refresh", 0, 0, true, false});
      }
      const std::string schema = mirrored ? "app" : "";
      for (std::string delimiter : {"$$", "//", ";;"}) {
        const auto prefix = "-- 订单😀\nDELIMITER " + delimiter +
            "\nCREATE PROCEDURE archive.p(IN p_id INT) BEGIN DECLARE v_qty INT; ";
        const auto suffix = " END" + delimiter + "\nDELIMITER ;\nSELECT * FROM orders;";
        const auto edit = [&](std::string fragment, const std::string &label, CompletionKind kind,
                              const std::string &expected) {
          auto sql = prefix + fragment + suffix;
          const auto result = complete(dialect, sql, &catalog, schema);
          expect(result, label, kind);
          const auto &item = *find(result, label, kind);
          const auto at = sql.find('|');
          const auto range = item.replacement;
          check(range.begin <= at && range.end >= at && range.end < sql.size(), "invalid routine edit range");
          sql.erase(at, 1);
          sql.replace(range.begin, range.end - range.begin, item.insertText);
          check(sql == prefix + expected + suffix, "routine edit changed its context: " + sql);
        };
        edit("SELECT `p_|d;", "p_id", CompletionKind::Variable, "SELECT `p_id`;");
        edit("SET `v_| = p_id;", "v_qty", CompletionKind::Variable, "SET `v_qty` = p_id;");
        edit("SELECT o.`ar| FROM `orders` o;", "archive_qty", CompletionKind::Column,
             "SELECT o.`archive_qty` FROM `orders` o;");
        edit("SELECT a.ap| FROM app.orders a;", "app_qty", CompletionKind::Column,
             "SELECT a.app_qty FROM app.orders a;");
        edit("SELECT * FROM `ar| WHERE id=1;", "archive_log", CompletionKind::Table,
             "SELECT * FROM `archive_log` WHERE id=1;");
        edit("BEGIN DECLARE v_inner INT; SELECT `v_i|; END;", "v_inner", CompletionKind::Variable,
             "BEGIN DECLARE v_inner INT; SELECT `v_inner`; END;");
        const auto locals = complete(dialect, prefix + "BEGIN DECLARE v_inner INT; END; SELECT `v_|;" +
                                     suffix, &catalog, schema);
        expect(locals, "v_qty", CompletionKind::Variable);
        check(!find(locals, "v_inner", CompletionKind::Variable), "closed block leaked a local");
        const auto tables = complete(dialect, prefix + "SELECT * FROM |;" + suffix, &catalog, schema);
        expect(tables, "archive_log", CompletionKind::Table);
        check(!find(tables, "app_log", CompletionKind::Table), "editor database leaked into routine tables");
        const auto calls = complete(dialect, prefix + "CALL |;" + suffix, &catalog, schema);
        expect(calls, "archive_refresh", CompletionKind::Procedure);
        check(!find(calls, "app_refresh", CompletionKind::Procedure), "outer routine leaked into CALL");
        const auto after = complete(dialect, prefix + "SELECT 1;" + suffix + " SELECT o.| FROM orders o;",
                                    &catalog, schema);
        expect(after, "app_qty", CompletionKind::Column);
        check(!find(after, "archive_qty", CompletionKind::Column), "routine changed the following statement");
        for (const auto *literal : {"SELECT 'p_|", "SELECT \"p_|", "-- p_|", "/* p_|"})
          check(!find(complete(dialect, prefix + literal + suffix, &catalog, schema), "p_id", CompletionKind::Variable),
                "procedure parameters leaked into a comment or literal");
      }
    }
  }
}

int main() {
  try {
    sqlServerRoutinePrefixes();
    sqlServerDatabaseSelection();
    sqlServerDeclaredVariableSpelling();
    completionCallBoundaries();
    sqlServerInlineTableFunctions();
    mysqlQuotedSessionVariables();
    routineBlockEdits();
    mysqlRoutineCompletionScopes();
    fullTextColumnScopes();
    wideColumnPrefixes();
    truncatedCatalogPrefixes();
    incompleteCteScopes();
    relationQualifierBoundaries();
    catalogIdentifierRoundTrips();
    highGoSchemaCompletions();
    oracleCrossSchemaCompletion();
    sameNameJoinCompletions();
    dashedRelationCompletion();
    caseSensitiveRelationCompletion();
    caseAndDerivedScopes();
    mergedJoinReferences();
    outputNameDeclarations();
    mysqlOutputAliasScopes();
    postgresRoutineAttributeCompletion();
    quotedExpressionCompletion();
    explicitAliasColumnCompletion();
    catalogIdentifierDelimiters();
    clickHouseLambdaCompletion();
    clickHouseWithCompletion();
    sqlServerModuleOwnerEdits();
    schemaCallQualifierEdits();
    oracleCallQualifierEdits();
    incompleteUpdateTargets();
    joinedUpdateTargets();
    showCreateTargets();
    expressionQualifierEdits();
    bindingCaseCompletion();
    unfinishedPredicateCteScopes();
    spannerTableCompletions();
    olapViewNameCompletion();
    recursiveMemberCompletion();
    statementSnippetBoundaries();
    identifierInitials();
    groupingExpansion();
    derivedColumnComments();
    projectionExpansion();
    sqlServerDeclarationCompletion();
    sqlServerConversionCompletion();
    sqlServerPhysicalTemporaryNames();
    mySqlConversionCompletion();
    interSystemsPredicateCompletion();
    automaticAliasCompletion();
    replacementAndAliasSites();
    correlatedJoinTailCompletion();
    incompleteQueryScopes();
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
    {
      constexpr auto pg=Dialect::PostgreSQL;
      MemoryCatalog large;
      for (int i=0;i<128;++i) {
        large.tables.push_back({"app","public","noise_"+std::to_string(i),{}});
        large.routines.push_back({"app","public","noise_fn_"+std::to_string(i),0,1,false,false});
        large.routines.push_back({"app","public","noise_proc_"+std::to_string(i),0,1,true,false});
      }
      large.tables.push_back({"app","archive","audit_snapshot_rollup",{{"id",ValueType::Integer}}});
      large.tables.push_back({"other","archive","audit_snapshot_secret",{}});
      large.routines.push_back({"app","archive","refresh_audit",1,1,false,false});
      large.routines.push_back({"app","archive","rebuild_rollups",1,1,true,false});
      large.tables.push_back({"app","public","noise",{}});
      large.routines.push_back({"app","public","noise_fn",1,1,false,false});
      large.routines.push_back({"app","public","noise_proc",1,1,true,false});
      CompletionOptions options;
      options.maxCatalogEntries=8;
      const auto request=[&](std::string sql) {
        return completeSql(pg,sql,sql.size(),&large,{"app","public",pg},options);
      };
      const auto table=request("SELECT * FROM archive.auditsnap");
      expect(table,"audit_snapshot_rollup",CompletionKind::Table);
      check(!find(table,"audit_snapshot_secret",CompletionKind::Table),
            "typed catalog search crossed the current database");
      expect(request("SELECT * FROM archive."),"audit_snapshot_rollup",CompletionKind::Table);
      const auto qualified=request("WITH audit_snapshot_cte AS (SELECT 1 AS id) SELECT * FROM archive.auditsnap");
      expect(qualified,"audit_snapshot_rollup",CompletionKind::Table);
      check(!find(qualified,"audit_snapshot_cte",CompletionKind::Table),"CTE was suggested under a schema qualifier");
      expect(request("SELECT archive.refresh_a"),"refresh_audit",CompletionKind::Function);
      expect(request("CALL archive.rebuild_"),"rebuild_rollups",CompletionKind::Procedure);
      const auto exactTable=request("SELECT * FROM noise");
      expect(exactTable,"noise",CompletionKind::Table);
      check(exactTable.items.front().label=="noise","exact table match lost priority after reaching the catalog cap");
      expect(request("SELECT noise_fn"),"noise_fn",CompletionKind::Function);
      expect(request("CALL noise_proc"),"noise_proc",CompletionKind::Procedure);
      const auto later=request("CREATE TABLE archive.audit_snapshot_local(id int); SELECT * FROM archive.auditsnap");
      expect(later,"audit_snapshot_local",CompletionKind::Table);
      expect(later,"audit_snapshot_rollup",CompletionKind::Table);
      const auto dropped=request("DROP TABLE archive.audit_snapshot_rollup; SELECT * FROM archive.auditsnap");
      check(!find(dropped,"audit_snapshot_rollup",CompletionKind::Table),
            "completion filtered before applying the script's DROP TABLE");
    }
    {
      for (auto dialect:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,
                         Dialect::OceanBase,Dialect::Oracle,Dialect::SQLite,Dialect::SQLServer}) {
        const auto then=complete(dialect,"SELECT CASE WHEN 2>1 TH|");
        expect(then,"THEN",CompletionKind::Keyword);
        check(then.items.front().label=="THEN","CASE THEN was not ranked first");
        const auto elseArm=complete(dialect,"SELECT CASE 1 WHEN 1 THEN 2 EL|");
        expect(elseArm,"ELSE",CompletionKind::Keyword);
        expect(complete(dialect,"SELECT CASE WHEN 2>1 THEN 4 ELSE 2 E|"),"END",CompletionKind::Keyword);
        const auto partial=complete(dialect,"SELECT CASE WHEN 3 BETWEEN 1 TH|");
        check(!find(partial,"THEN",CompletionKind::Keyword),"CASE suggested THEN before BETWEEN upper bound");
      }
      const auto pg=Dialect::PostgreSQL;
      auto catalog=fixture();
      expect(complete(pg, "SELECT TRIM(lea|)"), "LEADING", CompletionKind::Keyword);
      expect(complete(pg, "SELECT TRIM(LEADING 'x' fr|)"), "FROM", CompletionKind::Keyword);
      expect(complete(pg, "SELECT TRIM(BOTH 'x' FROM dis|) FROM users", &catalog),
             "DisplayName", CompletionKind::Column);
      const auto scope=complete(pg,"SELECT CASE WHEN id>0 THEN dis| FROM users",&catalog);
      expect(scope,"DisplayName",CompletionKind::Column);
      check(scope.parsedScope,"incomplete CASE discarded its SELECT scope");
      expect(complete(pg,"SELECT CASE WHEN id>0 THEN CASE WHEN id<3 THEN dis| FROM users",&catalog),
             "DisplayName",CompletionKind::Column);
      expect(complete(pg,"SELECT CASE WHEN id BETWEEN 1 AND 3 TH| FROM users",&catalog),"THEN",CompletionKind::Keyword);
      const auto alreadyThen=complete(pg,"SELECT CASE WHEN id>1 | THEN 2 END FROM users",&catalog);
      check(!find(alreadyThen,"THEN",CompletionKind::Keyword),"CASE suggested duplicating the following THEN");
      expect(complete(Dialect::MySQL,
                 "CREATE PROCEDURE p() BEGIN WHILE 1 DO SET @counter=1; END W|; END;"),
             "END WHILE;", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle,
                 "CREATE PROCEDURE p AS BEGIN LOOP NULL; END L|; END;"),
             "END LOOP;", CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL,
                 "DO $$ BEGIN CASE WHEN TRUE THEN NULL; END C|; END; $$;"),
             "END CASE;", CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL,
                 "DO $$ BEGIN IF TRUE THEN NULL; EN|; END; $$;"),
             "END IF;", CompletionKind::Keyword);
      CompletionOptions duckRoutine;
      duckRoutine.language.extension = SqlExtension::DuckDb;
      const std::string duckCreate = "CREATE PRO";
      check(!find(completeSql(Dialect::PostgreSQL, duckCreate, duckCreate.size(), nullptr, {}, duckRoutine),
                  "PROCEDURE", CompletionKind::Snippet), "DuckDB completion leaked a PL/pgSQL template");
      expect(complete(Dialect::MySQL,"DELIMITER $$\nCREATE FUNCTION f(_id INT) RETURNS INT "
                      "BEGIN RETURN CASE WHEN _id>0 THEN _i| ELSE 0 END; END$$"),
             "_id",CompletionKind::Variable);
    }
    {
      const auto ora=Dialect::Oracle, ms=Dialect::SQLServer;
      const auto aggregates=complete(ora,"SELECT * FROM t PIVOT (co|");
      expect(aggregates,"COUNT",CompletionKind::Function);
      const auto *count=find(aggregates,"COUNT",CompletionKind::Function);
      check(count->insertText=="COUNT(*)" && count->selection==1,"Oracle PIVOT count did not select its argument");
      expect(complete(ms,"SELECT * FROM t PIVOT (count_b|"),"COUNT_BIG",CompletionKind::Function);
      const std::string oraclePivot="SELECT * FROM (SELECT 1 amount,2 sales_year FROM SYS.DUAL) PIVOT ";
      expect(complete(ora,oraclePivot+"(SUM(am|"),"AMOUNT",CompletionKind::Column);
      expect(complete(ora,oraclePivot+"(SUM(amount) AS total FO|"),"FOR",CompletionKind::Keyword);
      expect(complete(ora,oraclePivot+"(SUM(amount) FOR sal|"),"SALES_YEAR",CompletionKind::Column);
      expect(complete(ora,oraclePivot+"(SUM(amount) FOR sales_year I|"),"IN",CompletionKind::Keyword);
      const std::string tsqlPivot="SELECT * FROM (VALUES (1,2,2025)) s(user_id,amount,sales_year) PIVOT ";
      expect(complete(ms,tsqlPivot+"(SUM(a|) FOR sales_year IN ([2025])) p"),"amount",CompletionKind::Column);
      expect(complete(ms,tsqlPivot+"(SUM(amount) FOR s|;"),"sales_year",CompletionKind::Column);
      check(!find(complete(Dialect::PostgreSQL,"SELECT * FROM t PIVOT (count_b|"),
                  "COUNT_BIG",CompletionKind::Function),"SQL Server PIVOT completion leaked into PostgreSQL");
      expect(complete(ora,"SELECT * FROM sales UNPIVOT INC|"),"INCLUDE NULLS",CompletionKind::Keyword);
      expect(complete(ora,"SELECT * FROM sales UNPIVOT EXCLUDE NU|"),"NULLS",CompletionKind::Keyword);
      expect(complete(ora,"SELECT * FROM sales UNPIVOT INCLUDE NULLS (total FO|"),"FOR",CompletionKind::Keyword);
      expect(complete(ms,"SELECT * FROM sales s UNPIVOT (total FOR quarter I|"),"IN",CompletionKind::Keyword);
      const auto oracle=complete(ora,"SELECT u.qu| FROM (SELECT 1 id,2 q1,3 q2 FROM SYS.DUAL) "
                                    "UNPIVOT (total FOR quarter IN (q1,q2)) u");
      expect(oracle,"QUARTER",CompletionKind::Column);
      const auto server=complete(ms,"SELECT u.| FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                    "UNPIVOT (total FOR quarter IN (q1,q2)) AS u");
      expect(server,"total",CompletionKind::Column);
      expect(server,"id",CompletionKind::Column);
      check(!find(server,"q1",CompletionKind::Column),"UNPIVOT output suggested a consumed input column");
      const auto input=complete(ora,"SELECT * FROM (SELECT 1 id,2 q1,3 q2 FROM SYS.DUAL) "
                                   "UNPIVOT INCLUDE NULLS (total FOR quarter IN (q1 AS 'first', q|");
      expect(input,"Q2",CompletionKind::Column);
      check(!find(input,"Q1",CompletionKind::Column) && !find(input,"QUARTER",CompletionKind::Column),
            "Oracle UNPIVOT input suggested a used column or an output descriptor");
      const auto middle=complete(ms,"SELECT * FROM (VALUES (1,2,3)) s([Item ID],q1,q2) "
                                    "UNPIVOT (total FOR quarter IN ([It|],q2)) u");
      expect(middle,"Item ID",CompletionKind::Column);
      const auto incomplete=complete(ms,"SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                        "UNPIVOT (total FOR quarter IN (q|;");
      expect(incomplete,"q2",CompletionKind::Column);
      const auto all=complete(ms,"SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                 "UNPIVOT (total FOR quarter IN (|,q2)) u");
      expect(all,"q1",CompletionKind::Column);
      check(!find(all,"q2",CompletionKind::Column) && !find(all,"total",CompletionKind::Column),
            "UNPIVOT input suggested a later column or an output measure");
      expect(complete(ora,"SELECT * FROM sales UNPIVOT ((total,units) FO|"),"FOR",CompletionKind::Keyword);
      expect(complete(ora,"SELECT * FROM sales UNPIVOT ((total,units) FOR (quarter,year_no) I|"),"IN",CompletionKind::Keyword);
      const std::string multi="SELECT * FROM (SELECT 1 id,2 q1,3 q2,4 v1,5 v2 FROM SYS.DUAL) "
                              "UNPIVOT ((total,units) FOR (quarter,year_no) IN ";
      expect(complete(ora,multi+"((q1,v1) AS ('first',2026),(q2,v|"),"V2",CompletionKind::Column);
      const auto reuse=complete(ora,multi+"((q1,v1) AS ('first',2026),(q2,|) AS ('second',2027))) u");
      expect(reuse,"V1",CompletionKind::Column);
      check(!find(reuse,"Q2",CompletionKind::Column),"UNPIVOT tuple suggested an already listed field");
      expect(complete(ora,"SELECT u.ye| FROM (SELECT 1 q1,2 v1 FROM SYS.DUAL) "
                          "UNPIVOT ((total,units) FOR (quarter,year_no) IN ((q1,v1) AS ('first',2026))) u"),
             "YEAR_NO",CompletionKind::Column);
      check(!find(complete(Dialect::PostgreSQL,"SELECT * FROM sales UNPIVOT INC|"),
                  "INCLUDE NULLS",CompletionKind::Keyword),"Oracle UNPIVOT completion leaked into PostgreSQL");
      CompletionOptions calcite;
      calcite.language.calciteExtensions=true;
      const std::string inputList="SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                  "UNPIVOT INCLUDE NULLS (total FOR label IN (q1 AS 'used', q";
      expect(completeSql(Dialect::PostgreSQL,inputList,inputList.size(),nullptr,{},calcite),"q2",CompletionKind::Column);
      const std::string mode="SELECT * FROM sales UNPIVOT EXC";
      expect(completeSql(Dialect::PostgreSQL,mode,mode.size(),nullptr,{},calcite),"EXCLUDE NULLS",CompletionKind::Keyword);
      const std::string tuple="SELECT * FROM (VALUES (1,2,3,4,5)) s(id,q1,v1,q2,v2) "
          "UNPIVOT ((total,units) FOR (label,period) IN ((q1,v1),(q2,q";
      const auto tupleFields=completeSql(Dialect::PostgreSQL,tuple,tuple.size(),nullptr,{},calcite);
      expect(tupleFields,"q1",CompletionKind::Column);
      check(!find(tupleFields,"q2",CompletionKind::Column),"Calcite UNPIVOT suggested a duplicate within one tuple");
      const std::string pivot="SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) PIVOT ";
      const auto completePivot=[&](std::string text) {
        return completeSql(Dialect::PostgreSQL,text,text.size(),nullptr,{},calcite);
      };
      expect(completePivot(pivot+"(co"),"COUNT",CompletionKind::Function);
      expect(completePivot(pivot+"(MIN(q"),"q1",CompletionKind::Column);
      expect(completePivot(pivot+"(COUNT(*) AS n FO"),"FOR",CompletionKind::Keyword);
      expect(completePivot(pivot+"(COUNT(*) FOR q"),"q2",CompletionKind::Column);
      expect(completePivot(pivot+"(MIN(q1) FOR (q"),"q2",CompletionKind::Column);
      expect(completePivot(pivot+"(MIN(q1) FOR (q2) I"),"IN",CompletionKind::Keyword);
      const auto composite=completePivot(pivot+"(MIN(q1) FOR (q1,q");
      expect(composite,"q2",CompletionKind::Column);
      check(!find(composite,"q1",CompletionKind::Column),"Calcite PIVOT suggested a repeated axis");
      expect(completePivot(pivot+"(MIN(q1) FOR (id,q2) I"),"IN",CompletionKind::Keyword);
    }
    {
      const auto catalog=fixture();
      const auto pg=Dialect::PostgreSQL;
      const auto suggested=complete(pg,"SELECT mo| FROM users",&catalog);
      expect(suggested,"MODE",CompletionKind::Function);
      const auto *mode=find(suggested,"MODE",CompletionKind::Function);
      check(mode->insertText=="mode() WITHIN GROUP (ORDER BY )" && mode->cursor+1==mode->insertText.size(),
            "MODE completion did not place the cursor in the ordering clause");
      expect(complete(pg,"SELECT pg_catalog.mo| FROM users",&catalog),"MODE",CompletionKind::Function);
      expect(complete(pg,"SELECT MODE() WI|"),"WITHIN GROUP",CompletionKind::Keyword);
      expect(complete(pg,"SELECT MODE() WITHIN G|"),"GROUP",CompletionKind::Keyword);
      expect(complete(pg,"SELECT MODE() WITHIN GROUP (ORD|"),"ORDER BY",CompletionKind::Keyword);
      expect(complete(pg,"SELECT MODE() WITHIN GROUP (ORDER B|"),"BY",CompletionKind::Keyword);
      const auto incomplete=complete(pg,"SELECT MODE() WITHIN GROUP (ORDER BY u.na| FROM public.users u",&catalog);
      expect(incomplete,"name",CompletionKind::Column);
      check(incomplete.parsedScope,"unterminated WITHIN GROUP lost its parsed table scope");
      const auto fraction=complete(pg,"SELECT percentile_di| FROM users",&catalog);
      expect(fraction,"PERCENTILE_DISC",CompletionKind::Function);
      const auto *percentile=find(fraction,"PERCENTILE_DISC",CompletionKind::Function);
      check(percentile->selection==3 && percentile->insertText.substr(percentile->cursor,3)=="0.5" &&
            percentile->insertText.find("WITHIN GROUP (ORDER BY )")!=std::string::npos,
            "percentile suggestion did not select the editable fraction");
      expect(complete(pg,"SELECT percentile_cont((0.5)) WI|"),"WITHIN GROUP",CompletionKind::Keyword);
    }
    {
      MemoryCatalog mysqlCatalog;
      mysqlCatalog.tables.push_back({"app","app","source_row",
                                    {{"account_id",ValueType::Integer},{"display_name",ValueType::String}}});
      mysqlCatalog.tables.push_back({"app","app","audit_row",{{"audit_text",ValueType::String}}});
      for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB}) {
        const std::string header="CREATE TRIGGER audit_row_trg ";
        const auto prefix=header+"BEFORE UPDATE ON app.source_row FOR EACH ROW ";
        expect(complete(dialect,prefix+"SET NEW.dis|",&mysqlCatalog),"display_name",CompletionKind::Column);
        const auto read=complete(dialect,prefix+"SET NEW.display_name = OLD.di|",&mysqlCatalog);
        expect(read,"display_name",CompletionKind::Column);
        check(!find(read,"audit_text",CompletionKind::Column),"trigger candidate leaked a column from a different table");
        check(!find(complete(dialect,header+"BEFORE INSERT ON source_row FOR EACH ROW SET @v = OLD.di|",&mysqlCatalog),
                    "display_name",CompletionKind::Column),"INSERT trigger exposed OLD");
        check(!find(complete(dialect,header+"AFTER DELETE ON source_row FOR EACH ROW SET @v = NEW.di|",&mysqlCatalog),
                    "display_name",CompletionKind::Column),"DELETE trigger exposed NEW");
        check(!find(complete(dialect,header+"AFTER UPDATE ON source_row FOR EACH ROW SET NEW.di|",&mysqlCatalog),
                    "display_name",CompletionKind::Column),"AFTER trigger offered an UPDATE to NEW");
        expect(complete(dialect,header+"AFTER UPDATE ON source_row FOR EACH ROW SET @v = NEW.di|",&mysqlCatalog),
               "display_name",CompletionKind::Column);
        expect(complete(dialect,"DELIMITER $$\n"+prefix+
                        "BEGIN SET @v = CASE WHEN OLD.account_id=0 THEN 1 ELSE 2 END; SET NEW.display_|",
                        &mysqlCatalog),"display_name",CompletionKind::Column);
        check(!find(complete(dialect,prefix+"BEGIN SET @v = OLD.display_name; END; SELECT NEW.di|",
                            &mysqlCatalog),"display_name",CompletionKind::Column),"trigger scope escaped END");
      }
      expect(complete(Dialect::MySQL,"CREATE TABLE source_row (id INT, text_name VARCHAR(20)); "
                      "CREATE DEFINER=CURRENT_USER TRIGGER tr BEFORE UPDATE ON source_row FOR EACH ROW SET NEW.te|"),
             "text_name",CompletionKind::Column);
      MemoryCatalog sqliteCatalog;
      sqliteCatalog.tables.push_back({"main","main","source_row",{{"display_name",ValueType::String}}});
      const auto sqliteCompletion=[&](std::string sql) {
        const auto cursor=sql.find('|');
        sql.erase(cursor,1);
        return completeSql(Dialect::SQLite,std::move(sql),cursor,&sqliteCatalog,{"main","main",Dialect::SQLite});
      };
      expect(sqliteCompletion("CREATE TRIGGER tr AFTER UPDATE ON source_row WHEN NEW.di|"),
             "display_name",CompletionKind::Column);
      expect(sqliteCompletion("CREATE TRIGGER tr AFTER UPDATE ON main.source_row "
                              "BEGIN SELECT 'NOT END'; SELECT OLD.di|; END;"),
             "display_name",CompletionKind::Column);
      check(!find(sqliteCompletion("CREATE TRIGGER tr AFTER INSERT ON source_row BEGIN SELECT OLD.di|"),
                  "display_name",CompletionKind::Column),"SQLite INSERT trigger exposed OLD");
    }
    {
      const auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      const auto alterations=complete(pg,"ALTER TABLE public.users |",&catalog);
      expect(alterations,"ALTER COLUMN",CompletionKind::Keyword);
      expect(alterations,"RENAME COLUMN",CompletionKind::Keyword);
      check(!find(alterations,"orders",CompletionKind::Table),"ALTER action suggested another table");
      const auto dropColumn=complete(pg,"ALTER TABLE IF EXISTS public.users DROP COLUMN IF EXISTS |",&catalog);
      expect(dropColumn,"name",CompletionKind::Column);
      check(!find(dropColumn,"amount",CompletionKind::Column),"ALTER column escaped the target table");
      expect(complete(pg,"ALTER TABLE public.users DROP COLUMN IF EX|",&catalog),"EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE I|",&catalog),"IF EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ADD COLUMN I|",&catalog),"IF NOT EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ADD IF N|",&catalog),"NOT EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ADD IF NOT E|",&catalog),"EXISTS",CompletionKind::Keyword);
      check(!find(complete(pg,"ALTER TABLE public.users ADD IF NOT EXISTS |",&catalog),
                  "id",CompletionKind::Column),"guarded declaration suggested an existing column");
      expect(complete(pg,"ALTER TABLE public.users ADD IF NOT EXISTS note TE|",&catalog),"TEXT",CompletionKind::Type);
      expect(complete(pg,"ALTER TABLE public.users ALTER name SET D|",&catalog),"DATA TYPE",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ALTER name SET DATA T|",&catalog),"TYPE",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ALTER name SET DATA TYPE TE|",&catalog),"TEXT",CompletionKind::Type);
      expect(complete(pg,"ALTER TABLE public.users RENAME na|",&catalog),"name",CompletionKind::Column);
      expect(complete(pg,"ALTER TABLE public.users RENAME name T|",&catalog),"TO",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ALTER COLUMN name SET N|",&catalog),"NOT NULL",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users RENAME COLUMN name T|",&catalog),"TO",CompletionKind::Keyword);
      check(!find(complete(pg,"ALTER TABLE public.users RENAME COLUMN name TO |",&catalog),
                  "id",CompletionKind::Column),"rename destination suggested an existing column");
      check(!find(complete(pg,"ALTER TABLE public.users ADD COLUMN |",&catalog),
                  "id",CompletionKind::Column),"new column suggested an existing column");
      expect(complete(pg,"ALTER TABLE public.users ADD COLUMN note TE|",&catalog),"TEXT",CompletionKind::Type);
      const auto subsequent=complete(pg,"ALTER TABLE public.users ADD COLUMN note TEXT, DROP COLUMN name, "
                                        "ALTER COLUMN |",&catalog);
      expect(subsequent,"note",CompletionKind::Column);
      check(!find(subsequent,"name",CompletionKind::Column),"a column dropped earlier in ALTER remained visible");
      const auto guardedChanges=complete(pg,"ALTER TABLE public.users ADD IF NOT EXISTS note TEXT, "
                                           "DROP IF EXISTS name, ALTER COLUMN |",&catalog);
      expect(guardedChanges,"note",CompletionKind::Column);
      check(!find(guardedChanges,"name",CompletionKind::Column),"a guarded drop did not update the statement scope");
      const auto my=Dialect::MySQL;
      for (const auto dialect:{Dialect::MariaDB,Dialect::TiDB}) {
        expect(complete(dialect,"ALTER TABLE app.users ADD COLUMN I|",&catalog),"IF NOT EXISTS",CompletionKind::Keyword);
        expect(complete(dialect,"ALTER TABLE app.users DROP IF EX|",&catalog),"EXISTS",CompletionKind::Keyword);
      }
      expect(complete(Dialect::MariaDB,"ALTER TABLE IF E|",&catalog),"EXISTS",CompletionKind::Keyword);
      check(!find(complete(my,"ALTER TABLE app.users ADD COLUMN I|",&catalog),"IF NOT EXISTS",CompletionKind::Keyword),
            "MySQL offered a MariaDB column guard");
      expect(complete(my,"ALTER TABLE app.users CHANGE COLUMN na|",&catalog),"name",CompletionKind::Column);
      expect(complete(my,"ALTER TABLE app.users MODIFY na| VARCHAR(20)",&catalog),"name",CompletionKind::Column);
      const auto ms=Dialect::SQLServer;
      const auto reservedSchema=complete(ms,"SELECT * FROM pu|",&catalog);
      expect(reservedSchema,"public",CompletionKind::Schema);
      check(find(reservedSchema,"public",CompletionKind::Schema)->insertText=="[public].",
            "SQL Server reserved schema completion was not delimited");
      auto reservedCatalog=catalog;
      reservedCatalog.tables.front().columns.push_back({"fillfactor",ValueType::Integer});
      const auto reservedColumn=complete(ms,"SELECT fi| FROM [public].users",&reservedCatalog);
      expect(reservedColumn,"fillfactor",CompletionKind::Column);
      check(find(reservedColumn,"fillfactor",CompletionKind::Column)->insertText=="[fillfactor]",
            "SQL Server reserved column completion was not delimited");
      const auto sessionValue=complete(ms,"SELECT CURRENT_U|");
      expect(sessionValue,"CURRENT_USER",CompletionKind::Function);
      check(find(sessionValue,"CURRENT_USER",CompletionKind::Function)->insertText=="CURRENT_USER",
            "SQL Server value keyword completion added invalid parentheses");
      const auto keywordCall=complete(ms,"SELECT COAL|");
      expect(keywordCall,"COALESCE",CompletionKind::Function);
      check(find(keywordCall,"COALESCE",CompletionKind::Function)->insertText=="COALESCE()",
            "SQL Server builtin function completion was quoted as an identifier");
      expect(complete(ms,"ALTER TABLE app.[public].users ALTER COLUMN na|",&catalog),"name",CompletionKind::Column);
      expect(complete(ms,"ALTER TABLE app.[public].users ALTER COLUMN name NV|",&catalog),"NVARCHAR",CompletionKind::Type);
      const auto output=complete(ms,"INSERT INTO [public].users(id) OUTPUT ins|",&catalog);
      expect(output,"inserted",CompletionKind::Alias);
      check(find(output,"inserted",CompletionKind::Alias)->insertText=="inserted.",
            "OUTPUT row alias did not enter the member slot");
      expect(complete(ms,"INSERT INTO [public].users(id) OUTPUT INSERTED.na| VALUES(1)",&catalog),
             "name",CompletionKind::Column);
      expect(complete(ms,"INSERT INTO [public].users(id) OUTPUT inserted.[Dis|]",&catalog),
             "DisplayName",CompletionKind::Column);
      check(!find(complete(ms,"INSERT INTO [public].users(id) OUTPUT deleted.na| VALUES(1)",&catalog),
                  "name",CompletionKind::Column),"INSERT OUTPUT exposed DELETED");
      const auto qualifiedOutput=complete(ms,"DELETE FROM [public].users OUTPUT na|",&catalog);
      expect(qualifiedOutput,"deleted.name",CompletionKind::Column);
      check(!find(qualifiedOutput,"name",CompletionKind::Column),"DELETE OUTPUT suggested a bare target column");
      expect(complete(ms,"DELETE FROM [public].users OUTPUT deleted.na| WHERE id=1",&catalog),
             "name",CompletionKind::Column);
      check(!find(complete(ms,"DELETE FROM [public].users OUTPUT inserted.na| WHERE id=1",&catalog),
                  "name",CompletionKind::Column),"DELETE OUTPUT exposed INSERTED");
      const std::string outputTail=" FROM [public].users u JOIN [public].orders o ON o.user_id=u.id";
      expect(complete(ms,"UPDATE u SET u.name='edited' OUTPUT inserted.na|"+outputTail,&catalog),
             "name",CompletionKind::Column);
      expect(complete(ms,"UPDATE u SET u.name='edited' OUTPUT o.am|"+outputTail,&catalog),
             "amount",CompletionKind::Column);
      check(!find(complete(ms,"UPDATE u SET u.name='edited' OUTPUT u.na|"+outputTail,&catalog),
                  "name",CompletionKind::Column),"UPDATE OUTPUT exposed target alias directly");
      check(!find(complete(ms,"UPDATE [public].users SET name='edited' OUTPUT inserted.name "
                             "WHERE inserted.na|='edited'",&catalog),
                  "name",CompletionKind::Column),"OUTPUT pseudo-row escaped into WHERE");
      expect(complete(ms,"CREATE TABLE scratch (own_value INT); INSERT INTO scratch OUTPUT inserted.own|"),
             "own_value",CompletionKind::Column);
      auto auditCatalog=catalog;
      auditCatalog.tables.push_back({"app","public","audit_log",{{"item_id",ValueType::Integer},
          {"old_name",ValueType::String},{"new_name",ValueType::String}},true,true});
      const auto stored=std::string("UPDATE [public].users SET name='edited' OUTPUT deleted.name,inserted.name INTO ");
      expect(complete(ms,stored+"[public].aud|",&auditCatalog),"audit_log",CompletionKind::Table);
      expect(complete(ms,stored+"[public].audit_log (old_|)",&auditCatalog),"old_name",CompletionKind::Column);
      const auto sinkColumns=complete(ms,stored+"[public].audit_log (item_id, |, new_name)",&auditCatalog);
      expect(sinkColumns,"old_name",CompletionKind::Column);
      check(!find(sinkColumns,"item_id",CompletionKind::Column) && !find(sinkColumns,"new_name",CompletionKind::Column),
            "OUTPUT INTO repeated a target column already listed");
      expect(complete(ms,"INSERT INTO [public].users OUTPUT inserted.na| INTO [public].audit_log(old_name) VALUES(1)",&auditCatalog),
             "name",CompletionKind::Column);
      expect(complete(ms,stored+"[public].audit_log (old_name,new_name) OUTPUT inserted.na|",&auditCatalog),
             "name",CompletionKind::Column);
      expect(complete(ms,"CREATE TABLE #audit (old_name VARCHAR(20)); "
                         "DELETE FROM [public].users OUTPUT deleted.name INTO #audit (old_|",&auditCatalog),
             "old_name",CompletionKind::Column);
      const std::string merge="MERGE INTO [public].users u USING [public].orders o ON u.id=o.user_id "
                              "WHEN MATCHED THEN UPDATE SET u.name='updated' "
                              "WHEN NOT MATCHED THEN INSERT (id,name) VALUES (o.id,'new') OUTPUT ";
      const auto action=complete(ms,merge+"$ac|",&auditCatalog);
      expect(action,"$action",CompletionKind::Column);
      check(find(action,"$action",CompletionKind::Column)->replacement.begin==merge.size(),
            "MERGE completion did not replace the partial dollar-prefixed value");
      expect(complete(ms,merge+"inserted.na|",&auditCatalog),"name",CompletionKind::Column);
      expect(complete(ms,merge+"deleted.na|;",&auditCatalog),"name",CompletionKind::Column);
      expect(complete(ms,merge+"o.am|;",&auditCatalog),"amount",CompletionKind::Column);
      expect(complete(ms,merge+"deleted.name INTO [public].audit_log(old_|",&auditCatalog),
             "old_name",CompletionKind::Column);
      check(!find(complete(ms,"INSERT INTO [public].users OUTPUT $ac|",&auditCatalog),
                  "$action",CompletionKind::Column),"MERGE pseudo-column was suggested in INSERT");
      const auto ora=Dialect::Oracle;
      MemoryCatalog oracleCatalog;
      oracleCatalog.tables.push_back({"app","PUBLIC","USERS",{{"ID",ValueType::Integer},{"NAME",ValueType::String}}});
      expect(complete(ora,"ALTER TABLE public.users MODIFY (name VARCHAR2(20), id|",&oracleCatalog),"ID",CompletionKind::Column);
      expect(complete(pg,"CREATE TABLE scratch (nickname TEXT); ALTER TABLE scratch DROP COLUMN ni|"),
             "nickname",CompletionKind::Column);
      const auto primary=complete(pg,"CREATE TABLE scratch (ticket_id int, site_id int, "
                                     "PRIMARY KEY (ticket_id, |",&catalog);
      expect(primary,"site_id",CompletionKind::Column);
      check(!find(primary,"ticket_id",CompletionKind::Column) && !find(primary,"amount",CompletionKind::Column),
            "PRIMARY KEY suggestions repeated a field or used an unrelated table");
      const auto foreign=complete(pg,"CREATE TABLE scratch (child_id int, owner_id int, "
                                     "CONSTRAINT fk FOREIGN KEY (o|) REFERENCES public.users(id))",&catalog);
      expect(foreign,"owner_id",CompletionKind::Column);
      const auto unique=complete(pg,"CREATE TABLE scratch (alpha int, beta int, gamma int, "
                                    "UNIQUE (alpha, |, gamma))");
      expect(unique,"beta",CompletionKind::Column);
      check(!find(unique,"gamma",CompletionKind::Column),"UNIQUE completion repeated a later field");
      expect(complete(my,"CREATE TEMPORARY TABLE app.scratch (item_id INT, unit_cost DECIMAL(10,2), "
                         "PRIMARY KEY (itemid|"),"item_id",CompletionKind::Column);
      expect(complete(ms,"CREATE TABLE dbo.scratch ([Item ID] INT, CONSTRAINT pk PRIMARY KEY ([It|"),
             "Item ID",CompletionKind::Column);
      expect(complete(ora,"CREATE TABLE scratch (local_code NUMBER(10), CONSTRAINT uq UNIQUE (LOCAL_|"),
             "LOCAL_CODE",CompletionKind::Column);
      expect(complete(Dialect::SQLite,"CREATE TABLE scratch (local_code INTEGER, UNIQUE (loc|"),
             "local_code",CompletionKind::Column);
      for (const auto dialect:{pg,my,ms,ora,Dialect::SQLite}) {
        const auto constraint=complete(dialect,"CREATE TABLE scratch (minimum_count INTEGER, max_count INTEGER, "
                                               "CONSTRAINT bounds CHECK ((minimum_count <= maxc|",&catalog);
        expect(constraint,dialect==ora?"MAX_COUNT":"max_count",CompletionKind::Column);
        if (dialect!=ora)
          check(!find(constraint,"amount",CompletionKind::Column),"CHECK completion leaked an unrelated table field");
      }
      expect(complete(pg,"ALTER TABLE public.orders ADD CONSTRAINT nonnegative CHECK (am|",&catalog),
             "amount",CompletionKind::Column);
      expect(complete(pg,"CREATE TABLE scratch (pay NUMERIC, fee NUMERIC CHECK (pa|"),
             "pay",CompletionKind::Column);
      auto insert = complete(pg, "INSERT INTO public.users (id, |) VALUES (1, 'name');", &catalog);
      expect(insert, "name", CompletionKind::Column);
      check(!find(insert, "id", CompletionKind::Column), "INSERT repeated a target column");
      check(std::all_of(insert.items.begin(), insert.items.end(), [](const auto &item) {
        return item.kind == CompletionKind::Column;
      }), "INSERT target list contains expression candidates");
      auto conflict=complete(pg,"INSERT INTO public.users AS u(id) SELECT user_id FROM orders "
                                "ON CONFLICT (id, na|",&catalog);
      expect(conflict,"name",CompletionKind::Column);
      check(!find(conflict,"user_id",CompletionKind::Column),"conflict inference offered source query columns");
      const auto middle=complete(pg,"INSERT INTO public.users(id) VALUES (1) "
                                    "ON CONFLICT (id, |, \"DisplayName\") DO NOTHING",&catalog);
      expect(middle,"name",CompletionKind::Column);
      check(middle.items.size()==1,"conflict inference repeated a column left or right of the cursor");
      expect(complete(pg,"CREATE TABLE scratch (account_id INT, nickname TEXT); "
                         "INSERT INTO scratch DEFAULT VALUES ON CONFLICT (ni|"),"nickname",CompletionKind::Column);
      MemoryCatalog sqliteCatalog;
      auto sqliteTable=catalog.tables.front();
      sqliteTable.database=sqliteTable.schema="main";
      sqliteCatalog.tables.push_back(std::move(sqliteTable));
      const std::string sqliteInsert="INSERT INTO main.users(id) VALUES(1) ON CONFLICT (na";
      expect(completeSql(Dialect::SQLite,sqliteInsert,sqliteInsert.size(),&sqliteCatalog,
                         {"main","main",Dialect::SQLite}),"name",CompletionKind::Column);
      const std::string upsert="INSERT INTO public.users AS u(id) SELECT user_id FROM orders "
                               "ON CONFLICT (id) DO UPDATE SET ";
      const auto assignments=complete(pg,upsert+"id=excluded.id, |",&catalog);
      expect(assignments,"name",CompletionKind::Column);
      check(!find(assignments,"id",CompletionKind::Column) && !find(assignments,"user_id",CompletionKind::Column),
            "upsert assignment candidates include an assigned or source column");
      const auto assignmentMiddle=complete(pg,upsert+"|=excluded.name, \"DisplayName\"='x'",&catalog);
      expect(assignmentMiddle,"name",CompletionKind::Column);
      check(!find(assignmentMiddle,"DisplayName",CompletionKind::Column),"upsert repeated a later assignment");
      expect(complete(pg,upsert+"name=excluded.na|",&catalog),"name",CompletionKind::Column);
      const auto mysql=Dialect::MySQL;
      expect(complete(mysql,"INSERT INTO app.users (id) VALUES (1) ON DUPLICATE KEY UPDATE users.na|",
                      &catalog),"name",CompletionKind::Column);
      const std::string sqliteAssignment=sqliteInsert.substr(0,sqliteInsert.size()-2)+
                                         "id) DO UPDATE SET na";
      expect(completeSql(Dialect::SQLite,sqliteAssignment,sqliteAssignment.size(),&sqliteCatalog,
                         {"main","main",Dialect::SQLite}),"name",CompletionKind::Column);
      auto update = complete(pg, "UPDATE public.users u SET id=COALESCE(1,2), n|= 'name' FROM orders;", &catalog);
      expect(update, "name", CompletionKind::Column);
      check(!find(update,"amount",CompletionKind::Column), "UPDATE SET column came from FROM");
      auto updateContext = complete(pg, "WITH src AS (SELECT 1 AS n) UPDATE public.users SET |", &catalog);
      expect(updateContext,"name",CompletionKind::Column);
      auto tsqlTarget = complete(Dialect::SQLServer,
          "UPDATE u SET n| = '' FROM [public].users AS u JOIN [public].orders AS o ON u.id=o.id;", &catalog);
      expect(tsqlTarget, "name", CompletionKind::Column);
      check(!find(tsqlTarget, "amount", CompletionKind::Column), "UPDATE alias resolved to the wrong side");
      auto insertMiddle = complete(pg, R"(INSERT INTO public.users (id, |, "DisplayName") VALUES (1, 'n', 'd');)", &catalog);
      expect(insertMiddle, "name", CompletionKind::Column);
      check(insertMiddle.items.size() == 1, "INSERT repeated a target column after the cursor");
      expect(complete(pg, "SELECT public.users.n| FROM public.users;", &catalog), "name", CompletionKind::Column);
      check(!find(complete(pg, "SELECT other.u.n| FROM public.users AS u;", &catalog), "name", CompletionKind::Column),
            "a partially matching qualifier leaked columns");
      check(!find(complete(pg, "SELECT public.users.n| FROM public.users AS u;", &catalog), "name", CompletionKind::Column),
            "an alias did not hide the physical relation name");
      auto literal = complete(pg, "UPDATE public.users SET id=COAL|;", &catalog);
      expect(literal, "COALESCE", CompletionKind::Function);
      auto quote = complete(pg, R"(INSERT INTO public.users ("Disp|") VALUES ('name');)", &catalog);
      const auto *column = find(quote,"DisplayName",CompletionKind::Column);
      check(column && column->insertText=="\"DisplayName\"", "quoted target column lost original spelling");
      check(!find(complete(pg,"INSERT INTO missing (|)",&catalog),"name",CompletionKind::Column),
            "unknown target borrowed unrelated column names");
    }
    {
      auto catalog = fixture();
      for (auto &table : catalog.tables)
        if (table.name == "orders") table.columns.push_back({"name", ValueType::String});
      const auto pg = Dialect::PostgreSQL;
      auto joined = complete(pg, "SELECT * FROM users u JOIN orders o USING (|", &catalog);
      expect(joined, "id", CompletionKind::Column);
      expect(joined, "name", CompletionKind::Column);
      check(joined.items.size() == 2, "USING suggested a non-common column or another kind");
      auto used = complete(pg, "SELECT * FROM users u JOIN orders o USING (id, |);", &catalog);
      expect(used, "name", CompletionKind::Column);
      check(used.items.size() == 1, "USING suggested an already used column");
      auto cte = complete(pg, "WITH x(pk) AS (SELECT id FROM users) "
                             "SELECT * FROM x JOIN (SELECT id AS pk FROM orders) y USING (p|);", &catalog);
      expect(cte, "pk", CompletionKind::Column);
      auto merged = complete(pg, "SELECT * FROM users u JOIN orders o USING(id) "
                              "JOIN users x USING (i|);", &catalog);
      expect(merged, "id", CompletionKind::Column);
      auto ambiguous = complete(pg, "SELECT * FROM users u JOIN orders o ON u.id=o.id "
                                 "JOIN users x USING (i|);", &catalog);
      check(!find(ambiguous, "id", CompletionKind::Column), "USING suggested an ambiguous name");
      auto missing = complete(pg, "SELECT * FROM users u JOIN unknown x USING (|);", &catalog);
      check(missing.items.empty(), "USING guessed a column from a missing table");
      auto mysql = complete(Dialect::MySQL, "SELECT * FROM users JOIN orders USING (|)", &catalog);
      expect(mysql, "id", CompletionKind::Column);
    }
    {
      const auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      auto order = complete(pg, "SELECT COUNT(*) AS total, id FROM users GROUP BY id ORDER BY to| DESC;", &catalog);
      expect(order, "total", CompletionKind::Column);
      auto group = complete(pg, "SELECT id AS person_id, COUNT(*) AS rows_n FROM users GROUP BY per|;", &catalog);
      expect(group, "person_id", CompletionKind::Column);
      check(!find(complete(pg, "SELECT COUNT(*) AS rows_n FROM users GROUP BY rows|;", &catalog),
                  "rows_n", CompletionKind::Column), "GROUP BY suggested an aggregate output");
      check(!find(complete(pg, "SELECT id AS person_id FROM users WHERE per|;", &catalog),
                  "person_id", CompletionKind::Column), "output alias leaked into WHERE");
      check(!find(complete(pg, "SELECT id AS n FROM users ORDER BY n| + 1;", &catalog),
                  "n", CompletionKind::Column), "bare PostgreSQL order alias leaked into a scalar expression");
      check(!find(complete(pg, "SELECT id AS shared, name AS shared FROM users ORDER BY sh|;", &catalog),
                  "shared", CompletionKind::Column), "an ambiguous output alias was suggested");
      auto set = complete(pg, "SELECT id AS person_id FROM users UNION ALL "
                             "SELECT user_id AS wrong_name FROM orders ORDER BY |;", &catalog);
      check(set.items.size() == 1, "compound ORDER BY suggested non-output names");
      expect(set, "person_id", CompletionKind::Column);
      const auto grouped = complete(Dialect::MySQL,
          "(SELECT id AS person_id FROM users ORDER BY name LIMIT 3) ORDER BY | LIMIT 1;", &catalog);
      expect(grouped, "person_id", CompletionKind::Column);
      check(!find(grouped, "name", CompletionKind::Column),
            "inner source column leaked into the parenthesized query's outer order");
      expect(complete(Dialect::SQLServer, "SELECT id AS person_id FROM users ORDER BY per|;", &catalog),
             "person_id", CompletionKind::Column);
      check(!find(complete(Dialect::SQLServer, "SELECT id AS person_id FROM users GROUP BY per|;", &catalog),
                  "person_id", CompletionKind::Column), "SQL Server GROUP BY suggested a SELECT alias");
    }
    {
      const auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      auto inJoin = complete(pg, "SELECT * FROM users u JOIN orders o ON o.us|=u.id "
                               "JOIN (SELECT 1 AS future_id) x ON TRUE;", &catalog);
      expect(inJoin, "user_id", CompletionKind::Column);
      auto future = complete(pg, "SELECT * FROM users u JOIN orders o ON | "
                               "JOIN (SELECT 1 AS future_id) x ON TRUE;", &catalog);
      check(!find(future,"future_id",CompletionKind::Column) && !find(future,"x",CompletionKind::Alias),
            "JOIN ON suggested a relation from a later join");
      auto comma = complete(pg, "SELECT * FROM users before_join, "
                              "orders o JOIN users u ON before_join.n|=u.name;", &catalog);
      check(!find(comma,"name",CompletionKind::Column),
            "JOIN ON suggested the left side of a separate comma join");
      auto later = complete(pg, "SELECT * FROM users u JOIN orders o ON o.user_id=u.id "
                              "JOIN (SELECT 1 AS future_id) x ON x.fut|=o.id;", &catalog);
      expect(later,"future_id",CompletionKind::Column);
    }
    {
      const auto my = Dialect::MySQL;
      expect(complete(my, "CREATE ALGO|"),"ALGORITHM",CompletionKind::Keyword);
      expect(complete(my, "CREATE ALGORITHM = TEM|"),"TEMPTABLE",CompletionKind::Keyword);
      expect(complete(my, "CREATE OR REPLACE ALGORITHM=MERGE DEF|"),"DEFINER",CompletionKind::Keyword);
      expect(complete(my, "CREATE ALGORITHM=MERGE DEFINER = CUR|"),"CURRENT_USER",CompletionKind::Keyword);
      expect(complete(my, "CREATE ALGORITHM=UNDEFINED DEFINER='reader'@'localhost' SQL SEC|"),
             "SECURITY",CompletionKind::Keyword);
      auto security = complete(my, "CREATE SQL SECURITY |");
      expect(security,"INVOKER",CompletionKind::Keyword);
      expect(security,"DEFINER",CompletionKind::Keyword);
      check(security.items.size() == 2, "view security mode suggested unrelated expressions");
      expect(complete(my, "CREATE DEFINER=CURRENT_USER() FUN|"),"FUNCTION",CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB, "CREATE SQL SECURITY INVOKER VI|"),"VIEW",CompletionKind::Keyword);
      check(!find(complete(Dialect::PostgreSQL,"CREATE ALGO|"),"ALGORITHM",CompletionKind::Keyword),
            "MySQL view header keyword leaked to PostgreSQL");
    }
    {
      auto catalog = fixture();
      catalog.tables.front().primaryKey = {"id"};
      catalog.tables.front().primaryKeyKnown = true;
      const auto pg = Dialect::PostgreSQL;
      auto reference = complete(pg, "CREATE TABLE people (owner_id int REFERENCES public.users(|", &catalog);
      expect(reference, "id", CompletionKind::Column);
      expect(reference, "name", CompletionKind::Column);
      check(reference.items.front().label == "id", "foreign-key completion did not prefer the primary key");
      check(!find(reference, "amount", CompletionKind::Column), "foreign-key completion used another table");
      auto more = complete(pg, "ALTER TABLE orders ADD FOREIGN KEY (user_id, amount) "
                             "REFERENCES public.users(id, n|);", &catalog);
      expect(more, "name", CompletionKind::Column);
      check(!find(more,"id",CompletionKind::Column), "foreign-key completion repeated a column");
      check(!find(complete(pg, "ALTER TABLE orders ADD FOREIGN KEY (user_id) REFERENCES public.unknown(|", &catalog),
                  "id", CompletionKind::Column), "foreign-key completion pulled from the altered table");
      expect(complete(Dialect::MySQL, "CREATE TABLE people (id int, "
                      "FOREIGN KEY (id) REFERENCES users(i|));", &catalog),"id",CompletionKind::Column);
    }
    {
      const auto my = Dialect::MySQL;
      expect(complete(my,"CREATE PROCEDURE I|"),"IF NOT EXISTS",CompletionKind::Keyword);
      expect(complete(my,"CREATE FUNCTION IF N|"),"NOT EXISTS",CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB,"CREATE PROCEDURE IF NOT E|"),"EXISTS",CompletionKind::Keyword);
      expect(complete(my,"CREATE PROCEDURE p() COM|"),"COMMENT",CompletionKind::Keyword);
      expect(complete(my,"CREATE PROCEDURE p() LANGUAGE S|"),"SQL",CompletionKind::Keyword);
      expect(complete(my,"CREATE FUNCTION f(x INT) RETURNS INT READS SQL D|"),"DATA",CompletionKind::Keyword);
      expect(complete(my,"CREATE FUNCTION f() RETURNS INT SQL SECURITY IN|"),"INVOKER",CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB,"CREATE PROCEDURE p() COMMENT 'demo' BE|"),"BEGIN",CompletionKind::Keyword);
      check(complete(my,"CREATE PROCEDURE p() COMMENT 'de|mo' SELECT 1;").suppressed,
            "routine header completion interfered with a comment string");
    }
    {
      const auto tidb = Dialect::TiDB, oceanbase = Dialect::OceanBase;
      expect(complete(tidb, "CREATE TABLE t(id BIGINT A|)"), "AUTO_RANDOM", CompletionKind::Keyword);
      expect(complete(tidb, "CREATE TABLE t(id BIGINT,PRIMARY KEY(id) C|)"), "CLUSTERED", CompletionKind::Keyword);
      expect(complete(tidb, "CREATE TABLE t(id BIGINT) PRE|"), "PRE_SPLIT_REGIONS", CompletionKind::Keyword);
      expect(complete(tidb, "ALTER TABLE t PLACEMENT P|"), "POLICY", CompletionKind::Keyword);
      expect(complete(tidb, "ADMIN SHOW DDL J|"), "JOBS", CompletionKind::Keyword);
      expect(complete(tidb, "SELECT TIDB_VER|"), "TIDB_VERSION", CompletionKind::Function);
      const auto create = complete(tidb, "CREATE |");
      check(!find(create,"FUNCTION",CompletionKind::Snippet) &&
            !find(create,"TRIGGER",CompletionKind::Keyword), "TiDB offered unsupported stored objects");
      expect(complete(oceanbase, "CREATE TABLE t(id INT) TAB|"), "TABLEGROUP", CompletionKind::Keyword);
      const auto groupCompletion = [](Dialect dialect, LanguageOptions language, std::string text) {
        CompletionOptions options;
        options.language = std::move(language);
        return completeSql(dialect, text, text.size(), nullptr, {}, options);
      };
      LanguageOptions oracleMode;
      oracleMode.extension = SqlExtension::OceanBaseOracle;
      oracleMode.oceanBaseVersion = parseEngineVersion("4.2.0");
      expect(groupCompletion(Dialect::Oracle, oracleMode, "CREATE TABLEG"), "TABLEGROUP", CompletionKind::Keyword);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "ALTER TABLEGROUP order_group SH"), "SHARDING",
             CompletionKind::Keyword);
      auto oracleLegacy = oracleMode;
      oracleLegacy.oceanBaseVersion = parseEngineVersion("4.1.0");
      check(!find(groupCompletion(Dialect::Oracle, oracleLegacy, "ALTER TABLEGROUP order_group SH"),
                  "SHARDING", CompletionKind::Keyword), "old OceanBase offered an unavailable SHARDING clause");
      check(!find(groupCompletion(Dialect::Oracle, {}, "CREATE TABLEG"), "TABLEGROUP", CompletionKind::Keyword),
            "Oracle inherited the OceanBase-only TABLEGROUP keyword");
      const std::string declared = "CREATE TABLEGROUP billing_group SHARDING='NONE'; ";
      expect(groupCompletion(oceanbase, {}, declared + "DROP TABLEGROUP billing"),
             "billing_group", CompletionKind::TableGroup);
      expect(groupCompletion(oceanbase, {}, declared + "SHOW CREATE TABLEGROUP billing"),
             "billing_group", CompletionKind::TableGroup);
      expect(groupCompletion(oceanbase, {}, declared + "CREATE TABLE bills(id INT) TABLEGROUP=billing"),
             "billing_group", CompletionKind::TableGroup);
      expect(groupCompletion(Dialect::Oracle, oracleMode, declared + "ALTER TABLEGROUP billing"),
             "BILLING_GROUP", CompletionKind::TableGroup);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "ALTER TABLEGROUP billing_group A"),
             "ADD", CompletionKind::Keyword);
      const std::string billingTables = declared + "CREATE TABLE BILLING_INVOICES (id NUMBER); "
          "CREATE TABLE BILLING_PAYMENTS (id NUMBER); ";
      expect(groupCompletion(Dialect::Oracle, oracleMode, billingTables + "ALTER TABLEGROUP billing_group ADD BILLING_I"),
             "BILLING_INVOICES", CompletionKind::Table);
      expect(groupCompletion(Dialect::Oracle, oracleMode,
              billingTables + "ALTER TABLEGROUP billing_group ADD TABLE BILLING_INVOICES, BILLING_P"),
             "BILLING_PAYMENTS", CompletionKind::Table);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "CREATE TABLE invoices (id NUMBER) TABLEG"),
             "TABLEGROUP", CompletionKind::Keyword);
      expect(groupCompletion(Dialect::Oracle, oracleMode, billingTables + "ALTER TABLE billing_invoices SET TABLEGROUP = billing"),
             "BILLING_GROUP", CompletionKind::TableGroup);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "CREATE SEQUENCE billing_seq NOOR"),
             "NOORDER", CompletionKind::Keyword);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "ALTER SEQUENCE billing_seq START WITH 9 RE"),
             "RESTART", CompletionKind::Keyword);
      check(!find(groupCompletion(Dialect::Oracle, oracleMode, "CREATE SEQUENCE billing_seq ORDER NOOR"),
                  "NOORDER", CompletionKind::Keyword), "a sequence with ORDER offered a conflicting NOORDER");
      check(!find(groupCompletion(oceanbase, {}, declared + "DROP TABLEGROUP billing_group; DROP TABLEGROUP billing"),
                  "billing_group", CompletionKind::TableGroup), "dropped group leaked into completion");
      expect(complete(oceanbase, "CREATE INDEX k ON t(id) LO|"), "LOCAL", CompletionKind::Keyword);
      expect(complete(oceanbase, "SHOW TABLEG|"), "TABLEGROUPS", CompletionKind::Keyword);
      check(!find(complete(Dialect::MySQL, "CREATE TABLE t(id INT) TAB|"),
                  "TABLEGROUP", CompletionKind::Keyword), "OceanBase tablegroup leaked to MySQL");
    }
    {
      CompletionOptions dameng;
      dameng.language.extension = SqlExtension::Dameng;
      const auto completeDm = [&](const std::string &sql) {
        return completeSql(Dialect::Oracle, sql, sql.size(), nullptr, {}, dameng);
      };
      expect(completeDm("CREATE PROCEDURE stock_total WITH ENC"), "ENCRYPTION", CompletionKind::Keyword);
      expect(completeDm("CREATE PROCEDURE stock_total WI"), "WITH ENCRYPTION", CompletionKind::Keyword);
      expect(completeDm("CREATE FUNCTION stock_total FO"), "FOR CALCULATE", CompletionKind::Keyword);
      expect(completeDm("CREATE FUNCTION stock_total WITH ENCRYPTION FOR CA"), "CALCULATE", CompletionKind::Keyword);
      expect(completeDm("CREATE PROCEDURE stock_total(p_amount IN INT) AS BEGIN p_am"),
             "P_AMOUNT", CompletionKind::Variable);
      const std::string table = "CREATE TABLE stock (id INT, amount INT); ";
      const std::string trigger = table + "CREATE TRIGGER stock_guard BEFORE UPDATE ON stock FOR EACH ROW ";
      expect(completeDm(table + "CREATE TRIGGER stock_guard BEFORE UPDATE ON stoc"),
             "STOCK", CompletionKind::Table);
      expect(completeDm(trigger + "BEGIN :NEW.am"), "AMOUNT", CompletionKind::Column);
      expect(completeDm(trigger + "BEGIN :NEW.amount := :OLD.am"), "AMOUNT", CompletionKind::Column);
      expect(completeDm(trigger + "WHEN (NEW.am"), "AMOUNT", CompletionKind::Column);
      const auto newRow = completeDm(trigger + "BEGIN :ne");
      const auto *alias = find(newRow, ":NEW", CompletionKind::Variable);
      check(alias && alias->insertText == ":NEW.", "Dameng trigger alias was missing or inserted as a quoted name");
      const auto colon = completeDm(trigger + "BEGIN :");
      expect(colon, ":NEW", CompletionKind::Variable);
      check(colon.replacement.begin == trigger.size() + std::string_view("BEGIN ").size() &&
                !find(colon, ":OLD", CompletionKind::Variable),
            "Dameng trigger alias completion did not replace the colon or exclude read-only rows");
      check(!find(completeDm(trigger + "BEGIN :OLD.am"), "AMOUNT", CompletionKind::Column),
            "Dameng completion offered a read-only trigger write target");
    }
    {
      const auto completeOracle = [](const std::string &text, int major) {
        CompletionOptions options;
        options.language.oracleMajor = major;
        return completeSql(Dialect::Oracle, text, text.size(), nullptr, {}, options);
      };
      expect(completeOracle("BEGIN FOR counter MU", 23), "MUTABLE", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 B", 23), "BY", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 BY 2 WHI", 23), "WHILE", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 BY 2 WHILE counter < 7 WHE", 23),
             "WHEN", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 BY 2 WHILE cou", 23),
             "COUNTER", CompletionKind::Variable);
      expect(completeOracle("BEGIN FOR counter IN 1..3, counter+1..cou", 23),
             "COUNTER", CompletionKind::Variable);
      expect(completeOracle("BEGIN FOR counter IN 1, REP", 23), "REPEAT", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1, REPEAT cou", 23), "COUNTER", CompletionKind::Variable);
      expect(completeOracle("BEGIN FOR counter IN 1, REPEAT counter + 1 WHI", 23),
             "WHILE", CompletionKind::Keyword);
      check(!find(completeOracle("BEGIN FOR counter IN REP", 19), "REPEAT", CompletionKind::Keyword),
            "Oracle 19c offered a 21c iteration control");
      expect(completeOracle("BEGIN FOR n IN VAL", 23), "VALUES OF", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR k, v IN PA", 23), "PAIRS OF", CompletionKind::Keyword);
      expect(completeOracle("DECLARE numbers SYS.ODCINUMBERLIST; BEGIN FOR n IN VALUES OF num", 23),
             "NUMBERS", CompletionKind::Variable);
      expect(completeOracle("DECLARE TYPE amounts_type IS VAR", 23), "VARRAY", CompletionKind::Keyword);
      expect(completeOracle("DECLARE TYPE amounts_type IS TABLE OF NUMBER; amounts amounts_ty", 23),
             "AMOUNTS_TYPE", CompletionKind::Type);
      expect(completeOracle("DECLARE TYPE amounts_type IS TABLE OF NUMBER; amounts amounts_type := amounts_ty", 23),
             "AMOUNTS_TYPE", CompletionKind::Function);
      const std::string arrays = "DECLARE TYPE amounts_type IS TABLE OF NUMBER INDEX BY VARCHAR2(10); "
          "amounts amounts_type; n NUMBER; BEGIN ";
      expect(completeOracle(arrays + "n := amounts.CO", 23), "COUNT", CompletionKind::Function);
      const auto exists = completeOracle(arrays + "IF amounts.EX", 23);
      expect(exists, "EXISTS", CompletionKind::Function);
      const auto *existsItem = find(exists, "EXISTS", CompletionKind::Function);
      check(existsItem && existsItem->insertText == "EXISTS()", "collection index completion omitted its argument slot");
      expect(completeOracle(arrays + "amounts.DEL", 23), "DELETE", CompletionKind::Procedure);
      check(!find(completeOracle(arrays + "amounts.TR", 23), "TRIM", CompletionKind::Procedure),
            "associative array offered TRIM");
      const std::string constant = "DECLARE nums CONSTANT SYS.ODCINUMBERLIST := SYS.ODCINUMBERLIST(1); n NUMBER; BEGIN ";
      expect(completeOracle(constant + "n := nums.LIM", 23), "LIMIT", CompletionKind::Function);
      check(!find(completeOracle(constant + "nums.EX", 23), "EXTEND", CompletionKind::Procedure),
            "read-only collection offered a mutating method");
      const std::string indexedType = "DECLARE TYPE lookup_type IS TABLE OF NUMBER INDEX BY VARCHAR2(10); "
          "first_key VARCHAR2(10) := 'id'; score NUMBER := 1; entries lookup_type := lookup_type(";
      expect(completeOracle(indexedType + "first_ke", 23), "FIRST_KEY", CompletionKind::Variable);
      expect(completeOracle(indexedType + "first_key ", 23), "=>", CompletionKind::Keyword);
      expect(completeOracle(indexedType + "first_key => sco", 23), "SCORE", CompletionKind::Variable);
      const std::string iterator = "DECLARE TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "ids ids_t; BEGIN ids := ids_t(FOR idx IN 1..5 ";
      expect(completeOracle(iterator + "B", 21), "BY", CompletionKind::Keyword);
      expect(completeOracle(iterator + "WHEN id", 21), "IDX", CompletionKind::Variable);
      expect(completeOracle(iterator + "INDEX -id", 21), "IDX", CompletionKind::Variable);
      expect(completeOracle(iterator + "SEQUENCE => id", 21), "IDX", CompletionKind::Variable);
      check(!find(completeOracle(iterator + "=> idx, 8 => id", 21), "IDX", CompletionKind::Variable),
            "Oracle associative iterand leaked into its sibling choice");
      check(!find(completeOracle(iterator + "=> id", 19), "IDX", CompletionKind::Variable),
            "Oracle 19c exposed a 21c associative iterand");
      const std::string iteratedRecords = "DECLARE TYPE rec_t IS RECORD (code NUMBER, title VARCHAR2(20)); "
          "TYPE recs_t IS TABLE OF rec_t INDEX BY PLS_INTEGER; recs recs_t; "
          "TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; ids ids_t; BEGIN ids := ids_t(";
      expect(completeOracle(iteratedRecords + "FOR rowdata IN VAL", 21), "VALUES OF", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR rowdata IN REP", 21), "REPEAT", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAI", 21), "PAIRS OF", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAIRS OF recs WHEN id", 21),
             "IDX", CompletionKind::Variable);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAIRS OF recs INDEX idx => rowdata.co", 21),
             "CODE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata IN VALUES OF recs WHEN rowdata.ti", 21),
             "TITLE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata IN (SELECT 1 AS code, 'title' AS title FROM dual) "
              "INDEX rowdata.co", 21), "CODE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata rec_t IN (SELECT 1 AS x, 'title' AS y FROM dual) "
              "INDEX rowdata.ti", 21), "TITLE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAIRS OF (WITH data AS (SELECT 5 AS code FROM dual) "
              "SELECT * FROM data) INDEX idx => rowdata.co", 21), "CODE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata rec_t IN (EXE", 21), "EXECUTE IMMEDIATE", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR rowdata rec_t IN (EXECUTE IMMEDIATE 'SELECT 1, ''t'' FROM dual') "
              "INDEX rowdata.co", 21), "CODE", CompletionKind::Column);
      const std::string iteratorCursor = "DECLARE TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "CURSOR catalog_cursor(amount NUMBER) IS SELECT amount code, 'name' title FROM dual; "
          "weak_cursor SYS_REFCURSOR; ids ids_t; BEGIN ids := ids_t(";
      expect(completeOracle(iteratorCursor + "FOR rowdata IN catalog_cur", 21), "CATALOG_CURSOR", CompletionKind::Cursor);
      expect(completeOracle(iteratorCursor + "FOR rowdata IN catalog_cursor(am", 21),
             "AMOUNT", CompletionKind::RoutineParameter);
      expect(completeOracle(iteratorCursor + "FOR rowdata IN catalog_cursor(5) INDEX rowdata.co", 21),
             "CODE", CompletionKind::Column);
      check(!find(completeOracle(iteratorCursor + "FOR rowdata IN weak_cur", 21), "WEAK_CURSOR", CompletionKind::Cursor),
            "a first weak cursor source was offered before the iterand type");
      expect(completeOracle(iteratorCursor + "FOR rowdata NUMBER IN weak_cur", 21), "WEAK_CURSOR", CompletionKind::Cursor);
      const std::string bulk = "DECLARE TYPE keys_type IS TABLE OF PLS_INTEGER; selected_keys keys_type; "
                               "row_ids SYS.ODCINUMBERLIST; selected_count NUMBER; BEGIN ";
      expect(completeOracle(bulk + "FORA", 19), "FORALL", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index ", 19), "IN", CompletionKind::Keyword);
      const auto bulkRange = completeOracle(bulk + "FORALL bulk_index IN ", 19);
      expect(bulkRange, "INDICES OF", CompletionKind::Keyword);
      expect(bulkRange, "VALUES OF", CompletionKind::Keyword);
      const auto bulkCollection = completeOracle(bulk + "FORALL bulk_index IN INDICES OF sele", 19);
      expect(bulkCollection, "SELECTED_KEYS", CompletionKind::Variable);
      check(!find(bulkCollection, "SELECTED_COUNT", CompletionKind::Variable),
            "FORALL collection source suggested a scalar variable");
      expect(completeOracle(bulk + "FORALL bulk_index IN INDICES OF selected_keys ", 19),
             "BETWEEN", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 SAVE ", 19),
             "EXCEPTIONS", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 SAVE EXCEPTIONS ", 19),
             "INSERT INTO", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 INSERT INTO dest VALUES (row_ids(bulk_ind", 19),
             "BULK_INDEX", CompletionKind::Variable);
      check(!find(completeOracle(bulk + "FORALL bulk_index IN 1..bulk_ind", 19),
                  "BULK_INDEX", CompletionKind::Variable),
            "FORALL index was offered within its own bounds");
      const auto implicitBulk = completeOracle(bulk + "selected_count := SQL%", 19);
      expect(implicitBulk, "BULK_ROWCOUNT", CompletionKind::Keyword);
      expect(implicitBulk, "BULK_EXCEPTIONS", CompletionKind::Keyword);
      expect(completeOracle(bulk + "selected_count := SQL%BULK_EXCEPTIONS.", 19),
             "COUNT", CompletionKind::Keyword);
      const auto detail = completeOracle(bulk + "selected_count := SQL%BULK_EXCEPTIONS(1).ERROR_", 19);
      expect(detail, "ERROR_CODE", CompletionKind::Keyword);
      expect(detail, "ERROR_INDEX", CompletionKind::Keyword);
      expect(completeOracle(bulk + "selected_count := SQL%BULK_ROWCOUNT(selected_c", 19),
             "SELECTED_COUNT", CompletionKind::Variable);
      expect(completeOracle(bulk + "selected_count := SQLCO", 19), "SQLCODE", CompletionKind::Function);
      expect(completeOracle(bulk + "selected_count := STANDARD.SQLER", 19), "SQLERRM", CompletionKind::Function);
      expect(completeOracle(bulk + "DBMS_OUTPUT.PUT_LINE(SQLCO", 19), "SQLCODE", CompletionKind::Function);
      expect(completeOracle(bulk + "IF SQLCO", 19), "SQLCODE", CompletionKind::Function);
      check(!find(completeOracle("BEGIN SELECT SQLCO", 19), "SQLCODE", CompletionKind::Function),
            "embedded SQL offered the PL/SQL error status");
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 EXEC", 19),
             "EXECUTE IMMEDIATE", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 EXECUTE ", 19),
             "IMMEDIATE", CompletionKind::Keyword);
      const std::string immediate = "FORALL bulk_index IN 1..3 EXECUTE IMMEDIATE "
          "'delete from dest where id = :id returning id into :ret'";
      expect(completeOracle(bulk + immediate + " ", 19), "USING", CompletionKind::Keyword);
      expect(completeOracle(bulk + immediate + " USING row_ids(bulk_ind", 19),
             "BULK_INDEX", CompletionKind::Variable);
      expect(completeOracle(bulk + immediate + " USING row_ids(bulk_index) RETURNING BULK ", 19),
             "COLLECT", CompletionKind::Keyword);
      const auto destination = completeOracle(bulk + immediate +
          " USING row_ids(bulk_index) RETURNING BULK COLLECT INTO sele", 19);
      expect(destination, "SELECTED_KEYS", CompletionKind::Variable);
      check(!find(destination, "SELECTED_COUNT", CompletionKind::Variable),
            "Oracle BULK COLLECT offered a scalar output destination");
      check(!find(completeOracle("BEGIN FOR counter IN 1..9 B", 19), "BY", CompletionKind::Keyword),
            "Oracle 19c offered the 21c range clause");
      check(!find(completeOracle("DECLARE counter INT := 3; BEGIN FOR counter IN 1..cou", 19),
                  "COUNTER", CompletionKind::Variable),
            "Oracle 19c offered its unreadable loop index in the bounds");
    }
    for(auto dialect:{Dialect::PostgreSQL,Dialect::SQLite}) {
      auto r=complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE |)");
      expect(r,"CURRENT ROW",CompletionKind::Keyword);expect(r,"GROUP",CompletionKind::Keyword);expect(r,"TIES",CompletionKind::Keyword);expect(r,"NO OTHERS",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO |)"),"OTHERS",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE CURRENT |)"),"ROW",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING E|)"),"EXCLUDE",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER w FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING EXCLUDE T|)"),"TIES",CompletionKind::Keyword);
    }
    for (const auto dialect:{Dialect::PostgreSQL,Dialect::SQLite,Dialect::MySQL,Dialect::MariaDB,
                             Dialect::SQLServer,Dialect::Oracle,Dialect::TiDB,Dialect::OceanBase}) {
      expect(complete(dialect,"SELECT SUM(amount) OVER (PA|"),"PARTITION BY",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (PARTITION B|"),"BY",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (PARTITION BY id O|"),"ORDER BY",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BET|"),"BETWEEN",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BETWEEN UNBOUNDED P|"),"PRECEDING",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BETWEEN 3 PRECEDING A|"),"AND",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BETWEEN CURRENT ROW AND UNBOUNDED F|"),
             "FOLLOWING",CompletionKind::Keyword);
      auto catalog=fixture();
      if (dialect==Dialect::Oracle)
        catalog.tables.push_back({"app","PUBLIC","USERS",{{"NAME",ValueType::String}}});
      const auto relation=isMySqlDialect(dialect) || dialect==Dialect::SQLite?"users":
          dialect==Dialect::SQLServer?"[public].users":"public.users";
      const auto scope=complete(dialect,std::string("SELECT COUNT(*) OVER (PARTITION BY u.na| FROM ")+relation+" u",&catalog);
      check(find(scope,dialect==Dialect::Oracle?"NAME":"name",CompletionKind::Column) && scope.parsedScope,
            std::string("incomplete window lost source bindings in ")+dialectName(dialect));
    }
    {
      const auto pg=Dialect::PostgreSQL;
      const auto catalog=fixture();
      const auto direct=complete(pg,"SELECT COUNT(*) OVER fr| FROM public.users "
                                     "WINDOW framed AS (ORDER BY id ROWS UNBOUNDED PRECEDING)",&catalog);
      expect(direct,"framed",CompletionKind::Alias);
      check(!find(complete(pg,"SELECT COUNT(*) OVER (fr|) FROM public.users "
                              "WINDOW framed AS (ORDER BY id ROWS UNBOUNDED PRECEDING)",&catalog),
                  "framed",CompletionKind::Alias),"window copy offered a declaration with its own frame");
      const auto copied=complete(pg,"SELECT COUNT(*) OVER (| ORDER BY id) FROM public.users "
                                     "WINDOW shared AS (PARTITION BY id), ordered AS (ORDER BY id)",&catalog);
      expect(copied,"shared",CompletionKind::Alias);
      check(!find(copied,"ordered",CompletionKind::Alias),"window copy offered a competing ORDER BY");
      check(!find(complete(pg,"SELECT COUNT(*) OVER (| PARTITION BY id) FROM public.users "
                              "WINDOW shared AS (PARTITION BY id)",&catalog),
                  "shared",CompletionKind::Alias),"window copy offered a parent beside PARTITION BY");
      expect(complete(pg,"SELECT COUNT(*) OVER \"Daily|\" FROM public.users "
                         "WINDOW \"Daily Reports\" AS (ORDER BY id)",&catalog),"Daily Reports",CompletionKind::Alias);
      const auto outer=complete(pg,"SELECT COUNT(*) OVER | FROM (SELECT id,COUNT(*) OVER inner_w FROM public.users "
                                  "WINDOW inner_w AS ()) q WINDOW outer_w AS (ORDER BY id)",&catalog);
      expect(outer,"outer_w",CompletionKind::Alias);
      check(!find(outer,"inner_w",CompletionKind::Alias),"named window candidate escaped a nested SELECT");
      expect(complete(Dialect::MySQL,"SELECT COUNT(*) OVER ow| FROM users WINDOW owned_w AS (ORDER BY id)",&catalog),
             "owned_w",CompletionKind::Alias);
      const auto inlineWindow=complete(Dialect::SQLServer,"SELECT COUNT(*) OVER |");
      expect(inlineWindow,"PARTITION BY",CompletionKind::Keyword);
      const auto *partition=find(inlineWindow,"PARTITION BY",CompletionKind::Keyword);
      check(partition->insertText=="(PARTITION BY )" && partition->cursor+1==partition->insertText.size(),
            "OVER snippet did not place the caret inside parentheses");
      check(find(complete(pg,"SELECT (SELECT COUNT(*) OVER (ORDER BY u.na| FROM public.users u);",&catalog),
                 "name",CompletionKind::Column),"nested window recovery closed its query before FROM");
      expect(complete(pg,"SELECT COUNT(*) OVER (ORDER BY id NULLS F|)"),"FIRST",CompletionKind::Keyword);
      expect(complete(pg,"SELECT COUNT(*) OVER (ORDER BY id GR|)"),"GROUPS",CompletionKind::Keyword);
      check(!find(complete(Dialect::SQLServer,"SELECT COUNT(*) OVER (ORDER BY id NULLS F|)"),
                  "FIRST",CompletionKind::Keyword),"SQL Server window offered NULLS FIRST");
      check(!find(complete(Dialect::SQLServer,"SELECT COUNT(*) OVER (ORDER BY id RANGE 1 P|)"),
                  "PRECEDING",CompletionKind::Keyword) &&
            !compile(Dialect::SQLServer,"SELECT COUNT(*) OVER (ORDER BY id RANGE 1 PRECEDING) FROM t")->syntaxValid,
            "SQL Server accepted a numeric RANGE frame offset");
      check(!find(complete(Dialect::MySQL,"SELECT COUNT(*) OVER (ORDER BY id GR|)"),
                  "GROUPS",CompletionKind::Keyword),"MySQL window offered unsupported GROUPS frame");
      expect(complete(pg,"SELECT COUNT(*) OVER w FROM users WINDOW first AS (ORDER BY id), w AS (PA|",&catalog),
             "PARTITION BY",CompletionKind::Keyword);
      CompletionOptions punctuation;
      punctuation.columnListOnly=true;
      const std::string opening="SELECT COUNT(*) OVER (";
      expect(completeSql(pg,opening,opening.size(),&catalog,{"app","public",pg},punctuation),
             "PARTITION BY",CompletionKind::Keyword);
    }
    {
      auto r=complete(Dialect::MySQL,"SELECT CAST(1 AS |)");
      expect(r,"SIGNED",CompletionKind::Type);expect(r,"UNSIGNED",CompletionKind::Type);
      check(!find(r,"INTEGER",CompletionKind::Type) && !find(r,"VARCHAR",CompletionKind::Type),"MySQL CAST completion suggests invalid declaration targets");
      expect(complete(Dialect::MySQL,"CREATE TABLE t(id I|)"),"INTEGER",CompletionKind::Type);
      expect(complete(Dialect::PostgreSQL,"SELECT CAST(1 AS I|)"),"INTEGER",CompletionKind::Type);
    }
    {
      auto catalog=fixture();
      auto field=complete(Dialect::PostgreSQL,"SELECT EXTRACT(Y| FROM created_at) FROM users;",&catalog);
      expect(field,"YEAR",CompletionKind::Keyword);
      for(const auto &item:field.items)check(item.kind==CompletionKind::Keyword,"EXTRACT field polluted by columns/functions");
      expect(complete(Dialect::PostgreSQL,"SELECT EXTRACT(YEAR F|)", &catalog),"FROM",CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL,"SELECT EXTRACT(YEAR FROM u.|) FROM users u;",&catalog),"id",CompletionKind::Column);
      expect(complete(Dialect::PostgreSQL,"SELECT INTERVAL '1' DAY TO S|"),"SECOND",CompletionKind::Keyword);
      const auto intervalType = complete(Dialect::Oracle, "CREATE TABLE t (d INTERVAL |)");
      expect(intervalType, "DAY", CompletionKind::Keyword);
      expect(intervalType, "YEAR", CompletionKind::Keyword);
      check(!find(intervalType, "HOUR", CompletionKind::Keyword), "Oracle type narrowed to literal");
      const auto dayType = complete(Dialect::Oracle, "SELECT CAST(NULL AS INTERVAL DAY(4) TO |) FROM SYS.DUAL");
      expect(dayType, "SECOND", CompletionKind::Keyword);
      check(!find(dayType, "MINUTE", CompletionKind::Keyword), "Oracle interval column permits partial qualifier");
      expect(complete(Dialect::Oracle, "CREATE TABLE t (d INTERVAL YEAR(3) TO M|)"), "MONTH", CompletionKind::Keyword);
      const auto dayLiteral = complete(Dialect::Oracle, "SELECT INTERVAL '3 04:05' DAY TO | FROM SYS.DUAL");
      expect(dayLiteral, "MINUTE", CompletionKind::Keyword);
      expect(dayLiteral, "HOUR", CompletionKind::Keyword);
      const auto qualifier = complete(Dialect::Oracle, "SELECT INTERVAL '2' | FROM SYS.DUAL");
      expect(qualifier, "MONTH", CompletionKind::Keyword);
      check(!find(qualifier, "AS", CompletionKind::Keyword), "Oracle literal missing qualifier");
      auto year=complete(Dialect::Oracle,"SELECT INTERVAL '1' YEAR TO | FROM SYS.DUAL;");
      expect(year,"MONTH",CompletionKind::Keyword);
      check(!find(year,"DAY",CompletionKind::Keyword),"year-month qualifier suggested a day-time field");
      expect(complete(Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL 1 D|"),"DAY",CompletionKind::Keyword);
      auto snippet=complete(Dialect::PostgreSQL,"SELECT EXT|");const auto *item=find(snippet,"EXTRACT template",CompletionKind::Snippet);
      check(item && item->insertText.substr(item->cursor,item->selection)=="2000-01-01","EXTRACT snippet selection misses value");
    }

    for(auto d:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::Oracle}) {
      auto r=complete(d,"SELECT DA|");expect(r,"DATE literal",CompletionKind::Snippet);
      const auto *item=find(r,"DATE literal",CompletionKind::Snippet);
      check(item && item->insertText=="DATE '2000-01-01'","date snippet has no valid payload");
    }

    {
      auto catalog=fixture();
      const auto pg=Dialect::PostgreSQL, ms=Dialect::SQLServer;
      auto start=complete(pg,"SELECT |",&catalog);
      expect(start,"*",CompletionKind::Snippet);
      expect(start,"* FROM",CompletionKind::Snippet);
      auto wildcard=complete(pg,"SELECT * |",&catalog);
      check(!wildcard.items.empty() && wildcard.items.front().label=="FROM","SELECT star lacks FROM continuation");
      auto projection=complete(pg,"SELECT COUNT(*) |",&catalog);
      expect(projection,"FROM",CompletionKind::Keyword);
      expect(projection,"AS",CompletionKind::Keyword);
      check(!find(projection,"CREATE",CompletionKind::Keyword),"unrelated keyword in projection continuation");
      auto relation=complete(pg,"SELECT * FROM users u |",&catalog);
      check(!relation.items.empty() && relation.items.front().label=="WHERE","relation continuation priority");
      expect(relation,"LEFT JOIN",CompletionKind::Keyword);
      expect(complete(pg,"SELECT * FROM users u LEFT |",&catalog),"JOIN",CompletionKind::Keyword);
      expect(complete(pg,"SELECT * FROM users u JOIN orders o |",&catalog),"USING",CompletionKind::Keyword);
      check(!find(complete(ms,"SELECT * FROM users u JOIN orders o |",&catalog),"USING",CompletionKind::Keyword),
            "SQL Server join suggested USING");
      expect(complete(pg,"SELECT * FROM users u CROSS JOIN orders o |",&catalog),"WHERE",CompletionKind::Keyword);
      expect(complete(pg,"SELECT * FROM (SELECT id |) v;",&catalog),"FROM",CompletionKind::Keyword);
      expect(complete(pg,"SELECT id | FROM users;",&catalog),"AS",CompletionKind::Keyword);
      check(!find(complete(pg,"SELECT id | FROM users;",&catalog),"FROM",CompletionKind::Keyword),
            "duplicated following FROM");
      expect(complete(pg,"SELECT * FROM users WHERE |",&catalog),"id",CompletionKind::Column);
      auto comparison=complete(pg,"SELECT * FROM users WHERE id >= 2 |",&catalog);
      check(!comparison.items.empty() && comparison.items.front().label=="AND","comparison continuation priority");
      expect(comparison,"ORDER BY",CompletionKind::Keyword);
      auto between=complete(pg,"SELECT * FROM users WHERE id BETWEEN 2 |",&catalog);
      check(between.items.size()==1 && between.items.front().label=="AND","BETWEEN must continue with AND");
      expect(complete(pg,"SELECT id FROM users ORDER |",&catalog),"BY",CompletionKind::Keyword);
      expect(complete(pg,"SELECT id FROM users ORDER BY id |",&catalog),"NULLS LAST",CompletionKind::Keyword);
      check(!find(complete(ms,"SELECT id FROM users ORDER BY id |",&catalog),"NULLS LAST",CompletionKind::Keyword),
            "SQL Server ORDER BY suggested unsupported NULL placement");
    }

    {
      auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      auto view = catalog.tables.front();
      view.name = "users_view";
      view.kind = ObjectKind::View;
      catalog.tables.push_back(view);
      auto materialized = view;
      materialized.name = "users_snapshot";
      materialized.kind = ObjectKind::MaterializedView;
      catalog.tables.insert(catalog.tables.begin(), materialized);
      const auto lock = complete(pg, "LOCK |", &catalog);
      expect(lock, "TABLE", CompletionKind::Keyword);
      expect(lock, "ONLY", CompletionKind::Keyword);
      expect(lock, "users", CompletionKind::Table);
      expect(lock, "users_view", CompletionKind::View);
      check(!find(lock, "users_snapshot", CompletionKind::MaterializedView)
            && !find(lock, "generate_series", CompletionKind::Function),
            "LOCK TABLE offered a non-lockable PostgreSQL object");
      expect(complete(pg, "LOCK TABLE ONLY public.us|, orders IN ROW SHARE MODE;", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, "LOCK TABLE users, o| IN ACCESS SHARE MODE;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "LOCK TABLE users IN SHA|"), "SHARE UPDATE EXCLUSIVE", CompletionKind::Keyword);
      expect(complete(pg, "LOCK TABLE users IN SHARE U|"), "UPDATE EXCLUSIVE", CompletionKind::Keyword);
      expect(complete(pg, "LOCK TABLE users IN SHARE UPDATE EXCLUSIVE M|"), "MODE", CompletionKind::Keyword);
      expect(complete(pg, "LOCK TABLE users IN ROW EXCLUSIVE MODE NO|"), "NOWAIT", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PROCEDURE lock_users() LANGUAGE plpgsql AS $$ BEGIN "
                          "LOCK TABLE us| IN ACCESS SHARE MODE; END; $$;", &catalog),
             "users", CompletionKind::Table);
      const auto ora = Dialect::Oracle;
      MemoryCatalog oracle;
      auto users = catalog.tables[1];
      users.name = "USERS";
      users.schema = "APP";
      oracle.tables.push_back(users);
      expect(complete(ora, "LOCK T|"), "TABLE", CompletionKind::Keyword);
      expect(complete(ora, "LOCK TABLE APP.U| IN SHARE MODE;", &oracle, "APP"),
             "USERS", CompletionKind::Table);
      expect(complete(ora, "LOCK TABLE APP.USERS PARTITION (Q4) I|"), "IN", CompletionKind::Keyword);
      expect(complete(ora, "LOCK TABLE USERS IN SHARE U|"), "UPDATE", CompletionKind::Keyword);
      expect(complete(ora, "LOCK TABLE USERS IN EXCLUSIVE MODE W|"), "WAIT", CompletionKind::Keyword);
      check(!find(complete(ora, "LOCK TABLE USERS IN A|"), "ACCESS SHARE", CompletionKind::Keyword),
            "Oracle received a PostgreSQL-only lock mode");
      expect(complete(ora, "CREATE PROCEDURE hold_users AS BEGIN LOCK TABLE APP.U| IN SHARE MODE; END;",
             &oracle, "APP"), "USERS", CompletionKind::Table);
    }
    {
      const auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "APP", "CUSTOMERS",
          {{"ID", ValueType::Integer}, {"QUANTITY", ValueType::Integer}}, true, true});
      const std::string header =
          "CREATE OR REPLACE PACKAGE BODY store_api AS cached_total NUMBER := 0; "
          "FUNCTION adjust_total(p_count NUMBER) RETURN NUMBER IS "
          "BEGIN RETURN p_count + 1; END adjust_total; "
          "PROCEDURE refresh_total(p_customer NUMBER) IS local_qty NUMBER; BEGIN ";
      const std::string trailer =
          "; cached_total := adjust_total(local_qty); END refresh_total; "
          "BEGIN refresh_total(1); END store_api;";
      expect(complete(oracle, header + "SELECT q.qu| INTO local_qty FROM customers q "
             "WHERE q.id=p_customer" + trailer, &catalog, "APP"), "QUANTITY", CompletionKind::Column);
      expect(complete(oracle, header + "SELECT q.quantity INTO local_qty FROM cu| q "
             "WHERE q.id=p_customer" + trailer, &catalog, "APP"), "CUSTOMERS", CompletionKind::Table);
      expect(complete(oracle, header + "SELECT q.quantity INTO local_qty FROM customers q "
             "WHERE q.id=p_cus|" + trailer, &catalog, "APP"), "P_CUSTOMER", CompletionKind::Variable);
      expect(complete(oracle, header + "cached_total := adj|" + trailer, &catalog, "APP"),
             "ADJUST_TOTAL", CompletionKind::Function);
      expect(complete(oracle, header + "cache| := 1" + trailer, &catalog, "APP"),
             "CACHED_TOTAL", CompletionKind::Variable);
      expect(complete(oracle, header + "NULL" + trailer +
             "\n/\nBEGIN SEL|; END;", &catalog, "APP"), "SELECT", CompletionKind::Keyword);
      expect(complete(oracle, header + "NULL; END refresh_total; BEGIN ref|; END store_api;",
             &catalog, "APP"), "REFRESH_TOTAL", CompletionKind::Procedure);
      check(!find(complete(oracle, header + "NULL" + trailer +
             "\n/\nBEGIN ref|; END;", &catalog, "APP"), "REFRESH_TOTAL", CompletionKind::Procedure),
             "private member appeared outside its Oracle package");
      catalog.objects.push_back({CatalogObjectKind::Package, "app", "APP", "STORE_API", {}, {}});
      expect(complete(oracle, "CREATE OR REPLACE PACKAGE BODY APP.sto|", &catalog, "APP"),
             "STORE_API", CompletionKind::Package);
      expect(complete(oracle, "DROP PACKAGE BODY APP.sto|", &catalog, "APP"),
             "STORE_API", CompletionKind::Package);
      const std::string specification =
          "CREATE PACKAGE store_api AS PROCEDURE first_run; PROCEDURE later_run(p_key NUMBER); "
          "FUNCTION later_calc(p_val NUMBER) RETURN NUMBER; END store_api;\n/\n";
      const std::string publicBody =
          "CREATE PACKAGE BODY store_api AS PROCEDURE first_run AS n NUMBER; BEGIN ";
      const std::string publicTail =
          " END first_run; PROCEDURE later_run(p_key NUMBER) AS BEGIN NULL; END; "
          "FUNCTION later_calc(p_val NUMBER) RETURN NUMBER IS BEGIN RETURN p_val; END; END store_api;";
      expect(complete(oracle, specification + publicBody + "later_r|;" + publicTail, &catalog, "APP"),
             "LATER_RUN", CompletionKind::Procedure);
      expect(complete(oracle, specification + publicBody + "n := later_c|;" + publicTail, &catalog, "APP"),
             "LATER_CALC", CompletionKind::Function);
      const auto preserved = complete(oracle, specification +
          "DROP PACKAGE BODY store_api; BEGIN store_api.later_r|; END;", &catalog, "APP");
      expect(preserved, "LATER_RUN", CompletionKind::Procedure);
    }
    {
      const auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      auto view = catalog.tables.front();
      view.name = "users_view";
      view.kind = ObjectKind::View;
      catalog.tables.push_back(view);
      const auto target = complete(pg, "CREATE POLICY active ON public.us| FOR SELECT USING (id > 0)",
                                   &catalog);
      expect(target, "users", CompletionKind::Table);
      check(!find(target, "users_view", CompletionKind::View), "row policy table site offered a view");
      expect(complete(pg, "CREATE POLICY active ON users AS RE|"), "RESTRICTIVE", CompletionKind::Keyword);
      expect(complete(pg, "CREATE POLICY active ON users FOR UP|"), "UPDATE", CompletionKind::Keyword);
      expect(complete(pg, "CREATE POLICY active ON users TO PUB|"), "PUBLIC", CompletionKind::Keyword);
      expect(complete(pg, "ALTER POLICY active ON users REN|"), "RENAME TO", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE public.u| ENABLE ROW LEVEL SECURITY", &catalog), "users", CompletionKind::Table);
      expect(complete(pg, "ALTER TABLE users EN|"), "ENABLE ROW LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users DISABLE |"), "ROW LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users ENABLE ROW LE|"), "LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users NO F|"), "FORCE ROW LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users NO FORCE ROW LEVEL SE|"), "SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "DROP POLICY IF EX|"), "EXISTS", CompletionKind::Keyword);
      expect(complete(pg, "CREATE POLICY active ON users USING (na| = 'guest')", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "CREATE POLICY active ON users WITH CHECK (users.na| = 'guest')", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "CREATE POLICY active ON users USING (calc|(id) > 0)", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, "ALTER POLICY active ON users USING (EXISTS (SELECT 1 FROM ord|))", &catalog),
             "orders", CompletionKind::Table);
      const auto insert = complete(pg, "CREATE POLICY active ON users FOR INSERT |", &catalog);
      expect(insert, "WITH CHECK", CompletionKind::Keyword);
      check(!find(insert, "USING", CompletionKind::Keyword), "INSERT policy completion offered USING");
    }
    auto c = fixture();
    c.objects={{CatalogObjectKind::Index,"app","public","idx_users_name","users",{}},
      {CatalogObjectKind::Sequence,"app","public","order_seq",{},{}},
      {CatalogObjectKind::Trigger,"app","public","users_audit","users",{}},
      {CatalogObjectKind::Type,"app","public","order_state",{},{}},
      {CatalogObjectKind::Schema,"app",{},"public",{},{}},
      {CatalogObjectKind::Database,"",{},"app",{},{}},
      {CatalogObjectKind::Index,"other","public","secret_index",{},{}}};
    auto materialized=c.tables.front();materialized.name="users_summary";materialized.kind=ObjectKind::MaterializedView;c.tables.push_back(materialized);
    expect(complete(Dialect::MySQL,"SHOW |",&c),"TABLES",CompletionKind::Keyword);
    expect(complete(Dialect::MySQL,"SHOW FULL |",&c),"COLUMNS",CompletionKind::Keyword);
    expect(complete(Dialect::MySQL,"SHOW GLOBAL |",&c),"VARIABLES",CompletionKind::Keyword);
    expect(complete(Dialect::MySQL,"SHOW TABLES FROM |",&c),"app",CompletionKind::Database);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM |",&c),"users",CompletionKind::Table);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM app.|",&c),"users",CompletionKind::Table);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM users FROM |",&c),"app",CompletionKind::Database);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM users WHERE F|",&c),"Field",CompletionKind::Column);
    check(!find(complete(Dialect::MySQL,"SHOW COLUMNS FROM users WHERE i|",&c),"id",CompletionKind::Column),"SHOW predicate leaked inspected table columns");
    expect(complete(Dialect::MySQL,"SHOW FULL TABLES FROM app WHERE T|",&c),"Table_type",CompletionKind::Column);
    expect(complete(Dialect::MySQL,"SHOW CREATE PROCEDURE |",&c),"process_order",CompletionKind::Procedure);
    expect(complete(Dialect::MySQL,"DESCRIBE |",&c),"users",CompletionKind::Table);
    {
      auto catalog = c;
      auto table = c.tables.front();
      table.database = "archive";
      table.schema = "dbo";
      table.name = "stored_orders";
      catalog.tables.push_back(table);
      catalog.objects.push_back({CatalogObjectKind::Database, "", "", "archive", "", ""});
      catalog.objects.push_back({CatalogObjectKind::Schema, "archive", "", "dbo", "", ""});
      catalog.routines.push_back({"archive", "dbo", "process_orders", 1, 1, true, false});
      const auto ms = Dialect::SQLServer;
      expect(complete(ms, "SELECT * FROM arch|", &catalog), "archive", CompletionKind::Database);
      expect(complete(ms, "SELECT * FROM archive.db|", &catalog), "dbo", CompletionKind::Schema);
      expect(complete(ms, "SELECT * FROM [archive].[dbo].sto|", &catalog), "stored_orders", CompletionKind::Table);
      expect(complete(ms, "SELECT t.Disp| FROM archive.dbo.stored_orders t", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(ms, "EXEC [archive].[dbo].process_o|", &catalog), "process_orders", CompletionKind::Procedure);
      catalog.routines.push_back({"archive", "archive", "archive_calc", 1, 1, false, false});
      catalog.routines.push_back({"archive", "archive", "archive_proc", 1, 1, true, false});
      expect(complete(Dialect::MySQL, "SELECT archive.archive_ca|", &catalog), "archive_calc", CompletionKind::Function);
      expect(complete(Dialect::MySQL, "CALL archive.archive_pr|", &catalog), "archive_proc", CompletionKind::Procedure);
      expect(complete(Dialect::MySQL, "SHOW CREATE FUNCTION archive.archive_ca|", &catalog),
             "archive_calc", CompletionKind::Function);
    }
    auto view = c.tables.front();
    view.name = "user_view";
    view.kind = ObjectKind::View;
    c.tables.push_back(view);
    expect(complete(Dialect::MySQL, "DESCRIBE app.us|", &c), "users", CompletionKind::Table);
    expect(complete(Dialect::MySQL, "DESC app.user_view Disp|;", &c), "DisplayName", CompletionKind::Column);
    expect(complete(Dialect::MariaDB, "DESCRIBE users na|;", &c), "name", CompletionKind::Column);
    expect(complete(Dialect::MySQL, "EXPLAIN app.orders usrid|;", &c), "user_id", CompletionKind::Column);
    const auto quotedDescribe = complete(Dialect::MySQL, "DESCRIBE app.users `Display|`;", &c);
    const auto *described = find(quotedDescribe, "DisplayName", CompletionKind::Column);
    check(described && described->insertText == "`DisplayName`", "DESCRIBE lost the quoted column spelling");
    check(!find(complete(Dialect::MySQL, "DESC users |;", &c), "user_id", CompletionKind::Column),
          "DESCRIBE exposed columns from the wrong table");
    expect(complete(Dialect::MySQL, "SHOW CREATE TABLE |", &c), "users", CompletionKind::Table);
    expect(complete(Dialect::MySQL, "SHOW CREATE TABLE app.|", &c), "users", CompletionKind::Table);
    expect(complete(Dialect::MySQL, "SHOW CREATE TABLE app.user_v|", &c), "user_view", CompletionKind::View);
    expect(complete(Dialect::MySQL, "ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE app.us|", &c),
           "users", CompletionKind::Table);
    check(!find(complete(Dialect::MySQL, "ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE app.user_v|", &c),
                "user_view", CompletionKind::View), "EXCHANGE PARTITION should offer base tables");
    {
      auto catalog = c;
      auto view = c.tables.back();
      auto table = c.tables.front();
      catalog.tables.clear();
      for (int i = 0; i < 40; ++i) {
        view.name = "users_view_" + std::to_string(i);
        catalog.tables.push_back(view);
      }
      catalog.tables.push_back(table);
      auto other = table;
      other.database = "archive";
      other.name = "users_history";
      catalog.tables.push_back(other);
      CompletionOptions opts;
      opts.maxCatalogEntries = 4;
      const auto input = std::string("ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE users");
      expect(completeSql(Dialect::MySQL, input, input.size(), &catalog,
                         {"app", "public", Dialect::MySQL}, opts),
             "users", CompletionKind::Table);
      expect(complete(Dialect::MySQL, "SELECT * FROM archive.us|", &catalog),
             "users_history", CompletionKind::Table);
      check(!find(complete(Dialect::MySQL, "SELECT * FROM us|", &catalog),
                  "users_history", CompletionKind::Table), "cross-database candidate leaked into unqualified lookup");
    }
    auto pg = Dialect::PostgreSQL, my = Dialect::MySQL, ora = Dialect::Oracle,
         ms = Dialect::SQLServer;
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
    CompletionOptions o;
    o.language.shouldStop = [] { return true; };
    r = completeSql(pg, "SELECT x", 8, &c, {}, o);
    check(r.items.empty() && !r.diagnostics.empty(), "cancellation ignored");
    std::cout << "PASS contextual completion: catalog, aliases, scopes, CTEs, "
                 "routines, templates, Unicode, opaque text\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL completion: " << e.what() << '\n';
    return 1;
  }
}
