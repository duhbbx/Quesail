#include "compiler_test_common.hpp"

void mysqlPartitionLayouts() {
  constexpr auto dialect = Dialect::MySQL;
  const auto parsed = compile(dialect,
      "create table deliveries (account_id int, region varchar(8)) partition by list columns(account_id,region) "
      "(partition central values in ((1,'east'),(2,null)) comment='central list',partition other values in ((3,'west')));");
  success(*parsed);
  const auto &partition = *parsed->model.front().ddl->partition;
  CHECK(partition.method == PartitionMethod::List && partition.columnList);
  CHECK(partition.columns == (std::vector<std::string>{"account_id", "region"}));
  CHECK(partition.definitions[0].values.size() == 2);
  CHECK(partition.definitions[0].comment == std::optional<std::string>{"central list"});
  CHECK(dumpAST(*parsed).find("\"method\":\"list\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"columnList\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("\nPARTITION BY LIST COLUMNS (") != std::string::npos);
  success(*compile(dialect, formatted.sql));

  const auto composite = compile(dialect,
      "create table sales (id int, purchased date) partition by range (year(purchased)) "
      "subpartition by hash (to_days(purchased)) subpartitions 2 "
      "(partition p0 values less than (2025) (subpartition early, subpartition late), "
      "partition p1 values less than maxvalue (subpartition current_a, subpartition current_b));");
  success(*composite);
  const auto &layout = *composite->model.front().ddl->partition;
  CHECK(layout.subpartition && layout.subpartition->keyExpression && layout.subpartition->count == 2);
  CHECK(layout.definitions.back().subpartitions.front().name == "current_a");
  CHECK(dumpAST(*composite).find("\"subpartition\":{") != std::string::npos);
  CHECK(dumpModel(*composite).find("\"subpartitions\":[") != std::string::npos);
  const auto regenerated = generateSql(composite->model, dialect);
  CHECK(regenerated.ok());
  success(*compile(dialect, regenerated.sql));
  const auto compositeFormatted = formatSql(dialect, composite->source.text());
  CHECK(compositeFormatted.ok() && compositeFormatted.sql.find("\nSUBPARTITION BY HASH (") != std::string::npos);
  success(*compile(dialect, compositeFormatted.sql));

  const auto partitionedDml = compile(dialect,
      "ALTER TABLE log EXCHANGE PARTITION history WITH TABLE archive WITHOUT VALIDATION; "
      "UPDATE log PARTITION(history) AS history_row SET kind=0 WHERE history_row.id=1; "
      "SELECT * FROM log PARTITION (current, history);");
  success(*partitionedDml);
  const auto &exchange = *partitionedDml->model.front().ddl->partitionOperation;
  CHECK(exchange.kind == PartitionOperationKind::Exchange && exchange.validation == false);
  CHECK(exchange.exchangeTable == std::vector<std::string>{"archive"});
  const auto &update = partitionedDml->model.queries[partitionedDml->model.roots[1] - 1];
  CHECK(update.target && update.target->partitionSelection == std::vector<std::string>{"history"});
  const auto emitted = generateSql(partitionedDml->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(partitionedDml->model, Dialect::PostgreSQL).ok());
  const auto dmlFormatted = formatSql(dialect, partitionedDml->source.text());
  CHECK(dmlFormatted.ok() && dmlFormatted.sql.find("PARTITION (history)") != std::string::npos);
  success(*compile(dialect, dmlFormatted.sql));

  const auto scalarBounds = compile(dialect,
      "CREATE TABLE partition_bounds (id int) PARTITION BY LIST(id) "
      "(PARTITION p VALUES IN (-1, +2, -2 * 3 + 4, 9 DIV 2 + 3, 2 * (1 + 3)));");
  success(*scalarBounds);
  const auto emittedBounds = generateSql(scalarBounds->model, dialect);
  CHECK(emittedBounds.ok());
  success(*compile(dialect, emittedBounds.sql));
}

void postgresReturningRows() {
  constexpr auto dialect = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"id", ValueType::Integer, {}, true},
      {"label", ValueType::String, {}, true}, {"old", ValueType::String}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto parsed = compile(dialect,
      "insert into items(id,label) values (1,'one') returning with (new as current_row, old as previous_row) "
      "previous_row.id, current_row.id, row_to_json(previous_row.*), previous_row, old;",
      {}, &catalog, names);
  success(*parsed);
  const auto &q = parsed->model.front();
  CHECK(q.ext().postgresReturning && q.ext().postgresReturning->aliases.size() == 2);
  CHECK(q.ext().postgresReturning->aliases[0].version == DmlRowVersion::New);
  const auto &before = q.expressions.at(q.returning.at(0).expression);
  const auto &after = q.expressions.at(q.returning.at(1).expression);
  CHECK(before.binding && q.tables.at(before.binding->table).rowVersion == DmlRowVersion::Old);
  CHECK(after.binding && q.tables.at(after.binding->table).rowVersion == DmlRowVersion::New);
  CHECK(parsed->model.types.get(before.sqlType).nullability == Nullability::Nullable);
  CHECK(parsed->model.types.get(after.sqlType).nullability == Nullability::NotNull);
  CHECK(q.expressions.at(q.returning.at(3).expression).extraOrEmpty().rowBinding);
  CHECK(!q.expressions.at(q.returning.at(4).expression).extraOrEmpty().rowBinding);
  CHECK(dumpAST(*parsed).find("\"postgresReturning\":{") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"rowVersion\":\"old\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("RETURNING WITH (NEW AS") != std::string::npos);
  success(*compile(dialect, generated.sql, {}, &catalog, names));
  CHECK(!generateSql(parsed->model, Dialect::SQLServer).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("WITH (NEW AS") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));

  LanguageOptions older;
  older.postgresMajor = 17;
  CHECK(has(*compile(dialect, parsed->source.text(), older), DiagnosticCode::UnsupportedVersion));
  const std::string nativeMerge =
      "MERGE INTO items i USING staged s ON i.id=s.id WHEN NOT MATCHED BY SOURCE THEN DELETE RETURNING MERGE_ACTION();";
  success(*compile(dialect, nativeMerge, older));
  const auto oldOutput = compile(dialect, "UPDATE items SET label='x' RETURNING id;", older, &catalog, names);
  success(*oldOutput);
  CHECK(std::none_of(oldOutput->model.front().tables.begin(), oldOutput->model.front().tables.end(),
      [](const auto &table) { return table.rowVersion.has_value(); }));
  older.postgresMajor = 16;
  CHECK(has(*compile(dialect, nativeMerge, older), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "MERGE INTO items i USING staged s ON i.id=s.id WHEN MATCHED THEN DELETE;", older));
  older.postgresMajor = 14;
  CHECK(has(*compile(dialect, "MERGE INTO items i USING staged s ON i.id=s.id WHEN MATCHED THEN DELETE;", older),
            DiagnosticCode::UnsupportedVersion));
}

void sqliteJsonRowSources() {
  constexpr auto dialect = Dialect::SQLite;
  LanguageOptions options;
  options.describeQueryOutput = true;
  const std::string query =
      "WITH data AS (SELECT '[1,2]' AS payload) "
      "SELECT j.*, j.json, J.ROOT FROM json_tree(d.payload, '$') AS j, data AS d;";
  const auto checked = compile(dialect, query, options);
  success(*checked);
  const auto &root = checked->model.queries.at(checked->model.roots.front() - 1);
  CHECK(root.tables.front().sqliteJsonWalk->kind == SqliteJsonWalkKind::Tree);
  CHECK(checked->queryOutput && checked->queryOutput->columns.size() == 10);
  CHECK(checked->queryOutput->columns[0].name == "key" && checked->queryOutput->columns[7].name == "path");
  CHECK(checked->queryOutput->columns[8].name == "json");
  CHECK(root.tables.front().definition->columns[4].sqlType->bits == 64);
  CHECK(root.tables.front().definition->columns[8].hidden);
  const auto argument = root.tables.front().sqliteJsonWalk->arguments.front();
  CHECK(root.expressions.at(argument).binding->table == 1);
  const auto generated = generateSql(checked->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql, options));
  CHECK(!generateSql(checked->model, Dialect::PostgreSQL).ok());

  const auto assertArity = [&](const std::string &sql, std::size_t size) {
    const auto c = compile(dialect, sql, options);
    success(*c);
    CHECK(c->queryOutput && c->queryOutput->columns.size() == size);
  };
  const std::string data = "WITH d AS (SELECT '[1,2]' AS json) ";
  assertArity(data + "SELECT * FROM d NATURAL JOIN json_each(d.json) AS j;", 9);
  assertArity(data + "SELECT * FROM d JOIN json_each('[1,2]') AS j USING (json);", 9);
  assertArity(data + "SELECT * FROM json_each('[1,2]') AS j JOIN d USING (json);", 8);
  assertArity("WITH json_each AS (SELECT 1 AS k) SELECT * FROM JSON_EACH;", 1);
  assertArity("SELECT rowid, j._rowid_, j.oid FROM json_each('[1]') AS j;", 3);
  assertArity("SELECT rowid FROM json_each('[1]') AS j, (SELECT 99 AS rowid) AS other;", 1);
  CHECK(has(*compile(dialect, "SELECT rowid FROM json_each('[1]') j, json_each('[2]') k;"),
            DiagnosticCode::AmbiguousColumn));
  CHECK(has(*compile(dialect, "SELECT * FROM json_each('[1]') j JOIN (SELECT 1 AS rowid) k USING (rowid);"),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(dialect, data + "SELECT json FROM d, json_each(d.json) j;"),
            DiagnosticCode::AmbiguousColumn));
  CHECK(has(*compile(dialect, "SELECT * FROM json_tree('[1]', 'wrong');"), DiagnosticCode::InvalidQueryShape));
  success(*compile(dialect, "SELECT * FROM json_tree(NULL, 'wrong');"));
  success(*compile(dialect, "SELECT * FROM json_tree(X'5b315d');"));
  CHECK(!compile(dialect, "SELECT * FROM json_tree(X'1');")->syntaxValid);
  options.sqliteVersionNumber = 3050002;
  CHECK(has(*compile(dialect, "SELECT * FROM jsonb_each('[]');", options), DiagnosticCode::UnsupportedVersion));
  options.sqliteVersionNumber = 3054001;
  success(*compile(dialect, "SELECT * FROM jsonb_each('[]');", options));
  options.sqliteBinaryJsonWalk = false;
  CHECK(has(*compile(dialect, "SELECT * FROM jsonb_each('[]');", options), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "SELECT * FROM json_each('[]');", options));
}

void sqliteNativeJoinPrecedence() {
  constexpr auto dialect = Dialect::SQLite;
  MemoryCatalog catalog;
  catalog.tables.push_back({"db", "main", "a", {{"aa", ValueType::String}, {"id", ValueType::Integer}}});
  catalog.tables.push_back({"db", "main", "b", {{"bb", ValueType::String}, {"id", ValueType::Integer}}});
  catalog.tables.push_back({"db", "main", "c", {{"cc", ValueType::String}, {"id", ValueType::Integer}}});
  const NameResolutionContext names{"db", "main", dialect};
  const auto mixed = compile(dialect, "SELECT a.aa,b.bb,c.cc FROM a,b FULL JOIN c ON a.id=c.id;", {}, &catalog, names);
  success(*mixed);
  const auto &q = mixed->model.front();
  const auto &full = q.relations.at(q.from - 1);
  CHECK(full.join == JoinKind::Full && q.relations.at(full.left - 1).comma);
  const auto generated = generateSql(mixed->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql, {}, &catalog, names));

  const auto cross = compile(dialect, "SELECT a.aa,b.bb FROM a CROSS JOIN b ON a.id=b.id;", {}, &catalog, names);
  success(*cross);
  const auto &crossQuery = cross->model.front();
  CHECK(crossQuery.relations.at(crossQuery.from - 1).fixedOrder);
  CHECK(generateSql(cross->model, dialect).ok());
  CHECK(!generateSql(cross->model, Dialect::PostgreSQL).ok());

  const auto right = compile(dialect, "WITH joined AS (SELECT * FROM a RIGHT JOIN b USING(id)) SELECT id FROM joined;", {}, &catalog, names);
  success(*right);
  const auto &root = right->model.queries.at(right->model.roots.front() - 1);
  const auto &cols = root.ctes.front().definition->columns;
  CHECK(cols.size() == 3 && cols[0].name == "aa" && cols[1].name == "id" && cols[2].name == "bb");
  const auto direct = compile(dialect, "SELECT id FROM a RIGHT JOIN b USING(id);", {}, &catalog, names);
  success(*direct);
  const auto &id = projection(*direct);
  CHECK(id.binding && id.binding->table == 1);
}

void sqliteUpsertArms() {
  constexpr auto dialect = Dialect::SQLite;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "main", "contact", {{"id", ValueType::Integer},
      {"email", ValueType::String}, {"name", ValueType::String}}});
  const NameResolutionContext names{"app", "main", dialect};
  const auto parsed = compile(dialect,
      "insert into contact values(1, 'a', 'A') on conflict(id asc) do update set name=excluded.name "
      "on conflict(email collate nocase desc) do nothing on conflict do update set name=excluded.name returning id;",
      {}, &catalog, names);
  success(*parsed);
  const auto &q = parsed->model.front();
  CHECK(q.conflicts.size() == 3 && q.conflicts.back().targets.empty());
  CHECK(q.conflicts[0].targets[0].sort == ConflictSort::Ascending);
  CHECK(q.conflicts[1].targets[0].sort == ConflictSort::Descending);
  CHECK(q.conflicts[1].targets[0].collation == std::vector<std::string>{"nocase"});
  CHECK(q.conflicts[0].incomingTable && q.conflicts[0].incomingTable == q.conflicts[2].incomingTable);
  CHECK(!q.conflicts[1].incomingTable);
  for (const auto *arm : {&q.conflicts[0], &q.conflicts[2]}) {
    const auto &ref = q.expressions.at(arm->assignments.at(0).value);
    CHECK(ref.binding && ref.binding->table == arm->incomingTable);
  }
  CHECK(dumpAST(*parsed).find("\"conflicts\":[") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"targetModifiers\":[") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  const auto roundTrip = compile(dialect, generated.sql, {}, &catalog, names);
  success(*roundTrip);
  CHECK(roundTrip->model.front().conflicts.size() == 3);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("\nON CONFLICT") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
}

void sqlServerTableFunctions() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs", {{"payload", ValueType::String}}});
  const NameResolutionContext names{"app", "dbo", dialect};
  const auto parsed = compile(dialect,
      "select j.id,j.subdoc from docs d outer apply openjson(d.payload) "
      "with (id int N'$.id', subdoc nvarchar(max) '$.details' as json) j;", {}, &catalog, names);
  success(*parsed);
  const auto &query = parsed->model.front();
  const auto &source = query.tables.at(1);
  CHECK(source.sqlServerFunction->kind == SqlServerRowFunction::OpenJson);
  CHECK(source.sqlServerFunction->columns.at(1).asJson);
  CHECK(source.sqlServerFunction->argumentTables == std::vector<std::size_t>{0});
  const auto &binding = query.expressions.at(source.sqlServerFunction->arguments.front()).binding;
  CHECK(binding && binding->table == 0);
  CHECK(query.relations.at(query.from - 1).join == JoinKind::Left);
  const auto &idType = parsed->model.types.get(projection(*parsed).sqlType);
  CHECK(idType.bits == 32);
  CHECK(idType.nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"tableFunction\":{\"kind\":\"OPENJSON\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"asJson\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("OUTER APPLY OPENJSON") != std::string::npos);
  CHECK(generated.sql.find("N'$.id'") != std::string::npos);
  success(*compile(dialect, generated.sql, {}, &catalog, names));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  success(*compile(dialect, formatted.sql, {}, &catalog, names));

  const auto defaults = compile(dialect,
      "SELECT j.[key], j.value, j.type FROM OPENJSON(N'{\"a\":null}') j;");
  success(*defaults);
  const auto &key = defaults->model.types.get(projection(*defaults).sqlType);
  const auto &value = defaults->model.types.get(projection(*defaults, 1).sqlType);
  CHECK(key.family == TypeFamily::VarCharacter && key.length == 4000 && key.nationalCharacter == true);
  CHECK(value.family == TypeFamily::VarCharacter && value.flavor == "max" && value.nationalCharacter == true);
  CHECK(defaults->model.types.get(projection(*defaults, 2).sqlType).bits == 32);
  const auto split = compile(dialect,
      "SELECT s.value, s.ordinal FROM STRING_SPLIT(CAST('a,b' AS varchar(12)), N',', 1) s;");
  success(*split);
  const auto &part = split->model.types.get(projection(*split).sqlType);
  CHECK(part.family == TypeFamily::VarCharacter && part.nationalCharacter == true && part.length == 12);
  CHECK(split->model.types.get(projection(*split, 1).sqlType).bits == 64);
}

void sqlServerSerializedOutput() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string input =
      "select (select 1 as id, N'active' as [row.status] for json path, root(N'任务'), include_null_values) as payload, "
      "(select 1 as id for xml path(''), type, elements xsinil) as xml_payload;";
  const auto parsed = compile(dialect, input);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &document = q.expressions.at(q.projections.at(0).expression);
  const auto &json = parsed->model.queries.at(document.query - 1).ext().sqlServerOutput;
  CHECK(json && json->mode == SqlServerOutputMode::JsonPath && json->root && json->includeNullValues);
  const auto &jsonType = parsed->model.types.get(document.sqlType);
  CHECK(jsonType.family == TypeFamily::VarCharacter && jsonType.nationalCharacter == true && jsonType.flavor == "max");
  const auto &xml = q.expressions.at(q.projections.at(1).expression);
  CHECK(parsed->model.types.get(xml.sqlType).opaqueName == std::vector<std::string>{"xml"});
  CHECK(dumpAST(*parsed).find("\"mode\":\"JSON PATH\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"typedXml\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("ROOT(N'任务')") != std::string::npos);
  CHECK(generated.sql.find("FOR XML PATH('')") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.sql.find("FOR JSON PATH") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}

void mysql() {
  auto c =
      compile(Dialect::MySQL, "SELECT `x`, \"a\", 'b\\n' FROM `t` LIMIT 4, 10");
  success(*c);
  CHECK(projection(*c).name[0] == "x");
  CHECK(projection(*c, 1).kind == ExprKind::String);
  CHECK(projection(*c, 2).value == "b\n");
  const auto &m = c->model[0];
  CHECK(m.expressions[m.limit].value == "10");
  CHECK(m.expressions[m.offset].value == "4");
  auto logical = compile(Dialect::MySQL, "SELECT a || b && c FROM t");
  success(*logical);
  CHECK(projection(*logical).value == "OR");
  LanguageOptions options;
  options.mysqlAnsiQuotes = true;
  options.mysqlPipesAsConcat = true;
  options.mysqlNoBackslashEscapes = true;
  auto modes =
      compile(Dialect::MySQL, "SELECT \"x\" || 'b\\n' FROM t", options);
  success(*modes);
  CHECK(projection(*modes).value == "CONCAT");
  CHECK(modes->model[0].expressions[2].value == "b\\n");
  auto unaryConcat = compile(Dialect::MySQL, "SELECT -a || b FROM t", options);
  success(*unaryConcat);
  CHECK(projection(*unaryConcat).value == "CONCAT");
  auto between = compile(Dialect::MySQL, "SELECT a BETWEEN 1 AND b=3 FROM t");
  success(*between);
  CHECK(projection(*between).value == "=");
  CHECK(between->model[0].expressions[projection(*between).operands[0]].kind ==
        ExprKind::Between);
  auto nullSafe = compile(Dialect::MySQL, "SELECT a <=> ? FROM t");
  success(*nullSafe);
  CHECK(projection(*nullSafe).value == "NULL_SAFE_EQUAL");
  CHECK(
      !compile(Dialect::MySQL, "SELECT * FROM a FULL JOIN b ON a.x=b.x")->ok());
  success(*compile(Dialect::MySQL, "SELECT 2--1"));
  success(*compile(Dialect::MySQL, "SELECT 1 # trailing comment"));
}

void postgres() {
  auto c = compile(
      Dialect::PostgreSQL,
      "SELECT MiXeD, \"MiXeD\", $tag$a'b$tag$, E'a\\n', x::numeric(10,2) FROM "
      "Public.Items WHERE x ILIKE $1 LIMIT ALL OFFSET 2");
  success(*c);
  CHECK(projection(*c).name[0] == "mixed");
  CHECK(projection(*c, 1).name[0] == "MiXeD");
  CHECK(projection(*c, 2).value == "a'b");
  CHECK(projection(*c, 3).value == "a\n");
  CHECK(projection(*c, 4).kind == ExprKind::Cast);
  CHECK(c->model[0].limit == 0);
  CHECK(c->model[0].offset != 0);
  CHECK(c->model[0].tables[0].name[0] == "public");
  success(
      *compile(Dialect::PostgreSQL, "SELECT 1 /* outer /* nested */ done */"));
  CHECK(!compile(Dialect::PostgreSQL, "SELECT `x`")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "SELECT $0")->ok());
  const auto escaped = compile(Dialect::PostgreSQL,
      R"(SELECT E'\141\x62\u4E2D\U0001F642\uD83D\uDE00', E'\xC3\xA9', E'\x\8';)");
  success(*escaped);
  CHECK(projection(*escaped).value == "ab中🙂😀");
  CHECK(projection(*escaped, 1).value == "é");
  CHECK(projection(*escaped, 2).value == "x8");
  const auto continued = compile(Dialect::PostgreSQL,
      "SELECT E'a' -- continuation\n '\\n'\r 'b', 'x'\n '\\n';");
  success(*continued);
  CHECK(projection(*continued).value == "a\nb");
  CHECK(projection(*continued, 1).value == "x\\n");
  for (const auto *bad : {
         R"(SELECT E'\uD83D';)", R"(SELECT E'\U00110000';)", R"(SELECT E'\xFF';)",
         R"(SELECT E'\0';)", R"(SELECT 'one' 'two';)", "SELECT 'one' /* split */\n 'two';"})
    CHECK(!compile(Dialect::PostgreSQL, bad)->ok());
  auto concat = compile(Dialect::PostgreSQL, "SELECT a||b+c FROM t");
  success(*concat);
  CHECK(projection(*concat).value == "CONCAT");
  CHECK(concat->model[0].expressions[projection(*concat).operands[1]].value ==
        "+");
  auto between =
      compile(Dialect::PostgreSQL, "SELECT a BETWEEN 1 AND b=3 FROM t");
  success(*between);
  CHECK(projection(*between).value == "=");
}

void oracle() {
  auto c =
      compile(Dialect::Oracle,
              "SELECT mixed, \"mixed\", q'[it's ok]', :name FROM app.items i "
              "ORDER BY i.id NULLS LAST OFFSET 2 ROWS FETCH NEXT 5 ROWS ONLY");
  success(*c);
  CHECK(projection(*c).name[0] == "MIXED");
  CHECK(projection(*c, 1).name[0] == "mixed");
  CHECK(projection(*c, 2).value == "it's ok");
  CHECK(projection(*c, 3).kind == ExprKind::Parameter);
  CHECK(c->model[0].expressions[c->model[0].limit].value == "5");
  CHECK(!compile(Dialect::Oracle, "SELECT x FROM t AS a")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT x FROM t LIMIT 2")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT 1")->ok());
  success(
      *compile(Dialect::Oracle, "SELECT x AS a FROM t FETCH FIRST ROW ONLY"));
}

void sqlserver() {
  auto c = compile(Dialect::SQLServer,
                   "SELECT TOP (10) [a]]b], N'你好', @id FROM [dbo].[items]");
  success(*c);
  CHECK(projection(*c).name[0] == "a]b");
  CHECK(projection(*c, 1).value == "你好");
  CHECK(c->model[0].expressions[c->model[0].limit].value == "10");
  success(*compile(
      Dialect::SQLServer,
      "SELECT id FROM t ORDER BY id OFFSET 2 ROWS FETCH NEXT 3 ROWS ONLY"));
  CHECK(!compile(Dialect::SQLServer, "SELECT id FROM t OFFSET 2 ROWS")->ok());
  success(*compile(Dialect::SQLServer, "SELECT TOP 10 PERCENT id FROM t"));
  CHECK(!compile(Dialect::SQLServer,
                 "SELECT TOP 10 id FROM t ORDER BY id OFFSET 2 ROWS")
             ->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT TOP @n id FROM t")->ok());
  CHECK(
      !compile(Dialect::SQLServer,
               "SELECT id FROM t ORDER BY id OFFSET 0 ROWS FETCH NEXT ROW ONLY")
           ->ok());
  success(*compile(Dialect::SQLServer, "SELECT TOP (@n) id FROM t"));
}

void sqlite() {
  auto c =
      compile(Dialect::SQLite,
              "SELECT [name], ?1, :p, @p, $p FROM main.items LIMIT 3 OFFSET 4");
  success(*c);
  CHECK(projection(*c, 1).value == "?1");
  CHECK(projection(*c, 4).value == "$p");
  auto concat = compile(Dialect::SQLite, "SELECT 'a'||'b'+'c'");
  success(*concat);
  CHECK(projection(*concat).value == "+");
  auto unary = compile(Dialect::SQLite, "SELECT -a||b FROM t");
  success(*unary);
  CHECK(projection(*unary).value == "CONCAT");
  CHECK(!compile(Dialect::SQLite, "SELECT [a]]b] FROM t")->ok());
}

void scopes() {
  MemoryCatalog cat;
  cat.tables = {{"demo",
                 "public",
                 "items",
                 {{"id", ValueType::Integer}, {"title", ValueType::String}}},
                {"demo", "public", "other", {{"id", ValueType::Integer}}}};
  auto c = compile(Dialect::PostgreSQL,
                   "SELECT i.id, i.title AS label FROM items i LEFT JOIN other "
                   "o ON i.id=o.id "
                   "WHERE o.id IS NOT NULL ORDER BY label",
                   {}, &cat, {"demo", "public"});
  success(*c);
  CHECK(c->model[0].catalogChecked);
  CHECK(projection(*c).binding.has_value());
  CHECK(projection(*c).binding->table == 0);
  CHECK(projection(*c, 1).type == ValueType::String);
  CHECK(c->model[0].tables[1].join == JoinKind::Left);
  auto ambiguous = compile(Dialect::PostgreSQL,
                           "SELECT id FROM items i JOIN other o ON i.id=o.id",
                           {}, &cat, {"demo", "public"});
  CHECK(has(*ambiguous, DiagnosticCode::AmbiguousColumn));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT missing FROM items", {}, &cat,
                     {"demo", "public"}),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT id FROM absent", {}, &cat,
                     {"demo", "public"}),
            DiagnosticCode::UnknownTable));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT 1 FROM items i JOIN other i ON 1=1"),
            DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT items.id FROM items i"),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT i.id FROM items i JOIN other o ON "
                     "z.id=o.id JOIN items z ON z.id=i.id"),
            DiagnosticCode::UnknownColumn));
  auto unchecked =
      compile(Dialect::PostgreSQL, "SELECT missing FROM unknown_table");
  success(*unchecked);
  CHECK(!projection(*unchecked).binding);
  CHECK(!unchecked->model[0].catalogChecked);
  MemoryCatalog mysqlCat;
  mysqlCat.tables = {{"shop", "", "items", {{"id", ValueType::Integer}}}};
  success(*compile(Dialect::MySQL, "SELECT id FROM shop.items", {}, &mysqlCat));
  MemoryCatalog starCat;
  starCat.tables = {{"", "", "items", {{"*", ValueType::Integer}}}};
  auto literalStar = compile(Dialect::PostgreSQL,
                             "SELECT \"*\", items.* FROM items", {}, &starCat);
  success(*literalStar);
  CHECK(projection(*literalStar).kind == ExprKind::Name);
  CHECK(projection(*literalStar).binding.has_value());
  CHECK(projection(*literalStar, 1).kind == ExprKind::Star);
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT invalid.* FROM items"),
            DiagnosticCode::UnknownColumn));
}

void sourceAndRecovery() {
  auto c = compile(Dialect::PostgreSQL,
                   "-- first\r\nSELECT '中文' /* keep */;\rSELECT 2");
  success(*c);
  CHECK(c->source.position(10).line == 2);
  CHECK(c->source.position(10).byteColumn == 1);
  CHECK(c->model.roots.size() == 2);
  CHECK(c->tokens[0].kind == TokenKind::Comment);
  auto token = c->tokens[2];
  CHECK(c->source.slice(token.range) == "'中文'");
  auto bad =
      compile(Dialect::MySQL, "SELECT ; SELECT 2; CREATE TABLE ; SELECT 3;");
  CHECK(!bad->syntaxValid);
  CHECK(bad->cstRoot && bad->cstRoot->hasErrors &&
        bad->cstRoot->toText() == "SELECT ; SELECT 2; CREATE TABLE ; SELECT 3;");
  CHECK(bad->model.empty());
  CHECK(bad->diagnostics.size() == 2);
  CHECK(!compile(Dialect::MySQL, "SELECT 1 /*!80000 + 2 */")->ok());
  CHECK(!compile(Dialect::Oracle, "SELECT /*+ INDEX(t) */ 1 FROM t")->ok());
  CHECK(!compile(Dialect::MySQL, "SELECT 'unterminated")->ok());
  CHECK(has(
      *compile(Dialect::PostgreSQL, std::string("SELECT '") + char(0xff) + "'"),
      DiagnosticCode::InvalidEncoding));
  CHECK(has(*compile(Dialect::MySQL, std::string("SELECT 1\0;", 10)),
            DiagnosticCode::InvalidEncoding));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x OVER() FROM t")->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT * FROM (SELECT 1)"));
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::PostgreSQL, Dialect::SQLite}) {
    const std::string source = "WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL "
                               "SELECT n + 1 FROM seq WHERE n < 6) SELECT n FROM seq;";
    auto compiled = compile(dialect, source);
    success(*compiled);
    const auto &root = compiled->model.front();
    CHECK(root.recursiveWith && root.ctes.size() == 1);
    const auto &cte = compiled->model.at(root.ctes.front().query - 1);
    CHECK(cte.setOperation && cte.setOperation->recursive && cte.setOperation->all);
    const auto &member = compiled->model.at(cte.setOperation->right - 1);
    CHECK(member.tables.size() == 1 && member.tables.front().workingTableOf == cte.id);
    CHECK(member.tables.front().query == cte.setOperation->left);
    CHECK(compiled->model.types.get(projection(*compiled).sqlType).family == TypeFamily::Integer);
    const auto emitted = generateSql(compiled->model, dialect);
    CHECK(emitted.ok() && emitted.sql.find("WITH RECURSIVE") != std::string::npos);
    success(*compile(dialect, emitted.sql));
  }
  for (const auto dialect : {Dialect::SQLServer, Dialect::Oracle, Dialect::SQLite}) {
    const std::string source = std::string("WITH seq(n) AS (SELECT 1") +
        (dialect == Dialect::Oracle ? " FROM dual" : "") +
        " UNION ALL SELECT s.n+1 FROM seq s WHERE s.n < 6) SELECT n FROM seq;";
    MemoryCatalog catalog;
    auto compiled = compile(dialect, source, {}, &catalog);
    success(*compiled);
    const auto &root = compiled->model.front();
    CHECK(!root.recursiveWith && root.ctes.size() == 1);
    const auto &cte = compiled->model.at(root.ctes.front().query - 1);
    CHECK(cte.setOperation && cte.setOperation->recursive);
    const auto &member = compiled->model.at(cte.setOperation->right - 1);
    CHECK(member.tables.size() == 1 && member.tables.front().workingTableOf == cte.id);
    CHECK(member.tables.front().query == cte.setOperation->left);
    const auto emitted = generateSql(compiled->model, dialect);
    CHECK(emitted.ok() && emitted.sql.find("WITH RECURSIVE") == std::string::npos);
    success(*compile(dialect, emitted.sql, {}, &catalog));
  }
  auto nonrecursive = compile(Dialect::PostgreSQL, "WITH RECURSIVE t(n) AS (SELECT 1) SELECT n FROM t;");
  success(*nonrecursive);
  CHECK(nonrecursive->model.front().recursiveWith);
  CHECK(!nonrecursive->model.at(nonrecursive->model.front().ctes.front().query - 1).setOperation);
  for (auto sql : {
           "WITH RECURSIVE t(n) AS (SELECT n FROM t UNION ALL SELECT 1) SELECT n FROM t;",
           "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT n FROM (SELECT n FROM t) x) SELECT n FROM t;",
           "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT a.n FROM t a JOIN t b ON a.n=b.n) SELECT n FROM t;",
           "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT SUM(n) FROM t) SELECT n FROM t;"}) {
    auto rejected = compile(Dialect::PostgreSQL, sql);
    CHECK(rejected->syntaxValid && has(*rejected, DiagnosticCode::UnsupportedSyntax));
  }
  auto wrongArity = compile(Dialect::PostgreSQL,
      "WITH RECURSIVE t(n) AS (SELECT 1 UNION ALL SELECT n, n FROM t) SELECT n FROM t;");
  CHECK(wrongArity->syntaxValid && has(*wrongArity, DiagnosticCode::InvalidQueryShape));
  for (auto sql : {"SELECT * + 1 FROM t", "SELECT * AS x FROM t",
                   "SELECT x FROM t WHERE *", "SELECT x FROM t ORDER BY *",
                   "SELECT COUNT(*, 1) FROM t"})
    CHECK(!compile(Dialect::PostgreSQL, sql)->ok());
  success(*compile(Dialect::PostgreSQL,
                   "SELECT COUNT(*), CAST(price AS numeric(10,2)) FROM items "
                   "WHERE id NOT IN (1,2) "
                   "GROUP BY price HAVING COUNT(*) > 1 ORDER BY price"));
}

void limits() {
  LanguageOptions options;
  options.limits.sourceBytes = 8;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 10", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.tokens = 2;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 1+2", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.nodes = 2;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 1+2", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.nesting = 4;
  CHECK(has(*compile(Dialect::MySQL, "SELECT (((((1)))))", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.statements = 1;
  CHECK(has(*compile(Dialect::MySQL, "SELECT 1; SELECT 2", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.diagnostics = 1;
  CHECK(compile(Dialect::MySQL, "SELECT ;SELECT ;SELECT ;", options)
            ->diagnostics.size() == 1);
  std::string flat = "SELECT 1";
  for (int i = 0; i < 10000; ++i)
    flat += "+1";
  success(*compile(Dialect::PostgreSQL, flat));
}

void ownershipAndParallelism() {
  ModelSelect retained;
  {
    auto c = compile(
        Dialect::Oracle,
        "SELECT x AS label FROM items OFFSET 2 ROWS FETCH NEXT 3 ROWS ONLY");
    success(*c);
    retained = c->model[0];
  }
  CHECK(retained.tables[0].name[0] == "ITEMS");
  CHECK(retained.projections[0].alias == "LABEL");
  std::vector<std::future<bool>> jobs;
  for (int i = 0; i < 16; ++i)
    jobs.push_back(std::async(std::launch::async, [i] {
      auto c = compile(i % 2 ? Dialect::Oracle : Dialect::PostgreSQL,
                       "SELECT Mixed FROM Items");
      return c->ok() && projection(*c).name[0] == (i % 2 ? "MIXED" : "mixed");
    }));
  for (auto &job : jobs)
    CHECK(job.get());
  auto dump = compile(Dialect::MySQL, "SELECT 'a\\0b', 'x\"y'");
  success(*dump);
  CHECK(dumpAST(*dump).find("\\u0000") != std::string::npos);
  CHECK(dumpModel(*dump).find("\"queries\"") != std::string::npos);
}

void nestedQueriesAndCases() {
  for (auto d :
       {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLite,
        Dialect::SQLServer, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    auto c = compile(
        d,
        "WITH q AS (SELECT id FROM items) SELECT CASE WHEN q.id > 0 THEN 'yes' "
        "ELSE 'no' END, COUNT(DISTINCT q.id) FROM q GROUP BY q.id");
    success(*c);
    CHECK(c->model.roots.size() == 1);
    CHECK(c->model.size() == 2);
    CHECK(projection(*c).kind == ExprKind::Case);
    CHECK(projection(*c, 1).distinct);
    CHECK(c->model[0].tables[0].query == c->model[0].ctes[0].query);
  }
  auto implicit = compile(
      Dialect::PostgreSQL,
      "SELECT CASE x WHEN 1 THEN 'one' WHEN 2 THEN 'two' END FROM items");
  success(*implicit);
  CHECK(projection(*implicit).value == "simple");
  CHECK(implicit->model[0]
            .expressions[projection(*implicit).operands.back()]
            .kind == ExprKind::Null);
  CHECK(dumpAST(*implicit).find("\"implicitCaseElse\":true") != std::string::npos);
  CHECK(!compile(Dialect::PostgreSQL, "SELECT CASE WHEN 1 THEN END")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "SELECT COUNT(DISTINCT *) FROM items")
             ->ok());
  auto derived =
      compile(Dialect::PostgreSQL, "SELECT d.id FROM (SELECT 1 AS id) d");
  success(*derived);
  CHECK(projection(*derived).binding.has_value());
  CHECK(projection(*derived).type == ValueType::Integer);
  auto chained = compile(
      Dialect::PostgreSQL,
      "WITH a(n) AS (SELECT 1), b AS (SELECT n FROM a) SELECT b.n FROM b");
  success(*chained);
  CHECK(projection(*chained).binding.has_value());
  CHECK(chained->model.size() == 3);
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "WITH a(x,y) AS (SELECT 1) SELECT x FROM a"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "WITH a AS (SELECT 1), a AS (SELECT 2) SELECT * FROM a"),
            DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT (SELECT 1,2)"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT 1 IN (SELECT 1,2)"),
            DiagnosticCode::InvalidQueryShape));
  success(*compile(Dialect::PostgreSQL, "SELECT EXISTS (SELECT 1,2)"));
  auto partialStar = compile(
      Dialect::PostgreSQL, "SELECT q.id FROM (SELECT * FROM unknown_table) q");
  success(*partialStar);
  CHECK(!projection(*partialStar).binding);
}

void correlatedScopeAndOwnership() {
  MemoryCatalog catalog;
  catalog.tables = {
      {"demo",
       "public",
       "items",
       {{"id", ValueType::Integer}, {"title", ValueType::String}}},
      {"demo", "public", "other", {{"id", ValueType::Integer}}}};
  auto c = compile(Dialect::PostgreSQL,
                   "SELECT i.id, (SELECT o.id FROM other o WHERE o.id=i.id) AS "
                   "related FROM items i",
                   {}, &catalog, {"demo", "public"});
  success(*c);
  CHECK(c->model.size() == 2);
  CHECK(c->model.roots[0] == 1);
  const auto child = projection(*c, 1).query;
  CHECK(child != 0);
  const auto &inner = c->model[child - 1];
  CHECK(inner.scope.parent == c->model[0].id);
  bool correlated = false;
  for (const auto &e : inner.expressions)
    if (e.binding && e.binding->scope == 1)
      correlated = true;
  CHECK(correlated);
  auto fallback = compile(Dialect::PostgreSQL,
                          "SELECT (SELECT title FROM other o) FROM items i", {},
                          &catalog, {"demo", "public"});
  success(*fallback);
  const auto &expr =
      fallback->model[1]
          .expressions[fallback->model[1].projections[0].expression];
  CHECK(expr.binding->scope == 1);
  auto shadow = compile(Dialect::PostgreSQL,
                        "SELECT (SELECT x.title FROM other x) FROM items x", {},
                        &catalog, {"demo", "public"});
  CHECK(has(*shadow, DiagnosticCode::UnknownColumn));
  auto illegalLateral =
      compile(Dialect::PostgreSQL,
              "SELECT d.id FROM items i JOIN (SELECT i.id) d ON d.id=i.id", {},
              &catalog, {"demo", "public"});
  CHECK(has(*illegalLateral, DiagnosticCode::UnknownColumn));
  auto forward = compile(Dialect::PostgreSQL,
                         "SELECT i.id FROM items i JOIN other o ON "
                         "EXISTS(SELECT z.id) JOIN items z ON z.id=i.id",
                         {}, &catalog, {"demo", "public"});
  CHECK(has(*forward, DiagnosticCode::UnknownColumn));
  ModelProgram retained = c->model;
  c.reset();
  CHECK(retained.queries[child - 1].scope.parent == 1);
  CHECK(retained.queries[child - 1].tables[0].name.back() == "other");
  std::string many = "WITH ";
  for (int i = 0; i < 180; ++i) {
    if (i)
      many += ",";
    many += "q" + std::to_string(i) + " AS (SELECT 1 AS n)";
  }
  many += " SELECT n FROM q179";
  auto arena = compile(Dialect::PostgreSQL, many);
  success(*arena);
  CHECK(arena->model.size() == 181);
  CHECK(projection(*arena).binding.has_value());

  // A nested WITH recurses through the statement dispatcher. Each level
  // contributes a query to the model and consumes the same nesting budget.
  std::string nestedWith = "SELECT 1 AS n";
  for (int i = 0; i < 8; ++i) {
    const auto name = "cte_" + std::to_string(i);
    nestedWith = "WITH " + name + " AS (" + nestedWith + ") SELECT n FROM " + name;
  }
  auto nested = compile(Dialect::PostgreSQL, nestedWith);
  success(*nested);
  CHECK(nested->model.size() == 9);
  CHECK(projection(*nested).binding.has_value());
#if defined(__APPLE__) || (defined(__linux__) && defined(_GNU_SOURCE)) || defined(_WIN32)
  // Near the syntax limit the query may fit the parser stack but exhaust
  // the lowering stack. Never publish a partially filled model in that case.
  auto nearLimit = nestedWith;
  for (int i = 8; i < 126; ++i) {
    const auto name = "cte_" + std::to_string(i);
    nearLimit = "WITH " + name + " AS (" + nearLimit + ") SELECT n FROM " + name;
  }
  auto guarded = compile(Dialect::PostgreSQL, nearLimit);
  if (guarded->ok()) {
    CHECK(guarded->model.size() == 127);
    CHECK(projection(*guarded).binding.has_value());
  } else {
    CHECK(has(*guarded, DiagnosticCode::ResourceLimit));
    CHECK(guarded->model.empty());
  }
#endif
  LanguageOptions options;
  options.limits.nesting = 4;
  for (const auto &sql : {nestedWith, std::string("SELECT 1 UNION ALL (SELECT 2 UNION ALL "
                                                 "(SELECT 3 UNION ALL (SELECT 4 UNION ALL (SELECT 5))))")}) {
    auto limited = compile(Dialect::PostgreSQL, sql, options);
    CHECK(has(*limited, DiagnosticCode::ResourceLimit));
    CHECK(limited->model.empty());
  }
  options.limits.nesting = 12;
  std::string deep = "1";
  for (int i = 0; i < 20; ++i)
    deep = "(SELECT " + deep + ")";
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT " + deep, options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.shouldStop = [] { return true; };
  auto stopped = compile(Dialect::PostgreSQL, "SELECT 1", options);
  CHECK(has(*stopped, DiagnosticCode::Stopped));
  CHECK(stopped->model.empty());
}

void inferredShapeBudgets() {
  std::string sql = "WITH q0 AS (SELECT 1 AS n)";
  for (int i = 1; i < 30; ++i)
    sql += ",q" + std::to_string(i) + " AS (SELECT p.*,p.* FROM q" +
           std::to_string(i - 1) + " p)";
  sql += " SELECT * FROM q29";
  auto bounded = compile(Dialect::PostgreSQL, sql);
  CHECK(has(*bounded, DiagnosticCode::ResourceLimit));
  CHECK(bounded->model.empty());
  LanguageOptions options;
  options.limits.queries = 2;
  CHECK(has(
      *compile(Dialect::PostgreSQL,
               "WITH a AS(SELECT 1 AS n),b AS(SELECT n FROM a) SELECT n FROM b",
               options),
      DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.columnsPerQuery = 1;
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT d.a FROM (SELECT 1 AS a,2 AS b) d", options),
            DiagnosticCode::ResourceLimit));
  options = {};
  options.limits.inferredColumns = 0;
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "WITH a AS (SELECT 1 AS n) SELECT n FROM a", options),
            DiagnosticCode::ResourceLimit));
}

void dmlStatementsAndOwnership() {
  for (auto d :
       {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLite,
        Dialect::SQLServer, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    for (auto sql :
         {"INSERT INTO items(id,title) VALUES(1,'one')",
          "INSERT INTO items(id) SELECT id FROM other WHERE id IN(SELECT id "
          "FROM third)",
          "UPDATE items SET title='new', id=id+1 WHERE EXISTS(SELECT 1 FROM "
          "other WHERE other.id=items.id)",
          "DELETE FROM items WHERE id=(SELECT max(id) FROM other)"}) {
      auto c = compile(d, sql);
      success(*c);
      CHECK(c->model.roots.size() == 1);
      CHECK(c->model[0].target.has_value());
      CHECK(c->model[0].kind != StatementKind::Select);
      CHECK(!dumpAST(*c).empty());
      CHECK(dumpModel(*c).find("target") != std::string::npos);
    }
  }
  auto c = compile(Dialect::PostgreSQL,
                   "WITH q AS(SELECT id FROM other) INSERT INTO items(id) "
                   "SELECT id FROM q RETURNING id");
  success(*c);
  CHECK(c->model[0].kind == StatementKind::Insert);
  CHECK(c->model[0].source != 0);
  CHECK(c->model[0].returning.size() == 1);
  CHECK(c->model[c->model[0].source - 1].tables[0].query != 0);
  auto m = c->model;
  c.reset();
  CHECK(m[0].target->name.back() == "items");
  CHECK(m[m[0].source - 1].tables[0].name.back() == "q");
  auto many =
      compile(Dialect::SQLite, "INSERT INTO items VALUES(1,2),(3,4);UPDATE "
                               "items SET id=2;DELETE FROM items;SELECT 3");
  success(*many);
  CHECK(many->model.roots.size() == 4);
  CHECK(many->model[0].rows.size() == 2);
  CHECK(many->model[1].assignments.size() == 1);
  CHECK(many->model[2].kind == StatementKind::Delete);
}

void dmlDialectExtensions() {
  {
    const auto source=R"(SELECT j.ord,j.val,j.item FROM (SELECT '[{"a":1}]' AS doc) AS src
       LEFT JOIN JSON_TABLE(src.doc, '$[*]' COLUMNS(
         ord FOR ORDINALITY, val INT PATH '$.a' DEFAULT '0' ON EMPTY,
         NESTED PATH '$.items[*]' COLUMNS(item DECIMAL(10,2) PATH '$')
       )) j ON j.val=1;)";
    const auto compiled=compile(Dialect::MySQL,source);
    success(*compiled);
    const auto &query=compiled->model.front();
    CHECK(query.tables.size()==2 && query.tables[1].jsonTable);
    CHECK(query.tables[1].jsonTable->documentTables==std::vector<std::size_t>{0});
    CHECK(query.tables[1].definition->columns.size()==3);
    CHECK(compiled->model.types.get(projection(*compiled).sqlType).unsignedInteger==true);
    CHECK(compiled->model.types.get(projection(*compiled,2).sqlType).precision==10);
    CHECK(query.relations.back().implicitLateral && query.relations.back().condition);
    CHECK(dumpModel(*compiled).find("\"implicitLateral\":true")!=std::string::npos);
    const auto canonical=generateSql(compiled->model,Dialect::MySQL);
    CHECK(canonical.ok() && canonical.sql.find("NESTED PATH")!=std::string::npos);
    success(*compile(Dialect::MySQL,canonical.sql));
    CHECK(has(*compile(Dialect::MySQL,
        R"(SELECT j.val FROM a CROSS JOIN JSON_TABLE(future.doc, '$[*]' COLUMNS(val INT PATH '$')) j
           JOIN b future ON 1=1;)"),DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(Dialect::MySQL,
        R"(SELECT j.x FROM JSON_TABLE('[]', '$[*]' COLUMNS(x INT PATH '$', NESTED PATH '$' COLUMNS(X INT PATH '$'))) j;)"),
        DiagnosticCode::DuplicateAlias));
    CHECK(!compile(Dialect::MySQL,"SELECT * FROM JSON_TABLE('[]','$' COLUMNS(ord FOR ORDINALITY));")->ok());
  }
  const auto control = compile(Dialect::MySQL, "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY;");
  success(*control);
  CHECK(control->model.front().kind == StatementKind::Transaction);
  CHECK(control->model.front().transaction && control->model.front().transaction->consistentSnapshot);
  CHECK(control->model.front().transaction->access == TransactionAccess::ReadOnly);
  CHECK(control->model.front().transactionEffect == TransactionEffect::ExplicitControl);
  for (const auto source : {"START TRANSACTION READ ONLY, READ WRITE;",
                            "START TRANSACTION WITH CONSISTENT SNAPSHOT,;",
                            "COMMIT AND RELEASE;", "SAVEPOINT;"})
    CHECK(!compile(Dialect::MySQL,source)->ok());
  CHECK(!compile(Dialect::SQLServer,"RELEASE SAVEPOINT s;")->ok());
  for (auto d : {Dialect::MySQL, Dialect::MariaDB, Dialect::OceanBase}) {
    for (auto sql :
         {"INSERT IGNORE INTO items(id,title) VALUES(1,DEFAULT),(2,'two') ON "
          "DUPLICATE KEY UPDATE title=VALUES(title)",
          "INSERT items SET id=1,title=DEFAULT",
          "UPDATE items i JOIN other o ON i.id=o.id SET i.title=o.title WHERE "
          "o.id>0",
          "UPDATE items SET id=3 ORDER BY id DESC LIMIT 1",
          "DELETE i FROM items i JOIN other o ON i.id=o.id WHERE i.id=1",
          "DELETE FROM items USING items JOIN other ON items.id=other.id",
          "DELETE FROM items ORDER BY id LIMIT 1",
          "INSERT INTO items () VALUES ()",
          "INSERT INTO items () SELECT 3, 'three'",
          "INSERT INTO items (SELECT 4, 'four')",
          "REPLACE INTO items(id,title) VALUES(1,'new')",
          "REPLACE LOW_PRIORITY items SET id=1,title='new'",
          "INSERT INTO items(id) WITH q AS(SELECT id FROM other) SELECT id "
          "FROM q"})
      success(*compile(d, sql));
    const auto replaced=compile(d, "REPLACE INTO items(id) VALUES(1);");
    CHECK(replaced->model.front().replaceExisting);
    const auto emitted=generateSql(replaced->model, d);
    CHECK(emitted.ok() && emitted.sql.find("REPLACE INTO") == 0);
    CHECK(!compile(d, "REPLACE INTO items(id) VALUES(1) ON DUPLICATE KEY UPDATE title='x';")->ok());
    for (const auto sql : {"SELECT 1 IN (SELECT 1 LIMIT 1);",
                           "SELECT 1 NOT IN (SELECT 1 LIMIT 1);",
                           "SELECT 1 = ANY (SELECT 1 LIMIT 1);",
                           "SELECT 1 = ALL (SELECT 1 LIMIT 1);"}) {
      const auto result = compile(d, sql);
      CHECK(result->syntaxValid && has(*result, DiagnosticCode::InvalidQueryShape));
      CHECK(result->source.slice(result->diagnostics.front().range) == "1");
    }
    success(*compile(d, "SELECT EXISTS(SELECT 1 LIMIT 1),"
                        " 1 IN (SELECT id FROM (SELECT 1 AS id LIMIT 1) t);"));
  }
  success(*compile(Dialect::PostgreSQL, "SELECT 1 IN (SELECT 1 LIMIT 1);"));
  {
    MemoryCatalog catalog;
    catalog.tables = {{"", "", "items", {{"a",ValueType::Integer},{"b",ValueType::Integer},{"c",ValueType::Integer}}}};
    const std::string prefix = "INSERT INTO items(a,b) VALUES(1,2) AS incoming";
    const auto compiled=compile(Dialect::MySQL, prefix +
        "(x,y) ON DUPLICATE KEY UPDATE items.c=incoming.x+items.b;",{},&catalog);
    success(*compiled);
    const auto &model=compiled->model.front();
    const auto &conflict=model.conflicts.at(0);
    CHECK(conflict.incomingTable && conflict.columnAliases.size()==2);
    const auto &incoming=model.tables[*conflict.incomingTable];
    CHECK(incoming.pseudo && incoming.definition && incoming.definition->complete &&
          incoming.definition->columns[0].name=="x");
    const auto &value=model.expressions[conflict.assignments[0].value];
    CHECK(model.expressions[value.operands[0]].binding->table==*conflict.incomingTable);
    CHECK(model.expressions[value.operands[1]].binding->table==*model.targetTable);
    const auto generated=generateSql(compiled->model,Dialect::MySQL);
    CHECK(generated.ok());
    success(*compile(Dialect::MySQL,generated.sql,{},&catalog));
    success(*compile(Dialect::MySQL, "INSERT INTO items SET a=1,b=2 AS incoming(x,y) "
                                    "ON DUPLICATE KEY UPDATE c=x+y;",{},&catalog));
    success(*compile(Dialect::MySQL, "INSERT INTO future_items VALUES(1,2,3) AS r "
                                    "ON DUPLICATE KEY UPDATE c=r.c;"));
    success(*compile(Dialect::MySQL, prefix + "(x,y);",{},&catalog));
    success(*compile(Dialect::MySQL, prefix + "(x,y) ON DUPLICATE KEY UPDATE c=incoming.X;"));
    CHECK(has(*compile(Dialect::MySQL,prefix+" ON DUPLICATE KEY UPDATE c=b;",{},&catalog),
              DiagnosticCode::AmbiguousColumn));
    CHECK(has(*compile(Dialect::MySQL,prefix+" ON DUPLICATE KEY UPDATE c=incoming.c;",{},&catalog),
              DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(Dialect::MySQL,prefix+"(x,X) ON DUPLICATE KEY UPDATE c=1;",{},&catalog),
              DiagnosticCode::DuplicateAlias));
    CHECK(has(*compile(Dialect::MySQL,"INSERT INTO items(a,b) VALUES(1,2) AS items;",{},&catalog),
              DiagnosticCode::DuplicateAlias));
    CHECK(!compile(Dialect::MySQL,prefix+"(x) ON DUPLICATE KEY UPDATE c=x;")->syntaxValid);
    CHECK(!compile(Dialect::MariaDB,prefix+"(x,y) ON DUPLICATE KEY UPDATE c=x;")->ok());
  }
  for (auto sql :
       {"INSERT INTO items AS i(id,title) VALUES(1,DEFAULT),(2,'x') ON "
        "CONFLICT(id) DO UPDATE SET title=excluded.title WHERE i.id>0 "
        "RETURNING id,title",
        "INSERT INTO items DEFAULT VALUES RETURNING *",
        "UPDATE items i SET title=o.title FROM other o WHERE o.id=i.id "
        "RETURNING i.id",
        "DELETE FROM items i USING other o WHERE i.id=o.id RETURNING i.id",
        "UPDATE items SET (id,title)=(SELECT id,title FROM other)",
        "WITH q AS(SELECT id FROM other) DELETE FROM items WHERE id IN(SELECT "
        "id FROM q)"})
    success(*compile(Dialect::PostgreSQL, sql));
  for (auto sql :
       {"INSERT OR IGNORE INTO items VALUES(1,2) RETURNING *",
        "INSERT INTO items(id) VALUES(1) ON CONFLICT DO NOTHING",
        "UPDATE items SET (id,title)=(1,'two') RETURNING id",
        "DELETE FROM items WHERE id IN(SELECT id FROM other) RETURNING *"})
    success(*compile(Dialect::SQLite, sql));
  for (auto sql : {"INSERT INTO items(id) VALUES(1) RETURNING id INTO :v",
                   "UPDATE items i SET (id,title)=(SELECT id,title FROM other) "
                   "WHERE id=1 RETURNING id INTO :v",
                   "DELETE FROM items WHERE id=1 RETURNING id INTO :v"})
    success(*compile(Dialect::Oracle, sql));
  for (auto sql :
       {"INSERT TOP(1) INTO items(id) OUTPUT inserted.id VALUES(1),(2)",
        "INSERT INTO items OUTPUT INSERTED.* DEFAULT VALUES",
        "UPDATE TOP(1) i SET i.title=o.title OUTPUT inserted.id,deleted.title "
        "FROM items i JOIN other o ON i.id=o.id WHERE i.id=1",
        "DELETE TOP(1) i OUTPUT deleted.id FROM items i JOIN other o ON "
        "i.id=o.id WHERE i.id=1",
        "INSERT items DEFAULT VALUES"})
    success(*compile(Dialect::SQLServer, sql));
  for (auto sql : {
        "INSERT INTO items OUTPUT id DEFAULT VALUES",
        "INSERT INTO items OUTPUT * DEFAULT VALUES",
        "INSERT INTO items OUTPUT deleted.* DEFAULT VALUES",
        "DELETE FROM items OUTPUT inserted.id",
        "UPDATE i SET i.title=o.title OUTPUT i.id FROM items i JOIN other o ON i.id=o.id"}) {
    const auto checked=compile(Dialect::SQLServer,sql);
    CHECK(checked->syntaxValid && !checked->ok());
  }
}

void dmlBindingAndErrors() {
  MemoryCatalog cat;
  cat.tables = {{"",
                 "",
                 "items",
                 {{"id", ValueType::Integer}, {"title", ValueType::String}}},
                {"",
                 "",
                 "other",
                 {{"id", ValueType::Integer}, {"title", ValueType::String}}}};
  for (auto sql : {"INSERT INTO items(id,title) VALUES(1,'one') RETURNING id",
                   "INSERT INTO items(id) SELECT id FROM other",
                   "UPDATE items i SET title=(SELECT o.title FROM other o "
                   "WHERE o.id=i.id) WHERE i.id=1",
                   "DELETE FROM items WHERE id IN(SELECT id FROM other)",
                   "INSERT INTO items(id,title) VALUES(1,'x') ON CONFLICT(id) "
                   "DO UPDATE SET title=excluded.title RETURNING id"})
    success(*compile(Dialect::PostgreSQL, sql, {}, &cat));
  CHECK(
      has(*compile(Dialect::PostgreSQL, "UPDATE items SET absent=1", {}, &cat),
          DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL, "INSERT INTO items(absent) VALUES(1)",
                     {}, &cat),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "INSERT INTO items(id) SELECT id,title FROM other", {},
                     &cat),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "UPDATE items SET (id,title)=(SELECT id FROM other)", {},
                     &cat),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "INSERT INTO items(id) VALUES(items.id)", {}, &cat),
            DiagnosticCode::UnknownColumn));
  for (auto sql : {"INSERT INTO items(id) VALUES(1,2)",
                   "INSERT INTO items VALUES(1),(1,2)",
                   "INSERT INTO items VALUES", "UPDATE items SET",
                   "UPDATE items SET id= WHERE id=1", "DELETE FROM WHERE id=1",
                   "DELETE items", "INSERT INTO items VALUES(1) garbage"})
    CHECK(!compile(Dialect::PostgreSQL, sql)->ok());
  CHECK(!compile(Dialect::MySQL, "DELETE FROM items RETURNING id")->ok());
  CHECK(!compile(Dialect::MySQL, "INSERT INTO items DEFAULT VALUES")->ok());
  CHECK(!compile(Dialect::Oracle, "INSERT INTO items VALUES(1),(2)")->ok());
  LanguageOptions oracle19;
  oracle19.oracleMajor = 19;
  CHECK(has(*compile(Dialect::Oracle, "UPDATE items SET id=1 FROM other", oracle19),
            DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(Dialect::SQLite, "DELETE FROM items USING other")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "UPDATE items SET id=1 LIMIT 1")->ok());
  CHECK(!compile(Dialect::SQLServer, "INSERT INTO items VALUES(1) RETURNING id")
             ->ok());
  auto recovery = compile(
      Dialect::PostgreSQL,
      "INSERT INTO items VALUES(;DELETE FROM items;UPDATE items SET id=2");
  CHECK(!recovery->syntaxValid);
  CHECK(recovery->model.empty());
  CHECK(recovery->cstRoot && recovery->cstRoot->hasErrors &&
        recovery->cstRoot->toText() == "INSERT INTO items VALUES(;DELETE FROM items;UPDATE items SET id=2");
}

void joinTreesAndMergedColumns() {
  MemoryCatalog cat;
  cat.tables = {
      {"", "", "a", {{"id", ValueType::Integer}, {"x", ValueType::String}}},
      {"", "", "b", {{"id", ValueType::Integer}, {"y", ValueType::String}}},
      {"", "", "c", {{"id", ValueType::Integer}}}};
  for (auto d : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle,
                 Dialect::SQLite}) {
    auto q = compile(d, "SELECT id FROM a JOIN b USING(id)");
    success(*q);
    CHECK(q->model[0].relations.size() == 3);
    CHECK(q->model[0].relations.back().usingColumns.size() == 1);
  }
  auto q =
      compile(Dialect::PostgreSQL,
              "SELECT id,a.id,b.id FROM a FULL JOIN b USING(id)", {}, &cat);
  success(*q);
  CHECK(projection(*q).extraOrEmpty().coalescedBindings.size() == 2);
  auto star = compile(
      Dialect::PostgreSQL,
      "SELECT d.id,d.x,d.y FROM (SELECT * FROM a NATURAL JOIN b) d", {}, &cat);
  success(*star);
  CHECK(projection(*star).binding.has_value());
  success(*compile(
      Dialect::PostgreSQL,
      "SELECT a.id FROM a LEFT JOIN (b JOIN c ON b.id=c.id) ON a.id=b.id", {},
      &cat));
  success(*compile(Dialect::PostgreSQL,
                   "SELECT a.id FROM a,b JOIN c ON b.id=c.id", {}, &cat));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT a.id FROM a,b JOIN c ON a.id=c.id", {}, &cat),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "SELECT id FROM a JOIN b USING(absent)", {}, &cat),
            DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::SQLServer, "SELECT * FROM a JOIN b USING(id)")->ok());
  CHECK(!compile(Dialect::MySQL, "SELECT * FROM a FULL JOIN b ON a.id=b.id")
             ->ok());
  CHECK(!compile(Dialect::PostgreSQL,
                 "SELECT * FROM a NATURAL JOIN b ON a.id=b.id")
             ->ok());
}

void subqueryPredicatesAndLimits() {
  success(*compile(Dialect::MySQL,
                   "DELETE a.*,b FROM items a JOIN other b ON a.id=b.id"));
  success(*compile(Dialect::MySQL,
                   "DELETE FROM a,b USING items a JOIN other b ON a.id=b.id"));
  success(*compile(Dialect::SQLServer,
                   "INSERT INTO items(id) OUTPUT INSERTED.id VALUES(1)"));
  CHECK(!compile(Dialect::SQLite, "INSERT INTO items VALUES(DEFAULT)")->ok());
  auto boundedJson = compile(Dialect::PostgreSQL, "SELECT 1");
  bool limited = false;
  try {
    dumpModel(*boundedJson, 10);
  } catch (const std::exception &) {
    limited = true;
  }
  CHECK(limited);
  CHECK(dumpModel(*boundedJson).find("SELECT") != std::string::npos);

  success(*compile(Dialect::PostgreSQL,
                   "SELECT id FROM items WHERE (id,title) IN(SELECT id,title "
                   "FROM other) AND id>=ALL(SELECT id FROM other)"));
  CHECK(!compile(Dialect::SQLite,
                 "SELECT id FROM items WHERE id=ANY(SELECT id FROM other)")
             ->ok());
  LanguageOptions o;
  o.limits.nesting = 8;
  std::string source = "a";
  for (int i = 0; i < 15; ++i)
    source = "(" + source + " JOIN b" + std::to_string(i) + " ON 1=1)";
  CHECK(has(*compile(Dialect::PostgreSQL, "SELECT * FROM " + source, o),
            DiagnosticCode::ResourceLimit));
  std::string values = "INSERT INTO items VALUES(1)";
  for (int i = 0; i < 100; ++i)
    values += ",(2)";
  o = {};
  o.limits.nodes = 30;
  CHECK(has(*compile(Dialect::PostgreSQL, values, o),
            DiagnosticCode::ResourceLimit));
}

void routineCallsAndCatalogValidation() {
  MemoryCatalog catalog;
  catalog.routines = {{"demo", "public", "p", 2, 2, true, false},
                      {"demo", "public", "f", 1, 2, false, false},
                      {"demo", "public", "f", 3, 3, false, false}};
  NameResolutionContext context{"demo", "public", Dialect::PostgreSQL};
  auto valid = compile(Dialect::PostgreSQL, "CALL public.p(1,NULL)", {},
                       &catalog, context);
  success(*valid);
  CHECK(valid->model[0].kind == StatementKind::Call);
  CHECK(valid->model[0].arguments.size() == 2);
  CHECK(dumpAST(*valid).find("routine") != std::string::npos);
  CHECK(dumpModel(*valid).find("CALL") != std::string::npos);
  auto sql = generateSql(valid->model, Dialect::PostgreSQL);
  CHECK(sql.ok());
  success(*compile(Dialect::PostgreSQL, sql.sql));
  CHECK(has(
      *compile(Dialect::PostgreSQL, "CALL public.p(1)", {}, &catalog, context),
      DiagnosticCode::RoutineArgumentCount));
  success(*compile(Dialect::PostgreSQL, "SELECT public.f(1)", {}, &catalog,
                   context));
  success(*compile(Dialect::PostgreSQL, "SELECT public.f(1,2,3)", {}, &catalog,
                   context));
  CHECK(has(
      *compile(Dialect::PostgreSQL, "SELECT public.f()", {}, &catalog, context),
      DiagnosticCode::RoutineArgumentCount));
  auto mysql = compile(Dialect::MySQL, "CALL p(1,@result)");
  success(*mysql);
  CHECK(mysql->model[0].expressions[mysql->model[0].arguments[1]].kind ==
        ExprKind::Variable);
  auto emitted = generateSql(mysql->model, Dialect::MySQL);
  CHECK(emitted.ok());
  success(*compile(Dialect::MySQL, emitted.sql));
  auto settings =
      compile(Dialect::MySQL, "SELECT @@version,@@session.sql_mode,@value");
  success(*settings);
  emitted = generateSql(settings->model, Dialect::MySQL);
  CHECK(emitted.ok());
  success(*compile(Dialect::MySQL, emitted.sql));
  CHECK(!compile(Dialect::SQLite, "CALL p(1)")->ok());
}

void ddlCoreAndOwningModel() {
  for (auto d : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle,
                 Dialect::SQLite, Dialect::SQLServer}) {
    for (auto sql :
         {"CREATE TABLE items(id INTEGER PRIMARY KEY,title VARCHAR(40) NOT "
          "NULL,n DECIMAL(10,2) DEFAULT 0,CONSTRAINT ck CHECK(n>=0))",
          "ALTER TABLE items ADD extra INTEGER",
          "CREATE VIEW item_view AS SELECT id FROM items",
          "CREATE INDEX item_idx ON items(id DESC)", "DROP VIEW item_view",
          "DROP TABLE items"}) {
      auto c = compile(d, sql);
      success(*c);
      CHECK(c->model[0].ddl.has_value());
      CHECK(c->model.sourceDialect == d);
      CHECK(!dumpAST(*c).empty());
      CHECK(dumpModel(*c).find("ddl") != std::string::npos);
    }
  }
  auto c =
      compile(Dialect::MySQL,
              "CREATE TABLE items(id BIGINT UNSIGNED AUTO_INCREMENT PRIMARY "
              "KEY,title VARCHAR(50) CHARACTER SET utf8mb4 COMMENT "
              "'title',created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP) "
              "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COMMENT='hello'");
  success(*c);
  CHECK(c->model[0].ddl->engine == "InnoDB");
  CHECK(c->model[0].ddl->definitions[0].identity ==
        IdentityKind::AutoIncrement);
  CHECK(c->model[0].ddl->definitions[1].comment == "title");
  ModelProgram owned = c->model;
  c.reset();
  CHECK(owned[0].ddl->tableComment == "hello");
  CHECK(owned.sourceDialect == Dialect::MySQL);
}

void ddlDialectCases() {
  for (auto sql :
       {"CREATE TABLE IF NOT EXISTS app.items(id bigint GENERATED ALWAYS AS "
        "IDENTITY(START WITH 5 INCREMENT BY 2),tags int[],stamp timestamp WITH "
        "TIME ZONE DEFAULT CURRENT_TIMESTAMP)",
        "CREATE UNIQUE INDEX IF NOT EXISTS ix ON items USING btree(id DESC) "
        "INCLUDE(title) WHERE id>0",
        "ALTER TABLE items ALTER COLUMN id TYPE bigint USING id::bigint, ALTER "
        "COLUMN title SET DEFAULT 'x'",
        "ALTER TABLE items ALTER COLUMN title DROP DEFAULT,ALTER COLUMN title "
        "SET NOT NULL",
        "TRUNCATE TABLE items,other RESTART IDENTITY CASCADE",
        "CREATE SEQUENCE seq START WITH 5 INCREMENT BY 2 CACHE 10 NO CYCLE",
        "COMMENT ON TABLE items IS 'hello'"})
    success(*compile(Dialect::PostgreSQL, sql));
  for (auto sql :
       {"CREATE GLOBAL TEMPORARY TABLE items(id NUMBER(10),title VARCHAR2(40 "
        "CHAR),stamp DATE DEFAULT SYSDATE) ON COMMIT DELETE ROWS",
        "ALTER TABLE items MODIFY title VARCHAR2(80)",
        "ALTER TABLE items RENAME COLUMN title TO label",
        "DROP TABLE items CASCADE CONSTRAINTS PURGE",
        "TRUNCATE TABLE items REUSE STORAGE",
        "CREATE SEQUENCE seq START WITH 1 INCREMENT BY 1 NOCACHE NOCYCLE",
        "RENAME items TO newer"})
    success(*compile(Dialect::Oracle, sql));
  for (auto sql :
       {"CREATE TABLE dbo.items(id int IDENTITY(1,1) NOT NULL,extra AS(id+1) "
        "PERSISTED)",
        "ALTER TABLE dbo.items ALTER COLUMN title nvarchar(100) NULL",
        "CREATE UNIQUE INDEX ix ON dbo.items(id) INCLUDE(title) WHERE id>0",
        "DROP TABLE IF EXISTS dbo.items", "TRUNCATE TABLE dbo.items"})
    success(*compile(Dialect::SQLServer, sql));
  for (auto sql : {"CREATE TEMP TABLE items(id PRIMARY KEY,title)",
                   "CREATE TABLE IF NOT EXISTS items(id INTEGER, title TEXT "
                   "GENERATED ALWAYS AS('x') STORED)",
                   "ALTER TABLE items RENAME COLUMN title TO label",
                   "CREATE INDEX IF NOT EXISTS ix ON items(id) WHERE id>0"})
    success(*compile(Dialect::SQLite, sql));
  for (auto sql :
       {"ALTER TABLE items CHANGE title label VARCHAR(90)",
        "ALTER TABLE items MODIFY id BIGINT NOT NULL", "DROP INDEX ix ON items",
        "RENAME TABLE items TO newer,other TO older",
        "CREATE TABLE IF NOT EXISTS items LIKE other",
        "CREATE TABLE items AS SELECT id FROM other"})
    success(*compile(Dialect::MySQL, sql));
}

void ddlBoundariesAndEffects() {
  CHECK(!compile(Dialect::MySQL, "TRUNCATE t,other")->ok());
  for (auto sql :
       {"CREATE TABLE", "CREATE TABLE t(id)", "CREATE TABLE t(id int,)",
        "CREATE TABLE t(id int DEFAULT)", "ALTER TABLE t", "DROP TABLE",
        "CREATE TABLE t(id int) unsupported"})
    CHECK(!compile(Dialect::PostgreSQL, sql)->ok());
  CHECK(
      !compile(Dialect::MySQL, "CREATE INDEX IF NOT EXISTS ix ON t(id)")->ok());
  CHECK(!compile(Dialect::MySQL, "CREATE SEQUENCE seq")->ok());
  LanguageOptions oracleBeforeGuards;
  oracleBeforeGuards.oracleMajor = 19;
  oracleBeforeGuards.oracleReleaseUpdate = 27;
  CHECK(!compile(Dialect::Oracle, "CREATE TABLE IF NOT EXISTS t(id int)", oracleBeforeGuards)->ok());
  CHECK(!compile(
             Dialect::Oracle,
             "ALTER TABLE t ADD id int REFERENCES other(id) ON UPDATE CASCADE")
             ->ok());
  CHECK(!compile(Dialect::SQLite, "TRUNCATE TABLE t")->ok());
  CHECK(!compile(Dialect::SQLServer, "RENAME TABLE t TO newer")->ok());
  CHECK(
      compile(Dialect::MySQL, "TRUNCATE TABLE t")->model[0].transactionEffect ==
      TransactionEffect::ImplicitCommit);
  CHECK(compile(Dialect::Oracle, "TRUNCATE TABLE t")
            ->model[0]
            .transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(compile(Dialect::PostgreSQL, "TRUNCATE TABLE t")
            ->model[0]
            .transactionEffect == TransactionEffect::TransactionalDdl);
  CHECK(compile(Dialect::SQLServer, "TRUNCATE TABLE t")
            ->model[0]
            .transactionEffect == TransactionEffect::TransactionalDdl);
  LanguageOptions o;
  o.limits.nodes = 5;
  CHECK(has(*compile(Dialect::PostgreSQL,
                     "CREATE TABLE t(a int,b int,c int,d int)", o),
            DiagnosticCode::ResourceLimit));
}

void ddlValidationAndLiteralModes() {
  for (const auto &text :
       {"CREATE TABLE t(a int,a int)",
        "CREATE TABLE t(a int PRIMARY KEY,b int PRIMARY KEY)",
        "CREATE TABLE t(a int,PRIMARY KEY(missing))",
        "CREATE TABLE t(a int,CONSTRAINT ck CHECK(a>0),CONSTRAINT ck "
        "CHECK(a<9))",
        "CREATE VIEW v(a,b) AS SELECT 1"})
    CHECK(!compile(Dialect::PostgreSQL, text)->ok());
  for (bool noEscapes : {false, true}) {
    LanguageOptions options;
    options.mysqlNoBackslashEscapes = noEscapes;
    auto c = compile(Dialect::MySQL,
                     R"(SELECT 'a\b''c',1-(2-3),8/(4/2),'中文')", options);
    success(*c);
    auto emitted = generateSql(c->model, Dialect::MySQL);
    CHECK(emitted.ok());
    auto again = compile(Dialect::MySQL, emitted.sql, options);
    success(*again);
    const auto &a = c->model[0];
    const auto &b = again->model[0];
    CHECK(a.expressions[a.projections[0].expression].value ==
          b.expressions[b.projections[0].expression].value);
    CHECK(generateSql(again->model, Dialect::MySQL).sql == emitted.sql);
  }
}

void canonicalSqlRoundTrips() {
  const std::vector<std::pair<Dialect, std::string>> cases = {
      {Dialect::Oracle,
       "ALTER TABLE items ADD(extra NUMBER(10),title VARCHAR2(40))"},
      {Dialect::Oracle,
       "ALTER TABLE items MODIFY(title VARCHAR2(90),extra NOT NULL)"},
      {Dialect::Oracle,
       "CREATE VIEW v AS SELECT id FROM items WITH CHECK OPTION"},
      {Dialect::SQLServer,
       "CREATE VIEW v AS SELECT id FROM items WITH CHECK OPTION"},
      {Dialect::PostgreSQL,
       "CREATE SEQUENCE seq START WITH -5 INCREMENT BY -1 CACHE 5"},
      {Dialect::MySQL,
       "INSERT IGNORE INTO items(id,title) VALUES(1,'one'),(2,DEFAULT) ON "
       "DUPLICATE KEY UPDATE title=VALUES(title)"},
      {Dialect::MySQL, "UPDATE items i JOIN other o ON i.id=o.id SET "
                       "i.title=o.title WHERE o.id>0"},
      {Dialect::MySQL,
       "DELETE i FROM items i JOIN other o ON i.id=o.id WHERE i.id=1"},
      {Dialect::MySQL, "CREATE TABLE items(id BIGINT UNSIGNED AUTO_INCREMENT "
                       "PRIMARY KEY,title VARCHAR(50),stamp TIMESTAMP DEFAULT "
                       "CURRENT_TIMESTAMP) ENGINE=InnoDB COMMENT='hello'"},
      {Dialect::MySQL, "CREATE INDEX ix ON items(title(10) DESC)"},
      {Dialect::PostgreSQL, "WITH q AS(SELECT id FROM other) INSERT INTO "
                            "items(id) SELECT id FROM q RETURNING id"},
      {Dialect::PostgreSQL, "UPDATE items i SET title=o.title FROM other o "
                            "WHERE i.id=o.id RETURNING i.id"},
      {Dialect::PostgreSQL,
       "DELETE FROM items i USING other o WHERE i.id=o.id RETURNING i.id"},
      {Dialect::PostgreSQL,
       "SELECT id,CASE WHEN id>0 THEN 'yes' ELSE 'no' END,(SELECT id FROM "
       "other o WHERE o.id=i.id) AS other_id FROM items i WHERE id IN(SELECT id FROM "
       "other) ORDER BY id LIMIT 3"},
      {Dialect::PostgreSQL, "SELECT id FROM a NATURAL LEFT JOIN b JOIN c "
                            "USING(id) WHERE id>=ALL(SELECT id FROM other)"},
      {Dialect::PostgreSQL,
       "CREATE TABLE app.items(id bigint GENERATED ALWAYS AS IDENTITY(START "
       "WITH 5 INCREMENT BY 2),tags int[],stamp timestamp WITH TIME ZONE "
       "DEFAULT CURRENT_TIMESTAMP)"},
      {Dialect::PostgreSQL,
       "CREATE VIEW v AS SELECT id FROM items WITH LOCAL CHECK OPTION"},
      {Dialect::PostgreSQL, "CREATE UNIQUE INDEX ix ON items USING btree(id "
                            "DESC NULLS LAST) INCLUDE(title) WHERE id>0"},
      {Dialect::PostgreSQL,
       "ALTER TABLE items DROP COLUMN a CASCADE,DROP COLUMN b RESTRICT"},
      {Dialect::PostgreSQL,
       "TRUNCATE TABLE ONLY items,other * RESTART IDENTITY CASCADE"},
      {Dialect::Oracle,
       "CREATE GLOBAL TEMPORARY TABLE items(id NUMBER(10),title VARCHAR2(40 "
       "CHAR),stamp DATE DEFAULT SYSDATE) ON COMMIT DELETE ROWS"},
      {Dialect::Oracle, "UPDATE items SET (id,title)=(SELECT id,title FROM "
                        "other) RETURNING id INTO :v"},
      {Dialect::Oracle,
       "SELECT id FROM items ORDER BY id OFFSET 2 ROWS FETCH NEXT 3 ROWS ONLY"},
      {Dialect::Oracle, "DROP TABLE items CASCADE CONSTRAINTS PURGE"},
      {Dialect::SQLite,
       "INSERT INTO items(id) VALUES(1) ON CONFLICT DO NOTHING RETURNING id"},
      {Dialect::SQLite, "CREATE TABLE IF NOT EXISTS items(id INTEGER PRIMARY "
                        "KEY,title TEXT GENERATED ALWAYS AS('x') STORED)"},
      {Dialect::SQLServer,
       "UPDATE TOP(1) i SET i.title=o.title OUTPUT inserted.id FROM items i "
       "JOIN other o ON i.id=o.id WHERE i.id=1"},
      {Dialect::SQLServer, "DELETE TOP(1) i OUTPUT deleted.id FROM items i "
                           "JOIN other o ON i.id=o.id WHERE i.id=1"},
      {Dialect::SQLServer,
       "CREATE TABLE dbo.items(id int IDENTITY(1,1) NOT NULL,title "
       "nvarchar(max),extra AS(id+1) PERSISTED)"},
      {Dialect::SQLServer,
       "INSERT INTO items(title) OUTPUT inserted.title VALUES(N'中文')"}};
  for (const auto &sample : cases) {
    auto c = compile(sample.first, sample.second);
    success(*c);
    auto generated = generateSql(c->model, sample.first);
    if (!generated.ok())
      throw std::runtime_error(std::string("generation failed for ") +
                               sample.second + ": " +
                               generated.diagnostics.front().message);
    auto again = compile(sample.first, generated.sql);
    if (!again->ok())
      throw std::runtime_error(std::string("generated SQL failed to parse: ") +
                               generated.sql + ": " +
                               again->diagnostics.front().message);
    auto stable = generateSql(again->model, sample.first);
    CHECK(stable.ok());
    CHECK(stable.sql == generated.sql);
    CHECK(c->model.roots.size() == again->model.roots.size());
  }
}

void generationSafetyAndBudgets() {
  auto c = compile(Dialect::PostgreSQL, "SELECT 1");
  success(*c);
  auto cross = generateSql(c->model, Dialect::MySQL);
  CHECK(!cross.ok());
  CHECK(cross.sql.empty());
  GenerationOptions options;
  options.maxBytes = 5;
  auto shortSql = generateSql(c->model, Dialect::PostgreSQL, options);
  CHECK(!shortSql.ok());
  CHECK(shortSql.sql.empty());
  options = {};
  options.shouldStop = [] { return true; };
  auto stopped = generateSql(c->model, Dialect::PostgreSQL, options);
  CHECK(!stopped.ok());
  CHECK(stopped.diagnostics[0].code == DiagnosticCode::Stopped);
  std::string longSql = "SELECT 1";
  for (int i = 0; i < 10000; ++i)
    longSql += "+1";
  auto longModel = compile(Dialect::PostgreSQL, longSql);
  success(*longModel);
  auto flat = generateSql(longModel->model, Dialect::PostgreSQL);
  CHECK(flat.ok());
  auto reparsed = compile(Dialect::PostgreSQL, flat.sql);
  success(*reparsed);
  CHECK(generateSql(reparsed->model, Dialect::PostgreSQL).sql == flat.sql);
  auto cycle = c->model;
  cycle.queries[0].projections[0].expression = 1;
  cycle.queries[0].expressions[1].kind = ExprKind::Subquery;
  cycle.queries[0].expressions[1].query = 1;
  auto bounded = generateSql(cycle, Dialect::PostgreSQL);
  CHECK(!bounded.ok());
  CHECK(bounded.sql.empty());
}

void unifiedLexerRulesParity() {
  namespace lr = quesail::sql::lexical;
  {
    const std::string pg =
        "/* outer /* nested */ comment */ SELECT E'a\\'b', $$body$$, a < b, j->>'k' "
        "FROM (SELECT 1 a, 2 b, '{\"k\":\"v\"}'::json j) t;";
    const auto flags = lr::flagsForProfile({Dialect::PostgreSQL, SqlExtension::None});
    CHECK(flags.nestedComments && flags.dollarQuoting && flags.pgEscapeString);
    const auto comment = lr::scanBlockComment(pg, 0, true);
    CHECK(comment.matched && comment.closed && pg.substr(0, comment.end) == "/* outer /* nested */ comment */");
    const auto dollarPos = pg.find("$$body$$");
    const auto dollar = lr::scanDollarQuote(pg, dollarPos, false);
    CHECK(dollar.matched && dollar.closed && dollar.isString && pg.substr(dollarPos, dollar.end - dollarPos) == "$$body$$");
    CHECK(lr::scanMultiCharOperator("<->", 0, {Dialect::PostgreSQL, SqlExtension::None}) == 3);
    CHECK(lr::scanMultiCharOperator("->>", 0, {Dialect::PostgreSQL, SqlExtension::None}) == 3);
    const auto c = compile(Dialect::PostgreSQL, pg);
    success(*c);
  }
  {
    const std::string my = "-- mysql comment\nSELECT 'a\\'b', \"c\\\"d\";";
    const auto flags = lr::flagsForProfile({Dialect::MySQL, SqlExtension::None});
    CHECK(flags.backslashEscapesInSingle && flags.backslashEscapesInDouble && !flags.nestedComments);
    const auto c = compile(Dialect::MySQL, my);
    success(*c);
  }
  {
    const std::string h2 = "SET MODE MSSQLServer; SELECT [col] FROM (SELECT 1 AS [col]) t;";
    LanguageOptions options;
    const auto c = compile(Dialect::H2, h2, options);
    success(*c);
  }
  {
    const std::string ora = "SELECT q'[hello]' FROM (SELECT 1 FROM dual);";
    const auto flags = lr::flagsForProfile({Dialect::Oracle, SqlExtension::None});
    CHECK(flags.alternativeQuote && flags.alternativeQuoteOracle);
    const auto c = compile(Dialect::Oracle, ora);
    success(*c);
  }
  {
    const std::string cr = "SELECT 1:::int, b'a\\'b';";
    const auto flags = lr::flagsForProfile({Dialect::PostgreSQL, SqlExtension::CockroachDb});
    CHECK(flags.cockroachByteEscape && flags.nestedComments);
    LanguageOptions options;
    options.extension = SqlExtension::CockroachDb;
    const auto c = compile(Dialect::PostgreSQL, cr, options);
    success(*c);
  }
}

void phase2IrSlimmingAndPayloads() {
  static_assert(sizeof(ModelExpression) <= 320);
  static_assert(sizeof(ModelStatement) <= 2048);
  static_assert(sizeof(ModelTable) <= 1024);

  {
    const auto plain = compile(Dialect::PostgreSQL, "SELECT 1 + 2, 'abc';");
    success(*plain);
    const auto &q = plain->model.front();
    for (ExprId id = 1; id < q.expressions.size(); ++id) {
      const auto &e = q.expressions[id];
      CHECK(!e.ext && e.dialectPayloadMask() == 0 && !e.hasDialectPayload() &&
            e.firstDialectPayloadName() == nullptr);
      CHECK(e.argumentCount() == e.operands.size());
    }
    auto copied = plain->model;
    copied.queries[0].expressions[q.projections[0].expression].extraMut().routineSchema = "custom";
    copied.queries[0].ddl.emplace();
    copied.queries[0].ddl->name = {"mutated"};
    CHECK(!plain->model.queries[0].expressions[q.projections[0].expression].ext);
    CHECK(!plain->model.queries[0].ddl);
  }
  {
    const auto c = compile(Dialect::Oracle,
        "SELECT LISTAGG(n, ',') WITHIN GROUP (ORDER BY n) FROM (SELECT 'a' n FROM dual);");
    success(*c);
    const auto &call = c->model.front().expressions.at(c->model.front().projections.front().expression);
    CHECK(call.ext && call.oracle() && call.oracle()->listAgg);
    CHECK((call.dialectPayloadMask() & ExprDialectPayload::Oracle) != 0);
    CHECK(!call.hasDialectPayloadOutside(ExprDialectPayload::Oracle));
    CHECK(std::string_view(call.firstDialectPayloadName()) == "oracle");
    CHECK(call.firstDialectPayloadName(ExprDialectPayload::Oracle) == nullptr);
  }
  {
    const auto c = compile(Dialect::MySQL, "SELECT JSON_VALUE('{\"a\":1}', '$.a' RETURNING UNSIGNED);");
    success(*c);
    const auto &call = c->model.front().expressions.at(c->model.front().projections.front().expression);
    CHECK((call.dialectPayloadMask() & ExprDialectPayload::MySql) != 0);
    CHECK(!call.hasDialectPayloadOutside(ExprDialectPayload::MySql));
  }
  {
    const auto c = compile(Dialect::PostgreSQL, "SELECT JSON_VALUE('{\"a\":1}', '$.a' RETURNING INT);");
    success(*c);
    const auto &call = c->model.front().expressions.at(c->model.front().projections.front().expression);
    CHECK((call.dialectPayloadMask() & ExprDialectPayload::Postgres) != 0);
  }
  {
    const auto c = compile(Dialect::SQLServer, "SELECT ISJSON('{\"a\": 1}', OBJECT);");
    success(*c);
    const auto &call = c->model.front().expressions.at(c->model.front().projections.front().expression);
    CHECK((call.dialectPayloadMask() & ExprDialectPayload::SqlServer) != 0);
  }
  {
    LanguageOptions opts;
    opts.extension = SqlExtension::DuckDb;
    const auto c = compile(Dialect::PostgreSQL, "SELECT list_transform([1, 2], lambda x, i: x + i);", opts);
    success(*c);
    const auto &q = c->model.front();
    bool sawDuck = false;
    for (ExprId id = 1; id < q.expressions.size(); ++id)
      sawDuck |= (q.expressions[id].dialectPayloadMask() & ExprDialectPayload::DuckDb) != 0;
    CHECK(sawDuck);
  }
  {
    const auto c = compile(Dialect::Firebird, "SELECT _UTF8 'hi' FROM rdb$database;");
    success(*c);
    const auto &q = c->model.front();
    const auto &lit = q.expressions.at(q.projections.front().expression);
    CHECK((lit.dialectPayloadMask() & ExprDialectPayload::Firebird) != 0);
  }
  {
    LanguageOptions opts;
    opts.extension = SqlExtension::ClickHouse;
    const auto c = compile(Dialect::MySQL, "SELECT {id:Int32};", opts);
    success(*c);
    const auto &q = c->model.front();
    const auto &sub = q.expressions.at(q.projections.front().expression);
    CHECK((sub.dialectPayloadMask() & ExprDialectPayload::ClickHouse) != 0);
    int count = 0;
    sub.forEachDialectPayload([&](ExprDialectPayload bit) {
      ++count;
      CHECK(bit == ExprDialectPayload::ClickHouse);
    });
    CHECK(count == 1);
  }
}
