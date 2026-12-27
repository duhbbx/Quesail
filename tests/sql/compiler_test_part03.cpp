#include "compiler_test_common.hpp"

void drillQuoteModesFollowTheScript() {
  const auto dialect = Dialect::Drill;
  const NameResolutionContext names{"dfs", "tmp", dialect};
  ScriptContext session(dialect, nullptr, names);
  const auto apply = [&](const std::string &sql) {
    const auto change = compile(dialect, sql, {}, &session, names);
    success(*change);
    CHECK(change->model.roots.size() == 1);
    const auto root = change->model.roots.front();
    const auto &statement = change->model.at(root - 1);
    CHECK(statement.ext().drillCommand && statement.ext().drillCommand->kind == DrillCommandKind::Quoting);
    CHECK(statement.ext().drillCommand->quoting && change->source.slice(statement.ext().drillCommand->quoting->origin) == sql);
    CHECK(!session.observe(change->model, root));
  };
  apply(R"sql(ALTER SYSTEM SET planner.parser.quoting_identifiers = '"')sql");
  success(*compile(dialect, R"sql(SELECT 1 AS "double quote")sql", {}, &session, names));
  apply(R"sql(SET "planner.parser.quoting_identifiers" = '[')sql");
  success(*compile(dialect, "SELECT 1 AS [bracket]", {}, &session, names));
  apply("RESET [planner.parser.quoting_identifiers]");
  success(*compile(dialect, R"sql(SELECT 1 AS "double again")sql", {}, &session, names));
  apply("ALTER SYSTEM RESET planner.parser.quoting_identifiers");
  success(*compile(dialect, "SELECT 1 AS `backtick`", {}, &session, names));

  const std::string source = R"sql(
    alter SYSTEM set planner.parser.quoting_identifiers = '"';
    SELECT "x" FROM (SELECT 1 AS "x") t;
    SET "planner.parser.quoting_identifiers"='[';
    SELECT [y] FROM (SELECT 1 AS [y]) t;
  )sql";
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  const auto script = compile(dialect, formatted.sql);
  success(*script);
  CHECK(script->model.roots.size() == 4);
  CHECK(dumpModel(*script).find("\"scope\":\"system\"") != std::string::npos);
  CHECK(dumpModel(*script).find("\"mode\":\"bracket\"") != std::string::npos);
}

void clickHouseArrayLambdas() {
  constexpr auto dialect = Dialect::MySQL;
  FormatOptions options;
  options.language.extension = SqlExtension::ClickHouse;
  const std::string sql =
      "WITH tags AS (SELECT id FROM dim.codes WHERE dim.codes.code IN ('A','B')) "
      "SELECT id, arrayMap(x->dictGet('dim.names','label',x), tag_ids) AS names "
      "FROM store.goods WHERE hasAny(tag_ids, (SELECT groupArray(id) FROM tags));";
  const auto layout = formatSql(dialect, sql, {}, options);
  CHECK(layout.ok() && layout.syntaxSupported);
  CHECK(layout.sql.find("arrayMap(x -> dictGet(") != std::string::npos);
  CHECK(formatSql(dialect, layout.sql, {}, options).sql == layout.sql);
  for (const auto &source : {sql, layout.sql}) {
    const auto parsed = compile(dialect, source, options.language);
    success(*parsed);
    const auto &query = parsed->model.front();
    CHECK(query.ctes.size() == 1 && query.projections.size() == 2);
    const auto &call = projection(*parsed, 1);
    CHECK(call.argumentCount() == 2 && call.name.front() == "arrayMap");
    const auto &lambda = query.expressions.at(call.operands.front());
    CHECK(lambda.duckDbOrEmpty().lambda && lambda.duckDbOrEmpty().lambda->size() == 1 && lambda.value == "->");
    const auto &lookup = query.expressions.at(lambda.operands.at(0));
    const auto &ref = query.expressions.at(lookup.operands.at(2));
    CHECK(ref.duckDbOrEmpty().lambdaSymbol && ref.duckDbOrEmpty().lambdaSymbol == lambda.duckDbOrEmpty().lambda->front().symbol);
    CHECK(!ref.binding && source.substr(ref.origin.begin, ref.origin.end - ref.origin.begin) == "x");
    CHECK(dumpAST(*parsed).find("\"kind\":\"ClickHouseLambda\"") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"lambdaSymbol\":") != std::string::npos);
    CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  }

  const auto nested = compile(dialect,
      "WITH 7 AS x SELECT arrayMap(x -> arrayMap(x -> x + 1, x), [[1,2],[3]]), x", options.language);
  success(*nested);
  const auto &query = nested->model.front();
  const auto &outer = query.expressions.at(projection(*nested).operands.at(0));
  const auto &innerCall = query.expressions.at(outer.operands.at(0));
  const auto &inner = query.expressions.at(innerCall.operands.at(0));
  const auto &input = query.expressions.at(innerCall.operands.at(1));
  const auto &sum = query.expressions.at(inner.operands.at(0));
  const auto &item = query.expressions.at(sum.operands.at(0));
  CHECK(input.duckDbOrEmpty().lambdaSymbol == outer.duckDbOrEmpty().lambda->front().symbol);
  CHECK(item.duckDbOrEmpty().lambdaSymbol == inner.duckDbOrEmpty().lambda->front().symbol);
  CHECK(item.duckDbOrEmpty().lambdaSymbol != input.duckDbOrEmpty().lambdaSymbol);
  CHECK(!input.clickHouseOrEmpty().scalar.scope && !item.clickHouseOrEmpty().scalar.scope);
  CHECK(projection(*nested, 1).clickHouseOrEmpty().scalar.scope && !projection(*nested, 1).duckDbOrEmpty().lambdaSymbol);
  const auto &types = nested->model.types;
  CHECK(types.get(input.sqlType).arrayDimensions == 1 && types.get(item.sqlType).family == TypeFamily::Integer);
  CHECK(types.get(projection(*nested).sqlType).arrayDimensions == 2);

  const auto shapes = compile(dialect, "SELECT arrayFilter(x -> x > 0, [1]), arrayLast(x -> x > 0, [1]), "
      "arrayFirstIndex(x -> x > 0, [1]), arrayAll(x -> x > 0, [1])", options.language);
  success(*shapes);
  const auto type = [&](std::size_t index) { return shapes->model.types.get(projection(*shapes, index).sqlType); };
  CHECK(type(0).arrayDimensions == 1 && type(1).family == TypeFamily::Integer && !type(1).arrayDimensions);
  CHECK(type(2).bits == 32 && type(2).unsignedInteger == true);
  CHECK(type(3).bits == 8 && type(3).unsignedInteger == true);
  CHECK(!compile(dialect, "SELECT arrayMap(x -> x, [1])")->syntaxValid);
  success(*compile(dialect, "SELECT doc -> '$.name' FROM goods"));
}

void clickHouseScalarScopes() {
  constexpr auto dialect = Dialect::MySQL;
  LanguageOptions options;
  options.extension = SqlExtension::ClickHouse;
  const std::string sql = "WITH 1 AS threshold, threshold + 2 AS upper_bound, "
                          "source AS (SELECT threshold AS id) "
                          "SELECT threshold, upper_bound, s.id FROM source s WHERE s.id >= threshold";
  const auto verify = [&](const std::string &text) {
    auto parsed = compile(dialect, text, options);
    success(*parsed);
    const auto &root = parsed->model.front();
    CHECK(root.ctes.size() == 1 && root.ext().clickHouseScalars.size() == 2);
    CHECK(root.ext().clickHouseScalars.at(0).name == "threshold");
    CHECK(root.ext().clickHouseScalars.at(1).name == "upper_bound");
    for (unsigned i = 0; i < 2; ++i) {
      const auto &value = projection(*parsed, i);
      CHECK(!value.binding && value.clickHouseOrEmpty().scalar.scope == root.id);
      CHECK(value.clickHouseOrEmpty().scalar.expression == root.ext().clickHouseScalars.at(i).expression);
    }
    CHECK(parsed->model.types.get(projection(*parsed).sqlType).family == TypeFamily::Integer);
    const auto &nested = parsed->model.at(1);
    const auto &ref = nested.expressions.at(nested.projections.at(0).expression).clickHouseOrEmpty().scalar;
    CHECK(ref.scope == root.id && ref.expression == root.ext().clickHouseScalars.front().expression);
    CHECK(dumpAST(*parsed).find("\"clickHouseScalars\":") != std::string::npos);
    const auto model = dumpModel(*parsed);
    CHECK(model.find("\"clickHouseScalars\":") != std::string::npos);
    CHECK(model.find("\"clickHouseScalar\":") != std::string::npos);
  };
  verify(sql);
  FormatOptions formatting;
  formatting.language = options;
  const auto formatted = formatSql(dialect, sql, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  CHECK(!compile(dialect, sql)->syntaxValid);

  auto shadow = compile(dialect, "WITH 1 AS x SELECT x, (WITH 2 AS x SELECT x), (SELECT x)", options);
  success(*shadow);
  for (const auto &query : shadow->model.queries) {
    const auto &ref = query.expressions.at(query.projections.front().expression).clickHouseOrEmpty().scalar;
    CHECK(ref.scope == (query.ext().clickHouseScalars.empty() ? shadow->model.front().id : query.id));
  }
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "events", {{"id", ValueType::Integer}}});
  const auto qualified = compile(dialect, "WITH 1 AS id SELECT e.id FROM events e",
                                 options, &catalog, {"app", "app", dialect});
  success(*qualified);
  CHECK(projection(*qualified).binding && !projection(*qualified).clickHouseOrEmpty().scalar.scope);
  auto duplicate = compile(dialect, "WITH 1 AS v, 2 AS v SELECT v", options);
  CHECK(duplicate->syntaxValid && has(*duplicate, DiagnosticCode::DuplicateAlias));

  // Each use is a reference, even when the fully expanded tree would double at every step.
  std::string chain = "WITH 1 AS x0";
  for (int i = 1; i <= 24; ++i) {
    const auto previous = "x" + std::to_string(i - 1);
    chain += ", " + previous + " + " + previous + " AS x" + std::to_string(i);
  }
  auto linear = compile(dialect, chain + " SELECT x24", options);
  success(*linear);
  const auto &q = linear->model.front();
  CHECK(q.expressions.size() < 100 && q.ext().clickHouseScalars.size() == 25);
  for (std::size_t i = 1; i < q.ext().clickHouseScalars.size(); ++i) {
    const auto &sum = q.expressions.at(q.ext().clickHouseScalars[i].expression);
    CHECK(sum.operands.size() == 2);
    for (const auto operand : sum.operands)
      CHECK(q.expressions.at(operand).clickHouseOrEmpty().scalar.expression == q.ext().clickHouseScalars[i - 1].expression);
  }
}

void clickHouseMergeSources() {
  constexpr auto dialect = Dialect::MySQL;
  LanguageOptions options;
  options.extension = SqlExtension::ClickHouse;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "merge", {{"unrelated", ValueType::Integer}}});
  const std::string sql = "SELECT m.id FROM merge('app', '^orders_.*') AS m WHERE m.qty > 0";
  const auto verify = [&](const std::string &source) {
    auto parsed = compile(dialect, source, options, &catalog, {"app", "app", dialect});
    success(*parsed);
    const auto &query = parsed->model.front();
    const auto &table = query.tables.at(0);
    CHECK(table.clickHouseMerge && !table.definition && !query.catalogChecked);
    CHECK(table.alias == "m");
    const auto &merge = *table.clickHouseMerge;
    CHECK(merge.database && merge.tablePattern && merge.database != merge.tablePattern);
    CHECK(parsed->source.slice(query.expressions.at(merge.database).origin) == "'app'");
    CHECK(parsed->source.slice(query.expressions.at(merge.tablePattern).origin) == "'^orders_.*'");
    CHECK(dumpAST(*parsed).find("\"clickHouseMerge\":") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"clickHouseMerge\":") != std::string::npos);
  };
  verify(sql);
  FormatOptions formatting;
  formatting.language = options;
  const auto formatted = formatSql(dialect, sql, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto pattern = compile(dialect, "SELECT * FROM merge('^log_')", options);
  success(*pattern);
  CHECK(pattern->model.front().tables.front().clickHouseMerge);
  CHECK(!pattern->model.front().tables.front().clickHouseMerge->database);
  CHECK(!compile(dialect, sql)->syntaxValid);
}

void drillFileTableRetainsInlineTypes() {
  const auto dialect = Dialect::Drill;
  const std::string sql =
      "select t.account, t.amount, t.extra from table(dfs.tmp.`sample.csv`(type=>'text', extractHeader=>true, "
      "schema=>'inline=(account VARCHAR NOT NULL, amount DECIMAL(8,2)) "
      "PROPERTIES {`drill.strict`=`true`}')) t;";
  const auto verify = [dialect](const std::string &source) {
    const auto parsed = compile(dialect, source);
    success(*parsed);
    const auto &read = parsed->model.front();
    const auto &table = read.tables.front();
    CHECK(table.name == (std::vector<std::string>{"dfs", "tmp", "sample.csv"}));
    CHECK(table.drillFileRead && table.drillFileRead->strict);
    CHECK(table.drillFileRead->schemaKind == DrillFileRead::SchemaKind::Inline);
    CHECK(table.drillFileRead->options.size() == 3);
    CHECK(table.drillFileRead->fields.at(0).notNull);
    const auto &amount = table.drillFileRead->fields.at(1);
    CHECK(parsed->source.slice(amount.origin) == "amount DECIMAL(8,2)");
    CHECK(!table.definition->complete && table.definition->columns.size() == 2);
    const auto &projection = read.expressions.at(read.projections.at(1).expression);
    CHECK(projection.binding.has_value());
    const auto &type = parsed->model.types.get(projection.sqlType);
    CHECK(type.family == TypeFamily::Decimal && type.precision == 8 && type.scale == 2);
    CHECK(dumpModel(*parsed).find("\"drillFileRead\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto malformed = compile(dialect,
      "SELECT * FROM TABLE(dfs.tmp.`file.csv`(schema=>'inline=(account VARCHAR total INT)'));");
  CHECK(!malformed->diagnostics.empty());
  CHECK(malformed->source.slice(malformed->diagnostics.front().range) == "total");
}

void crateDbTableModel() {
  LanguageOptions options;
  options.extension = SqlExtension::CrateDb;
  const auto result = compile(Dialect::PostgreSQL,
      "CREATE TABLE doc.events (id BIGINT, title TEXT INDEX USING FULLTEXT WITH (analyzer='simple'), "
      "tags ARRAY(ARRAY(TEXT)), attributes OBJECT(STRICT) AS (day DATE, label TEXT), "
      "INDEX search USING FULLTEXT (title, attributes['label'])) "
      "PARTITIONED BY (attributes['day']) CLUSTERED BY (id) INTO 2 SHARDS "
      "WITH (number_of_replicas='0-all');", options);
  success(*result);
  const auto &query = result->model.front();
  CHECK(query.ddl->name == (std::vector<std::string>{"doc", "events"}));
  const auto &layout = *query.ddl->crateTable;
  CHECK(layout.routing->column == "id" && layout.shards == 2 && layout.clusterOrigin);
  CHECK(layout.partitions.front().column == "attributes" &&
        layout.partitions.front().fields == std::vector<std::string>{"day"});
  CHECK(layout.fullTextIndexes.front().columns.at(1).fields == std::vector<std::string>{"label"});
  CHECK(query.ddl->definitions.at(1).crateIndex->analyzer == "simple");
  CHECK(query.ddl->definitions.at(2).type.arrayDimensions == 2);
  const auto &object = query.ddl->definitions.at(3).type;
  CHECK(object.structured && object.modifiers == std::vector<std::string>{"STRICT"});
  CHECK(query.expressions.at(layout.settings.front().expression).value == "0-all");
  CHECK(dumpModel(*result).find("\"crateTable\":") != std::string::npos);
}

void crateDbObjectExpressionModel() {
  const DialectProfile profile{Dialect::PostgreSQL, SqlExtension::CrateDb};
  LanguageOptions options;
  options.extension = profile.extension;
  const std::string sql =
      "create table inventory (item object(strict) as (\"Mixed\" int), "
      "batches array(object(strict) as (pieces bigint))); "
      "select {qty=2, \"Label\"='bolt'}, item['Mixed'], batches['pieces'], batches[2]['pieces'], "
      "[{x=1},{y=2}]['x'] from inventory; "
      "set error_on_unknown_object_key = false; select {a=1}['missing'];";
  const auto verify = [&](const std::string &source) {
    const auto compiled = compile(profile.dialect, source, options);
    success(*compiled);
    const auto &query = compiled->model.at(compiled->model.roots.at(1) - 1);
    const auto &object = query.expressions.at(query.projections.at(0).expression);
    CHECK(object.kind == ExprKind::CrateObject);
    CHECK(object.name == (std::vector<std::string>{"qty", "Label"}));
    CHECK(compiled->source.slice(object.origin).find("qty") != std::string_view::npos);
    const auto projected = [&](std::size_t ordinal) -> const SqlType & {
      return compiled->model.types.get(query.expressions.at(query.projections.at(ordinal).expression).sqlType);
    };
    CHECK(projected(0).structured && projected(0).structured->names == object.name);
    CHECK(projected(1).family == TypeFamily::Integer && projected(1).bits == 32);
    CHECK(projected(2).family == TypeFamily::Integer && projected(2).bits == 64 && projected(2).arrayDimensions == 1);
    CHECK(projected(3).family == TypeFamily::Integer && projected(3).bits == 64 && projected(3).arrayDimensions == 0);
    CHECK(projected(4).family == TypeFamily::Integer && projected(4).arrayDimensions == 1);
    CHECK(!compiled->model.at(compiled->model.roots.back() - 1).context.crateErrorOnUnknownObjectKey.value());
    CHECK(dumpModel(*compiled).find("\"crateObject\"") != std::string::npos);
    const auto emitted = generateExpression(compiled->model, query.id, query.projections.at(0).expression, profile);
    CHECK(emitted.ok());
    success(*compile(profile.dialect, "SELECT " + emitted.sql, options));
  };
  verify(sql);
  FormatOptions format;
  format.language = options;
  const auto formatted = formatSql(profile.dialect, sql, {}, format);
  CHECK(formatted.diagnostics.empty());
  verify(formatted.sql);
}

void ydbTableAndParameterModel() {
  const auto result = compile(Dialect::Ydb,
      "DECLARE $Id AS Uint64?; DECLARE $Id AS Uint32; SELECT $Id; "
      "CREATE TABLE audit (Created Timestamp NOT NULL, Id Uint64 NOT NULL, PRIMARY KEY(Created,Id)) "
      "PARTITION BY HASH(Id) WITH (STORE=COLUMN, AUTO_PARTITIONING_MIN_PARTITIONS_COUNT=8, "
      "TTL=Interval('PT2H5.5S') ON Created);");
  success(*result);
  CHECK(result->model.at(0).ext().ydbDeclaration->optional);
  const auto &read = result->model.at(2);
  const auto &bound = read.expressions.at(read.projections.front().expression);
  const auto &type = result->model.types.get(bound.sqlType);
  CHECK(type.family == TypeFamily::Integer && type.bits == 64 && type.unsignedInteger == true);
  CHECK(type.nullability == Nullability::Nullable);
  const auto &layout = *result->model.at(3).ddl->ydbTable;
  CHECK(layout.storage == YdbStorage::Column && layout.partitions == std::vector<std::string>{"Id"});
  CHECK(layout.settings.at(1).integer == 8 && layout.ttl->column == "Created");
  CHECK(layout.ttl->tiers.front().microseconds == 7205500000ULL);
  const auto dump = dumpModel(*result);
  CHECK(dump.find("\"ydbDeclaration\":") != std::string::npos);
  CHECK(dump.find("\"ydbTable\":") != std::string::npos);
}

void ydbIndexesThroughScriptContext() {
  const auto dialect = Dialect::Ydb;
  const std::string sql =
      "CREATE TABLE records (id Uint64, email Utf8, flag Bool, PRIMARY KEY(id), "
      "INDEX i GLOBAL ASYNC ON(email) COVER(flag)); "
      "ALTER TABLE records RENAME INDEX i TO renamed; "
      "SELECT r.flag FROM records VIEW renamed AS r; "
      "SELECT id FROM records VIEW PRIMARY KEY;";
  const auto verify = [&](const std::string &source) {
    auto parsed = compile(dialect, source);
    success(*parsed);
    const auto &index = parsed->model.at(0).ddl->tableIndexes.front();
    CHECK(index.name == "i" && index.global && !index.unique);
    CHECK(index.ydb && index.ydb->asynchronous);
    CHECK(index.ydb->keyColumns == std::vector<std::string>{"email"});
    CHECK(index.ydb->coveredColumns == std::vector<std::string>{"flag"});
    CHECK(parsed->source.slice(index.ydb->coveredOrigins.front()) == "flag");
    const auto &table = parsed->model.at(2).tables.front();
    CHECK(table.ydbIndexView && table.ydbIndexView->index == "renamed");
    CHECK(table.definition && table.definition->ydbIndexes->count("renamed") == 1);
    CHECK(table.definition->ydbIndexes->count("i") == 0);
    const auto &primary = parsed->model.at(3).tables.front().ydbIndexView;
    CHECK(primary && !primary->index);
    CHECK(dumpAST(*parsed).find("\"ydbIndexView\":") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"ydbIndex\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto stale = compile(dialect, sql + " SELECT id FROM records VIEW i;");
  CHECK(!stale->ok() && has(*stale, DiagnosticCode::InvalidQueryShape));
  CHECK(stale->source.slice(stale->diagnostics.back().range) == "i");
}

void monetDbSchemaSelection() {
  constexpr auto dialect = Dialect::MonetDb;
  const std::string sql =
      "CREATE TABLE main_schema.ledger (debit INT); "
      "CREATE TABLE \"ExactCase\".ledger (credit DOUBLE); "
      "SET SCHEMA main_schema; BEGIN TRANSACTION; "
      "SET CURRENT_SCHEMA \"ExactCase\"; ROLLBACK; "
      "SELECT credit, current_schema FROM ledger;";
  const auto verify = [&](const std::string &text) {
    const auto result = compile(dialect, text);
    success(*result);
    const auto &roots = result->model.roots;
    const auto &use = result->model.at(roots.at(4) - 1);
    CHECK(use.useSchema == "ExactCase" && use.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
    const auto &query = result->model.at(roots.back() - 1);
    CHECK(query.context.schema == "ExactCase" && query.tables.front().definition->schema == "ExactCase");
    const auto &current = query.expressions.at(query.projections.at(1).expression);
    CHECK(current.kind == ExprKind::Call && current.value == "KEYWORD" && current.type == ValueType::String);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
}

void monetDbIndexAndAccessModel() {
  constexpr auto dialect = Dialect::MonetDb;
  const std::string sql =
      "CREATE TABLE sales.sensor (id INT, label VARCHAR(20)); "
      "CREATE UNIQUE INDEX staged ON sales.sensor(id,label); "
      "ALTER TABLE sales.sensor SET READ ONLY; "
      "CREATE IMPRINTS INDEX search_name ON sales.sensor(label); "
      "CREATE ORDERED INDEX ordered_sensor ON sales.sensor(id,label); "
      "DROP INDEX sales.ordered_sensor; "
      "ALTER TABLE sales.sensor SET INSERT ONLY; "
      "INSERT INTO sales.sensor(id) VALUES (1);";
  const auto verify = [&](const std::string &text) {
    const auto compiled = compile(dialect, text);
    success(*compiled);
    const auto &roots = compiled->model.roots;
    const auto &ordinary = *compiled->model.at(roots.at(1) - 1).ddl;
    CHECK(ordinary.hasExt<MonetDbIndexSyntax>() && ordinary.getExt<MonetDbIndexSyntax>()->kind == MonetDbIndexKind::Declared);
    CHECK(ordinary.getExt<MonetDbIndexSyntax>()->uniqueSpelling && !ordinary.unique && ordinary.keys.size() == 2);
    CHECK(compiled->source.slice(ordinary.getExt<MonetDbIndexSyntax>()->tableOrigin) == "sales.sensor");
    const auto &imprints = compiled->model.at(roots.at(3) - 1);
    CHECK(imprints.ddl->getExt<MonetDbIndexSyntax>()->kind == MonetDbIndexKind::Imprints);
    CHECK(imprints.tables.front().definition->monetDbAccessMode == MonetDbAccessMode::ReadOnly);
    const auto &ordered = *compiled->model.at(roots.at(4) - 1).ddl;
    CHECK(ordered.getExt<MonetDbIndexSyntax>()->kind == MonetDbIndexKind::Ordered && ordered.keys.size() == 2);
    const auto &insert = compiled->model.at(roots.back() - 1);
    CHECK(insert.target->definition->monetDbAccessMode == MonetDbAccessMode::InsertOnly);
    CHECK(dumpAST(*compiled).find("\"monetDbIndex\":") != std::string::npos);
    CHECK(dumpModel(*compiled).find("\"monetDbTableAccess\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
  const auto transaction = compile(dialect,
      "CREATE TABLE sales.sensor (id INT); "
      "SET LOCAL TRANSACTION ISOLATION LEVEL SNAPSHOT; "
      "ALTER TABLE sales.sensor SET READ ONLY; ROLLBACK; "
      "INSERT INTO sales.sensor VALUES (1);");
  success(*transaction);
  const auto &begin = *transaction->model.at(transaction->model.roots.at(1) - 1).transaction;
  CHECK(begin.action == TransactionAction::Begin && begin.isolation == TransactionIsolation::Snapshot);
  const auto &afterRollback = transaction->model.at(transaction->model.roots.back() - 1);
  CHECK(afterRollback.target->definition &&
        afterRollback.target->definition->monetDbAccessMode == MonetDbAccessMode::ReadWrite);
}

void monetDbMergeTableModel() {
  const auto result = compile(Dialect::MonetDb,
      "CREATE MERGE TABLE audit (id INT, event_date DATE) PARTITION BY RANGE ON(event_date); "
      "ALTER TABLE audit ADD TABLE archived AS PARTITION FROM RANGE MINVALUE "
      "TO DATE '2026-07-01' WITH NULL VALUES;");
  success(*result);
  const auto &table = result->model.front();
  const auto &layout = *table.ddl->monetDbTable;
  CHECK(layout.kind == MonetDbTableKind::Merge && layout.strategy == MonetDbPartitionStrategy::Range);
  CHECK(layout.namedColumn && table.expressions.at(layout.key).binding);
  CHECK(table.expressions.at(layout.key).name == std::vector<std::string>{"event_date"});
  const auto &link = *result->model.at(1).ddl->monetDbLink;
  CHECK(link.action == MonetDbTableAction::Add && link.bound == MonetDbPartitionBound::Range);
  CHECK(!link.lower && link.upper && link.withNullValues);
  CHECK(link.relation == std::vector<std::string>{"archived"});
  const auto strings = compile(Dialect::MonetDb, R"sql(SELECT R'	', E'	', X'0 0';)sql");
  success(*strings);
  const auto &query = strings->model.front();
  CHECK(query.expressions.at(query.projections.at(0).expression).value == "\t");
  CHECK(query.expressions.at(query.projections.at(1).expression).value == "	");
  CHECK(query.expressions.at(query.projections.at(2).expression).value == "00");
}

void monetDbUnicodeTokens() {
  const auto dialect = Dialect::MonetDb;
  const std::string sql = R"sql(
CREATE TABLE U&"\8868" (U&"\5217" INT, U&"A""B" INT, "A""B" INT);
select u&'\4E2D', U&'\+01F680', U&'!00' /* split escape */ R'41' UESCAPE E'\041',
       U&"\5217", U&"A""B", U&"A\0022B" from "表";
)sql";
  const auto verifyValues = [dialect](const std::string &source) {
    const auto result = compile(dialect, source);
    success(*result);
    const auto &query = result->model.at(1);
    const auto projection = [&](std::size_t index) -> const auto & {
      return query.expressions.at(query.projections.at(index).expression);
    };
    CHECK(projection(0).value == "中");
    CHECK(projection(1).value == "🚀");
    CHECK(projection(2).value == "A");
    CHECK(result->source.slice(projection(2).origin) == R"sql(U&'!00' /* split escape */ R'41' UESCAPE E'\041')sql");
    CHECK(projection(3).name == std::vector<std::string>{"列"} && projection(3).binding);
    CHECK(projection(4).name == std::vector<std::string>{R"(A""B)"} && projection(4).binding);
    CHECK(projection(5).name == std::vector<std::string>{R"(A"B)"} && projection(5).binding);
  };
  verifyValues(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.diagnostics.empty());
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  verifyValues(formatted.sql);
  const auto invalid = compile(dialect, R"sql(SELECT U&'!0041' UESCAPE '!!';)sql");
  CHECK(!invalid->diagnostics.empty());
  CHECK(invalid->source.slice(invalid->diagnostics.front().range) == "'!!'");
}

void hologresTableOptions() {
  const auto dialect = parseDialectProfile("hologres");
  CHECK(dialect && dialect->dialect == Dialect::PostgreSQL && dialect->extension == SqlExtension::Hologres);
  LanguageOptions options;
  options.extension = dialect->extension;
  const auto result = compile(dialect->dialect,
      "CREATE TABLE events (id BIGINT PRIMARY KEY, category TEXT) "
      "WITH (orientation='row,column', distribution_key='id', clustering_key='id:desc', "
      "dictionary_encoding_columns='category:auto', time_to_live_in_seconds='3153600000');", options);
  success(*result);
  const auto &properties = *result->model.front().ddl->hologresProperties;
  CHECK(properties.size() == 5 && properties[0].orientation == HologresOrientation::Hybrid);
  CHECK(properties[1].columns.at(0).name == "id");
  CHECK(properties[2].columns.at(0).mode == HologresColumnMode::Descending);
  CHECK(properties[3].columns.at(0).mode == HologresColumnMode::Auto);
  CHECK(properties[4].ttlSeconds == 3153600000ULL);
  CHECK(result->source.slice(properties[3].valueOrigin) == "'category:auto'");
  CHECK(dumpModel(*result).find("\"hologresProperties\":") != std::string::npos);
}

void gBaseSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::GBase8a;
  const auto analytic = compile(Dialect::MySQL,
      "CREATE TABLE events (id BIGINT) DISTRIBUTED BY ('id'); "
      "CREATE TABLE dimension (name VARCHAR(24)) REPLICATED;", options);
  success(*analytic);
  const auto &hash = *analytic->model.at(0).ddl->mppLayout;
  CHECK(hash.placement == MppPlacement::Hash && (hash.distributionColumns == std::vector<std::string>{"id"}));
  CHECK(analytic->model.at(1).ddl->mppLayout->placement == MppPlacement::Replicated);
  options.extension = SqlExtension::GBase8s;
  const auto transactional = compile(Dialect::Informix,
      "CREATE DATABASE fixture IN rootdbs WITH BUFFERED LOG NLSCASE INSENSITIVE; "
      "CREATE STANDARD TABLE events (id INT) FRAGMENT BY EXPRESSION "
      "PARTITION a id IN (1, 2) IN rootdbs, PARTITION b REMAINDER IN rootdbs LOCK MODE ROW;", options);
  success(*transactional);
  const auto &db = *transactional->model.at(0).ddl->gbase8sLayout;
  CHECK(db.logging == GBase8sDatabaseLogging::Buffered && db.nlsCaseInsensitive == true && db.dbspace == "rootdbs");
  const auto &tableQuery = transactional->model.at(1);
  const auto &table = *tableQuery.ddl->gbase8sLayout;
  CHECK(table.tableKind == GBase8sTableKind::Standard && table.lockMode == GBase8sLockMode::Row);
  const auto &entries = table.fragmentation->entries;
  CHECK(entries.size() == 2 && entries[0].name == "a" && entries[1].remainder && entries[1].dbspace == "rootdbs");
  const auto &predicate = tableQuery.expressions.at(entries[0].predicate);
  CHECK(predicate.kind == ExprKind::In);
  CHECK(tableQuery.expressions.at(predicate.operands.front()).binding.has_value());
  CHECK(dumpModel(*transactional).find("\"fragmentation\":") != std::string::npos);
}

void ioTDbTreeFrontend() {
  constexpr auto dialect = Dialect::IoTDbTree;
  const auto compiled = compile(dialect,
      "CREATE DATABASE root.Forge; "
      "CREATE ALIGNED TIMESERIES root.Forge.floor.device(Temperature(celsius) INT64 ENCODING=RLE, Active BOOLEAN); "
      "INSERT INTO root.Forge.floor.device(time, Temperature, Active) ALIGNED VALUES(1, 21, true); "
      "SELECT Temperature, celsius FROM root.Forge.floor.device WHERE time < 2026-12-05T12:00:00.123+08:00; "
      "SELECT * FROM root.Forge.** LIMIT 4 SLIMIT 3 SOFFSET 0 ALIGN BY DEVICE; "
      "SHOW DEVICES root.Forge.** WITH DATABASE; "
      "DELETE TIMESERIES root.Forge.floor.device.Temperature; "
      "SELECT Temperature, Active FROM root.Forge.floor.device;");
  success(*compiled);
  const auto &tree = *compiled->model.at(1).ddl->iotDbTree;
  CHECK(tree.aligned && tree.measurements[0].name == "Temperature");
  CHECK(tree.measurements[0].alias == "celsius" && tree.measurements[0].encoding == "RLE");
  CHECK(compiled->model.at(2).ext().iotDbAlignedWrite);
  const auto &before = compiled->model.at(3);
  CHECK(before.tables[0].name == (std::vector<std::string>{"root", "Forge", "floor", "device"}));
  CHECK(before.expressions.at(before.projections[0].expression).binding);
  CHECK(before.expressions.at(before.projections[1].expression).binding);
  CHECK(compiled->model.types.get(before.expressions.at(before.projections[0].expression).sqlType).bits == 64);
  const auto &date = before.expressions.at(before.expressions.at(before.where).operands[1]);
  CHECK(date.kind == ExprKind::TypedLiteral && date.value == "2026-12-05T12:00:00.123+08:00");
  const auto &wild = compiled->model.at(4);
  CHECK(wild.tables[0].iotDbWildcards == std::vector<std::size_t>{2});
  CHECK(wild.ext().iotDbRead->alignment == IoTDbTreeAlignment::Device);
  CHECK(wild.ext().iotDbRead->seriesLimit == 3 && wild.ext().iotDbRead->seriesOffset == 0);
  CHECK(compiled->model.at(5).ext().iotDbCommand->kind == IoTDbTreeCommandKind::ShowDevices);
  CHECK(compiled->model.at(5).ext().iotDbCommand->withDatabase);
  const auto &after = compiled->model.at(7);
  CHECK(!after.expressions.at(after.projections[0].expression).binding);
  CHECK(after.expressions.at(after.projections[1].expression).binding);
  CHECK(dumpModel(*compiled).find("\"iotDbWildcards\":[2]") != std::string::npos);
}

void xuguAndGBase8cFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::XuguDb;
  const auto xugu = compile(Dialect::Oracle,
      "CREATE TABLE logs (id INT, created DATETIME) "
      "PARTITION BY RANGE(created) INTERVAL 5 DAY PARTITIONS (early VALUES LESS THAN('2025-01-01 00:00:00')); "
      "CREATE TABLE sites (id INT, city VARCHAR(40)) PARTITION BY LIST(city) PARTITIONS (('Chengdu'),(OTHERVALUES)) "
      "SUBPARTITION BY HASH(id) SUBPARTITIONS 4; "
      "INSERT INTO sites (id, city) VALUES (1,'Chengdu')(2,'Wuhan'); "
      "SELECT id FROM sites SUBPARTITION (first_part);", options);
  success(*xugu);
  const auto &dated = xugu->model.at(0);
  const auto &range = dated.ddl->xuguPartitions->primary;
  CHECK(range.method == PartitionMethod::Range && range.keys == std::vector<std::string>{"CREATED"});
  CHECK(range.interval && range.interval->amount == 5 && range.interval->unit == IntervalUnit::Day);
  CHECK(range.entries[0].name == "EARLY");
  CHECK(dated.expressions.at(range.entries[0].values[0]).value == "2025-01-01 00:00:00");
  const auto &list = *xugu->model.at(1).ddl->xuguPartitions;
  CHECK(list.primary.entries[1].boundary == XuguPartitionBoundary::OtherValues);
  CHECK(list.secondary && list.secondary->count == 4);
  CHECK(xugu->model.at(2).rows.size() == 2);
  const auto &scan = xugu->model.at(3).tables[0];
  CHECK(scan.xuguSubpartition && scan.partitionSelection == std::vector<std::string>{"FIRST_PART"});
  CHECK(dumpModel(*xugu).find("\"xuguSubpartition\":true") != std::string::npos);

  options.extension = SqlExtension::GBase8c;
  const auto gbase = compile(Dialect::PostgreSQL,
      "CREATE TABLE orders (id INT, qty BIGINT) WITH (orientation=column) COMPRESS "
      "DISTRIBUTE BY HASH(id,qty) TO GROUP default_group; "
      "ALTER TABLE orders DISTRIBUTE BY MODULO (qty) TO NODE (dn1,dn2);", options);
  success(*gbase);
  const auto &table = *gbase->model.at(0).ddl;
  CHECK(table.getExt<GBase8cStorage>()->orientation == GBase8cOrientation::Column && table.getExt<GBase8cStorage>()->compressed == true);
  CHECK(table.mppLayout->targetGroup == "default_group");
  CHECK(table.mppLayout->distributionColumns == (std::vector<std::string>{"id", "qty"}));
  const auto &alter = *gbase->model.at(1).ddl->mppLayout;
  CHECK(alter.placement == MppPlacement::Modulo);
  CHECK(alter.targetNodes == (std::vector<std::string>{"dn1", "dn2"}));
}

void goldenDbAndManticoreFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::GoldenDb;
  const auto golden = compile(Dialect::MySQL,
      "CREATE TABLE archive (id INT PRIMARY KEY, tag VARCHAR(30), GLOBAL UNIQUE INDEX uq_tag(tag)) "
      "DISTRIBUTED BY RANGE(id)(older VALUES LESS THAN(100), current_group VALUES LESS THAN(MAXVALUE)); "
      "CREATE GLOBAL INDEX search_tag ON archive(tag);", options);
  success(*golden);
  const auto &ddl = *golden->model.at(0).ddl;
  CHECK(ddl.tableIndexes[0].global && ddl.tableIndexes[0].unique);
  const auto &distribution = *ddl.goldenDistribution;
  CHECK(distribution.range && distribution.keys == std::vector<std::string>{"id"});
  CHECK(distribution.shards[0].group == "older" && distribution.shards[1].maximum);
  CHECK(golden->model.at(0).expressions.at(distribution.shards[0].bound[0]).value == "100");
  CHECK(golden->model.at(1).ddl->globalIndex);
  CHECK(dumpModel(*golden).find("\"globalIndex\":true") != std::string::npos);

  options.extension = SqlExtension::ManticoreSearch;
  const auto search = compile(Dialect::MySQL,
      "CREATE TABLE posts (title TEXT, tag STRING ATTRIBUTE INDEXED, content TEXT STORED) morphology='stem_en'; "
      "SELECT id, WEIGHT() FROM posts WHERE MATCH('@title quesail') "
      "OPTION ranker=expr('sum(lcs)'), max_matches=100, field_weights=(title=10); SHOW META LIKE 'total%';", options);
  success(*search);
  const auto &fields = search->model.at(0).ddl->definitions;
  CHECK(fields[0].manticoreText->stored && fields[0].manticoreText->indexed);
  CHECK(fields[1].manticoreText->attribute && !fields[1].manticoreText->stored);
  const auto &query = search->model.at(1);
  CHECK(query.expressions.at(query.projections[0].expression).binding);
  CHECK(search->model.types.get(query.expressions.at(query.projections[1].expression).sqlType).bits == 64);
  CHECK(query.expressions.at(query.where).value == "MANTICORE_MATCH");
  CHECK(query.ext().manticoreOptions->size() == 3);
  CHECK((query.ext().manticoreOptions->at(2).weights ==
         std::vector<std::pair<std::string, std::uint64_t>>{{"title", 10}}));
  CHECK(search->model.at(2).inspection->kind == InspectionKind::ManticoreMeta);
  CHECK(dumpModel(*search).find("\"manticoreOptions\":") != std::string::npos);
}

void transwarpSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::Inceptor;
  const auto inceptor = compile(Dialect::SparkSql,
      "CREATE TABLE logs (tenant INT, id BIGINT, note STRING COMMENT 'text') PARTITIONED BY (day DATE) "
      "CLUSTERED BY (tenant) SORTED BY (id DESC) INTO 8 BUCKETS STORED AS HOLODESK "
      "TBLPROPERTIES ('holodesk.storage.format'='row', 'holodesk.rowkey'='tenant,id'); "
      "ALTER TABLE logs ADD SECONDARY INDEX(note); SELECT day FROM logs;", options);
  success(*inceptor);
  const auto &layout = *inceptor->model.at(0).ddl->transwarpLayout;
  CHECK(layout.format == "HOLODESK" && layout.bucketCount == 8);
  CHECK(layout.rowKey == (std::vector<std::string>{"tenant", "id"}));
  CHECK(layout.order[0].column == "id" && layout.order[0].descending);
  CHECK(layout.partitionColumns[0].name == "day");
  CHECK(inceptor->model.at(1).ddl->transwarpSecondaryIndex->column == "note");
  const auto &select = inceptor->model.at(2);
  const auto &projected = select.expressions.at(select.projections[0].expression);
  CHECK(projected.binding);
  CHECK(inceptor->model.types.get(projected.sqlType).family == TypeFamily::Date);

  options.extension = SqlExtension::ArgoDb;
  const auto argo = compile(Dialect::SparkSql,
      "CREATE EXTERNAL TABLE events (event_id BIGINT) STORED AS CSVFILE "
      "LOCATION '/datasets/events.csv' TBLPROPERTIES ('field.delim'='|'); "
      "CREATE TABLE expiring (id BIGINT) STORED AS HOLODESK TBLPROPERTIES ('argodb.ttl'='3600');", options);
  success(*argo);
  const auto &external = *argo->model.at(0).ddl->transwarpLayout;
  CHECK(external.external && external.location == "/datasets/events.csv");
  CHECK(argo->model.at(1).ddl->transwarpLayout->properties[0].value == "3600");
  CHECK(dumpModel(*argo).find("\"transwarpLayout\":") != std::string::npos);
}

void doltgresAndIvorySqlFrontends() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::Doltgres;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "tracks", {{"id", ValueType::Integer}}, true, true});
  auto historical = compile(pg, "SELECT old_column FROM tracks AS OF SYSTEM TIME 'HEAD~'; "
                                "DESCRIBE tracks AS OF 'HEAD~';", options, &catalog, {"app", "public", pg});
  success(*historical);
  const auto &query = historical->model.at(0);
  const auto &revision = *query.tables[0].doltRevision;
  CHECK(revision.explicitSystemTime && !revision.ignoredOnCte);
  CHECK(!query.tables[0].definition);
  CHECK(query.expressions.at(revision.expression).value == "HEAD~");
  const auto &describe = historical->model.at(1);
  CHECK(!describe.inspection->doltRevision->explicitSystemTime);
  CHECK(describe.expressions.at(describe.inspection->doltRevision->expression).value == "HEAD~");
  CHECK(dumpModel(*historical).find("\"explicitSystemTime\":true") != std::string::npos);

  options.extension = SqlExtension::IvorySql;
  auto ivory = compile(pg, "SET ivorysql.compatible_mode=oracle; "
      "CREATE TABLE prices(total NUMBER(9,2), label VARCHAR2(12)); "
      "SELECT total, label FROM prices; SELECT SYSDATE, SYSTIMESTAMP, 1::NUMBER(70,2) FROM dual; "
      "BEGIN; SET LOCAL ivorysql.compatible_mode=pg; SELECT 4::sys.NUMBER(8,1); ROLLBACK; "
      "SELECT dummy FROM dual; RESET ivorysql.compatible_mode; SELECT 1;", options);
  success(*ivory);
  const auto &model = ivory->model;
  const auto type = [&](std::size_t queryIndex, std::size_t projectionIndex) -> const SqlType & {
    const auto &select = model.at(queryIndex);
    return model.types.get(select.expressions.at(select.projections.at(projectionIndex).expression).sqlType);
  };
  CHECK(type(2, 0).family == TypeFamily::Decimal && type(2, 0).precision == 9 && type(2, 0).scale == 2);
  CHECK(type(2, 1).family == TypeFamily::VarCharacter && type(2, 1).length == 12);
  CHECK(type(3, 0).family == TypeFamily::Date && type(3, 1).family == TypeFamily::Timestamp);
  CHECK(type(3, 2).precision == 70);
  CHECK(model.at(6).context.ivorySqlMode == IvorySqlMode::PostgreSQL && type(6, 0).precision == 8);
  CHECK(model.at(8).context.ivorySqlMode == IvorySqlMode::Oracle);
  CHECK(model.at(10).context.ivorySqlMode == IvorySqlMode::PostgreSQL);
}

void sunDbAndOscarFrontends() {
  constexpr auto dialect = Dialect::Oracle;
  LanguageOptions options;
  options.extension = SqlExtension::SunDb;
  auto sunDb = compile(dialect,
      "CREATE TABLE sales (site VARCHAR(40), PRIMARY KEY(site)) SHARDING BY LIST(site) "
      "SHARD producers VALUES IN ('north', 'west') AT CLUSTER GROUP g1, "
      "SHARD other VALUES IN (DEFAULT) AT CLUSTER GROUP g2; ALTER TABLE sales REBALANCE;", options);
  success(*sunDb);
  const auto &create = sunDb->model.at(0);
  const auto &placement = *create.ddl->sunDbLayout;
  CHECK(placement.placement == SunDbPlacement::List && !placement.clusterWide);
  CHECK(placement.keys == std::vector<std::string>{"SITE"});
  CHECK(placement.shards.at(0).group == "G1");
  CHECK(create.expressions.at(placement.shards.at(0).values.at(1)).value == "west");
  CHECK(placement.shards.at(1).boundary == SunDbBoundary::Default);
  CHECK(sunDb->model.at(1).ddl->sunDbLayout->placement == SunDbPlacement::Rebalance);
  CHECK(dumpModel(*sunDb).find("\"placement\":\"LIST\"") != std::string::npos);

  options.extension = SqlExtension::Oscar;
  auto oscar = compile(dialect,
      "CREATE TABLESPACE archive DATAFILE '/data/archive.dbf' SIZE 100M AUTOEXTEND ON NEXT 10M; SELECT version();",
      options);
  success(*oscar);
  const auto &storage = *oscar->model.at(0).ext().oracleStorage;
  CHECK(storage.action == OracleStorageAction::Create && storage.name == "ARCHIVE");
  CHECK(storage.files.at(0).name == "/data/archive.dbf");
  CHECK(storage.files.at(0).size->bytes() == 100 * 1024 * 1024);
  CHECK(storage.files.at(0).autoextend->next->bytes() == 10 * 1024 * 1024);
  const auto &select = oscar->model.at(1);
  const auto &result = select.expressions.at(select.projections.at(0).expression);
  CHECK(oscar->model.types.get(result.sqlType).family == TypeFamily::String);
}

void highGoLegacyCompatibility() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::HighGo;
  options.nativeProductVersion = parseEngineVersion("9.0");
  options.postgresMajor = 9;
  const std::string package = "CREATE OR REPLACE PACKAGE quesail.pkg AS PROCEDURE log_event(p_id IN number); END pkg;";
  for (const std::string eol : {"\n", "\r\n", "\r"}) {
    for (const std::string slash : {"/", "/ -- done", "/ /* done */"}) {
      const auto checked = checkSqlScript(dialect, package + eol + "  " + slash + eol + "SELECT 1;", options);
      CHECK(checked.ok() && checked.statements == 2);
    }
    CHECK(!checkSqlScript(dialect, package + eol + "/ 2" + eol + "SELECT 1;", options).ok());
  }
  const auto tags = compileRoutine(dialect, R"SQL(
CREATE FUNCTION fn_split_tags(p_tags text[])
RETURNS TABLE (tag text, tag_len integer) LANGUAGE sql IMMUTABLE AS $$
  SELECT t, length(t) FROM unnest(p_tags) AS t
$$;
)SQL", options);
  if (!tags.ok()) throw std::runtime_error(tags.diagnostics.front().message);
  const auto parameter = tags.model.parameters.at(0);
  CHECK(tags.model.symbols.at(parameter).name == "p_tags");
  const auto &body = tags.model.nodes.at(tags.model.nodes.at(tags.model.rootBody).syntax.children.at(0)).code;
  const auto &select = body.at(body.roots.at(0) - 1);
  const auto &source = body.at(select.tables.at(0).query - 1);
  const auto &unnest = source.expressions.at(source.projections.at(0).expression);
  const auto &input = source.expressions.at(unnest.operands.at(0));
  CHECK(input.localSymbol == parameter);
  const auto &inputType = body.types.get(input.sqlType);
  CHECK(inputType.arrayDimensions == 1 && inputType.flavor == "TEXT");
  const auto &outputType = body.types.get(unnest.sqlType);
  CHECK(outputType.arrayDimensions == 0 && outputType.flavor == "TEXT");
  const auto signature = routineSignature(tags.model);
  CHECK(signature.kind == RoutineKind::TableFunction);

  const auto unsupported = {
      "CREATE SEQUENCE seq_audit_id AS BIGINT START WITH 1 INCREMENT BY 1 CACHE 50;",
      "CREATE TABLE dim_customer(customer_id bigint GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY);",
      "CREATE TABLE fact_order(qty int, unit_price numeric, amount numeric GENERATED ALWAYS AS (qty * unit_price) STORED);",
      "CREATE TABLE measurements(measured_on date) PARTITION BY RANGE(measured_on);",
  };
  for (const auto *sql : unsupported)
    CHECK(has(*compile(dialect, sql, options), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect,
      "CREATE SEQUENCE seq_audit_id START WITH 1 INCREMENT BY 1 CACHE 50; "
      "CREATE TABLE dim_customer(customer_id BIGSERIAL PRIMARY KEY);", options));
  CHECK(!compileRoutine(dialect, "CREATE PROCEDURE do_work() LANGUAGE plpgsql AS $$ BEGIN NULL; END $$;",
                        options).ok());
  options.postgresMajor.reset();
  success(*compile(dialect, unsupported.begin()[0], options));
  success(*compile(dialect, unsupported.begin()[1], options));
}

void vastbaseAndHighGoFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::Vastbase;
  const auto vastbase = compile(Dialect::PostgreSQL,
      "CREATE TABLE prices (id INT DELTA, price NUMBER(48,2), label VARCHAR2(80) DICTIONARY, "
      "PARTIAL CLUSTER KEY(id)) WITH (ORIENTATION=COLUMN, COMPRESSION='no'); "
      "SELECT price, label FROM prices;", options);
  success(*vastbase);
  const auto &ddl = *vastbase->model.at(0).ddl;
  CHECK(ddl.vastbaseLayout->orientation == TableStorageOrientation::Column);
  CHECK(ddl.vastbaseLayout->clusterKey == std::vector<std::string>{"id"});
  CHECK(ddl.vastbaseLayout->parameters.at(1).value == "no");
  CHECK(ddl.definitions.at(2).vastbaseCompression == VastbaseColumnCompression::Dictionary);
  const auto &query = vastbase->model.at(1);
  const auto &price = query.expressions.at(query.projections.at(0).expression);
  const auto &label = query.expressions.at(query.projections.at(1).expression);
  CHECK(price.binding && label.binding);
  CHECK(vastbase->model.types.get(price.sqlType).precision == 48);
  CHECK(vastbase->model.types.get(label.sqlType).length == 80);
  CHECK(vastbase->model.types.get(label.sqlType).lengthUnit == LengthUnit::Bytes);
  CHECK(dumpModel(*vastbase).find("\"vastbaseCompression\":\"DICTIONARY\"") != std::string::npos);

  options.extension = SqlExtension::HighGoMySql;
  constexpr auto mysql = Dialect::MySQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "sales", "orders", {{"item", ValueType::String}}, true, true});
  catalog.tables.push_back({"app", "archive", "orders", {{"closed", ValueType::Unknown}}, true, true});
  const auto highgo = compile(mysql,
      "USE sales; SELECT item FROM orders; USE archive; SELECT closed FROM orders; SELECT item FROM sales.orders;",
      options, &catalog, {"app", "public", mysql});
  success(*highgo);
  const auto &program = highgo->model;
  CHECK(program.at(0).useSchema == "sales" && program.at(2).useSchema == "archive");
  CHECK(program.at(1).context.schema == "sales" && program.at(1).context.database == "app");
  CHECK(program.at(3).context.schema == "archive" && program.at(3).context.database == "app");
  CHECK(program.at(1).tables.at(0).definition->schema == "sales");
  CHECK(program.at(3).tables.at(0).definition->schema == "archive");
  CHECK(program.at(4).tables.at(0).definition->schema == "sales");
  CHECK(dumpModel(*highgo).find("\"useSchema\":\"archive\"") != std::string::npos);

  const NameResolutionContext names{"app", "public", mysql};
  ScriptContext session(mysql, &catalog, names);
  const auto use = compile(mysql, "USE archive;", options, &session, names);
  success(*use);
  CHECK(!session.observe(use->model, use->model.roots.front()));
  const auto next = compile(mysql, "SELECT closed FROM orders;", options, &session, names);
  success(*next);
  CHECK(next->model.at(0).context.schema == "archive");
}

void flinkFrontend() {
  const auto compiled = compile(Dialect::Flink,
      "CREATE TABLE Events (Id BIGINT, EventTime TIMESTAMP_LTZ(3), OffsetId BIGINT METADATA FROM 'offset' VIRTUAL, "
      "Processing AS PROCTIME(), WATERMARK FOR EventTime AS EventTime - INTERVAL '5' SECOND, "
      "PRIMARY KEY(Id) NOT ENFORCED) WITH ('connector'='kafka', 'topic'='events'); "
      "SELECT Id, OffsetId FROM Events;");
  success(*compiled);
  const auto &create = compiled->model.at(0);
  const auto &ddl = *create.ddl;
  CHECK(ddl.name == std::vector<std::string>{"Events"});
  CHECK(ddl.flinkLayout->watermark->column == "EventTime");
  CHECK(ddl.flinkLayout->options.at(1).value == "events");
  CHECK(ddl.constraints.at(0).notEnforced);
  CHECK(ddl.definitions.at(2).flinkMetadata->virtualColumn && ddl.definitions.at(2).flinkMetadata->key == "offset");
  const auto &call = create.expressions.at(ddl.definitions.at(3).generated);
  const auto &clock = compiled->model.types.get(call.sqlType);
  CHECK(clock.family == TypeFamily::Timestamp && clock.timeZone == TimeZoneKind::Local && clock.precision == 3);
  const auto &read = compiled->model.at(1);
  CHECK(read.tables.at(0).definition->columns.at(2).writable == false);
  CHECK(read.expressions.at(read.projections.at(1).expression).binding);
  CHECK(dumpModel(*compiled).find("\"notEnforced\":true") != std::string::npos);
}

void cubridSerialAndQueryModel() {
  const auto result = compile(Dialect::Cubrid,
      "CREATE SERIAL sales.batch START WITH 9999999999999999999999 "
      "INCREMENT BY 2 CACHE 5; "
      "CREATE TABLE route (id INT, qty INT); "
      "SELECT sales.batch.NEXT_VALUE, SERIAL_CURRENT_VALUE(sales.batch), id "
      "FROM route USING INDEX NONE ORDER BY id LIMIT 2, 4 FOR UPDATE;");
  success(*result);
  const auto &serial = *result->model.front().ddl;
  CHECK(serial.cubridSerial.has_value());
  CHECK(serial.name == (std::vector<std::string>{"sales", "batch"}));
  CHECK(serial.sequenceOptions.size() == 3);
  const auto &query = result->model.at(result->model.roots.back() - 1);
  const auto &value = query.expressions.at(query.projections.front().expression);
  CHECK(value.kind == ExprKind::SequenceValue && value.value == "NEXT");
  CHECK(result->model.types.get(value.sqlType).precision == 38);
  CHECK(query.ext().cubridIndexHints->mode == CubridIndexMode::None);
  CHECK(query.limitSyntax == LimitSyntax::CommaLimit && query.rowLocks.size() == 1);
  CHECK(dumpAST(*result).find("\"cubridSerial\":") != std::string::npos);
  CHECK(dumpModel(*result).find("\"cubridIndexHints\":") != std::string::npos);

  LanguageOptions options;
  options.cubridAnsiQuotes = false;
  const auto text = compile(Dialect::Cubrid, "SELECT \"literal\";", options);
  success(*text);
  const auto &queryWithText = text->model.front();
  CHECK(queryWithText.expressions.at(queryWithText.projections.front().expression).kind == ExprKind::String);

  const auto page = compile(Dialect::Cubrid,
      "CREATE TABLE route (id INT, qty INT); "
      "UPDATE route SET qty=qty+1 USING INDEX idx(+) KEYLIMIT 2, (4*3), spare "
      "ORDER BY id FOR qty > 0 LIMIT (1 + 2*3);");
  success(*page);
  const auto &update = page->model.at(page->model.roots.back() - 1);
  CHECK(update.orderBy.size() == 1 && update.ext().cubridOrderFilter);
  const auto &force = update.ext().cubridIndexHints->indexes.front();
  CHECK(update.ext().cubridIndexHints->indexes.size() == 2);
  CHECK(force.disposition == CubridIndexDisposition::Force);
  CHECK(update.expressions.at(force.keyLimit.offset).value == "2");
  CHECK(update.expressions.at(force.keyLimit.count).value == "*");
  CHECK(update.expressions.at(update.limit).value == "+");
  CHECK(dumpModel(*page).find("\"cubridOrderFilter\":") != std::string::npos);
}

void cubridCollectionModel() {
  const auto dialect = Dialect::Cubrid;
  const std::string source =
      "create table stock (id int, tags set of varchar(20), numbers list(int)); "
      "select tags, list{1,2}+sequence{3,4} as ordered, "
      "set{1,1}*set{1,2} as distinct_values, set(select id, tags from stock) as cells "
      "from stock where 'bolt' in tags;";
  const auto verify = [dialect](const std::string &sql) {
    auto compilation = compile(dialect, sql);
    success(*compilation);
    const auto &ddl = *compilation->model.front().ddl;
    CHECK(ddl.definitions.at(1).type.structured->kind == StructuredTypeKind::CubridSet);
    CHECK(ddl.definitions.at(2).type.structured->kind == StructuredTypeKind::CubridSequence);
    const auto &read = compilation->model.at(compilation->model.roots.back() - 1);
    const auto projection = [&](std::size_t index) -> const SqlType & {
      return compilation->model.types.get(read.expressions.at(read.projections.at(index).expression).sqlType);
    };
    CHECK(projection(0).structured && projection(0).structured->kind == StructuredTypeKind::CubridSet);
    CHECK(projection(0).structured->fields.at(0).length == 20);
    CHECK(projection(1).structured && projection(1).structured->kind == StructuredTypeKind::CubridSequence);
    CHECK(projection(2).structured && projection(2).structured->kind == StructuredTypeKind::CubridSet);
    CHECK(projection(3).structured && projection(3).structured->fields.size() == 2);
    CHECK(read.expressions.at(read.where).kind == ExprKind::CubridCollectionPredicate);
    CHECK(read.expressions.at(read.where).type == ValueType::Boolean);
    CHECK(dumpModel(*compilation).find("\"cubridCollection\"") != std::string::npos);
    return compilation;
  };
  const auto parsed = verify(source);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.diagnostics.empty());
  verify(formatted.sql);
  const auto &read = parsed->model.at(parsed->model.roots.back() - 1);
  const auto emitted = generateExpression(parsed->model, read.id, read.projections.at(1).expression, dialect);
  CHECK(emitted.ok() && emitted.sql.find("LIST{") != std::string::npos);
  auto roundTrip = compile(dialect, "SELECT " + emitted.sql);
  success(*roundTrip);
  const auto type = generateTypeSql(parsed->model.front().ddl->definitions.at(1).type, dialect);
  CHECK(type.ok() && type.sql == "SET(VARCHAR(20))");
  CHECK(!generateExpression(parsed->model, read.id, read.projections.at(1).expression, Dialect::PostgreSQL).ok());
}

void sqlAnywherePagingAndScopeModel() {
  const auto result = compile(Dialect::SqlAnywhere,
      "CREATE TABLE sales.stock (id INT, quantity INT); "
      "CREATE VARIABLE PageSize INTEGER = 10; "
      "SET QUOTED_IDENTIFIER OFF; "
      "SELECT TOP (pagesize - 1) START AT 3 ID, \"A\\x42\" AS label "
      "FROM SALES.Stock ORDER BY ID FOR UPDATE BY LOCK;");
  success(*result);
  const auto &declaration = result->model.at(result->model.roots.at(1) - 1);
  CHECK(declaration.ext().sqlAnywhereVariable->action == SqlAnywhereVariableAction::Create);
  CHECK(declaration.ext().sqlAnywhereVariable->type->name.front() == "INTEGER");
  const auto &select = result->model.at(result->model.roots.back() - 1);
  const auto &count = select.expressions.at(select.limit);
  const auto &variable = select.expressions.at(count.operands.front());
  const auto &offset = select.expressions.at(select.offset);
  CHECK(select.limitSyntax == LimitSyntax::SqlAnywhereTop && count.value == "-");
  CHECK(variable.kind == ExprKind::Variable && variable.localSymbol && variable.type == ValueType::Integer);
  CHECK(offset.kind == ExprKind::Binary && offset.operands.front() == select.ext().sqlAnywhereStartAt);
  CHECK(select.expressions.at(offset.operands.back()).value == "1");
  CHECK(select.ext().sqlAnywhereCursor->mode == SqlAnywhereCursorMode::Lock && select.rowLocks.empty());
  CHECK(select.expressions.at(select.projections.back().expression).value == "AB");
  CHECK(dumpModel(*result).find("\"sqlAnywhereStartAt\":") != std::string::npos);
  CHECK(dumpAST(*result).find("\"sqlAnywhereSetting\":") != std::string::npos);
}

void ksqlStreamWindowModel() {
  const auto result = compile(Dialect::KsqlDb,
      "CREATE STREAM orders (shop BIGINT KEY, trace BYTES HEADER('Trace-ID'), amount INT) "
      "WITH (KAFKA_TOPIC='order-events', VALUE_FORMAT='JSON'); "
      "SELECT shop, COUNT(*) AS item_count FROM orders "
      "WINDOW w HOPPING (SIZE 4 MINUTES, ADVANCE BY 30 SECONDS, RETENTION 1 DAY, "
      "GRACE PERIOD 0 MILLISECONDS) GROUP BY shop EMIT FINAL LIMIT 20;");
  success(*result);
  const auto &ddl = *result->model.front().ddl;
  CHECK(ddl.ksqlSource->kind == KsqlSourceKind::Stream);
  CHECK(ddl.ksqlSource->properties.front().value == "order-events");
  CHECK(ddl.definitions.front().ksqlColumn->role == KsqlColumnRole::Key);
  CHECK(ddl.definitions.at(1).ksqlColumn->header == "Trace-ID");
  const auto &query = result->model.at(result->model.roots.back() - 1);
  CHECK(query.ext().ksqlQuery->emission == KsqlEmitMode::Final);
  const auto &window = *query.ext().ksqlQuery->window;
  CHECK(window.name == "W" && window.kind == KsqlWindowKind::Hopping);
  CHECK(window.size.value == 4 && window.size.unit == KsqlTimeUnit::Minute);
  CHECK(window.advance->value == 30 && window.advance->unit == KsqlTimeUnit::Second);
  CHECK(window.grace->value == 0 && query.limit);
  CHECK(query.tables.front().definition->ksqlSource->kind == KsqlSourceKind::Stream);
  CHECK(query.tables.front().definition->columns.back().hidden);
  CHECK(dumpModel(*result).find("\"ksqlQuery\":") != std::string::npos);
  CHECK(dumpAST(*result).find("\"ksqlColumn\":") != std::string::npos);
}

void pinotTableModel() {
  const auto result = compile(Dialect::Pinot,
      "CREATE TABLE analytics.Events (id LONG NOT NULL, tags STRING DIMENSION ARRAY, "
      "ts LONG DATETIME FORMAT 'EPOCH|MILLISECONDS' GRANULARITY 'MILLISECONDS') "
      "PRIMARY KEY (id) TABLE_TYPE=OFFLINE PROPERTIES ('timeColumnName'='ts'); "
      "SHOW CREATE TABLE analytics.Events TYPE OFFLINE; SELECT id,tags FROM analytics.Events_OFFLINE;");
  success(*result);
  const auto &table = *result->model.front().ddl;
  CHECK(table.pinotTable->type == PinotTableType::Offline);
  CHECK(table.pinotTable->properties.front().value == "ts");
  CHECK(table.definitions.at(1).pinot->multiValue && table.definitions.at(1).type.arrayDimensions == 1);
  CHECK(table.definitions.at(2).pinot->role == PinotColumnRole::DateTime);
  CHECK(result->model.at(result->model.roots.at(1) - 1).inspection->pinotTableType == PinotTableType::Offline);
  const auto &query = result->model.at(result->model.roots.back() - 1);
  CHECK(query.tables.front().definition->database == "analytics");
  CHECK(query.tables.front().definition->columns.at(0).sqlType->bits == 64);
  CHECK(query.tables.front().definition->columns.at(1).sqlType->arrayDimensions == 1);
  CHECK(dumpAST(*result).find("\"pinotTable\":") != std::string::npos);
  CHECK(dumpModel(*result).find("\"pinotTableType\":\"OFFLINE\"") != std::string::npos);
}

void pinotRequestOptionsModel() {
  const auto result = compile(Dialect::Pinot,
      "SET useMultistageEngine=true; SET timeoutMs=1000; "
      "EXPLAIN PLAN FOR SELECT 1 OPTION(useMultistageEngine=false,maxExecutionThreads=2); SELECT 2;");
  success(*result);
  const auto &setting = result->model.front();
  const auto &explain = result->model.at(result->model.roots.at(2) - 1);
  const auto &next = result->model.at(result->model.roots.back() - 1);
  CHECK(setting.kind == StatementKind::PinotSetOption);
  CHECK(setting.ext<PinotQueryOptions>()->front().kind == PinotOptionValue::Boolean);
  CHECK(explain.ext().pinotMultiStage == true);
  CHECK(explain.ext().pinotEffectiveOptions->size() == 3);
  CHECK(explain.ext().pinotEffectiveOptions->at(1).value == "1000");
  CHECK(result->model.at(explain.source - 1).ext<PinotQueryOptions>()->front().value == "false");
  CHECK(!next.ext().pinotMultiStage && !next.ext().pinotEffectiveOptions);
  CHECK(dumpAST(*result).find("\"pinotOptions\":[") != std::string::npos);
  CHECK(dumpModel(*result).find("\"pinotMultiStage\":true") != std::string::npos);
}

void druidIngestionModel() {
  const auto result = compile(Dialect::Druid,
      "INSERT INTO events SELECT TIMESTAMP '2026-12-01 00:00:00' AS __time, 1 AS n "
      "PARTITIONED BY TIME_FLOOR(__time, 'P1D') CLUSTERED BY n; "
      "REPLACE INTO events OVERWRITE WHERE __time >= TIMESTAMP '2026-12-01 00:00:00' "
      "AND __time < TIMESTAMP '2026-12-02 00:00:00' SELECT __time, n AS item FROM events "
      "PARTITIONED BY DAY CLUSTERED BY 2; SELECT n,item FROM events;");
  success(*result);
  const auto &first = result->model.front();
  const auto &load = *first.ext().druidIngestion;
  CHECK(load.overwrite == DruidOverwriteMode::Append && load.granularitySyntax == DruidGranularitySyntax::TimeFloor);
  CHECK(load.granularity == "P1D" && load.clusteredBy.size() == 1);
  CHECK(first.targetReference->name.front() == "events");
  const auto &replace = result->model.at(result->model.roots.at(1) - 1);
  CHECK(replace.replaceExisting && replace.ext().druidIngestion->overwrite == DruidOverwriteMode::Filter);
  CHECK(replace.expressions.at(replace.ext().druidIngestion->overwriteWhere).value == "AND");
  const auto &interval = replace.ext().druidIngestion->overwriteIntervals->front();
  CHECK(interval.startMillis == 1796083200000LL && interval.endMillis == 1796169600000LL);
  CHECK(dumpModel(*result).find("\"overwriteIntervals\":[") != std::string::npos);
  CHECK(dumpModel(*result).find("\"granularity\":\"P1D\"") != std::string::npos);
}

void cqlKeyspaceCatalogModel() {
  MemoryCatalog catalog;
  catalog.objects.push_back({CatalogObjectKind::Schema, "", "", "legacy"});
  catalog.tables.push_back({"", "legacy", "entries", {{"old_note", ValueType::String}}});
  LanguageOptions scylla;
  scylla.extension = SqlExtension::ScyllaDb;
  const auto result = compile(Dialect::Cassandra,
      "DROP KEYSPACE legacy; CREATE KEYSPACE legacy WITH "
      "REPLICATION={'class':'NetworkTopologyStrategy','dc1':1} AND TABLETS={'initial':4,'enabled':true}; "
      "USE legacy; CREATE TABLE entries (id INT PRIMARY KEY, note TEXT); SELECT note FROM entries WHERE id=1;",
      scylla, &catalog);
  success(*result);
  const auto &spec = *result->model.at(result->model.roots.at(1) - 1).ddl->getExt<CqlKeyspaceSpec>();
  CHECK(spec.replication->strategy == CqlReplicationStrategy::NetworkTopology);
  CHECK(spec.replication->options.at(1).name == "dc1");
  CHECK(spec.tablets->initial == 4 && spec.tablets->enabled == true);
  CHECK(result->model.at(result->model.roots.at(2) - 1).useSchema == "legacy");
  const auto &query = result->model.at(result->model.roots.back() - 1);
  CHECK(query.context.schema == "legacy");
  CHECK(query.tables.front().definition->columns.at(1).name == "note");
  CHECK(dumpModel(*result).find("\"cqlKeyspace\":") != std::string::npos);
  const auto dropped = compile(Dialect::Cassandra,
      "DROP KEYSPACE legacy; SELECT old_note FROM legacy.entries;", scylla, &catalog);
  CHECK(!dropped->ok() && dropped->diagnostics.front().code == DiagnosticCode::UnknownTable);
}

void cqlIndexModel() {
  LanguageOptions options;
  options.extension = SqlExtension::ScyllaDb;
  const auto result = compile(Dialect::Cassandra,
      "CREATE TABLE nks.app (a INT,b INT,c INT,note TEXT,detail MAP<TEXT,TEXT>, PRIMARY KEY((a,b),c)); "
      "CREATE INDEX local_note ON nks.app((a,b),note); "
      "CREATE INDEX lookup ON nks.app(ENTRIES(detail)); "
      "DROP INDEX nks.lookup;", options);
  success(*result);
  const auto &local = result->model.at(result->model.roots.at(1) - 1);
  const auto &index = *local.ddl->cqlIndex;
  CHECK(index.localPartition == (std::vector<std::string>{"a", "b"}));
  CHECK(index.targets.front().selector == CqlIndexSelector::Column);
  CHECK(local.tables.front().definition->cqlPartitionKeyCount == 2);
  CHECK(result->model.at(result->model.roots.at(2) - 1).ddl->cqlIndex->targets.front().selector == CqlIndexSelector::Entries);
  CHECK(dumpModel(*result).find("\"localPartition\":[\"a\",\"b\"]") != std::string::npos);
}

void cqlFrontends() {
  const auto query = compile(Dialect::Cassandra,
      "CREATE TABLE events(tenant text, bucket int, ts timestamp, note text STATIC, "
      "PRIMARY KEY ((tenant,bucket),ts)) WITH CLUSTERING ORDER BY(ts DESC) AND default_time_to_live=60; "
      "INSERT INTO events(tenant,bucket,ts,note) VALUES('new',1,'2026-12-05','note') USING TTL 12; "
      "SELECT tenant FROM events PER PARTITION LIMIT :row_count LIMIT 7 ALLOW FILTERING;");
  success(*query);
  const auto &model = query->model;
  const auto &ddl = *model.at(0).ddl;
  CHECK(ddl.constraints.front().cqlPartitionCount == 2);
  CHECK(ddl.definitions.back().cqlStatic);
  CHECK(ddl.cqlLayout->clusteringOrder.at(0).name == "ts" && ddl.cqlLayout->clusteringOrder.at(0).descending);
  CHECK(ddl.cqlLayout->defaultTtl == 60);
  const auto &insert = model.at(1);
  CHECK(insert.expressions.at(insert.ext().cqlWrite->ttl).value == "12");
  const auto &select = model.at(2);
  CHECK(select.ext().cqlRead->allowFiltering);
  CHECK(select.expressions.at(select.ext().cqlRead->perPartitionLimit).value == ":row_count");
  CHECK(dumpModel(*query).find("\"cqlPartitionCount\":2") != std::string::npos);

  LanguageOptions scylla;
  scylla.extension = SqlExtension::ScyllaDb;
  const auto read = compile(Dialect::Cassandra, "SELECT id FROM logs LIMIT 0 BYPASS CACHE;", scylla);
  success(*read);
  CHECK(read->model.at(0).ext().cqlRead->bypassCache);
  CHECK(!compile(Dialect::Cassandra, "SELECT id FROM logs LIMIT 0;")->ok());
}

void sqlServerHierarchyId() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string source = "SELECT hierarchyid::GetRoot(), sys.hierarchyid::Parse('/7/3/').GetLevel(), "
      "hierarchyid::Parse('/7/3/').IsDescendantOf('/7/'), hierarchyid::Parse('/7/3/').ToString();";
  const auto compiled = compile(dialect, source);
  success(*compiled);
  const auto type = [&](std::size_t index) -> const SqlType & {
    CHECK(projection(*compiled, index).kind == ExprKind::SqlServerTypeMethod);
    return compiled->model.types.get(projection(*compiled, index).sqlType);
  };
  CHECK(type(0).opaqueName == std::vector<std::string>{"hierarchyid"});
  CHECK(type(0).nullability == Nullability::NotNull);
  CHECK(type(1).family == TypeFamily::Integer && type(1).bits == 16);
  CHECK(type(2).family == TypeFamily::Integer && type(2).bits == 1);
  CHECK(type(3).family == TypeFamily::VarCharacter && type(3).length == 4000 &&
        type(3).nationalCharacter == true);
  const auto emitted = generateSql(compiled->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("::[Parse](") != std::string::npos);
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));

  MemoryCatalog catalog;
  const auto hierarchyId = std::make_shared<const SqlType>(*catalogTypeFromText(dialect, "hierarchyid"));
  catalog.tables.push_back({"app", "dbo", "paths", {{"trees", ValueType::Unknown, hierarchyId}}, true, true});
  catalog.routines.push_back({"app", "trees", "GetLevel", 1, 1, false, false, ValueType::Integer});
  const NameResolutionContext names{"app", "dbo", dialect};
  const auto compileWithCatalog = [&](const std::string &query) {
    return compile(dialect, query, {}, &catalog, names);
  };
  const auto dotted = compileWithCatalog("SELECT p.trees.GetLevel() FROM dbo.paths AS p;");
  success(*dotted);
  const auto &method = projection(*dotted);
  CHECK(method.kind == ExprKind::SqlServerTypeMethod);
  const auto &receiver = dotted->model.front().expressions.at(method.operands.front());
  CHECK(receiver.binding && receiver.binding->column == 0);
  CHECK(dotted->source.slice(receiver.origin) == "p.trees");
  const auto dottedSql = generateSql(dotted->model, dialect);
  CHECK(dottedSql.ok() && dottedSql.sql.find("[p].[trees].[GetLevel]()") != std::string::npos);
  success(*compileWithCatalog(dottedSql.sql));
  const auto ambiguous = compileWithCatalog("SELECT trees.GetLevel() FROM dbo.paths;");
  CHECK(has(*ambiguous, DiagnosticCode::InvalidQueryShape));
  const auto udf = compileWithCatalog("SELECT trees.GetLevel(1) FROM dbo.paths;");
  success(*udf);
  CHECK(projection(*udf).kind == ExprKind::Call && projection(*udf).routineResolved);
  const auto explicitReceiver = compileWithCatalog("SELECT (trees).GetLevel() FROM dbo.paths;");
  success(*explicitReceiver);
  CHECK(projection(*explicitReceiver).kind == ExprKind::SqlServerTypeMethod);
}

void sqlServerXmlScalars() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string source = "SELECT CAST('<r><a>42</a></r>' AS xml).query('/r'), "
      "CAST('<r/>' AS xml).exist('false()'), "
      "CAST('<r><a>42</a></r>' AS xml).value('(/r/a/text())[1]', 'sys.int'), "
      "CAST('<r><a>42</a></r>' AS xml).value('(/r/a/text())[1]', 'decimal(12,3)');";
  const auto result = compile(dialect, source);
  success(*result);
  const auto typed = [&](std::size_t index) -> const SqlType & {
    const auto &expression = projection(*result, index);
    CHECK(expression.kind == ExprKind::SqlServerTypeMethod);
    return result->model.types.get(expression.sqlType);
  };
  CHECK(typed(0).opaqueName == std::vector<std::string>{"xml"});
  CHECK(typed(1).family == TypeFamily::Integer && typed(1).bits == 1);
  CHECK(typed(2).family == TypeFamily::Integer && typed(2).bits == 32);
  CHECK(typed(3).family == TypeFamily::Decimal && typed(3).precision == 12 && typed(3).scale == 3);
  CHECK(typed(3).nullability == Nullability::Nullable);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find(".[value](") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find(".value(") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}

void sqlServerTypedXml() {
  constexpr auto dialect = Dialect::SQLServer;
  const auto document = catalogTypeFromText(dialect, "sys.xml(DOCUMENT [dbo].[Order Schema])");
  CHECK(document && document->opaqueName == std::vector<std::string>{"xml"});
  CHECK(document->opaqueArguments == (std::vector<std::string>{"dbo", "Order Schema"}));
  CHECK(document->opaqueModifiers == std::vector<std::string>{"DOCUMENT"});
  const auto implicit = catalogTypeFromText(dialect, "xml([dbo].[Order Schema])");
  const auto content = catalogTypeFromText(dialect, "xml(CONTENT [dbo].[Order Schema])");
  CHECK(implicit && content && *implicit == *content && *implicit != *document);
  const std::string source = "SELECT CAST('<r>42</r>' AS XML(DOCUMENT [dbo].[Order Schema])), "
      "CAST('<r>42</r>' AS XML(DOCUMENT [dbo].[Order Schema])).query('/r');";
  const auto result = compile(dialect, source);
  success(*result);
  CHECK(result->model.types.get(projection(*result).sqlType).opaqueArguments == document->opaqueArguments);
  CHECK(result->model.types.get(projection(*result, 1).sqlType).opaqueArguments.empty());
  CHECK(dumpAST(*result).find("\"sqlServerXml\":{\"mode\":\"DOCUMENT\"") != std::string::npos);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find("XML(DOCUMENT [dbo].[Order Schema])") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
  const std::string create = "CREATE TABLE dbo.docs (body xml(CONTENT [dbo].[Order Schema]));";
  CHECK(convertSql(dialect, dialect, create).ok());
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, create).ok());
}

void sqlServerXmlNodes() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string source = "CREATE TABLE #docs (body xml); "
      "SELECT n.item.value('(@id)[1]', 'int') FROM #docs AS d "
      "OUTER APPLY d.body.nodes('/r/a') AS n(item);";
  const auto result = compile(dialect, source);
  success(*result);
  const auto &query = result->model.queries.at(result->model.roots.back() - 1);
  const auto &table = query.tables.at(1);
  CHECK(table.sqlServerFunction && table.sqlServerFunction->kind == SqlServerRowFunction::XmlNodes);
  CHECK(table.sqlServerFunction->xmlReceiver && table.sqlServerFunction->argumentTables == std::vector<std::size_t>{0});
  CHECK(table.definition->columns.size() == 1 && table.definition->columns.front().name == "item");
  CHECK(table.definition->columns.front().sqlType->opaqueName == std::vector<std::string>{"xml"});
  const auto &value = query.expressions.at(query.projections.front().expression);
  CHECK(value.kind == ExprKind::SqlServerTypeMethod);
  CHECK(result->model.types.get(value.sqlType).bits == 32);
  CHECK(result->model.types.get(query.expressions.at(value.operands.front()).sqlType).nullability == Nullability::Nullable);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find("[d].[body].nodes(") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(result->model, Dialect::PostgreSQL).ok());
}

void sqlServerXmlMutations() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string sql = "DECLARE @doc xml = N'<r>é</r>'; "
      "SET @doc.[modify](N'insert <n>甲</n> into (/r)[1]'); "
      "CREATE TABLE #docs (id int, body xml, revision int); "
      "UPDATE #docs SET body.modify('delete /r/n'), revision += 1 WHERE id=7;";
  const auto parsed = compile(dialect, sql);
  success(*parsed);
  const auto &variable = parsed->model.at(parsed->model.roots.at(1) - 1);
  CHECK(variable.ext().sqlServerScalarAssignment &&
        variable.ext().sqlServerScalarAssignment->operation == SqlServerScalarOperator::XmlModify);
  CHECK(variable.expressions.at(variable.arguments.front()).kind == ExprKind::String);
  const auto &update = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(update.assignments.size() == 2 && update.assignments[0].sqlServerOperation == SqlServerScalarOperator::XmlModify &&
        update.assignments[1].sqlServerOperation == SqlServerScalarOperator::Add);
  CHECK(update.expressions.at(update.assignments.front().targets.front()).binding.has_value());
  const auto emitted = generateSql(parsed->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("@doc.modify(N'insert") != std::string::npos &&
        emitted.sql.find("[body].modify('delete /r/n')") != std::string::npos);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("body.modify(") != std::string::npos);
  success(*compile(dialect, emitted.sql));
  success(*compile(dialect, formatted.sql));
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
  const std::string procedure = "CREATE PROCEDURE dbo.trim_xml @doc xml OUTPUT AS BEGIN "
      "SET @doc.modify('delete /r/n[1]'); END;";
  const auto routine = convertSql(dialect, dialect, procedure);
  CHECK(routine.ok() && routine.sql.find("@doc.modify('delete /r/n[1]')") != std::string::npos);
  CHECK(checkSqlScript(dialect, routine.sql).ok());
  const auto formattedRoutine = formatSql(dialect, procedure);
  CHECK(formattedRoutine.ok() && formattedRoutine.syntaxSupported &&
        formattedRoutine.sql.find("@doc.modify(") != std::string::npos &&
        checkSqlScript(dialect, formattedRoutine.sql).ok());

  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs", {{"id", ValueType::Integer}}, true, true});
  const NameResolutionContext names{"app", "dbo", dialect};
  const std::string procedurePrefix = "CREATE PROCEDURE dbo.trim_xml @doc xml OUTPUT AS BEGIN "
      "SET @doc.modify('delete /r/n[1]'); SELECT ";
  const auto known = compileRoutine(dialect, procedurePrefix + "id FROM dbo.docs; END;", {}, &catalog, names);
  CHECK(known.ok());
  const auto missing = compileRoutine(dialect, procedurePrefix + "absent FROM dbo.docs; END;", {}, &catalog, names);
  CHECK(std::any_of(missing.diagnostics.begin(), missing.diagnostics.end(), [](const auto &diagnostic) {
    return diagnostic.code == DiagnosticCode::UnknownColumn;
  }));
}

void timeZoneOperators() {
  constexpr auto pg = Dialect::PostgreSQL;
  constexpr auto ms = Dialect::SQLServer;
  constexpr auto ora = Dialect::Oracle;
  const auto verify = [](Dialect dialect, const std::string &sql, TypeFamily family, TimeZoneKind zone,
                        std::optional<int> precision = {}) {
    const auto parsed = compile(dialect, sql);
    success(*parsed);
    const auto &value = projection(*parsed);
    CHECK(value.kind == ExprKind::AtTimeZone);
    const auto &type = parsed->model.types.get(value.sqlType);
    if (type.family != family || type.timeZone != zone || type.precision != precision)
      throw std::runtime_error("unexpected time zone result type: " + sql);
    CHECK(dumpModel(*parsed).find("\"atTimeZone\"") != std::string::npos);
    const auto regenerated = generateSql(parsed->model, dialect);
    CHECK(regenerated.ok());
    const auto after = compile(dialect, regenerated.sql);
    success(*after);
    CHECK(after->model.types.get(projection(*after).sqlType) == type);
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported &&
          (formatted.sql.find("AT TIME ZONE") != std::string::npos || formatted.sql.find("AT LOCAL") != std::string::npos));
    success(*compile(dialect, formatted.sql));
  };
  verify(pg, "SELECT CAST('2026-12-04 08:00' AS timestamp(2)) at time zone 'UTC'",
        TypeFamily::Timestamp, TimeZoneKind::With);
  verify(pg, "SELECT TIMESTAMP WITH TIME ZONE '2026-12-04 08:00+08' AT TIME ZONE INTERVAL '+02:00'",
        TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(pg, "SELECT DATE '2026-12-04' AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(pg, "SELECT TIME '08:00' at local", TypeFamily::Time, TimeZoneKind::With);
  verify(pg, "SELECT '2026-12-04' AT LOCAL", TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(pg, "SELECT TIMESTAMP '2026-12-04 08:00' AT TIME ZONE 'UTC' AT TIME ZONE 'Asia/Shanghai'",
        TypeFamily::Timestamp, TimeZoneKind::Without);
  verify(ms, "SELECT CAST('2026-12-04T08:00:00' AS datetime2(2)) at time zone CONCAT('U','TC')",
        TypeFamily::Timestamp, TimeZoneKind::With, 2);
  verify(ms, "SELECT CAST('2026-12-04' AS datetime) + 1 AT TIME ZONE 'UTC'",
        TypeFamily::Timestamp, TimeZoneKind::With, 3);
  verify(ms, "SELECT CAST('2026-12-04' AS smalldatetime) AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::With, 0);
  verify(ms, "SELECT CURRENT_TIMESTAMP AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::With, 3);
  verify(ms, "SELECT NULL AT TIME ZONE 'UTC'", TypeFamily::Timestamp, TimeZoneKind::With, 7);
  verify(ora, "SELECT CAST(TIMESTAMP '2026-12-04 08:00:00.12' AS TIMESTAMP(2)) at local FROM dual",
        TypeFamily::Timestamp, TimeZoneKind::With, 2);
  verify(ora, "SELECT (SYSTIMESTAMP AT TIME ZONE DBTIMEZONE) AT TIME ZONE SESSIONTIMEZONE FROM dual",
        TypeFamily::Timestamp, TimeZoneKind::With);

  for (const auto &[dialect, sql] : std::vector<std::pair<Dialect,std::string>>{
      {pg,"SELECT 7 AT TIME ZONE 'UTC'"}, {pg,"SELECT NOW() AT TIME ZONE 7"},
      {pg,"SELECT CAST('2026-12-04' AS text) AT TIME ZONE 'UTC'"},
      {ms,"SELECT CAST('2026-12-04' AS date) AT TIME ZONE 'UTC'"},
      {ms,"SELECT GETDATE() AT TIME ZONE CAST('UTC' AS text)"},
      {ora,"SELECT DATE '2026-12-04' AT LOCAL FROM dual"},
      {ora,"SELECT SYSTIMESTAMP AT TIME ZONE 7 FROM dual"},
      {ora,"SELECT SYSTIMESTAMP AT TIME ZONE 'UTC' AT LOCAL FROM dual"}})
    CHECK(has(*compile(dialect,sql), DiagnosticCode::InvalidQueryShape));
  LanguageOptions legacy;
  legacy.postgresMajor = 16;
  legacy.sqlServerMajor = 12;
  CHECK(has(*compile(pg,"SELECT NOW() AT LOCAL",legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(ms,"SELECT GETDATE() AT TIME ZONE 'UTC'",legacy), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.targetLanguage = legacy;
  const auto downgraded = convertSql(pg,pg,"SELECT NOW() AT LOCAL, TIMESTAMP '2026-12-04 08:00' AT LOCAL AS zoned",conversion);
  CHECK(downgraded.ok() && downgraded.changes.size() >= 2 &&
        downgraded.sql.find("AS TIMESTAMP WITHOUT TIME ZONE") != std::string::npos &&
        downgraded.sql.find("AS TIMESTAMP WITH TIME ZONE") != std::string::npos);
  CHECK(!convertSql(pg,pg,"SELECT TIME '08:00' AT LOCAL",conversion).ok());
  CHECK(!convertSql(pg,pg,"SELECT unresolved_value AT LOCAL FROM unknown_table",conversion).ok());
  const auto returning = convertSql(pg,pg,"INSERT INTO items(id) VALUES(1) RETURNING NOW() AT LOCAL",conversion);
  CHECK(returning.ok() && returning.sql.find("AS \"timezone\"") != std::string::npos);
  CHECK(!convertSql(ms,pg,"SELECT GETDATE() AT TIME ZONE 'UTC'").ok());
  success(*compile(pg,"SELECT s.timezone FROM (SELECT NOW() AT TIME ZONE 'UTC') AS s"));
}

void mySqlConversions() {
  constexpr auto dialect = Dialect::MySQL;
  const std::string sql =
      "SELECT CONVERT('7', UNSIGNED INTEGER), CONVERT('a;b' USING UTF8MB4), "
      "CONVERT('x' USING binary), CONVERT('hello', CHAR(4) CHARACTER SET latin1);";
  auto parsed = compile(dialect, sql);
  success(*parsed);
  const auto type = [&](std::size_t i) -> const SqlType & {
    return parsed->model.types.get(projection(*parsed, i).sqlType);
  };
  CHECK(projection(*parsed).kind == ExprKind::Cast && type(0).unsignedInteger);
  CHECK(projection(*parsed, 1).kind == ExprKind::Convert);
  CHECK(type(1).characterSet == std::vector<std::string>{"utf8mb4"});
  CHECK(type(2).family == TypeFamily::Bytes);
  CHECK(type(3).length == 4 && type(3).characterSet == std::vector<std::string>{"latin1"});
  const auto layout = formatSql(dialect, sql);
  CHECK(layout.ok() && layout.syntaxSupported);
  success(*compile(dialect, layout.sql));
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find(" USING ") != std::string::npos);
  const auto again = compile(dialect, generated.sql);
  success(*again);
  for (std::size_t i = 0; i < 4; ++i)
    CHECK(type(i) == again->model.types.get(projection(*again, i).sqlType));
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, "SELECT CONVERT('a' USING utf8mb4)").ok());
  CHECK(projection(*compile(dialect, "SELECT app.CONVERT(1,2)")).kind == ExprKind::Call);
  CHECK(projection(*compile(Dialect::SQLServer, "SELECT CONVERT(int,'1')")).value == "CONVERT");
  auto &root = parsed->model.queries.front();
  root.expressions.at(root.projections.at(1).expression).name.front() = "ascii); SELECT 1; --";
  CHECK(!generateSql(parsed->model, dialect).ok());
}

void mySqlUtcCast() {
  constexpr auto dialect = Dialect::MySQL;
  MemoryCatalog catalog;
  auto column = [&](const char *name, const char *type) {
    const auto known = std::make_shared<const SqlType>(*catalogTypeFromText(dialect, type));
    return ColumnDefinition{name, valueCategory(*known), known};
  };
  catalog.tables.push_back({"app", "", "events", {column("received", "timestamp(6)"), column("scheduled", "datetime(6)")}});
  const NameResolutionContext names{"app", "", dialect};
  const std::string sql = "SELECT CAST(t.received at time zone interval '+00:00' AS DATETIME(4)) AS utc "
                          "FROM events t;";
  const auto parsed = compile(dialect, sql, {}, &catalog, names);
  success(*parsed);
  const auto &cast = projection(*parsed);
  CHECK(cast.kind == ExprKind::AtTimeZone && cast.castType && cast.operands.size() == 2);
  CHECK(cast.value == "AT TIME ZONE INTERVAL" && parsed->model.types.get(cast.sqlType).precision == 4);
  const auto &input = parsed->model.front().expressions.at(cast.operands.front());
  CHECK(input.binding.has_value());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("AT TIME ZONE INTERVAL") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find(" AT TIME ZONE INTERVAL '+00:00' AS DATETIME(4)") != std::string::npos);
  success(*compile(dialect, generated.sql, {}, &catalog, names));
  success(*compile(dialect, "SELECT CAST(TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE 'UTC' AS DATETIME)"));
  success(*compile(dialect, "SELECT CAST(NULL AT TIME ZONE '+00:00' AS DATETIME)"));
  CHECK(has(*compile(dialect, "SELECT CAST(scheduled AT TIME ZONE '+00:00' AS DATETIME) FROM events",
                     {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  LanguageOptions old;
  old.mySqlVersion = parseMySqlVersion("8.0.21");
  CHECK(has(*compile(dialect, sql, old, &catalog, names), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(Dialect::TiDB, sql), DiagnosticCode::UnsupportedSyntax));
  CHECK(!compile(dialect, "SELECT received AT TIME ZONE '+00:00' FROM events")->ok());
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
}

void compatibleTimeZones() {
  constexpr auto dialect = Dialect::PostgreSQL;
  for (const auto extension : {SqlExtension::YugabyteDb, SqlExtension::DuckDb}) {
    const bool duckDb = extension == SqlExtension::DuckDb;
    LanguageOptions language;
    language.extension = extension;
    const std::string sql = "SELECT DATE '2026-12-04' AT TIME ZONE 'UTC'";
    const auto compiled = compile(dialect, sql, language);
    success(*compiled);
    const auto &type = compiled->model.types.get(projection(*compiled).sqlType);
    CHECK(type.family == TypeFamily::Timestamp && type.timeZone == (duckDb ? TimeZoneKind::With : TimeZoneKind::Without));
    CHECK(compiled->model.front().projections.front().alias == (duckDb ? "" : "timezone"));
    const auto generated = generateSql(compiled->model, DialectProfile{dialect, extension});
    if (!generated.ok()) throw std::runtime_error(generated.diagnostics.front().message);
    success(*compile(dialect, generated.sql, language));
    CHECK(!generateSql(compiled->model, dialect).ok());
    CHECK(has(*compile(dialect,"SELECT CURRENT_TIMESTAMP AT LOCAL",language), DiagnosticCode::UnsupportedSyntax));
    const auto nullZone = compile(dialect,"SELECT NULL AT TIME ZONE 'UTC'",language);
    success(*nullZone);
    CHECK(nullZone->model.types.get(projection(*nullZone).sqlType).family ==
          (duckDb ? TypeFamily::Time : TypeFamily::Timestamp));
    for (const auto *example : {"SELECT TIME '08:00' AT TIME ZONE 'UTC'",
             "SELECT TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE INTERVAL '1 hour'",
             "SELECT '2026-12-04 08:00:00' AT TIME ZONE 'UTC'"})
      CHECK(has(*compile(dialect,example,language), DiagnosticCode::InvalidQueryShape) == duckDb);
    if (duckDb)
      CHECK(has(*compile(dialect,"SELECT TIMESTAMP '2026-12-04' AT TIME ZONE '+05:00'",language),
                DiagnosticCode::InvalidQueryShape));
  }
  LanguageOptions cockroach;
  cockroach.extension = SqlExtension::CockroachDb;
  const auto text = compile(dialect,"SELECT CAST('2026-12-04' AS varchar) AT TIME ZONE 'UTC'",cockroach);
  success(*text);
  CHECK(text->model.types.get(projection(*text).sqlType).timeZone == TimeZoneKind::Without);
  const auto nullZone = compile(dialect,"SELECT CURRENT_TIMESTAMP AT TIME ZONE NULL",cockroach);
  success(*nullZone);
  CHECK(nullZone->model.types.get(projection(*nullZone).sqlType).family == TypeFamily::Null);
  CHECK(has(*compile(dialect,"SELECT DATE '2026-12-04' AT TIME ZONE 'UTC'",cockroach), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(dialect,"SELECT CURRENT_TIMESTAMP AT TIME ZONE INTERVAL '1 hour'",cockroach), DiagnosticCode::InvalidQueryShape));
}

void openGaussTimeZones() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  const std::string source = "SELECT DATE '2026-12-04' AT TIME ZONE 'UTC', "
      "CAST('2026-12-04' AS text) AT TIME ZONE 'UTC', "
      "TIMESTAMP '2026-12-04' AT TIME ZONE 3, "
      "TIMESTAMPTZ '2026-12-04 08:00:00+08' AT TIME ZONE INTERVAL '1 hour', "
      "TIME '08:00:00' AT TIME ZONE 'UTC', CURRENT_DATE AT TIME ZONE 'UTC', "
      "CURRENT_TIMESTAMP AT TIME ZONE 'UTC', NOW() AT TIME ZONE 'UTC'";
  const auto unknown = compile(pg, source, language);
  success(*unknown);
  CHECK(unknown->model.types.get(projection(*unknown).sqlType).timeZone == TimeZoneKind::Unknown);
  CHECK(unknown->model.types.get(projection(*unknown, 6).sqlType).timeZone == TimeZoneKind::Unknown);
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::Teradata,
                          OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto compiled = compile(pg, source, language);
    success(*compiled);
    const auto type = [&](std::size_t index) -> const SqlType & {
      return compiled->model.types.get(projection(*compiled, index).sqlType);
    };
    CHECK(type(0).timeZone == (mode == OpenGaussMode::Oracle ? TimeZoneKind::With : TimeZoneKind::Without));
    CHECK(type(1).timeZone == TimeZoneKind::With && type(2).timeZone == TimeZoneKind::With);
    CHECK(type(3).timeZone == TimeZoneKind::Without);
    CHECK(type(4).family == TypeFamily::Time && type(4).timeZone == TimeZoneKind::With);
    CHECK(type(5).timeZone == TimeZoneKind::Without);
    CHECK(type(6).timeZone == (mode == OpenGaussMode::MySql ? TimeZoneKind::With : TimeZoneKind::Without));
    CHECK(type(7) == type(6));
    CHECK(compiled->model.front().projections.front().alias == "timezone");
    const auto emitted = generateSql(compiled->model, profile);
    CHECK(emitted.ok());
    success(*compile(pg, emitted.sql, language));
    CHECK(!generateSql(compiled->model, pg).ok());
    FormatOptions format;
    format.language = language;
    const auto formatted = formatSql(pg, source, {}, format);
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("AT TIME ZONE") != std::string::npos);
    success(*compile(pg, formatted.sql, language));
    const auto numericOperand = compile(pg, "SELECT 20261204 AT TIME ZONE 'UTC'", language);
    CHECK(numericOperand->ok() == (mode == OpenGaussMode::MySql));
    CHECK(has(*compile(pg, "SELECT CAST(20261204 AS DOUBLE PRECISION) AT TIME ZONE 'UTC'", language),
              DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(pg, "SELECT CURRENT_TIMESTAMP AT TIME ZONE TRUE", language), DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(pg, "SELECT CURRENT_TIMESTAMP AT LOCAL", language), DiagnosticCode::UnsupportedSyntax));
  }
}

void h2TimeZones() {
  constexpr auto h2 = Dialect::H2;
  LanguageOptions language;
  language.nativeProductVersion = parseEngineVersion("2.3.232");
  const std::string source = "SELECT CAST('2026-12-04 08:00:00.123456789' AS TIMESTAMP(9)) AT TIME ZONE 'UTC' AS ts, "
      "TIME '08:00:00' AT LOCAL AS tm, TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE 1 + 2 AS calc, "
      "TIMESTAMP '2026-12-04 08:00:00' AT TIME ZONE INTERVAL -'2:30' HOUR(11) TO MINUTE AS shifted";
  auto compiled = compile(h2, source, language);
  success(*compiled);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return compiled->model.types.get(projection(*compiled, index).sqlType);
  };
  CHECK(type(0).family == TypeFamily::Timestamp && type(0).timeZone == TimeZoneKind::With && type(0).precision == 9);
  CHECK(type(1).family == TypeFamily::Time && type(1).timeZone == TimeZoneKind::With);
  const auto &query = compiled->model.front();
  CHECK(query.expressions.at(projection(*compiled, 2).operands.back()).kind == ExprKind::Binary);
  const auto &interval = query.expressions.at(projection(*compiled, 3).operands.back());
  CHECK(interval.interval && interval.value == "-2:30" && interval.interval->leadingPrecision == 11);
  const auto emitted = generateSql(compiled->model, h2);
  CHECK(emitted.ok());
  success(*compile(h2, emitted.sql, language));
  FormatOptions options;
  options.language = language;
  const auto formatted = formatSql(h2, source, {}, options);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(h2, formatted.sql, language));
  success(*compile(h2, "SELECT CAST(INTERVAL '5.12' SECOND(12,3) AS INTERVAL SECOND(12,3))", language));
  CHECK(has(*compile(h2, "SELECT CURRENT_DATE AT TIME ZONE 'UTC'", language), DiagnosticCode::InvalidQueryShape));
  const auto clock = compile(h2, "SELECT CURRENT_TIME(9) AT LOCAL, CURRENT_TIMESTAMP AT LOCAL", language);
  success(*clock);
  CHECK(clock->model.types.get(projection(*clock).sqlType).precision == 9);
  CHECK(clock->model.types.get(projection(*clock, 1).sqlType).precision == 6);
  CHECK(has(*compile(h2, "SELECT NULL AT LOCAL", language), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(h2, "SELECT TIMESTAMP '2026-12-04' AT TIME ZONE INTERVAL '1' MONTH", language), DiagnosticCode::InvalidQueryShape));
  auto old = language;
  old.nativeProductVersion = parseEngineVersion("1.4.197");
  CHECK(has(*compile(h2, "SELECT CURRENT_TIMESTAMP AT LOCAL", old), DiagnosticCode::UnsupportedVersion));
  ConversionOptions crossing;
  crossing.language.nativeProductVersion = parseEngineVersion("2.1.214");
  crossing.targetLanguage = language;
  const std::string zoned = "SELECT TIMESTAMP WITH TIME ZONE '2026-12-04 08:00:00+00' AT LOCAL";
  CHECK(!convertSql(h2, h2, zoned, crossing).ok());
  CHECK(convertSql(h2, h2, "SELECT TIMESTAMP '2026-12-04 08:00:00' AT LOCAL", crossing).ok());
  crossing.language.nativeProductVersion = parseEngineVersion("2.2");
  CHECK(!convertSql(h2, h2, zoned, crossing).ok());
  crossing.language.nativeProductVersion = parseEngineVersion("2.2.220");
  CHECK(convertSql(h2, h2, zoned, crossing).ok());

  std::string nested = "SELECT TIMESTAMP '2026-12-04' ";
  for (int i = 0; i < 512; ++i) nested += "AT TIME ZONE TIMESTAMP '2026-12-04' ";
  nested += "AT TIME ZONE 'UTC'";
  auto limited = language;
  limited.limits.nesting = 96;
  CHECK(has(*compile(h2, nested, limited), DiagnosticCode::ResourceLimit));
}

void mySqlOrderedRoutineSet() {
  const std::string prefix = "CREATE PROCEDURE set_pair(IN seed INT) BEGIN "
      "DECLARE first_value INT DEFAULT seed; DECLARE second_value INT; ";
  const std::string body = "SET first_value = seed+1, @saved = first_value, "
      "second_value := IF(first_value>0,first_value,seed); SELECT second_value; END;";
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
    const auto routine = compileRoutine(dialect, prefix + body);
    CHECK(routine.ok());
    const auto group = std::find_if(routine.model.nodes.begin(), routine.model.nodes.end(), [](const auto &m) { const auto &node = m.syntax;
      return node.kind == ProceduralKind::MySqlSetAssignments;
    });
    CHECK(group != routine.model.nodes.end() && group->syntax.children.size() == 3);
    const auto first = routine.model.nodes.at(group->syntax.children.front()).syntax.target;
    CHECK(first && routine.model.symbols[first].name == "first_value");
    for (std::size_t i = 1; i < group->syntax.children.size(); ++i) {
      const auto &item = routine.model.nodes.at(group->syntax.children[i]);
      CHECK(!item.code.empty() && item.syntax.origin.begin > group->syntax.origin.begin);
      const auto &query = item.code.at(item.code.roots.front() - 1);
      CHECK(std::any_of(query.expressions.begin(), query.expressions.end(), [&](const auto &expression) {
        return expression.localSymbol == first;
      }));
    }
    const auto generated = convertSql(dialect, dialect, prefix + body);
    CHECK(generated.ok() && checkSqlScript(dialect, generated.sql).ok());
    CHECK(generated.sql.find(", @saved = ") != std::string::npos);
    const auto formatted = formatSql(dialect, prefix + body);
    CHECK(formatted.ok() && formatted.syntaxSupported && checkSqlScript(dialect, formatted.sql).ok());
    const auto missing = compileRoutine(dialect, prefix + "SET first_value=1, absent=first_value; END;");
    CHECK(std::any_of(missing.diagnostics.begin(), missing.diagnostics.end(), [](const auto &diagnostic) {
      return diagnostic.code == DiagnosticCode::UnknownColumn;
    }));
  }
  const auto reset = prefix + "SET seed=9, first_value=DEFAULT, second_value=first_value; END;";
  const auto maria = compileRoutine(Dialect::MariaDB, reset);
  CHECK(maria.ok() && dumpRoutineModel(maria).find("\"mariaDbAssignmentDefault\"") != std::string::npos);
  const auto emitted = convertSql(Dialect::MariaDB, Dialect::MariaDB, reset);
  CHECK(emitted.ok() && emitted.sql.find(" = DEFAULT,") != std::string::npos &&
        checkSqlScript(Dialect::MariaDB, emitted.sql).ok());
  CHECK(!compileRoutine(Dialect::MySQL, reset).ok());
  CHECK(!convertSql(Dialect::MariaDB, Dialect::MySQL, reset).ok());
  CHECK(!compileRoutine(Dialect::MariaDB, prefix + "SET @saved=DEFAULT; END;").ok());
}

void sharedRoutineBindings() {
  constexpr auto dialect = Dialect::MySQL;
  const auto scoped = compileRoutine(dialect, "CREATE PROCEDURE scope_test() BEGIN "
      "DECLARE score SMALLINT DEFAULT 10; SELECT score; "
      "BEGIN DECLARE score BIGINT DEFAULT score; SELECT score; BEGIN SELECT score; END; END; "
      "SELECT score; END;");
  CHECK(scoped.ok());
  std::vector<const ModelStatement *> selects;
  for (const auto &node : scoped.model.nodes)
    if (node.syntax.kind == ProceduralKind::Sql)
      selects.push_back(&node.code.at(node.code.roots.front() - 1));
  CHECK(selects.size() == 4 && selects.front()->context.localScope && selects[1]->context.localScope);
  CHECK(selects.front()->context.localScope == selects.back()->context.localScope);
  CHECK(selects[1]->context.localScope == selects[2]->context.localScope &&
        selects[1]->context.localScope != selects.front()->context.localScope);
  const auto local = [](const ModelStatement &statement) {
    return statement.expressions.at(statement.projections.front().expression).localSymbol;
  };
  const auto outer = local(*selects.front());
  const auto inner = local(*selects[1]);
  CHECK(outer && inner && outer != inner && local(*selects[2]) == inner && local(*selects.back()) == outer);
  const auto init = std::find_if(scoped.model.nodes.begin(), scoped.model.nodes.end(), [&](const auto &node) {
    return node.syntax.kind == ProceduralKind::Declare && node.syntax.target == inner;
  });
  CHECK(init != scoped.model.nodes.end());
  const auto &initializer = init->code.at(init->code.roots.front() - 1);
  CHECK(!initializer.context.localScope && local(initializer) == outer);

  std::string source = "CREATE PROCEDURE many_locals() BEGIN ";
  for (int i = 0; i < 512; ++i) source += "DECLARE v" + std::to_string(i) + " BIGINT; ";
  for (int i = 0; i < 128; ++i) source += "SET v" + std::to_string(i+1) + "=v" + std::to_string(i) + "; ";
  const auto many = compileRoutine(dialect, source + "END;");
  CHECK(many.ok());
  std::shared_ptr<const LocalBindingScope> scope;
  int assignments = 0;
  for (const auto &node : many.model.nodes) {
    if (node.syntax.kind != ProceduralKind::Assign) continue;
    const auto &query = node.code.at(node.code.roots.front() - 1);
    const auto &value = query.expressions.at(query.projections.front().expression);
    CHECK(query.context.localSymbols().size() == 512 && query.context.localScope);
    CHECK(value.localSymbol && node.code.types.get(value.sqlType).bits == 64);
    if (!scope) scope = query.context.localScope;
    CHECK(scope == query.context.localScope);
    ++assignments;
  }
  CHECK(assignments == 128);

  constexpr auto mariaDb = Dialect::MariaDB;
  std::string rows = "CREATE PROCEDURE many_locals_with_record() BEGIN "
      "DECLARE rec ROW (counter BIGINT, title VARCHAR(20)); ";
  for (int i = 0; i < 512; ++i) rows += "DECLARE v" + std::to_string(i) + " BIGINT; ";
  for (int i = 0; i < 128; ++i) rows += "SELECT REC.counter, rec.title; ";
  const auto mixed = compileRoutine(mariaDb, rows + "END;");
  CHECK(mixed.ok() && mixed.runtimeDiagnostics.empty());
  scope.reset();
  int reads = 0;
  for (const auto &node : mixed.model.nodes) {
    if (node.syntax.kind != ProceduralKind::Sql) continue;
    const auto &query = node.code.at(node.code.roots.front() - 1);
    CHECK(query.context.localSymbols().size() == 513 && query.context.localScope);
    const auto &count = query.expressions.at(query.projections.front().expression);
    const auto &title = query.expressions.at(query.projections.back().expression);
    CHECK(count.localSymbol == 1 && title.localSymbol == 1 && count.type == ValueType::Integer);
    CHECK(node.code.types.get(title.sqlType).length == 20);
    if (!scope) scope = query.context.localScope;
    CHECK(scope == query.context.localScope);
    ++reads;
  }
  CHECK(reads == 128);
}
