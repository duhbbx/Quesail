#include "quesail/sql/compiler/compiler.hpp"
#include "completion_test_common.hpp"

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
