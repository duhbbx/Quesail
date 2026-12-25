#include "compiler_test_common.hpp"

void sapAseSelectIntoAndTypes() {
  LanguageOptions options;
  options.extension = SqlExtension::SapAse;
  const auto compiled = compile(Dialect::SQLServer, R"sql(
    CREATE TABLE dbo.invoice (id UNSIGNED BIGINT PRIMARY KEY, posted BIGDATETIME, code UNIVARCHAR(24))
      LOCK DATAROWS;
    SELECT TOP 3 id, posted, code, CAST('03:15:33.812345' AS BIGTIME) AS latest
      INTO dbo.invoice_copy ON audit_segment LOCK DATAPAGES WITH DML_LOGGING=MINIMAL
      FROM dbo.invoice ORDER BY id;
    ALTER TABLE dbo.invoice_copy ADD created_at BIGDATETIME;
    ALTER TABLE dbo.invoice LOCK ALLPAGES;
    SELECT copy.id, copy.posted, copy.code, copy.latest, copy.created_at
      FROM dbo.invoice_copy copy JOIN dbo.invoice origin ON copy.id=origin.id;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 5);
  const auto &into = compiled->model.at(roots.at(1) - 1);
  CHECK(into.kind == StatementKind::Create && into.ddl && into.ddl->sapAseSelectInto && into.source);
  CHECK(into.ddl->sapAseSelectInto->segment == "audit_segment");
  CHECK(into.ddl->sapAseSelectInto->logging == SapAseDmlLogging::Minimal);
  CHECK(compiled->source.slice(into.ddl->sapAseSelectInto->origin).find("INTO dbo.invoice_copy") == 0);
  const auto &query = compiled->model.at(into.source - 1);
  CHECK(query.limitSyntax == LimitSyntax::Top && query.orderBy.size() == 1);
  CHECK(into.derivedTableDefinition && into.derivedTableDefinition->columns.size() == 4);

  const auto &select = compiled->model.at(roots.back() - 1);
  const auto &copy = *select.tables.at(0).definition;
  CHECK(copy.sapAseLockScheme == SapAseLockScheme::DataPages && copy.columns.size() == 5);
  const auto &id = *copy.columns.at(0).sqlType;
  CHECK(id.family == TypeFamily::Integer && id.bits == 64 && id.unsignedInteger == true);
  const auto &posted = *copy.columns.at(1).sqlType;
  CHECK(posted.family == TypeFamily::Timestamp && posted.precision == 6);
  const auto &code = *copy.columns.at(2).sqlType;
  CHECK(code.family == TypeFamily::VarCharacter && code.length == 24 && code.lengthUnit == LengthUnit::Utf16CodeUnits);
  const auto &latest = *copy.columns.at(3).sqlType;
  CHECK(latest.family == TypeFamily::Time && latest.precision == 6);
  CHECK(copy.columns.at(4).sqlType->family == TypeFamily::Timestamp);
  const auto &source = *select.tables.at(1).definition;
  CHECK(source.sapAseLockScheme == SapAseLockScheme::AllPages && source.primaryKeyKnown);
  CHECK(source.primaryKey.size() == 1 && source.primaryKey.front() == "id");
  CHECK(dumpAST(*compiled).find("\"sapAseSelectInto\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sapAseSelectInto\":") != std::string::npos);
}

void sapAseProfile() {
  const auto profile = parseDialectProfile("sap-ase");
  CHECK(profile && profile->dialect == Dialect::SQLServer && profile->extension == SqlExtension::SapAse);
  CHECK(parseDialectProfile("sybase-ase") == profile);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto compiled = compile(profile->dialect, R"sql(
    SELECT "a ""quoted"" string" AS message;
    SET QUOTED_IDENTIFIER ON;
    CREATE TABLE "order report" ("order number" INT) LOCK DATAROWS;
    SELECT TOP 4294967295 "order number" FROM "order report" AT ISOLATION REPEATABLE READ;
    SELECT "order number" FROM "order report" ORDER BY "order number" ROWS OFFSET 2 LIMIT 5;
    ALTER TABLE "order report" LOCK DATAPAGES;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 6);
  const auto &literal = compiled->model.at(roots.front() - 1);
  CHECK(literal.expressions.at(literal.projections.front().expression).value == "a \"quoted\" string");
  CHECK(!literal.context.sqlServerQuotedIdentifier.value_or(true));
  const auto &table = *compiled->model.at(roots.at(2) - 1).ddl;
  CHECK(table.hasExt<SapAseTableLock>() && table.getExt<SapAseTableLock>()->scheme == SapAseLockScheme::DataRows);
  const auto &top = compiled->model.at(roots.at(3) - 1);
  CHECK(top.context.sqlServerQuotedIdentifier.value_or(false));
  CHECK(top.limitSyntax == LimitSyntax::Top && top.expressions.at(top.limit).value == "4294967295");
  CHECK(top.sapAseIsolation && top.sapAseIsolation->level == 2 && !top.sapAseIsolation->numeric);
  CHECK(compiled->source.slice(top.sapAseIsolation->origin) == "AT ISOLATION REPEATABLE READ");
  const auto &paged = compiled->model.at(roots.at(4) - 1);
  CHECK(paged.limitSyntax == LimitSyntax::SapAseRows);
  CHECK(paged.expressions.at(paged.limit).value == "5" && paged.expressions.at(paged.offset).value == "2");
  const auto &alter = *compiled->model.at(roots.at(5) - 1).ddl;
  CHECK(alter.hasExt<SapAseTableLock>() && alter.getExt<SapAseTableLock>()->scheme == SapAseLockScheme::DataPages);
  CHECK(dumpAST(*compiled).find("\"sapAseIsolation\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sapAseTableLock\":") != std::string::npos);

  LanguageOptions quoted = options;
  quoted.sapAseQuotedIdentifier = true;
  success(*compile(profile->dialect, "CREATE TABLE \"order report\" (id INT);", quoted));
}

void athenaPartitionMaintenance() {
  LanguageOptions options;
  options.extension = SqlExtension::Athena;
  const auto compiled = compile(Dialect::Trino, R"sql(
    CREATE EXTERNAL TABLE source_events (id BIGINT)
    PARTITIONED BY (region STRING, day_id INT) LOCATION 's3://example/events/';
    ALTER TABLE source_events ADD IF NOT EXISTS PARTITION (region="eu", day_id=-5)
    LOCATION 's3://example/events/region=eu/day_id=-5/' PARTITION (region='us', day_id=7);
    ALTER TABLE source_events DROP IF EXISTS PARTITION (region='eu');
    MSCK REPAIR TABLE source_events;
    SELECT region, day_id FROM source_events;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 5);
  const auto &add = compiled->model.at(roots.at(1) - 1);
  const auto &partitions = *add.ddl->athenaPartitionChange;
  CHECK(partitions.action == AthenaPartitionAction::Add && partitions.guarded);
  CHECK(partitions.partitions.size() == 2);
  const auto &first = partitions.partitions.front();
  CHECK(first.keys.size() == 2 && first.keys.at(1).column == "day_id");
  CHECK(first.location == "s3://example/events/region=eu/day_id=-5/");
  CHECK(compiled->source.slice(first.keys.at(1).origin) == "day_id=-5");
  CHECK(add.expressions.at(first.keys.at(0).value).value == "eu");
  CHECK(add.expressions.at(first.keys.at(1).value).kind == ExprKind::Unary);
  const auto &drop = *compiled->model.at(roots.at(2) - 1).ddl->athenaPartitionChange;
  CHECK(drop.action == AthenaPartitionAction::Drop && drop.guarded);
  const auto &repair = compiled->model.at(roots.at(3) - 1);
  CHECK(repair.kind == StatementKind::AthenaRepairTable);
  CHECK(repair.ddl->athenaPartitionChange->action == AthenaPartitionAction::Repair);
  const auto &read = compiled->model.at(roots.back() - 1);
  const auto &table = *read.tables.at(0).definition;
  CHECK(table.columns.size() == 3 && table.athenaLayout);
  CHECK((table.athenaLayout->partitionColumns == std::vector<std::string>{"region", "day_id"}));
  CHECK(dumpAST(*compiled).find("\"athenaPartitionChange\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"athenaPartitionChange\":") != std::string::npos);
}

void athenaUnload() {
  LanguageOptions options;
  options.extension = SqlExtension::Athena;
  const auto compiled = compile(Dialect::Trino,
      "CREATE TABLE source_events AS SELECT 1 AS id, 'ea' AS region WITH NO DATA; "
      "UNLOAD (SELECT id, region FROM source_events WHERE id > 0) TO 's3://example-export/events/' "
      "WITH (format='PARQUET', partitioned_by=ARRAY['region']);", options);
  success(*compiled);
  const auto &command = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(command.kind == StatementKind::AthenaUnload && command.hasExt<BasicAthenaUnload<std::string>>() && command.source);
  const auto &unload = *command.ext<BasicAthenaUnload<std::string>>();
  CHECK(unload.destination == "s3://example-export/events/");
  CHECK(compiled->source.slice(unload.destinationOrigin) == "'s3://example-export/events/'");
  CHECK(unload.properties.size() == 2 && unload.properties.at(1).name == "partitioned_by");
  const auto &partitioned = command.expressions.at(unload.properties.at(1).value);
  CHECK(partitioned.kind == ExprKind::ArrayConstructor && partitioned.operands.size() == 1);
  const auto &source = compiled->model.at(command.source - 1);
  CHECK(source.where && source.expressions.at(source.projections.at(1).expression).binding);
  CHECK(dumpAST(*compiled).find("\"athenaUnload\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"athenaUnload\":") != std::string::npos);
}

void athenaCtas() {
  const auto profile = parseDialectProfile("athena");
  CHECK(profile && profile->dialect == Dialect::Trino && profile->extension == SqlExtension::Athena);
  LanguageOptions options;
  options.extension = profile->extension;
  options.nativeProductVersion = parseEngineVersion("3");
  const auto compiled = compile(profile->dialect,
      "CREATE TABLE analytics.metrics WITH (table_type='ICEBERG', is_external=false, "
      "location='s3://example/metrics/', partitioning=ARRAY['day(day_value)','bucket(id, 16)']) "
      "AS SELECT DATE '2026-01-02' AS day_value, 39 AS id WITH NO DATA; "
      "SELECT id, day_value FROM analytics.metrics;", options);
  success(*compiled);
  const auto &definition = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(definition.ddl && definition.ddl->trino && definition.ddl->withNoData);
  CHECK(definition.ddl->trino->withData == false);
  CHECK(definition.ddl->trino->properties.size() == 4);
  const auto &layout = definition.ddl->trino->properties.at(3);
  CHECK(layout.name == "partitioning");
  CHECK(compiled->source.slice(layout.origin) == "partitioning=ARRAY['day(day_value)','bucket(id, 16)']");
  const auto &transforms = definition.expressions.at(layout.value);
  CHECK(transforms.kind == ExprKind::ArrayConstructor && transforms.operands.size() == 2);
  const auto &read = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(read.tables.front().definition && read.tables.front().definition->columns.size() == 2);
  CHECK(read.expressions.at(read.projections.front().expression).binding);
  CHECK(dumpModel(*compiled).find("\"dialectProfile\":\"athena\"") != std::string::npos);
}

void sparkTypedLiterals() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT - /* tiny */ 128y, -32768S, -2147483648, -9223372036854775808L, "
      "9223372036854775808, 0123.4500BD, 1e-3BD, 1e3BD, 2.0F, 2e0, X 'abc';");
  success(*compiled);
  const auto type = [&](std::size_t column) -> const SqlType & {
    return compiled->model.types.get(projection(*compiled, column).sqlType);
  };
  CHECK(type(0).bits == 8 && type(1).bits == 16 && type(2).bits == 32 && type(3).bits == 64);
  CHECK(compiled->source.slice(projection(*compiled, 0).origin) == "- /* tiny */ 128y");
  CHECK(type(4).family == TypeFamily::Decimal && type(4).precision == 19 && type(4).scale == 0);
  CHECK(type(5).family == TypeFamily::Decimal && type(5).precision == 7 && type(5).scale == 4);
  CHECK(type(6).precision == 3 && type(6).scale == 3 && type(7).precision == 4 && type(7).scale == 0);
  CHECK(type(8).family == TypeFamily::Floating && type(8).bits == 32);
  CHECK(type(9).family == TypeFamily::Floating && type(9).bits == 64);
  const auto &hex = projection(*compiled, 10);
  CHECK(hex.kind == ExprKind::BinaryLiteral && hex.value == "0ABC" && type(10).length == 2);
  CHECK(compiled->source.slice(hex.origin) == "X 'abc'");

  LanguageOptions hive;
  hive.extension = SqlExtension::Hive;
  const auto dialect = compile(Dialect::SparkSql, "SELECT 123.4500BD, 1.25F, 9D, -128Y;", hive);
  CHECK(has(*dialect, DiagnosticCode::InvalidQueryShape));
  const auto &types = dialect->model.types;
  const auto &decimal = types.get(projection(*dialect, 0).sqlType);
  CHECK(decimal.precision == 5 && decimal.scale == 2);
  const auto &number = types.get(projection(*dialect, 1).sqlType);
  CHECK(number.family == TypeFamily::Decimal);
  CHECK(types.get(projection(*dialect, 2).sqlType).bits == 64);
}

void sparkTableFunctions() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT t.id, e.pos, e.col FROM range(2) t "
      "LEFT JOIN LATERAL posexplode(array(t.id,5L)) e ON e.pos > 0;");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &range = *query.tables.at(0).sparkGenerator;
  CHECK(range.syntax.kind == SparkGeneratorKind::Range);
  CHECK(range.syntax.site == SparkGeneratorSite::TableReference);
  const auto &explode = *query.tables.at(1).sparkGenerator;
  CHECK((explode.argumentTables == std::vector<std::size_t>{0}));
  CHECK(explode.syntax.site == SparkGeneratorSite::TableReference && explode.syntax.kind == SparkGeneratorKind::PosExplode);
  CHECK(query.tables.at(1).sourceLateralKeyword);
  const auto &join = query.relations.back();
  CHECK(join.join == JoinKind::Left && join.lateral && join.sourceLateralKeyword && join.condition);
  CHECK(compiled->source.slice(query.expressions.at(join.condition).origin) == "e.pos > 0");
  CHECK(compiled->source.slice(explode.syntax.origin) == "LATERAL posexplode(array(t.id,5L))");
  const auto &types = compiled->model.types;
  const auto &id = types.get(projection(*compiled, 0).sqlType);
  CHECK(id.family == TypeFamily::Integer && id.bits == 64 && id.nullability == Nullability::NotNull);
  const auto &position = types.get(projection(*compiled, 1).sqlType);
  CHECK(position.family == TypeFamily::Integer && position.bits == 32 && position.nullability == Nullability::Nullable);
  CHECK(dumpModel(*compiled).find("\"site\":\"table-reference\"") != std::string::npos);

  const auto named = compile(Dialect::SparkSql, "SELECT col FROM explode(collection => array(1));");
  success(*named);
  const auto &root = named->model.at(named->model.roots.front() - 1);
  const auto &arg = root.expressions.at(root.tables.front().sparkGenerator->syntax.arguments.front());
  CHECK(arg.kind == ExprKind::NamedArgument && (arg.name == std::vector<std::string>{"collection"}));
  CHECK(named->model.types.get(projection(*named).sqlType).family == TypeFamily::Integer);
}

void sparkTupleGenerators() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT st.col0, st.col1, j.c0, j.c1 FROM (SELECT '{\"a\":1}' AS doc, 'a' AS k) t "
      "LATERAL VIEW stack(1+1, 'title', 2L, NULL, 4L) st "
      "LATERAL VIEW json_tuple(t.doc, t.k, 'missing') j;");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &stack = *query.tables.at(1).sparkGenerator;
  CHECK(stack.syntax.kind == SparkGeneratorKind::Stack && stack.syntax.arguments.size() == 5);
  CHECK(query.tables.at(2).sparkGenerator->syntax.kind == SparkGeneratorKind::JsonTuple);
  const auto &types = compiled->model.types;
  CHECK(types.get(projection(*compiled, 0).sqlType).family == TypeFamily::String);
  const auto &number = types.get(projection(*compiled, 1).sqlType);
  CHECK(number.family == TypeFamily::Integer && number.bits == 64 && number.nullability == Nullability::Nullable);
  for (const auto index : {2u, 3u}) {
    const auto &property = types.get(projection(*compiled, index).sqlType);
    CHECK(property.family == TypeFamily::String && property.nullability == Nullability::Nullable);
  }
  const auto &input = *query.tables.at(2).definition;
  CHECK(input.complete && input.arityKnown && input.columns.size() == 2);
  CHECK(input.columns.at(0).name == "c0" && input.columns.at(1).name == "c1");
}

void sparkGenerators() {
  const auto compiled = compile(Dialect::SparkSql,
      "SELECT p.pos, p.key, p.value, q.pos FROM (SELECT map('a',1) AS entries) t "
      "LATERAL VIEW posexplode(t.entries) p "
      "LATERAL VIEW OUTER posexplode(array(p.value)) q;");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.tables.size() == 3 && query.relations.size() == 5);
  CHECK(query.relations.back().implicitLateral && query.relations.back().join == JoinKind::Left);
  const auto &source = *query.tables.at(2).sparkGenerator;
  CHECK(source.syntax.kind == SparkGeneratorKind::PosExplode && source.syntax.outer);
  CHECK((source.argumentTables == std::vector<std::size_t>{0, 1}));
  CHECK(compiled->source.slice(source.syntax.origin) == "LATERAL VIEW OUTER posexplode(array(p.value)) q");
  const auto &argument = query.expressions.at(source.syntax.arguments.front());
  const auto &boundValue = query.expressions.at(argument.operands.front());
  CHECK(boundValue.binding && boundValue.binding->table == 1 && boundValue.binding->column == 2);
  const auto &types = compiled->model.types;
  const auto &position = types.get(projection(*compiled, 0).sqlType);
  CHECK(position.family == TypeFamily::Integer && position.bits == 32 && position.nullability == Nullability::NotNull);
  CHECK(types.get(projection(*compiled, 1).sqlType).family == TypeFamily::String);
  CHECK(types.get(projection(*compiled, 2).sqlType).family == TypeFamily::Integer);
  CHECK(types.get(projection(*compiled, 3).sqlType).nullability == Nullability::Nullable);
  CHECK(dumpAST(*compiled).find("\"sparkGenerator\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sparkGenerator\":") != std::string::npos);

  const auto records = compile(Dialect::SparkSql,
      "SELECT item.code, item.label FROM (SELECT 1 AS id) t "
      "LATERAL VIEW inline(array(struct(t.id AS code, 'x' AS label))) item;");
  success(*records);
  CHECK(records->model.types.get(projection(*records).sqlType).family == TypeFamily::Integer);
  CHECK(records->model.types.get(projection(*records, 1).sqlType).family == TypeFamily::String);
}

void googleSqlValueSources() {
  LanguageOptions options;
  options.extension = SqlExtension::BigQuery;
  const auto sql = "SELECT elem, elem.a, idx FROM (SELECT 1 AS id) src "
                   "LEFT JOIN UNNEST([STRUCT(2 AS a, 'x' AS b)]) elem WITH OFFSET AS idx ON src.id < 0;";
  const auto parsed = compile(Dialect::GoogleSql, sql, options);
  success(*parsed);
  const auto &query = parsed->model.at(parsed->model.roots.front() - 1);
  const auto &join = query.relations.back();
  CHECK(join.join == JoinKind::Left && join.lateral && join.condition);
  CHECK(parsed->source.slice(query.expressions.at(join.condition).origin) == "src.id < 0");
  const auto &table = query.tables.back();
  CHECK(table.googleSqlUnnest && table.definition);
  const auto &unnest = *table.googleSqlUnnest;
  CHECK(!unnest.syntax.implicit && unnest.syntax.withOffset && unnest.syntax.offsetAlias == "idx");
  CHECK(unnest.argumentTables == std::vector<std::size_t>{0} && unnest.offsetColumn == 2);
  CHECK(table.definition->columns.size() == 3 && table.definition->columns[1].name == "b");
  CHECK(parsed->source.slice(unnest.syntax.origin) == "UNNEST([STRUCT(2 AS a, 'x' AS b)]) elem WITH OFFSET AS idx");
  const auto &record = projection(*parsed);
  CHECK(record.extraOrEmpty().rowBinding && record.extraOrEmpty().rowBinding->table == 1);
  const auto &types = parsed->model.types;
  const auto &row = types.get(record.sqlType);
  CHECK(row.structured && (row.structured->names == std::vector<std::string>{"a", "b"}));
  CHECK(row.nullability == Nullability::Nullable);
  const auto &field = projection(*parsed, 1);
  CHECK(field.binding && field.binding->column == 0 && types.get(field.sqlType).bits == 64);
  const auto &offset = projection(*parsed, 2);
  CHECK(offset.binding && offset.binding->column == 2);
  CHECK(types.get(offset.sqlType).family == TypeFamily::Integer && types.get(offset.sqlType).bits == 64);
  CHECK(types.get(offset.sqlType).nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"googleSqlUnnest\":") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"offsetAlias\":\"idx\"") != std::string::npos);

  const auto indexed = compile(Dialect::GoogleSql, "SELECT offset FROM UNNEST([0xA,0xE]) e WITH OFFSET;", options);
  success(*indexed);
  CHECK(indexed->model.types.get(projection(*indexed).sqlType).nullability == Nullability::NotNull);

  const auto implicit = compile(Dialect::GoogleSql,
      "SELECT n, i, 'abc' NOT IN UNNEST([]) "
      "FROM (SELECT [1,2] AS nums) src, src.nums n WITH OFFSET i;", options);
  success(*implicit);
  const auto &implicitQuery = implicit->model.at(implicit->model.roots.front() - 1);
  const auto &native = *implicitQuery.tables.back().googleSqlUnnest;
  CHECK(native.syntax.implicit && native.syntax.offsetAlias == "i");
  const auto &path = implicitQuery.expressions.at(native.syntax.expression);
  CHECK(path.binding && path.binding->table == 0);
  CHECK(implicit->source.slice(path.origin) == "src.nums");
  CHECK(implicit->model.types.get(projection(*implicit).sqlType).family == TypeFamily::Integer);
  const auto &membership = projection(*implicit, 2);
  CHECK(membership.kind == ExprKind::In && membership.value == "NOT IN UNNEST");
  const auto &boolean = implicit->model.types.get(membership.sqlType);
  CHECK(boolean.family == TypeFamily::Boolean && boolean.nullability == Nullability::NotNull);

  const auto values = compile(Dialect::GoogleSql,
      "SELECT ARRAY(SELECT AS STRUCT r.*, i FROM UNNEST([STRUCT(2 AS a, 'x' AS b)]) r WITH OFFSET i), "
      "(SELECT AS STRUCT 1 AS id, [2,3] AS nums), "
      "ARRAY(SELECT AS STRUCT 1 AS id UNION ALL SELECT AS STRUCT 2.5 AS renamed);", options);
  success(*values);
  const auto &array = projection(*values, 0);
  const auto &schema = *values->model.at(array.query - 1).googleSqlValueTable;
  CHECK(schema.syntax.mode == GoogleSqlSelectAs::Struct && schema.fields.size() == 3);
  CHECK(schema.fields[0].bindings.size() == 1 && schema.fields[2].expression);
  CHECK(values->source.slice(schema.syntax.origin) == "AS STRUCT");
  const auto &typesValue = values->model.types;
  const auto &arrayValue = typesValue.get(array.sqlType);
  CHECK(arrayValue.arrayDimensions == 1 && arrayValue.structured);
  CHECK((arrayValue.structured->names == std::vector<std::string>{"a", "b", "i"}));
  CHECK(arrayValue.structured->fields[0].family == TypeFamily::Integer);
  CHECK(arrayValue.structured->fields[1].family == TypeFamily::String);
  CHECK(arrayValue.structured->fields[2].family == TypeFamily::Integer);
  CHECK(typesValue.get(schema.rowType).arrayDimensions == 0);
  CHECK(typesValue.get(schema.rowType).nullability == Nullability::NotNull);

  const auto &scalar = typesValue.get(projection(*values, 1).sqlType);
  CHECK(scalar.structured && scalar.structured->fields[1].arrayDimensions == 1);
  CHECK(scalar.nullability == Nullability::Nullable);
  const auto &merged = typesValue.get(projection(*values, 2).sqlType);
  CHECK(merged.arrayDimensions == 1 && merged.structured && merged.structured->names.front() == "id");
  CHECK(merged.structured->fields.front().family == TypeFamily::Floating);
  CHECK(dumpAST(*values).find("\"googleSqlValueTable\":{\"mode\":\"struct\"") != std::string::npos);
  CHECK(dumpModel(*values).find("\"rowType\":") != std::string::npos);
}

void cloudSqlFrontends() {
  const auto redshift = parseDialectProfile("redshift");
  const auto spanner = parseDialectProfile("spanner-postgresql");
  const auto snowflake = parseDialectProfile("snowflake");
  CHECK(redshift && redshift->dialect == Dialect::PostgreSQL && redshift->extension == SqlExtension::Redshift);
  CHECK(spanner && spanner->dialect == Dialect::PostgreSQL && spanner->extension == SqlExtension::SpannerPostgres);
  CHECK(snowflake && snowflake->dialect == Dialect::Snowflake);

  LanguageOptions options;
  options.extension = redshift->extension;
  const auto layout = compile(redshift->dialect,
      "CREATE TABLE orders (Order_Id BIGINT, \"Account\" BIGINT) BACKUP NO "
      "DISTSTYLE KEY DISTKEY (\"Account\") INTERLEAVED SORTKEY (Order_Id) ENCODE AUTO;", options);
  success(*layout);
  const auto &redshiftDdl = layout->model.at(0).ddl;
  CHECK(redshiftDdl && redshiftDdl->redshiftLayout);
  const auto &keys = *redshiftDdl->redshiftLayout;
  CHECK(keys.distribution == RedshiftDistribution::Key && keys.distributionKey == "account");
  CHECK(keys.sortStyle == RedshiftSortStyle::Interleaved && keys.sortKeys == std::vector<std::string>{"order_id"});
  CHECK(keys.backup == false && keys.automaticEncoding);
  CHECK(layout->source.slice(keys.origin) == "BACKUP NO DISTSTYLE KEY DISTKEY (\"Account\") INTERLEAVED SORTKEY (Order_Id) ENCODE AUTO");
  CHECK(dumpAST(*layout).find("\"sortStyle\":\"INTERLEAVED\"") != std::string::npos);
  CHECK(dumpModel(*layout).find("\"sortStyle\":\"INTERLEAVED\"") != std::string::npos);

  options.extension = spanner->extension;
  const auto interleaved = compile(spanner->dialect,
      "CREATE TABLE child (id BIGINT PRIMARY KEY) INTERLEAVE IN PARENT public.parent ON DELETE CASCADE;", options);
  success(*interleaved);
  const auto &parent = interleaved->model.at(0).ddl->spannerInterleave;
  CHECK(parent && parent->enforceParent && parent->onDelete == ReferenceAction::Cascade);
  CHECK((parent->parent == std::vector<std::string>{"public", "parent"}));
  CHECK(dumpModel(*interleaved).find("\"spannerInterleave\"") != std::string::npos);

  const auto retention = compile(spanner->dialect,
      "CREATE TABLE messages (id BIGINT PRIMARY KEY, expires TIMESTAMPTZ) "
      "TTL INTERVAL '0.049 year 24:00:00' ON expires; "
      "ALTER TABLE messages ALTER TTL INTERVAL 'P2D' ON expires; "
      "DROP TABLE messages;", options);
  success(*retention);
  const auto &policy = *retention->model.front().ddl->spannerTtl;
  CHECK(policy.action == SpannerTtlAction::Create && policy.column == "expires");
  CHECK(policy.days == 31);
  CHECK(retention->source.slice(policy.intervalOrigin) == "'0.049 year 24:00:00'");
  CHECK(retention->model.at(1).ddl->spannerTtl->action == SpannerTtlAction::Alter);
  CHECK(retention->model.at(1).ddl->spannerTtl->days == 2);
  const auto indexOnChild = compile(spanner->dialect,
      "CREATE INDEX indexed ON app.child(id) INTERLEAVE IN app.parent WHERE id IS NOT NULL;", options);
  success(*indexOnChild);
  const auto &indexPlacement = *indexOnChild->model.front().ddl->spannerIndexInterleave;
  CHECK(indexPlacement.parent == (std::vector<std::string>{"app", "parent"}));
  CHECK(dumpModel(*indexOnChild).find("\"spannerIndexInterleave\":") != std::string::npos);

  options.extension = SqlExtension::Redshift;
  const auto document = compile(Dialect::PostgreSQL,
      "WITH documents AS (SELECT JSON_PARSE('{\"items\":[]}') AS payload) "
      "SELECT d.payload.items, d.payload.items[0].name, JSON_SERIALIZE(d.payload) FROM documents d;", options);
  success(*document);
  const auto &field = projection(*document);
  CHECK(field.binding && field.dialectOrEmpty().redshiftSuperColumnParts == 2);
  CHECK(field.name == (std::vector<std::string>{"d", "payload", "items"}));
  CHECK(document->model.types.get(field.sqlType).flavor == "redshift-super");
  CHECK(document->model.types.get(field.sqlType).nullability == Nullability::Nullable);
  CHECK(document->model.types.get(projection(*document, 1).sqlType).flavor == "redshift-super");
  CHECK(document->model.types.get(projection(*document, 2).sqlType).nullability == Nullability::NotNull);
  CHECK(dumpModel(*document).find("\"redshiftSuperColumnParts\":2") != std::string::npos);

  const auto path = compile(snowflake->dialect,
      "SELECT e.payload:Metrics.\"daily total\"[0] AS Amount, $$a;\\d+$$ AS message, "
      "CAST(1 AS NUMBER(18,2)) AS n FROM events AS e;");
  success(*path);
  const auto &query = path->model.at(0);
  const auto &index = projection(*path);
  CHECK(index.kind == ExprKind::Subscript && index.value == "[]");
  const auto &secondKey = query.expressions.at(index.operands.front());
  const auto &firstKey = query.expressions.at(secondKey.operands.front());
  CHECK(secondKey.value == "." && query.expressions.at(secondKey.operands.back()).value == "daily total");
  CHECK(firstKey.value == ":" && query.expressions.at(firstKey.operands.back()).value == "Metrics");
  CHECK((query.expressions.at(firstKey.operands.front()).name == std::vector<std::string>{"E", "PAYLOAD"}));
  CHECK(path->model.types.get(index.sqlType).opaqueName == std::vector<std::string>{"VARIANT"});
  CHECK(projection(*path, 1).value == "a;\\d+");
  const auto &number = path->model.types.get(projection(*path, 2).sqlType);
  CHECK(number.family == TypeFamily::Decimal && number.precision == 18 && number.scale == 2);

  const auto semiStructured = compile(snowflake->dialect,
      "SELECT TRY_PARSE_JSON('{}'), ARRAY_CONSTRUCT(1, NULL), OBJECT_CONSTRUCT('a', 1), "
      "GET_PATH(OBJECT_CONSTRUCT('a', 1), 'a'), TO_JSON(TO_VARIANT(1)), IS_OBJECT(PARSE_JSON('{}'));");
  success(*semiStructured);
  const std::vector<std::string> containers{"VARIANT", "ARRAY", "OBJECT", "VARIANT"};
  for (std::size_t i = 0; i < containers.size(); ++i) {
    const auto &type = semiStructured->model.types.get(projection(*semiStructured, i).sqlType);
    CHECK(type.flavor == "snowflake-semi-structured");
    CHECK(type.opaqueName == std::vector<std::string>{containers[i]});
  }
  CHECK(semiStructured->model.types.get(projection(*semiStructured, 4).sqlType).family == TypeFamily::VarCharacter);
  CHECK(semiStructured->model.types.get(projection(*semiStructured, 5).sqlType).family == TypeFamily::Boolean);
}

void snowflakeTimeTravelModel() {
  constexpr auto dialect = Dialect::Snowflake;
  const std::string sql = "CREATE TABLE events (id INT, cost NUMBER(10,2)); "
      "CREATE TABLE report CLONE events COPY GRANTS; "
      "SELECT r.cost FROM report BEFORE(OFFSET => -120) AS r;";
  const auto compiled = compile(dialect, sql);
  success(*compiled);
  const auto &clone = *compiled->model.at(1).ddl->snowflakeClone;
  CHECK(clone.source == std::vector<std::string>{"EVENTS"} && clone.copyGrants);
  CHECK(compiled->source.slice(clone.origin) == "CLONE events COPY GRANTS");
  const auto &query = compiled->model.at(2);
  const auto &point = *query.tables.front().snowflakeTimeTravel;
  CHECK(point.kind == SnowflakeSnapshotKind::Offset && point.before);
  CHECK(query.expressions.at(point.value).kind == ExprKind::Unary);
  CHECK(compiled->source.slice(point.origin) == "BEFORE(OFFSET => -120)");
  CHECK(query.expressions.at(query.projections.front().expression).binding.has_value());
  CHECK(dumpAST(*compiled).find("\"snowflakeClone\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"snowflakeTimeTravel\":{\"kind\":\"offset\"") != std::string::npos);
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  const auto outline = outlineSql(dialect, sql);
  CHECK(outline.roots.size() == 3);
}

void lakehouseSqlFrontends() {
  const auto impala = compile(Dialect::Impala,
      "CREATE TABLE events (id BIGINT) PARTITIONED BY (`Year_Id` SMALLINT) "
      "SORT BY (id) STORED AS PARQUET LOCATION 'file:///warehouse/events';");
  success(*impala);
  const auto &impalaDdl = impala->model.at(0).ddl;
  CHECK(impalaDdl && impalaDdl->lakehouseLayout);
  const auto &files = *impalaDdl->lakehouseLayout;
  CHECK(files.fileFormat == "PARQUET" && files.location == "file:///warehouse/events");
  CHECK(impalaDdl->definitions.size() == 2 && impalaDdl->definitions.back().name == "year_id");
  CHECK(files.partitions.front().column == "year_id" && files.localSort == std::vector<std::string>{"id"});

  const auto dremio = compile(Dialect::Dremio,
      "CREATE TABLE trips (id BIGINT, started TIMESTAMP) PARTITION BY (DAY(started), BUCKET(16,id)) LOCALSORT BY (id);");
  success(*dremio);
  const auto &iceberg = *dremio->model.at(0).ddl->lakehouseLayout;
  CHECK(iceberg.partitions.size() == 2);
  CHECK(iceberg.partitions[0].transform == LakehouseTransform::Day);
  CHECK(iceberg.partitions[1].transform == LakehouseTransform::Bucket && iceberg.partitions[1].size == 16);
  CHECK(dremio->source.slice(iceberg.partitions[1].origin) == "BUCKET(16,id)");
  CHECK(dumpAST(*dremio).find("\"transform\":\"BUCKET\"") != std::string::npos);
  CHECK(dumpModel(*dremio).find("\"transform\":\"BUCKET\"") != std::string::npos);

  const auto databend = compile(Dialect::Databend,
      "CREATE TABLE events (id UINT64, ts TIMESTAMP) ENGINE = FUSE CLUSTER BY (to_date(ts),id);");
  success(*databend);
  const auto &table = databend->model.at(0);
  CHECK(table.ddl && table.ddl->lakehouseLayout && table.ddl->engine == "FUSE");
  CHECK(table.ddl->lakehouseLayout->clusteringMethod == LakehouseClustering::Linear);
  const auto &cluster = table.ddl->lakehouseLayout->clustering;
  CHECK(cluster.size() == 2 && table.expressions.at(cluster.back()).binding);
  CHECK(table.expressions.at(cluster.front()).kind == ExprKind::Call);

  const auto literal = compile(Dialect::Databend, "SELECT 3::UINT64, $$a;b$$, 'a\\qb', 'a\\tb';");
  success(*literal);
  const auto &unsignedNumber = literal->model.types.get(projection(*literal).sqlType);
  CHECK(unsignedNumber.family == TypeFamily::Integer && unsignedNumber.bits == 64 && unsignedNumber.unsignedInteger == true);
  CHECK(projection(*literal, 1).value == "a;b");
  CHECK(projection(*literal, 2).value == "a\\qb");
  CHECK(projection(*literal, 3).value == "a\tb");
}

void enterpriseSqlFrontends() {
  const auto hana = compile(Dialect::SapHana,
      "UPSERT app.events PARTITION (2) (id) VALUES (?) WITH PRIMARY KEY;");
  success(*hana);
  const auto &upsert = hana->model.at(0);
  CHECK(upsert.nativeUpsert && upsert.nativeUpsert->mode == NativeUpsertMode::HanaPrimaryKey);
  CHECK(upsert.nativeUpsert->partition == 2 && !upsert.replaceExisting);
  CHECK(hana->source.slice(upsert.nativeUpsert->origin) ==
        "UPSERT app.events PARTITION (2) (id) VALUES (?) WITH PRIMARY KEY");
  CHECK(dumpAST(*hana).find("hana-primary-key") != std::string::npos);
  CHECK(dumpModel(*hana).find("hana-primary-key") != std::string::npos);

  const auto hanaType = compile(Dialect::SapHana, "SELECT CAST('2025-01-01 00:00:00' AS SECONDDATE) FROM DUMMY;");
  success(*hanaType);
  const auto &secondDate = hanaType->model.types.get(projection(*hanaType).sqlType);
  CHECK(secondDate.family == TypeFamily::Timestamp && secondDate.precision == 0);

  const auto phoenix = compile(Dialect::Phoenix,
      "CREATE TABLE events (id UNSIGNED_LONG PRIMARY KEY) SALT_BUCKETS=0, IMMUTABLE_ROWS=false SPLIT ON (10, ?);");
  success(*phoenix);
  const auto &table = phoenix->model.at(0);
  CHECK(table.ddl && table.ddl->phoenixLayout);
  const auto &layout = *table.ddl->phoenixLayout;
  CHECK(layout.saltBuckets == 0 && layout.immutableRows == false && layout.splitPoints.size() == 2);
  CHECK(table.expressions.at(layout.splitPoints.back()).kind == ExprKind::Parameter);
  CHECK(dumpModel(*phoenix).find("\"saltBuckets\":0") != std::string::npos);
  CHECK(dumpAST(*phoenix).find("\"immutableRows\":false") != std::string::npos);

  const auto kylin = compile(Dialect::Kylin, "SELECT 1 AS amount OFFSET 2 ROWS FETCH FIRST 3 ROWS ONLY;");
  success(*kylin);
  const auto &query = kylin->model.at(0);
  CHECK(query.limitSyntax == LimitSyntax::Fetch && query.projections.front().alias == "AMOUNT");
  CHECK(query.expressions.at(query.limit).value == "3" && query.expressions.at(query.offset).value == "2");
}

void mppAndInformixFrontends() {
  const auto informix = compile(Dialect::Informix,
      "CREATE TEMP TABLE events (id SERIAL8) WITH NO LOG; SELECT SKIP 1 FIRST ? id FROM events;");
  success(*informix);
  CHECK(informix->source.slice(*informix->model.at(0).ddl->informixNoLog) == "WITH NO LOG");
  const auto &paged = informix->model.at(1);
  CHECK(paged.limitSyntax == LimitSyntax::InformixProjection);
  CHECK(paged.expressions.at(paged.limit).kind == ExprKind::Parameter);
  CHECK(paged.expressions.at(paged.offset).value == "1");

  const auto vertica = compile(Dialect::Vertica,
      "SELECT item, total FROM events LIMIT 2 OVER (PARTITION BY kind ORDER BY total DESC NULLS LAST);");
  success(*vertica);
  const auto &grouped = *vertica->model.at(0).limitBy;
  CHECK(grouped.keys.size() == 1 && grouped.order.size() == 1 && grouped.order.front().descending);
  CHECK(grouped.order.front().nulls == "LAST" && vertica->model.at(0).limit == 0);
  CHECK(vertica->model.at(0).expressions.at(grouped.order.front().expression).name == std::vector<std::string>{"total"});
  CHECK(dumpModel(*vertica).find("\"limitBy\":{") != std::string::npos);

  const auto teradata = compile(Dialect::Teradata,
      "CREATE SET TABLE events (id BIGINT PRIMARY KEY, shard BIGINT) UNIQUE PRIMARY INDEX pi_events(shard);");
  success(*teradata);
  const auto &ddl = *teradata->model.at(0).ddl;
  CHECK(ddl.teradataMultiset == false && ddl.mppLayout);
  CHECK(ddl.mppLayout->primaryIndex == TeradataPrimaryIndex::Unique);
  CHECK(ddl.mppLayout->primaryIndexName == "pi_events");
  CHECK(ddl.mppLayout->distributionColumns == std::vector<std::string>{"shard"});

  const auto exasol = compile(Dialect::Exasol,
      "CREATE TABLE events (shard INT, day_id DATE, DISTRIBUTE BY shard, PARTITION BY day_id);");
  success(*exasol);
  const auto &keys = *exasol->model.at(0).ddl->mppLayout;
  CHECK(keys.distributionColumns == std::vector<std::string>{"SHARD"});
  CHECK(keys.partitionColumns == std::vector<std::string>{"DAY_ID"});
}

void questDbTimeJoinModel() {
  const auto dialect = Dialect::QuestDb;
  const std::string sql =
      "CREATE TABLE trades (ts TIMESTAMP, sym SYMBOL, qty INT) TIMESTAMP(ts); "
      "CREATE TABLE quotes (ts TIMESTAMP_NS, sym SYMBOL, px DOUBLE); "
      "SELECT t.qty, q.px FROM trades t ASOF JOIN "
      "(SELECT * FROM quotes TIMESTAMP(ts)) q ON sym TOLERANCE 5s; "
      "SELECT t.qty, q.px FROM trades t LT JOIN "
      "(SELECT * FROM quotes TIMESTAMP(ts)) q ON q.sym = t.sym;";
  const auto verify = [&](const std::string &text) {
    const auto result = compile(dialect, text);
    success(*result);
    const auto &asofRelation = result->model.at(result->model.roots.at(2) - 1).relations.back();
    CHECK(asofRelation.questDbTimeJoin);
    const auto &asof = *asofRelation.questDbTimeJoin;
    CHECK(asof.kind == QuestDbTimeJoinKind::AsOf);
    CHECK(asof.sameNameKeys.size() == 1 && asof.sameNameKeys.front().name == "sym");
    CHECK(asof.boundKeys.size() == 1 && asof.boundKeys[0].first.table == 0 && asof.boundKeys[0].second.table == 1);
    CHECK(asof.tolerance && asof.tolerance->amount == 5 && asof.tolerance->unit == 's');
    CHECK(result->source.slice(asof.tolerance->origin) == "5s");
    const auto &ltRelation = result->model.at(result->model.roots.at(3) - 1).relations.back();
    CHECK(ltRelation.questDbTimeJoin);
    const auto &lt = *ltRelation.questDbTimeJoin;
    CHECK(lt.kind == QuestDbTimeJoinKind::LessThan && !lt.tolerance && lt.sameNameKeys.empty());
    CHECK(lt.boundKeys.size() == 1 && lt.boundKeys[0].first.table == 0 && lt.boundKeys[0].second.table == 1);
    CHECK(dumpAST(*result).find("\"questDbTimestampOverride\":") != std::string::npos);
    CHECK(dumpModel(*result).find("\"questDbTimeJoin\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
}

void cnosDbInspectionModel() {
  constexpr auto dialect = Dialect::CnosDb;
  const std::string sql =
      "SHOW TABLES; SHOW DATABASES; SHOW QUERIES; "
      "DESC TABLE logging.sensors; DESCRIBE DATABASE logging;";
  const auto verify = [](const Compilation &compiled) {
    success(compiled);
    const auto &roots = compiled.model.roots;
    const auto statement = [&](size_t index) -> const ModelStatement & {
      return compiled.model.at(roots.at(index) - 1);
    };
    const auto output = [&](size_t index) -> const std::vector<ColumnDefinition> & {
      return statement(index).tables.front().definition->columns;
    };
    CHECK(roots.size() == 5);
    CHECK(output(0).size() == 1 && output(0)[0].name == "table_name");
    CHECK(output(1).size() == 1 && output(1)[0].name == "database_name");
    CHECK(output(2).size() == 8 && output(2)[0].name == "query_id" && output(2)[7].name == "duration");
    CHECK(statement(2).inspection->kind == InspectionKind::CnosDbQueries);
    CHECK(statement(3).inspection->object == InspectionObject::Table);
    CHECK(statement(3).inspection->target == (std::vector<std::string>{"logging", "sensors"}));
    CHECK(output(3).size() == 4 && output(3)[3].name == "compression_codec");
    CHECK(statement(4).inspection->object == InspectionObject::Database);
    CHECK(output(4).size() == 11 && output(4)[0].name == "ttl" && output(4)[10].name == "max_cache_readers");
  };
  verify(*compile(dialect, sql));
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(*compile(dialect, formatted.sql));
}

void cnosDbDatabaseAndSchemaModel() {
  constexpr auto dialect = Dialect::CnosDb;
  const std::string sql =
      "CREATE DATABASE recordings WITH TTL '1h30m25us' SHARD 2 PRECISION 'ms' WAL_SYNC 'true'; "
      "ALTER DATABASE recordings SET VNODE_DURATION '7d'; "
      "CREATE TABLE recordings.readings (speed DOUBLE, TAGS(device)); "
      "ALTER TABLE recordings.readings ADD FIELD battery BIGINT CODEC(DELTA); "
      "ALTER TABLE recordings.readings RENAME COLUMN device TO unit_name; "
      "ALTER TABLE recordings.readings ALTER speed SET CODEC(QUANTILE); "
      "SELECT time, unit_name, battery FROM recordings.readings;";
  const auto verify = [&](const std::string &text) {
    const auto compiled = compile(dialect, text);
    success(*compiled);
    const auto &root = compiled->model.roots;
    const auto &options = compiled->model.at(root.at(0) - 1).ddl->cnosDbDatabaseOptions;
    CHECK(options.size() == 4);
    const auto &ttl = std::get<CnosDbDuration>(options.front().value);
    CHECK(ttl.seconds == 5400 && ttl.nanoseconds == 25000 && !ttl.unlimited);
    CHECK(compiled->source.slice(options.front().valueOrigin) == "'1h30m25us'");
    CHECK(std::get<CnosDbPrecision>(options.at(2).value) == CnosDbPrecision::Millisecond);
    CHECK(std::get<bool>(options.back().value));
    const auto &codec = compiled->model.at(root.at(5) - 1).ddl->actions.front();
    CHECK(codec.kind == AlterKind::CnosDbSetCodec && codec.cnosDbCodec && codec.cnosDbCodec->name == "QUANTILE");
    const auto &select = compiled->model.at(root.back() - 1);
    const auto &definition = *select.tables.front().definition;
    CHECK(definition.database == "recordings" && definition.columns.size() == 4);
    CHECK(definition.columns[0].cnosDbRole == CnosDbColumnRole::Time);
    CHECK(definition.columns[1].cnosDbRole == CnosDbColumnRole::Tag && definition.columns[1].name == "unit_name");
    CHECK(definition.columns[3].cnosDbRole == CnosDbColumnRole::Field && definition.columns[3].name == "battery");
    const auto &timeType = compiled->model.types.get(select.expressions.at(select.projections.front().expression).sqlType);
    CHECK(timeType.family == TypeFamily::Timestamp && timeType.precision == 3);
    CHECK(dumpAST(*compiled).find("\"cnosDbDatabaseOptions\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  verify(formatted.sql);
}

void timeSeriesSqlFrontends() {
  const auto quest = compile(Dialect::QuestDb, "CREATE TABLE ticks (code SYMBOL, ts TIMESTAMP_NS, v DOUBLE) "
      "TIMESTAMP(ts) PARTITION BY DAY; SELECT ts, AVG(v) FROM ticks SAMPLE BY 5m FILL(0) ALIGN TO CALENDAR;");
  success(*quest);
  const auto &storage = *quest->model.at(0).ddl->questDbTable;
  CHECK(storage.partition == QuestDbPartition::Day && storage.timestamp == "ts");
  const auto &query = quest->model.at(1);
  const auto &sample = *query.questDbSample;
  CHECK(sample.amount == 5 && sample.unit == 'm' && sample.alignment == QuestDbSampleAlignment::Calendar);
  CHECK(sample.fill.size() == 1 && sample.fill.front().kind == QuestDbFillKind::Value);
  CHECK(query.expressions.at(sample.fill.front().value).value == "0");
  const auto previous = compile(Dialect::QuestDb, "CREATE TABLE ticks (ts TIMESTAMP, v DOUBLE) TIMESTAMP(ts); "
      "SELECT ts, MAX(v) AS maximum, MIN(v) AS minimum FROM ticks SAMPLE BY 1h FILL(PREV(minimum), 0);");
  success(*previous);
  const auto &previousQuery = previous->model.at(previous->model.roots.back() - 1);
  const auto &fill = previousQuery.questDbSample->fill.front();
  CHECK(fill.kind == QuestDbFillKind::Previous && fill.value);
  CHECK(previousQuery.expressions.at(fill.value).name == std::vector<std::string>{"minimum"});
  CHECK(previous->source.slice(fill.origin) == "PREV(minimum)");
  CHECK(quest->source.slice(sample.origin) == "SAMPLE BY 5m FILL(0) ALIGN TO CALENDAR");
  CHECK(dumpAST(*quest).find("\"questDbSample\":") != std::string::npos);

  const auto influx = compile(Dialect::InfluxDb3,
      "SELECT selector_last(CAST(4 AS BIGINT), TIMESTAMP '2026-01-01 00:00:00')['value'], $measure;");
  success(*influx);
  const auto &selected = projection(*influx);
  CHECK(selected.kind == ExprKind::Subscript);
  const auto &valueType = influx->model.types.get(selected.sqlType);
  CHECK(valueType.family == TypeFamily::Integer && valueType.bits == 64);
  const auto &row = influx->model.at(0).expressions.at(selected.operands.front());
  const auto &rowType = influx->model.types.get(row.sqlType);
  CHECK((rowType.structured && rowType.structured->names == std::vector<std::string>{"time", "value"}));
  CHECK(projection(*influx, 1).kind == ExprKind::Parameter && projection(*influx, 1).value == "$measure");

  const auto cnos = compile(Dialect::CnosDb,
      "CREATE TABLE sensors (count_id BIGINT UNSIGNED CODEC(DELTA), TAGS(station)); "
      "SELECT time, station, count_id FROM sensors;");
  success(*cnos);
  const auto &ddl = *cnos->model.at(0).ddl;
  CHECK(ddl.cnosDbTags == std::vector<std::string>{"station"});
  CHECK(ddl.definitions.size() == 3 && ddl.definitions.front().name == "time");
  CHECK(ddl.definitions.back().cnosDbCodec && ddl.definitions.back().cnosDbCodec->name == "DELTA");
  const auto &read = cnos->model.at(1);
  CHECK(cnos->model.types.get(read.expressions.at(read.projections.back().expression).sqlType).unsignedInteger == true);
  CHECK(dumpModel(*cnos).find("\"cnosDbTags\":[\"station\"]") != std::string::npos);
}

void telemetrySqlFrontends() {
  const auto tdengine = compile(Dialect::Tdengine,
      "CREATE STABLE s (ts TIMESTAMP, v FLOAT) TAGS (site VARCHAR(16)); "
      "CREATE TABLE s1 USING s (site) TAGS ('east'); "
      "SELECT _wstart, AVG(v) FROM s1 PARTITION BY site INTERVAL(1h,10m) SLIDING(30m);");
  success(*tdengine);
  const auto &stable = *tdengine->model.at(0).ddl;
  CHECK(stable.tdengineSuperTable && stable.tdengineTags.size() == 1);
  CHECK(stable.tdengineTags.front().name == "site");
  const auto &child = tdengine->model.at(1);
  CHECK(child.ddl->tdengineSubtable->columns == std::vector<std::string>{"site"});
  CHECK(child.expressions.at(child.ddl->tdengineSubtable->values.front()).value == "east");
  const auto &query = tdengine->model.at(2);
  const auto &window = *query.tdengineWindow;
  CHECK(window.interval->amount == 1 && window.interval->unit == 'h');
  CHECK(window.offset->amount == 10 && window.sliding->amount == 30);
  CHECK(query.expressions.at(window.keys.front()).binding);
  CHECK(tdengine->model.types.get(query.expressions.at(query.projections.front().expression).sqlType).family ==
        TypeFamily::Timestamp);
  CHECK(dumpModel(*tdengine).find("\"tdengineWindow\":") != std::string::npos);

  const auto iotdb = compile(Dialect::IoTDbTable,
      "CREATE TABLE sensors (site TAG, location ATTRIBUTE, reading INT32) WITH (TTL=3600); "
      "SELECT time, reading FROM sensors;");
  success(*iotdb);
  const auto &table = *iotdb->model.at(0).ddl;
  CHECK(table.getExt<IoTDbTtl>()->milliseconds == 3600 && table.definitions.size() == 4);
  CHECK(table.definitions[0].iotDbRole == IoTDbColumnRole::Time && table.definitions[0].name == "time");
  CHECK(table.definitions[1].iotDbRole == IoTDbColumnRole::Tag && table.definitions[1].type.name.front() == "string");
  CHECK(table.definitions[2].iotDbRole == IoTDbColumnRole::Attribute);
  CHECK(table.definitions[3].iotDbRole == IoTDbColumnRole::Field);
  CHECK(dumpModel(*iotdb).find("\"milliseconds\":3600") != std::string::npos);
}

void streamingSqlFrontends() {
  const auto cloud = *parseDialectProfile("cloudberry");
  LanguageOptions options;
  options.extension = cloud.extension;
  const auto distribution = compile(cloud.dialect,
      "CREATE TABLE sales (id BIGINT) DISTRIBUTED BY (id pg_catalog.int8_ops); "
      "CREATE TABLE copied AS SELECT id FROM sales WITH NO DATA DISTRIBUTED RANDOMLY;", options);
  success(*distribution);
  const auto &hash = *distribution->model.at(0).ddl->mppLayout;
  CHECK(hash.placement == MppPlacement::Hash);
  CHECK(hash.distributionColumns == std::vector<std::string>{"id"});
  CHECK(hash.distributionOperatorClasses.front() == (std::vector<std::string>{"pg_catalog", "int8_ops"}));
  const auto &copy = *distribution->model.at(1).ddl;
  CHECK(copy.withNoData && copy.mppLayout->placement == MppPlacement::Random);

  options.extension = SqlExtension::RisingWave;
  const auto risingwave = compile(Dialect::PostgreSQL,
      "CREATE TABLE events (ts TIMESTAMP, v INTEGER, WATERMARK FOR ts AS ts - INTERVAL '5 seconds') APPEND ONLY; "
      "CREATE MATERIALIZED VIEW m AS SELECT SUM(v) AS total FROM events EMIT ON UPDATE;",
      options);
  success(*risingwave);
  const auto &table = risingwave->model.at(0);
  CHECK(table.ddl->risingWaveAppendOnly && table.ddl->risingWaveWatermark->column == "ts");
  const auto &watermark = table.expressions.at(table.ddl->risingWaveWatermark->expression);
  CHECK(table.expressions.at(watermark.operands.front()).binding);
  CHECK(risingwave->model.at(1).ddl->risingWaveEmit == RisingWaveEmit::OnUpdate);
  CHECK(dumpModel(*risingwave).find("\"risingWaveEmit\":\"ON UPDATE\"") != std::string::npos);

  options.extension = SqlExtension::Materialize;
  const auto materialize = compile(Dialect::PostgreSQL,
      "CREATE MATERIALIZED VIEW m (id) IN CLUSTER \"Compute\" WITH (ASSERT NOT NULL id) AS SELECT 7;",
      options);
  success(*materialize);
  const auto &view = *materialize->model.at(0).ddl->materializeView;
  CHECK(view.cluster == "Compute" && view.assertNotNull.front().name == "id");
}

void greenplumPhysicalTableModel() {
  const auto profile = *parseDialectProfile("greenplum");
  CHECK(profile.extension == SqlExtension::Greenplum);
  LanguageOptions options;
  options.extension = profile.extension;
  const auto model = compile(profile.dialect,
      "CREATE TABLE events (id BIGINT, note TEXT ENCODING (compresstype=zlib, compresslevel=3), "
      "CONSTRAINT not_checked FOREIGN KEY (id) REFERENCES existing(id)) "
      "USING ao_column WITH (blocksize=16384) DISTRIBUTED BY (id); "
      "CREATE TABLE copy_events (event_id) AS SELECT id, note FROM events DISTRIBUTED BY (event_id); "
      "SELECT event_id, note FROM copy_events;", options);
  success(*model);
  const auto &table = *model->model.front().ddl;
  CHECK(table.definitions.at(1).mppEncoding->compression == MppCompressionMethod::Zlib);
  CHECK(table.mppStorage->accessMethod == (std::vector<std::string>{"ao_column"}));
  CHECK(table.mppStorage->encoding->blockSize == 16384);
  CHECK(table.mppStorage->relOptions.size() == 1);
  CHECK(table.constraints.front().notEnforced);
  const auto &select = model->model.at(model->model.roots.back() - 1);
  CHECK(select.tables.front().definition->columns.at(1).name == "note");
  CHECK(dumpModel(*model).find("\"compressionLevel\":3") != std::string::npos);
  CHECK(!compile(Dialect::PostgreSQL, "CREATE TABLE t (id INT) DISTRIBUTED BY (id)")->ok());
}

void igniteSqlFrontends() {
  const auto legacy = compile(Dialect::Ignite2,
      "CREATE TABLE example (id INT, city INT, label VARCHAR, PRIMARY KEY (id, city)) "
      "WITH \"BACKUPS=1,AFFINITY_KEY=city,CACHE_NAME=MixedCase\"; "
      "SELECT TOP 2 COUNT(*) FROM example WHERE city = ?;");
  success(*legacy);
  const auto &legacyTable = *legacy->model.at(0).ddl;
  const auto &cache = legacyTable.igniteTable->cacheOptions;
  CHECK(legacyTable.name.front() == "EXAMPLE" && cache.size() == 3);
  CHECK(cache[1].name == "AFFINITY_KEY" && cache[2].value == "MixedCase");
  CHECK(legacy->model.at(1).limitSyntax == LimitSyntax::Top);
  const auto &select = legacy->model.at(1);
  const auto &where = select.expressions.at(select.where);
  CHECK(select.expressions.at(where.operands.back()).kind == ExprKind::Parameter);

  const auto modern = compile(Dialect::Ignite3,
      "CREATE TABLE data (id INT, tenant INT, PRIMARY KEY USING SORTED (id DESC, tenant ASC)) "
      "COLOCATE BY (tenant) ZONE \"Default\" STORAGE PROFILE 'default';");
  success(*modern);
  const auto &ddl = *modern->model.at(0).ddl;
  CHECK(ddl.igniteTable->colocation == std::vector<std::string>{"TENANT"});
  CHECK(ddl.igniteTable->zone == "Default" && ddl.igniteTable->storageProfile == "default");
  const auto &index = *ddl.constraints.front().ignitePrimaryKey;
  CHECK(index.method == IgnitePrimaryIndex::Sorted);
  CHECK(index.descending == (std::vector<std::optional<bool>>{true, false}));
  CHECK(dumpModel(*modern).find("\"ignitePrimaryKey\":{\"method\":\"SORTED\"") != std::string::npos);

  const auto zones = compile(Dialect::Ignite3, R"S(
      CREATE ZONE app."EventZone" (PARTITIONS 16, REPLICAS ALL, AUTO SCALE UP OFF)
      STORAGE PROFILES ['default', 'with, comma'];
      ALTER ZONE IF EXISTS app."EventZone" RENAME TO renamed;
      ALTER ZONE renamed SET DEFAULT;
      DROP ZONE IF EXISTS renamed;
  )S");
  success(*zones);
  const auto &createZone = *zones->model.at(0).ddl;
  CHECK(createZone.object == ObjectKind::IgniteZone);
  CHECK(createZone.name == (std::vector<std::string>{"APP", "EventZone"}));
  CHECK(createZone.igniteZone->storageProfiles.at(1).name == "with, comma");
  const auto &options = createZone.igniteZone->options;
  CHECK(options.front().kind == IgniteZoneParameter::Partitions);
  CHECK(std::get<std::int64_t>(options.front().value) == 16);
  CHECK(std::get<IgniteZoneKeywordValue>(options.at(1).value) == IgniteZoneKeywordValue::All);
  CHECK(std::get<IgniteZoneKeywordValue>(options.at(2).value) == IgniteZoneKeywordValue::Off);
  CHECK(zones->model.at(1).ddl->igniteZone->renameTo == "RENAMED");
  CHECK(zones->model.at(2).ddl->igniteZone->makeDefault);
  CHECK(zones->model.at(3).ddl->ifExists);
  CHECK(dumpModel(*zones).find("\"igniteZone\":") != std::string::npos);

  const auto legacyIndex = compile(Dialect::Ignite2,
      "CREATE INDEX ON app.events (origin DESC) PARALLEL 0 INLINE_SIZE 80;");
  success(*legacyIndex);
  const auto &built = *legacyIndex->model.front().ddl;
  CHECK(built.name.empty() && built.indexedTable == (std::vector<std::string>{"APP", "EVENTS"}));
  CHECK(built.getExt<IgniteSecondaryIndex>()->inlineSize == 80 && built.getExt<IgniteSecondaryIndex>()->parallel == 0);
  const auto distributed = compile(Dialect::Ignite3,
      "CREATE INDEX sorted ON app.events USING SORTED (origin DESC NULLS FIRST); "
      "CREATE INDEX hashed ON app.events USING HASH (tenant);");
  success(*distributed);
  CHECK(distributed->model.front().ddl->keys.front().descending);
  CHECK(distributed->model.front().ddl->keys.front().nulls == "FIRST");
  CHECK(distributed->model.at(1).ddl->getExt<IgniteSecondaryIndex>()->kind == IgniteSecondaryIndexKind::Hash);
}

void mysqlIndexScriptOrder() {
  const std::string sql =
      "CREATE TABLE goods (id BIGINT NOT NULL AUTO_INCREMENT COMMENT '', created_at DATETIME COMMENT '',"
      "category_id BIGINT COMMENT '分类;编码', detail TEXT COMMENT '描述', `level` INT COMMENT '等级',"
      "parent_id BIGINT COMMENT '父级', PRIMARY KEY (id)) COMMENT '商品';\n"
      "CREATE INDEX ix_cat ON goods(category_id);\n"
      "CREATE INDEX ix_parent ON goods(parent_id);\n"
      "CREATE INDEX ix_level ON goods(`level`);\n"
      "CREATE INDEX ix_created ON goods(created_at);";
  const auto parsed = compile(Dialect::MySQL, sql);
  success(*parsed);
  const std::vector<std::string> names{"goods", "ix_cat", "ix_parent", "ix_level", "ix_created"};
  CHECK(parsed->model.roots.size() == names.size());
  for (std::size_t i = 0; i < names.size(); ++i) {
    const auto &stmt = parsed->model.at(parsed->model.roots.at(i) - 1);
    CHECK(stmt.ddl && stmt.ddl->name.at(0) == names[i]);
    CHECK(stmt.ddl->object == (i ? ObjectKind::Index : ObjectKind::Table));
    CHECK(stmt.origin.begin == sql.find(i ? "CREATE INDEX " + names[i] : "CREATE TABLE"));
  }
}

void tidbViewAliasScopes() {
  std::string tables = "CREATE TABLE goods (id INT";
  std::string view = "CREATE VIEW 库存汇总 AS SELECT DISTINCT a.id";
  std::string joins = " FROM goods a";
  for (int i = 1; i <= 14; ++i) {
    const auto n = std::to_string(i);
    tables += ", cat" + n + " INT";
    view += ", CASE WHEN b" + n + ".id IS NULL THEN '未知' ELSE b" + n + ".label END AS 分类" + n;
    joins += " LEFT JOIN tags b" + n + " ON b" + n + ".id = a.cat" + n;
  }
  tables += "); CREATE TABLE tags (id INT, label VARCHAR(24)); ";
  const auto sql = tables + view + joins + "; ";
  const auto read = compile(Dialect::TiDB, sql + "SELECT 分类1, 分类14 FROM 库存汇总;");
  success(*read);
  CHECK(read->model.roots.size() == 4);
  CHECK(read->model.at(read->model.roots[2] - 1).ddl->name.at(0) == "库存汇总");
  const auto outside = compile(Dialect::TiDB, sql + "SELECT b14.label FROM 库存汇总;");
  CHECK(outside->syntaxValid && has(*outside, DiagnosticCode::UnknownColumn));
  const auto missing = compile(Dialect::TiDB, sql + "SELECT 分类15 FROM 库存汇总;");
  CHECK(missing->syntaxValid && has(*missing, DiagnosticCode::UnknownColumn));
}

void sqlServerHintFormatting() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string sql =
      "with base as (select order_id from dbo.lines WITH (NOLOCK, INDEX(ix_line))) "
      "select b.order_id from base b join dbo.orders o with(nolock) on o.id=b.order_id "
      "join dbo.customers as c with(nolock) on c.id=o.customer_id;";
  const auto layout = formatSql(dialect, sql);
  CHECK(layout.ok() && layout.syntaxSupported);
  CHECK(layout.sql.find("o WITH (NOLOCK)") != std::string::npos);
  CHECK(layout.sql.find("AS c WITH (NOLOCK)") != std::string::npos);
  CHECK(formatSql(dialect, layout.sql).sql == layout.sql);
  for (const auto &source : {sql, layout.sql}) {
    const auto parsed = compile(dialect, source);
    success(*parsed);
    CHECK(parsed->model.roots.size() == 1);
    const auto &root = parsed->model.at(parsed->model.roots.front() - 1);
    CHECK(root.ctes.size() == 1 && root.tables.size() == 3);
    CHECK(root.tables.front().sqlServerHints.empty());
    for (std::size_t i = 1; i < root.tables.size(); ++i) {
      const auto &hints = root.tables.at(i).sqlServerHints;
      CHECK(hints.size() == 1 && hints.front().kind == SqlServerTableHintKind::NoLock);
    }
    const auto &cte = parsed->model.at(root.ctes.front().query - 1);
    const auto &hints = cte.tables.at(0).sqlServerHints;
    CHECK(hints.size() == 2 && hints.front().kind == SqlServerTableHintKind::NoLock);
    CHECK(hints.back().kind == SqlServerTableHintKind::Index);
    CHECK(std::get<std::string>(hints.back().indexes.at(0)) == "ix_line");
  }
}

void oracleNestedPackageFormatting() {
  constexpr auto dialect = Dialect::Oracle;
  const std::string spec = "create or replace package pkg as procedure log_item(n in number); "
                           "function fee(n in number) return number; end pkg;";
  const auto header = formatSql(dialect, spec);
  CHECK(header.ok() && header.syntaxSupported && formatSql(dialect, header.sql).sql == header.sql);
  const auto parsed = compile(dialect, header.sql);
  success(*parsed);
  CHECK(parsed->model.front().package && parsed->model.front().package->declarations.size() == 2);

  const std::string body =
      "create or replace package body pkg as procedure log_item(n in number) is begin "
      "if n > 0 then if n = 1 then null; else insert into t(id) values(n); end if; else null; end if; "
      "end log_item; function fee(n in number) return number is begin if n < 0 then return 0; "
      "elsif n = 0 then return 1; else return n; end if; end fee; begin log_item(0); end pkg;";
  const auto layout = formatSql(dialect, body);
  CHECK(layout.ok() && layout.syntaxSupported && formatSql(dialect, layout.sql).sql == layout.sql);
  CHECK(layout.sql.find("\n    IF n > 0 THEN\n      IF n = 1 THEN\n") != std::string::npos);
  CHECK(layout.sql.find("\n      END IF;\n    ELSE\n") != std::string::npos);
  CHECK(layout.sql.find("\n    ELSIF n = 0 THEN\n      RETURN 1;") != std::string::npos);
  CHECK(layout.sql.find("\n  END fee;\nBEGIN\n  log_item(0);\nEND pkg;") != std::string::npos);
  const auto before = compileRoutine(dialect, body);
  const auto after = compileRoutine(dialect, layout.sql);
  CHECK(before.ok() && after.ok());
  CHECK(before.model.nodes.size() == after.model.nodes.size());
  for (std::size_t i = 0; i < before.model.nodes.size(); ++i)
    CHECK(before.model.nodes[i].syntax.kind == after.model.nodes[i].syntax.kind);
}

void mysqlLongUnionFormatting() {
  std::string sql = "SELECT u.*, d.label FROM (";
  for (int i = 0; i < 20; ++i) {
    if (i) sql += " UNION ALL ";
    sql += "(SELECT id, category, qty, price, note, created_at, updated_at, status, cost, tax, discount, store "
           "FROM sales WHERE category = " + std::to_string(i) +
           " AND note <> 'A;B' AND status IN ('pending', 'ready', 'processed') AND qty > 0 "
           "AND created_at >= '2025-01-01' AND created_at < '2026-01-01' ORDER BY created_at DESC LIMIT 5)";
  }
  sql += ") u JOIN categories d ON d.id = u.category WHERE u.qty > 0 ORDER BY u.id DESC LIMIT 200;";
  const auto layout = formatSql(Dialect::MySQL, sql);
  CHECK(layout.ok() && layout.syntaxSupported);
  const auto parsed = compile(Dialect::MySQL, sql);
  success(*parsed);
  CHECK(parsed->tokens.back().kind == TokenKind::End);
  CHECK(layout.mapping.size() + 1 == parsed->tokens.size());
  std::size_t end = 0;
  for (std::size_t i = 0; i < layout.mapping.size(); ++i) {
    const auto &map = layout.mapping[i];
    const auto &token = parsed->tokens[i].range;
    CHECK(map.before.begin == token.begin && map.before.end == token.end);
    CHECK(map.after.begin >= end && map.after.end <= layout.sql.size());
    CHECK(layout.sql.substr(map.after.begin, map.after.end - map.after.begin) ==
          sql.substr(token.begin, token.end - token.begin));
    end = map.after.end;
  }
  CHECK(formatSql(Dialect::MySQL, layout.sql).sql == layout.sql);
  success(*compile(Dialect::MySQL, layout.sql));
}

void accessAndInterSystemsFrontends() {
  const auto access = compile(Dialect::Access,
      "CREATE TABLE [History] ([Id] COUNTER PRIMARY KEY, [Posted At] DATETIME, [Amount] CURRENCY); "
      "SELECT TOP 25 PERCENT [Amount] FROM [history] WHERE [Posted At] >= #2026-12-03# ORDER BY [Amount] DESC; "
      "SELECT DISTINCTROW [Amount] FROM [History];");
  success(*access);
  const auto &q = access->model.at(1);
  CHECK(q.limitUnit == RowLimitUnit::Percent && q.limitWithTies);
  const auto &numeric = access->model.types.get(q.expressions.at(q.projections.front().expression).sqlType);
  CHECK(numeric.family == TypeFamily::Decimal && numeric.scale == 4 && numeric.precision == 19);
  const auto &date = q.expressions.at(q.expressions.at(q.where).operands.back());
  CHECK(date.kind == ExprKind::TypedLiteral && date.value == "2026-12-03");
  CHECK(access->model.types.get(date.sqlType).family == TypeFamily::Timestamp);
  CHECK(access->model.at(2).accessDistinctRow);

  const auto iris = compile(Dialect::Iris,
      "CREATE TABLE SQLUser.Employees (Name VARCHAR(64), City VARCHAR(64)); "
      "SELECT %NOLOCK DISTINCT BY (City) Name FROM SQLUser.Employees WHERE Name %STARTSWITH 'Al';");
  success(*iris);
  const auto &read = iris->model.at(1);
  CHECK(read.irisNoLock && read.irisDistinctBy && read.distinctOn.size() == 1);
  CHECK(read.expressions.at(read.distinctOn.front()).binding);
  const auto &predicate = read.expressions.at(read.where);
  CHECK(predicate.value == "%STARTSWITH" && iris->model.types.get(predicate.sqlType).family == TypeFamily::Boolean);
  CHECK(dumpModel(*iris).find("\"irisNoLock\":") != std::string::npos);

  for (auto dialect : {Dialect::Iris, Dialect::Cache}) {
    const std::string sql =
        "CREATE TABLE items (id INT, label VARCHAR(40)); "
        "SELECT id FROM items WHERE label [ '测;试😀'; SELECT label FROM items;";
    const auto original = compile(dialect, sql);
    success(*original);
    CHECK(original->model.roots.size() == 3);
    const auto &query = original->model.at(1);
    const auto &contains = query.expressions.at(query.where);
    CHECK(contains.value == "[");
    CHECK(original->model.types.get(contains.sqlType).family == TypeFamily::Boolean);
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatted.sql.find("label [ '测;试😀'") != std::string::npos);
    CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
    const auto again = compile(dialect, formatted.sql);
    success(*again);
    CHECK(again->model.roots.size() == 3);
    const auto &second = again->model.at(1);
    CHECK(second.expressions.at(second.where).value == "[");
    FormatStyle compact;
    compact.spacesAroundOperators = false;
    CHECK(formatSql(dialect, "SELECT id FROM items WHERE label [ ?", compact).sql.find("label[?") !=
          std::string::npos);
  }
}

void embeddedJavaFrontends() {
  const auto hyper = compile(Dialect::HsqlDb,
      "CREATE CACHED TABLE store (id INT GENERATED BY DEFAULT AS IDENTITY (START WITH 2, INCREMENT BY 3, CYCLE), amount INT); "
      "CREATE TABLE copies (renamed, total) AS (SELECT id, amount FROM store) WITH DATA; "
      "SELECT LIMIT 2 5 total FROM copies ORDER BY renamed;");
  success(*hyper);
  const auto &store = *hyper->model.at(0).ddl;
  CHECK(store.hsqlTableStorage == HsqlTableStorage::Cached);
  CHECK(store.definitions.front().identityCycle == true);
  const auto &copy = *hyper->model.at(1).ddl;
  CHECK(!copy.withNoData && copy.columns == (std::vector<std::string>{"RENAMED", "TOTAL"}));
  const auto &slice = hyper->model.queries.at(hyper->model.roots.at(2) - 1);
  CHECK(slice.limitSyntax == LimitSyntax::HsqlPrefix);
  CHECK(slice.expressions.at(slice.limit).value == "5" && slice.expressions.at(slice.offset).value == "2");
  CHECK(slice.expressions.at(slice.projections.front().expression).binding);
  CHECK(dumpModel(*hyper).find("\"hsqlTableStorage\":\"CACHED\"") != std::string::npos);

  const auto derby = compile(Dialect::Derby,
      "CREATE TABLE source_table (id INT GENERATED ALWAYS AS IDENTITY (INCREMENT BY 2, NO CYCLE), "
      "payload VARCHAR(80) FOR BIT DATA); "
      "CREATE TABLE cloned (keyid, data) AS SELECT id, payload FROM source_table WITH NO DATA; "
      "SELECT data FROM cloned ORDER BY keyid FETCH FIRST ROW ONLY;");
  success(*derby);
  CHECK(derby->model.at(0).ddl->definitions.front().identityCycle == false);
  CHECK(derby->model.at(1).ddl->withNoData);
  const auto &read = derby->model.queries.at(derby->model.roots.at(2) - 1);
  const auto &binary = derby->model.types.get(read.expressions.at(read.projections.front().expression).sqlType);
  CHECK(binary.family == TypeFamily::VarBinary && binary.length == 80);
}

void domesticSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::YashanDb;
  const auto yashan = compile(Dialect::Oracle,
      "CREATE TABLE telemetry (id INT, description VARCHAR2(32)) ORGANIZATION LSC "
      "ORDER BY (id, description) NULLS LAST DESC SCOL DISABLE COMPACT TRANSFORM; "
      "ALTER TABLE telemetry ENABLE COMPACT;", options);
  success(*yashan);
  const auto &storage = *yashan->model.at(0).ddl->yashanTable;
  CHECK(storage.organization == YashanTableOrganization::Lsc);
  CHECK(storage.sortColumns == (std::vector<std::string>{"ID", "DESCRIPTION"}));
  CHECK(storage.sortDescending == true && storage.sortNullsFirst == false && storage.sortScol);
  CHECK(storage.maintenance.size() == 2 && !storage.maintenance.front().enable);
  const auto &change = yashan->model.at(1).ddl->yashanTable->maintenance.front();
  CHECK(change.action == YashanMaintenance::Compact && change.enable);

  options.extension = SqlExtension::KwDb;
  const auto kw = compile(Dialect::PostgreSQL,
      "CREATE TS DATABASE telemetry RETENTIONS 50 d PARTITION INTERVAL 2 day; "
      "CREATE TABLE readings (ts TIMESTAMPTZ NOT NULL, value REAL) "
      "TAGS (device_id INTEGER NOT NULL, station VARCHAR(64)) PRIMARY TAGS (device_id) RETENTIONS 30d WITH HASH(256); "
      "SELECT station FROM readings WHERE device_id = $1;", options);
  success(*kw);
  const auto &database = *kw->model.at(0).ddl->getExt<KwDbTimeSeriesDatabase>();
  CHECK(database.retention->amount == 50 && database.retention->unit == KwDbRetentionUnit::Day);
  CHECK(database.partitionInterval->amount == 2);
  const auto &table = *kw->model.at(1).ddl->kwDbTimeSeriesTable;
  CHECK(table.primaryTags == std::vector<std::string>{"device_id"});
  CHECK(table.tags.size() == 2 && table.retention->amount == 30 && table.hashSize == 256);
  CHECK(dumpModel(*kw).find("\"kwDbTimeSeriesTable\":") != std::string::npos);
  const auto &read = kw->model.at(2);
  CHECK(read.expressions.at(read.projections.front().expression).binding);
}

void shardSqlFrontends() {
  LanguageOptions options;
  options.extension = SqlExtension::TdSql;
  const auto tdsql = compile(Dialect::MySQL,
      "CREATE TABLE orders (tenant INT, order_id INT, PRIMARY KEY (tenant, order_id)) SHARDKEY=tenant; "
      "CREATE TABLE shared (id INT, value VARCHAR(20)) SHARDKEY=noshardkey_allset;", options);
  success(*tdsql);
  const auto &tenant = *tdsql->model.at(0).ddl->sharding;
  CHECK(tenant.placement == ShardPlacement::Hash && tenant.key == "tenant");
  CHECK(tdsql->model.at(1).ddl->sharding->placement == ShardPlacement::Broadcast);

  options.extension = SqlExtension::OpenTenBase;
  const auto open = compile(Dialect::PostgreSQL,
      "CREATE TABLE orders (tenant INT, order_id INT, PRIMARY KEY (tenant, order_id)) "
      "DISTRIBUTE BY SHARD (tenant) TO GROUP default_group;", options);
  success(*open);
  const auto &layout = *open->model.at(0).ddl->sharding;
  CHECK(layout.placement == ShardPlacement::Shard && layout.key == "tenant" && layout.group == "default_group");
  CHECK(open->model.sourceProfile().extension == SqlExtension::OpenTenBase);

  options.extension = SqlExtension::PolarDbX;
  const auto polar = compile(Dialect::MySQL,
      "CREATE TABLE orders (tenant INT, order_id INT, created DATE) "
      "DBPARTITION BY RANGE_HASH(tenant, order_id, 4) TBPARTITION BY MM(created) TBPARTITIONS 12 "
      "LOCALITY='dn=fixture';", options);
  success(*polar);
  const auto &drds = *polar->model.at(0).ddl->drdsLayout;
  CHECK(drds.database->algorithm == "RANGE_HASH" && drds.database->argument == 4);
  CHECK(drds.database->columns == (std::vector<std::string>{"tenant", "order_id"}));
  CHECK(drds.table->algorithm == "MM" && drds.tablePartitions == 12);
  CHECK(drds.locality == "dn=fixture");
  CHECK(dumpModel(*polar).find("\"drdsLayout\":") != std::string::npos);
  const auto autoPartition = compile(Dialect::MySQL,
      "CREATE DATABASE app PARTITION_MODE='partitioning' DEFAULT_SINGLE='off'; "
      "CREATE PARTITION TABLE app.orders (id INT PRIMARY KEY, created DATE, detail VARCHAR(24), "
      "UNIQUE GLOBAL KEY g_created(created) COVERING(detail) "
      "PARTITION BY RANGE(TO_DAYS(created)) "
      "(PARTITION historical VALUES LESS THAN (TO_DAYS('2026-01-01')), "
      "PARTITION current VALUES LESS THAN (MAXVALUE))) PARTITION BY KEY(id);", options);
  success(*autoPartition);
  const auto &database = *autoPartition->model.at(0).ddl->polarDbXDatabase;
  CHECK(database.mode == PolarDbXDatabaseMode::Auto && database.defaultSingle == false);
  const auto &table = autoPartition->model.at(1);
  CHECK(table.ddl->polarDbXPartitionPrefix);
  CHECK(table.ddl->partition->method == PartitionMethod::Key);
  const auto &secondary = table.ddl->tableIndexes.front();
  CHECK(secondary.unique && secondary.polarDbX->kind == PolarDbXIndexKind::Global);
  CHECK(secondary.polarDbX->coveringColumns == std::vector<std::string>{"detail"});
  const auto &indexPartition = *secondary.polarDbX->partition;
  CHECK(indexPartition.method == PartitionMethod::Range);
  const auto &partitionKey = table.expressions.at(indexPartition.keyExpression);
  CHECK(partitionKey.kind == ExprKind::Call);
  CHECK(table.expressions.at(partitionKey.operands.front()).binding);
  CHECK(table.expressions.at(indexPartition.definitions.front().values.front().front().expression).kind == ExprKind::Call);
  CHECK(indexPartition.definitions.back().values.front().front().maximum);
  CHECK(dumpModel(*autoPartition).find("\"polarDbXIndex\":") != std::string::npos);
}

void singleStoreSqlFrontend() {
  const auto profile = parseDialectProfile("singlestore");
  CHECK(profile && profile->dialect == Dialect::MySQL && profile->extension == SqlExtension::SingleStore);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto result = compile(profile->dialect,
      "CREATE TABLE warehouse.events (tenant BIGINT, code BIGINT, logged DATETIME(6) SERIES TIMESTAMP, "
      "PRIMARY KEY(tenant, code), SHARD KEY `routing` (tenant) METADATA_ONLY, "
      "SORT KEY `lookup` (logged DESC, code ASC), COLUMN GROUP docs(*)) AUTOSTATS_SAMPLING=ON; "
      "CREATE ROWSTORE GLOBAL TEMPORARY TABLE scratch (id BIGINT PRIMARY KEY, SHARD KEY(id));", options);
  success(*result);
  const auto &ddl = *result->model.front().ddl;
  CHECK(ddl.definitions.at(2).singleStoreSeriesTimestamp);
  const auto &layout = *ddl.singleStoreLayout;
  CHECK(layout.shard->name == "routing" && layout.shard->metadataOnly);
  CHECK(layout.shard->columns == std::vector<std::string>{"tenant"});
  CHECK(layout.sort->descending == (std::vector<std::optional<bool>>{true, false}));
  CHECK(layout.columnGroupName == "docs" && layout.options.front().value == "ON");
  const auto &temporary = *result->model.at(1).ddl;
  CHECK(temporary.temporary && temporary.globalTemporary && temporary.singleStoreLayout->rowstore);
  CHECK(dumpModel(*result).find("\"singleStoreLayout\":") != std::string::npos);
}

void fireboltPhysicalTableModel() {
  LanguageOptions options;
  options.extension = SqlExtension::Firebolt;
  const auto result = compile(Dialect::PostgreSQL,
      "CREATE DIMENSION TABLE events (id BIGINT, ts TIMESTAMPNTZ, labels ARRAY(ARRAY(TEXT))) "
      "PRIMARY INDEX id PARTITION BY DATE_TRUNC('day', ts) WITH (index_granularity=256); "
      "ALTER TABLE events SET PRIMARY INDEX (ts,id); CREATE TABLE snapshot CLONE events;", options);
  success(*result);
  const auto &table = result->model.front();
  const auto &layout = *table.ddl->fireboltTable;
  CHECK(layout.kind == FireboltTableKind::Dimension);
  CHECK(layout.primaryIndex == std::vector<std::string>{"id"});
  CHECK(layout.primaryIndexAction == FireboltPrimaryIndexAction::Define);
  CHECK(table.expressions.at(layout.partitions.front()).name == std::vector<std::string>{"date_trunc"});
  CHECK(table.expressions.at(layout.options.front().expression).value == "256");
  CHECK(table.ddl->definitions.at(2).type.arrayDimensions == 2);
  const auto &alter = *result->model.at(1).ddl->fireboltTable;
  CHECK(alter.primaryIndexAction == FireboltPrimaryIndexAction::Replace);
  CHECK(alter.primaryIndex == (std::vector<std::string>{"ts", "id"}));
  CHECK(result->model.at(2).ddl->fireboltTable->clone);
  CHECK(result->model.at(2).ddl->likeTable == std::vector<std::string>{"events"});
  CHECK(dumpModel(*result).find("\"fireboltTable\":") != std::string::npos);
  success(*compile(Dialect::PostgreSQL, "SELECT 1 AS " + std::string(255, 'x'), options));
  CHECK(!compile(Dialect::PostgreSQL, "SELECT 1 AS " + std::string(256, 'x'), options)->ok());
}

void fireboltCoreCatalogModel() {
  const auto profile = *parseDialectProfile("firebolt-core");
  CHECK(profile.extension == SqlExtension::FireboltCore);
  LanguageOptions options;
  options.extension = profile.extension;
  const auto result = compile(profile.dialect,
      "CREATE TABLE parent (id BIGINT UNIQUE, note TEXT COMPRESSION zstd COMPRESSION_LEVEL 3); "
      "CREATE TABLE child (id BIGINT, FOREIGN KEY(id) REFERENCES parent(id) NOT ENFORCED); "
      "CREATE TABLE snapshot (item) AS SELECT id,note FROM parent; SELECT note FROM snapshot;", options);
  success(*result);
  const auto &parent = *result->model.front().ddl;
  CHECK(parent.definitions.at(1).fireboltCompression->codec == "ZSTD");
  CHECK(parent.definitions.at(1).fireboltCompression->level == 3);
  CHECK(parent.definitions.front().constraints.front().notEnforced);
  const auto &child = *result->model.at(result->model.roots.at(1) - 1).ddl;
  CHECK(child.constraints.front().notEnforced && child.constraints.front().referencedColumns.size() == 1);
  const auto &select = result->model.at(result->model.roots.back() - 1);
  CHECK(select.tables.front().definition->columns.at(1).name == "note");
  CHECK(dumpModel(*result).find("\"fireboltCompression\":") != std::string::npos);
}

void fabricWarehouseStorageModel() {
  constexpr auto dialect = Dialect::SQLServer;
  const DialectProfile profile{dialect, SqlExtension::FabricWarehouse};
  CHECK(parseDialectProfile("fabric-warehouse") == profile);
  CHECK(parseDialectProfile("microsoft-fabric-warehouse") == profile);
  CHECK(analysisOnlyProfile(profile));
  LanguageOptions options;
  options.extension = profile.extension;
  const auto create = compile(dialect,
      "CREATE TABLE dbo.Events (Id BIGINT IDENTITY, EventTime DATETIME2(4), "
      "Label VARCHAR(64)) WITH (CLUSTER BY (EventTime, Label));", options);
  if (!create->ok()) throw std::runtime_error(create->diagnostics.front().message);
  CHECK(create->statements.front().ddl->fabricWarehouseTable->clusteringColumns.size() == 2);
  const auto &ddl = *create->model.front().ddl;
  CHECK(ddl.fabricWarehouseTable->storage == FabricWarehouseTableStorage::Warehouse);
  CHECK(ddl.fabricWarehouseTable->clusteringColumns == (std::vector<std::string>{"EventTime", "Label"}));
  CHECK(create->source.slice(ddl.fabricWarehouseTable->clusteringOrigins.front()) == "EventTime");
  CHECK(dumpModel(*create).find("\"fabricWarehouseTable\"") != std::string::npos);
  const auto sql = "CREATE TABLE dbo.Facts (Id INT NOT NULL, NextId INT); "
      "ALTER TABLE dbo.Facts ADD CONSTRAINT pk_facts PRIMARY KEY NONCLUSTERED (Id) NOT ENFORCED; "
      "SELECT id FROM dbo.Facts;";
  CHECK(!checkSqlScript(dialect, sql, options).ok());
  options.sqlServerCaseSensitiveIdentifiers = false;
  CHECK(checkSqlScript(dialect, sql, options).ok());
  CHECK(compile(dialect, "SELECT CAST('sample' AS NVARCHAR(20));", options)->ok());
  CHECK(!compile(dialect, "CREATE TABLE dbo.Facts AS SELECT CAST('sample' AS NVARCHAR(20)) AS sample;", options)->ok());
}

void fabricWarehouseQueryModel() {
  constexpr auto dialect = Dialect::SQLServer;
  LanguageOptions options;
  options.extension = SqlExtension::FabricWarehouse;
  const std::string source = "FROM (VALUES (1, 3), (2, 9)) AS input(id, score) "
      "SELECT id, ROW_NUMBER() OVER (ORDER BY score DESC) AS ranking "
      "QUALIFY ranking <= 2 ORDER BY ALL DESC OFFSET 0 ROWS;";
  const auto parsed = compile(dialect, source, options);
  if (!parsed->ok()) throw std::runtime_error(parsed->diagnostics.front().message);
  const auto &model = parsed->model.front();
  CHECK(model.fabricWarehouseFromFirst && parsed->source.slice(*model.fabricWarehouseFromFirst) == "FROM");
  CHECK(model.fabricWarehouseOrderAll && model.fabricWarehouseOrderAll->descending == true);
  CHECK(parsed->source.slice(model.fabricWarehouseOrderAll->origin) == "ORDER BY ALL DESC");
  CHECK(model.offset && model.orderBy.empty());
  CHECK(model.expressions.at(model.expressions.at(model.qualify).operands.front()).outputColumn == 1);
  CHECK(model.expressions.at(model.projections[1].expression).extraOrEmpty().window.has_value());
  CHECK(!compile(dialect, source)->ok());
}

void edbCompatibilityModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  constexpr DialectProfile profile{dialect, SqlExtension::EdbAdvancedServer};
  CHECK(parseDialectProfile("epas") == profile);
  CHECK(analysisOnlyProfile(profile));
  LanguageOptions options;
  options.extension = profile.extension;
  const auto script = compile(dialect,
      "CREATE TABLE default_date (event_time DATE); "
      "BEGIN; SET LOCAL edb_redwood_date = on; "
      "SAVEPOINT s; SET LOCAL edb_redwood_date = off; ROLLBACK TO s; "
      "CREATE TABLE scoped_date (event_time DATE); "
      "SELECT event_time FROM scoped_date; COMMIT; "
      "CREATE TABLE after_tx (event_time DATE); "
      "SELECT event_time FROM after_tx; "
      "SELECT CAST('2026-12-06 08:00:00' AS DATE), GREATEST(1,NULL), "
      "'prefix' || NULL; "
      "SET edb_redwood_strings = on; SET edb_redwood_greatest_least = off; "
      "SELECT SYSDATE, GREATEST(1,NULL), 'prefix' || NULL; "
      "RESET ALL; SELECT SYSDATE, GREATEST(1,NULL);", options);
  success(*script);
  std::vector<const ModelStatement *> queries;
  for (const auto root : script->model.roots) {
    const auto &statement = script->model.at(root - 1);
    if (statement.kind == StatementKind::Select) queries.push_back(&statement);
  }
  CHECK(queries.size() == 5);
  const auto type = [&](std::size_t query, std::size_t column) {
    const auto &select = *queries.at(query);
    return script->model.types.get(select.expressions.at(select.projections.at(column).expression).sqlType);
  };
  CHECK(type(0, 0).family == TypeFamily::Timestamp && type(0, 0).precision == 0);
  CHECK(type(1, 0).family == TypeFamily::Date);
  CHECK(type(2, 0).family == TypeFamily::Timestamp && type(2, 0).precision == 0);
  CHECK(type(2, 1).nullability == Nullability::Nullable);
  CHECK(type(2, 2).nullability == Nullability::Nullable);
  CHECK(type(3, 0).family == TypeFamily::Timestamp && type(3, 0).precision == 0);
  CHECK(type(3, 1).nullability == Nullability::NotNull);
  CHECK(type(3, 2).nullability == Nullability::NotNull);
  CHECK(type(4, 1).nullability == Nullability::Nullable);

  const auto large = compile(dialect, "CREATE TABLE payloads (raw_data LONG RAW);", options);
  success(*large);
  CHECK(large->source.slice(large->model.front().ddl->definitions.front().type.origin) == "LONG RAW");
  const auto decode = compile(dialect, "SELECT decode('41','hex'), decode(1,1,'A');", options);
  success(*decode);
  CHECK(decode->model.types.get(projection(*decode).sqlType).family == TypeFamily::Bytes);
}

void edbLexicalRoutineModel() {
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto power = compile(dialect, "SELECT 2 + 3 ** 4 ^ 2 * 5;", options);
  success(*power);
  const auto &root = projection(*power);
  const auto &expressions = power->model.front().expressions;
  CHECK(root.value == "+");
  const auto &product = expressions.at(root.operands[1]);
  CHECK(product.value == "*");
  const auto &outerPower = expressions.at(product.operands[0]);
  CHECK(outerPower.value == "^");
  const auto &innerPower = expressions.at(outerPower.operands[0]);
  CHECK(innerPower.value == "**" && power->source.slice(innerPower.origin) == "3 ** 4");
  CHECK(!compile(dialect, "SELECT 3 ** 4;")->ok());

  const std::string sql = "CREATE FUNCTION event_copy(Value# VARCHAR2) RETURN DATE LANGUAGE SQL "
      "RETURN CAST(Value# AS DATE);";
  const auto routine = compileRoutine(dialect, sql, options);
  if (!routine.ok()) throw std::runtime_error(routine.diagnostics.front().message);
  CHECK(routine.model.postgresBody == PostgresRoutineBody::SqlReturn);
  const auto parameter = routine.model.parameters.front();
  CHECK(routine.model.symbols.at(parameter).name == "value#");
  const auto &body = routine.model.nodes.at(routine.model.rootBody).code;
  CHECK(body.roots.size() == 1);
  const auto &returnQuery = body.at(body.roots.front() - 1);
  const auto &cast = returnQuery.expressions.at(returnQuery.projections.front().expression);
  CHECK(returnQuery.expressions.at(cast.operands.front()).localSymbol == parameter);
  CHECK(body.types.get(cast.sqlType).precision == 0);
  const auto signature = routineSignature(routine.model);
  CHECK(signature.sqlType->family == TypeFamily::Timestamp && signature.sqlType->timeZone == TimeZoneKind::Without);
  CHECK(!compileRoutine(dialect, sql).ok());

  const std::string autonomousSql =
      "BEGIN DECLARE PRAGMA AUTONOMOUS_TRANSACTION; "
      "BEGIN COMMIT; BEGIN ROLLBACK; END; END; COMMIT; END;";
  const auto autonomous = compileRoutine(dialect, autonomousSql, options);
  if (!autonomous.ok()) throw std::runtime_error(autonomous.diagnostics.front().message);
  std::vector<bool> transactionScopes;
  for (const auto &entry : autonomous.model.nodes)
    for (const auto &query : entry.code.queries)
      if (query.transaction) transactionScopes.push_back(query.context.edbAutonomous);
  CHECK(transactionScopes == (std::vector<bool>{true, true, false}));
  CHECK(dumpRoutineModel(autonomous).find("\"edbAutonomousPragma\"") != std::string::npos);
  const auto outline = outlineSql(dialect, autonomousSql, options);
  const auto includesPragma = [&](const auto &self, const auto &nodes) -> bool {
    return std::any_of(nodes.begin(), nodes.end(), [&](const auto &node) {
      return (node.label == "PRAGMA AUTONOMOUS_TRANSACTION" &&
              autonomousSql.substr(node.range.begin, node.range.end - node.range.begin) ==
                  "PRAGMA AUTONOMOUS_TRANSACTION;") || self(self, node.children);
    });
  };
  CHECK(includesPragma(includesPragma, outline.roots));
}

void edbSynonymAndDatabaseLinkModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  MemoryCatalog catalog;
  const auto parsed = compile(dialect,
      "CREATE TABLE accounting.invoices (id NUMBER(10), amount NUMERIC(12,2)); "
      "CREATE PUBLIC SYNONYM current_invoices FOR accounting.invoices; "
      "BEGIN; DROP PUBLIC SYNONYM current_invoices; ROLLBACK; "
      "SELECT i.amount FROM public.current_invoices i; "
      "CREATE PUBLIC DATABASE LINK \"Warehouse\" CONNECT TO reader IDENTIFIED BY 'private-value' "
      "USING postgres_fdw 'private-connection'; "
      "ALTER DATABASE LINK local_link OWNER TO SESSION_USER; "
      "SELECT r.external_amount FROM accounting.invoices@\"Warehouse\" r;", options, &catalog);
  success(*parsed);
  const auto at = [&](std::size_t statement) -> const ModelStatement & {
    return parsed->model.at(parsed->model.roots.at(statement) - 1);
  };
  CHECK(at(1).transactionEffect == TransactionEffect::TransactionalDdl);
  const auto &query = at(5);
  CHECK(query.tables.front().oracleSynonym == OracleSynonymResolution::Resolved);
  CHECK(query.tables.front().definition->name == "invoices");
  CHECK(query.expressions.at(query.projections.front().expression).binding->column == 1);
  CHECK(at(6).oracleDatabaseLink->name == "Warehouse");
  CHECK(at(6).oracleDatabaseLink->edbConnector == EdbDatabaseLinkConnector::PostgresFdw);
  CHECK(at(6).transactionEffect == TransactionEffect::TransactionalDdl);
  CHECK(at(7).oracleDatabaseLink->edbOwner->kind == EdbDatabaseLinkOwnerKind::SessionUser);
  const auto &remote = at(8).tables.front();
  CHECK(remote.oracleDatabaseLink && remote.oracleDatabaseLink->name == "Warehouse");
  CHECK(parsed->source.slice(remote.oracleDatabaseLink->origin) == "@\"Warehouse\"");
  CHECK(!remote.definition && !at(8).catalogChecked);
  for (const auto &dump : {dumpAST(*parsed), dumpModel(*parsed)}) {
    CHECK(dump.find("private-value") == std::string::npos);
    CHECK(dump.find("private-connection") == std::string::npos);
    CHECK(dump.find("\"edbConnector\":\"postgres_fdw\"") != std::string::npos);
  }
}

void edbHierarchicalQueryModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  MemoryCatalog catalog;
  const auto sql = "CREATE TABLE org.tree (id INTEGER NOT NULL, parent_id INTEGER, level VARCHAR(10)); "
      "SELECT t.id, LEVEL AS depth, PRIOR t.id AS parent, CONNECT_BY_ROOT t.id AS root, t.level "
      "FROM org.tree t START WITH t.parent_id IS NULL "
      "CONNECT BY NOCYCLE PRIOR t.id = t.parent_id AND LEVEL <= 8 ORDER SIBLINGS BY t.id DESC; "
      "SELECT level FROM org.tree;";
  const auto result = compile(dialect, sql, options, &catalog);
  success(*result);
  const auto &read = result->model.at(result->model.roots.at(1) - 1);
  const auto &tree = *read.hierarchy;
  CHECK(tree.noCycle && result->source.slice(tree.startWithRange) == "START WITH t.parent_id IS NULL");
  CHECK(result->source.slice(tree.orderSiblingsRange) == "ORDER SIBLINGS BY t.id DESC");
  CHECK(read.orderBy.size() == 1 && read.orderBy.front().descending);
  const auto &level = read.expressions.at(read.projections[1].expression);
  const auto &parent = read.expressions.at(read.projections[2].expression);
  const auto &root = read.expressions.at(read.projections[3].expression);
  CHECK(level.kind == ExprKind::HierarchyValue && level.value == "LEVEL");
  CHECK(result->model.types.get(level.sqlType).bits == 32);
  CHECK(parent.value == "PRIOR" && result->model.types.get(parent.sqlType).nullability == Nullability::Nullable);
  const auto &rootColumn = read.expressions.at(root.operands.front());
  CHECK(root.value == "CONNECT_BY_ROOT" && rootColumn.binding && rootColumn.binding->column == 0);
  const auto &ordinary = result->model.at(result->model.roots.at(2) - 1);
  const auto &ordinaryLevel = ordinary.expressions.at(ordinary.projections.front().expression);
  CHECK(ordinaryLevel.kind == ExprKind::Name && ordinaryLevel.binding && ordinaryLevel.binding->column == 2);
  CHECK(!compile(dialect, sql, {}, &catalog)->ok());
}

void h2CompatibilityModel() {
  constexpr auto dialect = Dialect::H2;
  constexpr DialectProfile oracle{dialect, SqlExtension::H2Oracle};
  constexpr DialectProfile strict{dialect, SqlExtension::H2Strict};
  CHECK(parseDialectProfile("h2-oracle") == oracle && parseDialectProfile("h2-strict") == strict);
  CHECK(analysisOnlyProfile(oracle) && analysisOnlyProfile(strict));
  LanguageOptions options;
  options.extension = oracle.extension;
  const auto result = compile(dialect,
      "CREATE TABLE item (d DATE, title VARCHAR2(20 BYTE), payload RAW(24), price NUMBER);"
      "SELECT d, title, payload, price FROM item;"
      "SELECT '', U&'\\+01F600', X'00 ff', 0x80000000, 0x8000000000000000, DATE '2026-06-05', "
      "'name'||NULL, SYSDATE, SYSTIMESTAMP(4), HEXTORAW('6162'), CAST('' AS CHAR(10)) FROM DUAL;"
      "CREATE SEQUENCE s AS SMALLINT; SELECT NEXT VALUE FOR PUBLIC.s, s.NEXTVAL;"
      "CREATE SEQUENCE ds; SELECT ds.NEXTVAL FROM DUAL;", options);
  success(*result);
  const auto query = [&](std::size_t i) -> const auto & {
    return result->model.at(result->model.roots.at(i) - 1);
  };
  const auto expr = [&](std::size_t i, std::size_t column) -> const auto & {
    return query(i).expressions.at(query(i).projections.at(column).expression);
  };
  const auto type = [&](std::size_t i, std::size_t column) -> const auto & {
    return result->model.types.get(expr(i, column).sqlType);
  };
  CHECK(type(1, 0).family == TypeFamily::Timestamp && type(1, 0).precision == 0);
  CHECK(type(1, 1).family == TypeFamily::VarCharacter && type(1, 1).length == 20 &&
        type(1, 1).lengthUnit == LengthUnit::Utf16CodeUnits);
  CHECK(type(1, 2).family == TypeFamily::VarBinary && type(1, 2).length == 24);
  CHECK(type(1, 3).family == TypeFamily::Floating && type(1, 3).precision == 40);
  CHECK(result->ast.expression(result->statements.at(2).projections.front().expression).kind == ExprKind::String);
  CHECK(expr(2, 0).kind == ExprKind::Null && type(2, 0).family == TypeFamily::Null);
  CHECK(result->source.slice(expr(2, 0).origin) == "''");
  CHECK(expr(2, 1).value == "😀" && type(2, 1).length == 2);
  CHECK(expr(2, 2).kind == ExprKind::BinaryLiteral && expr(2, 2).value == "00FF");
  CHECK(type(2, 3).family == TypeFamily::Integer && type(2, 3).bits == 64);
  CHECK(type(2, 4).family == TypeFamily::Numeric && type(2, 4).scale == 0);
  CHECK(type(2, 5).family == TypeFamily::Date);
  CHECK(type(2, 6).nullability == Nullability::NotNull && type(2, 6).length == 4);
  CHECK(type(2, 7).family == TypeFamily::Timestamp && type(2, 7).precision == 0 &&
        type(2, 7).timeZone == TimeZoneKind::Without);
  CHECK(type(2, 8).family == TypeFamily::Timestamp && type(2, 8).precision == 4 &&
        type(2, 8).timeZone == TimeZoneKind::With);
  CHECK(type(2, 9).family == TypeFamily::VarBinary && type(2, 9).length == 2);
  CHECK(type(2, 10).nullability == Nullability::Nullable);
  CHECK(query(2).tables.front().definition->columns.empty());
  CHECK(expr(4, 0).kind == ExprKind::SequenceValue && expr(4, 1).kind == ExprKind::SequenceValue);
  CHECK(type(4, 0).bits == 16 && type(4, 1).bits == 16);
  CHECK(type(6, 0).family == TypeFamily::Decimal && type(6, 0).precision == 19);
  const auto regular = compile(dialect, "SELECT '', CAST('2026-06-05' AS DATE), NULL IN ();");
  success(*regular);
  CHECK(projection(*regular).kind == ExprKind::String);
  CHECK(regular->model.types.get(projection(*regular, 1).sqlType).family == TypeFamily::Date);
  CHECK(regular->model.types.get(projection(*regular, 2).sqlType).nullability == Nullability::NotNull);

  const auto session = compile(dialect,
      "CREATE SCHEMA studio; BEGIN; SET SCHEMA studio; CREATE TABLE item(label VARCHAR2(20)); "
      "ROLLBACK; CREATE SEQUENCE ids AS SMALLINT; SELECT item.label, ids.NEXTVAL, CURRENT_SCHEMA FROM item;",
      options);
  success(*session);
  const auto selected = [&](std::size_t i) -> const auto & {
    return session->model.at(session->model.roots.at(i) - 1);
  };
  CHECK(selected(0).transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(selected(2).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(selected(3).transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(selected(6).context.schema == "STUDIO");
  CHECK(selected(6).tables.front().definition->schema == "STUDIO");
  const auto &sequence = selected(6).expressions.at(selected(6).projections.at(1).expression);
  CHECK(sequence.kind == ExprKind::SequenceValue && session->model.types.get(sequence.sqlType).bits == 16);

  const auto columns = compile(dialect,
      "CREATE TABLE item(d VARCHAR(19)); ALTER TABLE item ALTER COLUMN d SET DATA TYPE DATE; "
      "ALTER TABLE item ALTER COLUMN d SET NOT NULL; SELECT d FROM item;", options);
  success(*columns);
  const auto &select = columns->model.at(columns->model.roots.back() - 1);
  const auto &date = columns->model.types.get(select.expressions.at(select.projections.front().expression).sqlType);
  CHECK(date.family == TypeFamily::Timestamp && date.precision == 0 && date.nullability == Nullability::NotNull);
  const auto typedTable = compile(dialect, "SELECT d FROM TABLE(d DATE=ARRAY['2026-06-05 12:00:00']);", options);
  success(*typedTable);
  const auto &typedDate = typedTable->model.types.get(projection(*typedTable).sqlType);
  CHECK(typedDate.family == TypeFamily::Timestamp && typedDate.precision == 0);
  const auto rowNumber = compile(dialect, "SELECT ROWNUM, ROWNUM() FROM SYSTEM_RANGE(1,3);", options);
  success(*rowNumber);
  CHECK(rowNumber->model.types.get(projection(*rowNumber).sqlType).bits == 64);
  CHECK(projection(*rowNumber).routineVolatility == FunctionVolatility::Volatile);
}

void mysqlNdbStorageModel() {
  constexpr auto dialect = Dialect::MySQL;
  constexpr DialectProfile profile{dialect, SqlExtension::MySqlNdb};
  CHECK(parseDialectProfile("mysql-ndb") == profile && parseDialectProfile("ndbcluster") == profile);
  CHECK(analysisOnlyProfile(profile));
  LanguageOptions options;
  options.extension = profile.extension;
  const std::string write = "CREATE TABLE customer_docs (id INT PRIMARY KEY, owner VARCHAR(20), "
      "payload BLOB COMMENT 'NDB_COLUMN=BLOB_INLINE_SIZE=240,MAX_BLOB_PART_SIZE', INDEX owner_key(owner(5))) "
      "ENGINE=NDB COMMENT='owner docs NDB_TABLE=READ_BACKUP=1,PARTITION_BALANCE=FOR_RP_BY_NODE' "
      "PARTITION BY KEY(id);";
  const auto parsed = compile(dialect, write, options);
  success(*parsed);
  const auto &syntax = *parsed->statements.front().ddl;
  const auto &query = parsed->model.front();
  const auto &ddl = *query.ddl;
  CHECK(syntax.mysqlNdbTable->readBackup == true && ddl.mysqlNdbTable->readBackup == true);
  CHECK(ddl.mysqlNdbTable->partitionBalance == MySqlNdbPartitionBalance::PrimaryByNode);
  CHECK(parsed->source.slice(ddl.mysqlNdbTable->origin) ==
        "'owner docs NDB_TABLE=READ_BACKUP=1,PARTITION_BALANCE=FOR_RP_BY_NODE'");
  const auto &blob = *ddl.definitions.at(2).mysqlNdbBlob;
  CHECK(blob.inlineBytes == 240 && blob.maximumPartSize == true);
  CHECK(parsed->source.slice(blob.origin) == "'NDB_COLUMN=BLOB_INLINE_SIZE=240,MAX_BLOB_PART_SIZE'");
  CHECK(syntax.tableIndexes.front().keys.front().prefixLength != 0);
  const auto &key = ddl.tableIndexes.front().keys.front();
  CHECK(!key.prefixLength && key.mysqlNdbIgnoredPrefix);
  CHECK(parsed->source.slice(query.expressions.at(key.mysqlNdbIgnoredPrefix).origin) == "5");
  CHECK(dumpModel(*parsed).find("\"mysqlNdbIgnoredPrefix\":") != std::string::npos);
  CHECK(dumpAST(*parsed).find("\"partitionBalance\":\"FOR_RP_BY_NODE\"") != std::string::npos);

  const auto hash = compile(dialect, "CREATE TABLE t(id INT PRIMARY KEY) ENGINE=NDB PARTITION BY HASH(id);", options);
  success(*hash);
  CHECK(hash->model.front().ddl->mysqlNdbTable->deprecatedPartitioning);
  const auto other = compile(dialect, "CREATE TABLE t(id INT PRIMARY KEY) ENGINE=InnoDB COMMENT='NDB_TABLE=UNKNOWN=1';", options);
  success(*other);
  CHECK(!other->model.front().ddl->mysqlNdbTable);
  CHECK(!compile(dialect, write)->model.front().ddl->mysqlNdbTable);

  const auto catalog = compile(dialect,
      "CREATE TABLE t(id INT PRIMARY KEY, name VARCHAR(20)) ENGINE=InnoDB;"
      "ALTER TABLE t ENGINE=NDB COMMENT='NDB_TABLE=READ_BACKUP=1';"
      "ALTER TABLE t ADD COLUMN payload BLOB COMMENT 'NDB_COLUMN=BLOB_INLINE_SIZE=15';"
      "ALTER TABLE t ADD KEY alter_key(name(6));"
      "CREATE INDEX ndb_key ON t(name(7));"
      "CREATE TABLE copy_t LIKE t; SELECT name FROM copy_t;"
      "ALTER TABLE t ENGINE=InnoDB; CREATE UNIQUE INDEX native_key ON t(name(8));", options);
  success(*catalog);
  const auto compiled = [&](std::size_t i) -> const auto & {
    return catalog->model.at(catalog->model.roots.at(i) - 1);
  };
  CHECK(catalog->statements.at(1).ddl->mysqlNdbTable->readBackup == true);
  CHECK(compiled(2).ddl->actions.front().column->mysqlNdbBlob->inlineBytes == 15);
  const auto &alterKey = compiled(3).ddl->actions.front().index->keys.front();
  CHECK(!alterKey.prefixLength && alterKey.mysqlNdbIgnoredPrefix);
  const auto &ndbKey = compiled(4).ddl->keys.front();
  CHECK(catalog->statements.at(4).ddl->keys.front().prefixLength);
  CHECK(!ndbKey.prefixLength && ndbKey.mysqlNdbIgnoredPrefix);
  CHECK(catalog->source.slice(compiled(4).expressions.at(ndbKey.mysqlNdbIgnoredPrefix).origin) == "7");
  CHECK(compiled(6).tables.front().definition->mysqlNdbEngine == true);
  CHECK(compiled(8).ddl->keys.front().prefixLength && !compiled(8).ddl->keys.front().mysqlNdbIgnoredPrefix);
}

void synapseDedicatedTableModel() {
  LanguageOptions options;
  options.extension = SqlExtension::SynapseDedicated;
  const auto statements = compile(Dialect::SQLServer,
      "CREATE TABLE [warehouse].[Audit] (id BIGINT NOT NULL PRIMARY KEY NONCLUSTERED NOT ENFORCED, "
      "tenant INT, day_id INT) WITH (DISTRIBUTION=HASH(tenant,id), CLUSTERED COLUMNSTORE INDEX ORDER(day_id), "
      "PARTITION (day_id RANGE RIGHT FOR VALUES (20260101,20260201))); "
      "SELECT id FROM [warehouse].[Audit];", options);
  success(*statements);
  const auto &table = statements->model.front();
  const auto &layout = *table.ddl->synapseTable;
  CHECK(layout.distribution == SynapseDistribution::Hash);
  CHECK(layout.distributionKeys == (std::vector<std::string>{"tenant", "id"}));
  CHECK(layout.storage == SynapseStorage::Columnstore && layout.indexKeys.at(0).column == "day_id");
  CHECK(layout.partition && layout.partition->right && layout.partition->column == "day_id");
  CHECK(table.expressions.at(layout.partition->boundaries.at(0)).value == "20260101");
  CHECK(table.ddl->definitions.at(0).constraints.at(0).notEnforced);
  const auto &query = statements->model.at(statements->model.roots.at(1) - 1);
  CHECK(query.tables.at(0).definition && query.tables.at(0).definition->primaryKey.empty());
  CHECK(dumpModel(*statements).find("\"synapseTable\":") != std::string::npos);

  const std::string example = "CREATE TABLE t(a INTEGER,b INT) WITH (DISTRIBUTION=HASH(a,b));";
  options.synapseMultiColumnDistribution = false;
  CHECK(!compile(Dialect::SQLServer, example, options)->ok());
  options.synapseMultiColumnDistribution = true;
  success(*compile(Dialect::SQLServer, example, options));
  CHECK(!compile(Dialect::SQLServer, example)->ok());

  const auto batch = compile(Dialect::SQLServer,
      "ALTER DATABASE SCOPED CONFIGURATION SET DW_COMPATIBILITY_LEVEL=50; "
      "CREATE TABLE dist_source WITH (DISTRIBUTION=HASH(a,b)) AS "
      "SELECT 1 AS a, 2 AS b OPTION (MAXDOP 3); RENAME OBJECT dist_source TO moved; "
      "SELECT b FROM moved;", options);
  success(*batch);
  CHECK(batch->model.front().ext<SynapseCompatibility>()->level == 50);
  const auto &ctas = batch->model.at(batch->model.roots.at(1) - 1);
  CHECK(ctas.context.synapseMultiColumnDistribution == true);
  CHECK(ctas.ddl->synapseTable->maxDop == 3 && ctas.ddl->synapseTable->maxDopOrigin);
  const auto &renamed = batch->model.at(batch->model.roots.at(3) - 1);
  CHECK(renamed.tables.at(0).definition && renamed.tables.at(0).definition->columns.at(1).name == "b");
}

void drillWorkspaceAndFilesModel() {
  const auto result = compile(Dialect::Drill,
      "USE DFS.TMP; CREATE TABLE `Folder/Outcome` (a) PARTITION BY (A) AS SELECT 1 AS x; "
      "SELECT a FROM `Folder/Outcome`; SHOW TABLES IN dfs.tmp WHERE table_name = 'outcome';");
  success(*result);
  CHECK(result->model.front().drillCommand->workspace == (std::vector<std::string>{"dfs", "tmp"}));
  const auto &ddl = result->model.at(result->model.roots.at(1) - 1);
  CHECK(ddl.context.database == "dfs" && ddl.context.schema == "tmp");
  CHECK(ddl.ddl->name == std::vector<std::string>{"Folder/Outcome"});
  CHECK(ddl.ddl->drillTable->partitions == std::vector<std::string>{"A"});
  const auto &read = result->model.at(result->model.roots.at(2) - 1);
  CHECK(read.tables.at(0).definition && read.tables.at(0).definition->columns.at(0).name == "a");
  CHECK(read.expressions.at(read.projections.front().expression).binding);
  const auto &show = result->model.at(result->model.roots.at(3) - 1);
  CHECK(show.drillCommand->kind == DrillCommandKind::ShowTables && show.where);
  const auto &filter = show.expressions.at(show.where);
  CHECK(show.expressions.at(filter.operands.front()).binding);
  CHECK(dumpModel(*result).find("\"drillCommand\":") != std::string::npos);

  LanguageOptions mode;
  mode.drillIdentifierQuote = DrillIdentifierQuote::DoubleQuote;
  success(*compile(Dialect::Drill, "SELECT 1 AS \"double quote\"", mode));
  CHECK(!compile(Dialect::Drill, "SELECT 1 AS `backtick`", mode)->ok());
  mode.drillIdentifierQuote = DrillIdentifierQuote::Bracket;
  success(*compile(Dialect::Drill, "SELECT 1 AS [bracket identifier]", mode));
  CHECK(!compile(Dialect::Drill, "SELECT 1 AS \"double quote\"", mode)->ok());
}
