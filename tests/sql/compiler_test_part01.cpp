#include "compiler_test_common.hpp"

void wideCteCompletionAndDepthBudget() {
  constexpr auto pg = Dialect::PostgreSQL;
  std::string source = "WITH detail AS (SELECT ";
  for (int i = 0; i < 1250; ++i)
    source += std::to_string(i) + " AS col_" + std::to_string(i) + ", ";
  source += "1 AS tail_field), visible AS (SELECT d.* FROM detail AS d) "
            "SELECT v.tail_field FROM visible AS v;";
  const auto begin = source.rfind("tail_field");
  const auto deep = "WITH t AS (SELECT " + std::string(300, '(') + "1" +
                    std::string(300, ')') + " AS id) SELECT id FROM t;";
  for (const auto extension : {SqlExtension::None, SqlExtension::Greenplum, SqlExtension::Cloudberry}) {
    CompletionOptions options;
    options.language.extension = extension;
    const auto c = compile(pg, source, options.language);
    success(*c);
    CHECK(c->tokens.size() > 5000);
    const auto hints = completeSql(pg, source, begin + 4, nullptr, {}, options);
    CHECK(hints.replacement.begin == begin);
    CHECK(hints.replacement.end == begin + 10);
    CHECK(std::count_if(hints.items.begin(), hints.items.end(), [](const auto &item) {
      return item.kind == CompletionKind::Column && item.label == "tail_field";
    }) == 1);
    const auto guarded = compile(pg, deep, options.language);
    CHECK(!guarded->ok() && has(*guarded, DiagnosticCode::ResourceLimit));
  }
}

void postgresParameterTokens() {
  const std::string head = "SELECT 1, ";
  const std::string token = "$11名称_2";
  LanguageOptions options;
  options.postgresMajor = 15;
  const auto parsed = compile(Dialect::PostgreSQL, head + token + " FROM t", options);
  CHECK(!parsed->syntaxValid && has(*parsed, DiagnosticCode::LexicalError));
  CHECK(parsed->diagnostics.front().range.begin == head.size());
  CHECK(parsed->diagnostics.front().range.end == head.size() + token.size());
  options.postgresMajor = 14;
  success(*compile(Dialect::PostgreSQL, "SELECT $1label", options));
}

void postgresArrayBounds() {
  constexpr auto pg = Dialect::PostgreSQL;
  const std::string sql = "CREATE TABLE measurements(ids int ARRAY, scores numeric(8,2)[4][2], tags text ARRAY[8])";
  const auto table = compile(pg, sql);
  success(*table);
  const auto &columns = table->model.front().ddl->definitions;
  CHECK(columns.at(0).type.arrayDimensions == 1);
  CHECK(columns.at(1).type.arrayDimensions == 2);
  CHECK(columns.at(2).type.arrayDimensions == 1);
  const auto span = columns.at(1).type.origin;
  CHECK(sql.substr(span.begin, span.end - span.begin) == "numeric(8,2)[4][2]");
  const auto cast = compile(pg, "SELECT CAST($1 AS int ARRAY[3]), $2::varchar(8)[5]");
  success(*cast);
  for (const auto i : {0, 1})
    CHECK(cast->model.types.get(projection(*cast, i).sqlType).arrayDimensions == 1);
  const auto printed = convertSql(pg, pg, sql);
  CHECK(printed.ok());
  const auto roundTrip = compile(pg, printed.sql);
  success(*roundTrip);
  CHECK(roundTrip->model.front().ddl->definitions.at(1).type.arrayDimensions == 2);
  CHECK(!compile(Dialect::MySQL, "CREATE TABLE t(a integer ARRAY[4])")->syntaxValid);
}

void structuredEditorErrors() {
  const std::string sql = "SELECT '中文😀' FROM parcels WHERE mass = AND ok = 1;\r\nSELECT 3 WHERE 3 =";
  for (auto d : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite, Dialect::SQLServer}) {
    auto c = compile(d, sql);
    CHECK(!c->syntaxValid);
    CHECK(c->diagnostics.size() == 2);
    const auto &first = c->diagnostics[0];
    CHECK(first.code == DiagnosticCode::ExpectedToken);
    CHECK(first.expected == "expression" && first.found == "AND");
    CHECK(first.range.begin == sql.find("AND"));
    CHECK(c->source.slice(first.range) == "AND");
    const auto &last = c->diagnostics.back();
    CHECK(last.expected == "expression" && last.found == "<EOF>");
    CHECK(last.range.begin == sql.size() && last.range.end == sql.size());
    CHECK(c->source.position(last.range.begin).line == 2);
    CHECK(dumpAST(*c).find("\"found\":\"AND\"") != std::string::npos);
    auto script = checkSqlScript(d, sql);
    CHECK(script.diagnostics.size() == 2);
    CHECK(script.diagnostics.back().found == "<EOF>");
  }
  auto missing = compile(Dialect::PostgreSQL, "SELECT (\"未声明.名\".code) FROM parcels p");
  CHECK(has(*missing, DiagnosticCode::UnknownColumn));
  CHECK(missing->source.slice(missing->diagnostics.front().range) == "\"未声明.名\"");
  auto literal = compile(Dialect::PostgreSQL, "SELECT 1 AS 'private-text'");
  CHECK(!literal->ok());
  CHECK(literal->diagnostics.front().found == "<string>");
}

void sqlServerConditionals() {
  constexpr auto ss = Dialect::SQLServer;
  const auto invalid = compile(ss, "SELECT ISNULL(1 < 2, 0)");
  CHECK(invalid->diagnostics.size() == 1 && has(*invalid, DiagnosticCode::InvalidQueryShape));
  CHECK(invalid->source.slice(invalid->diagnostics.front().range) == "1 < 2");
  const std::string sql = "SELECT IIF(1 < 2, 10, 20)";
  auto c = compile(ss, sql);
  success(*c);
  const auto &e = projection(*c);
  CHECK(e.kind == ExprKind::Case && e.value == "searched" && !e.extraOrEmpty().implicitCaseElse);
  CHECK(e.operands.size() == 3 && e.type == ValueType::Integer);
  CHECK(c->source.slice(e.origin) == "IIF(1 < 2, 10, 20)");
  const auto written = generateSql(c->model, ss);
  CHECK(written.ok() && written.sql.find("CASE WHEN") != std::string::npos);
  success(*compile(ss, written.sql));
  const auto layout = formatSql(ss, sql);
  CHECK(layout.ok() && layout.syntaxSupported);
  success(*compile(ss, layout.sql));
  LanguageOptions lang;
  lang.sqlServerMajor = 10;
  CHECK(has(*compile(ss, sql, lang), DiagnosticCode::UnsupportedVersion));
  lang.sqlServerMajor = 11;
  success(*compile(ss, sql, lang));
  auto qualified = compile(ss, "SELECT dbo.IIF(1, 2, 3), [IIF](1, 2, 3)");
  CHECK(qualified->syntaxValid && projection(*qualified).kind == ExprKind::Call);
  CHECK(projection(*qualified, 1).kind == ExprKind::Call);
  std::string nested = "1";
  for (int i = 0; i < 10; ++i)
    nested = i % 2 ? "IIF(1 < 2, " + nested + ", 0)" : "CASE WHEN 1 < 2 THEN " + nested + " ELSE 0 END";
  success(*compile(ss, "SELECT " + nested));
  CHECK(has(*compile(ss, "SELECT IIF(2 < 3, " + nested + ", 0)"), DiagnosticCode::ResourceLimit));
}

void tableCommentAndHintRoundTrips() {
  const auto roundTrip = [](Dialect dialect, const std::string &input) {
    auto c = compile(dialect, input);
    success(*c);
    const auto written = generateSql(c->model, dialect);
    CHECK(written.ok());
    auto parsed = compile(dialect, written.sql);
    success(*parsed);
    auto layout = formatSql(dialect, input);
    CHECK(layout.ok() && layout.syntaxSupported);
    success(*compile(dialect, layout.sql));
    return parsed;
  };
  const auto comparison = roundTrip(Dialect::H2, "SELECT NULL IS DISTINCT FROM 3, 4 IS NOT DISTINCT FROM NULL, NULL IS UNKNOWN");
  CHECK(projection(*comparison).kind == ExprKind::Binary);
  CHECK(projection(*comparison, 1).value == "IS NOT DISTINCT FROM");
  CHECK(projection(*comparison, 2).kind == ExprKind::TruthTest);
  for (unsigned i = 0; i < 3; ++i) {
    const auto &type = comparison->model.types.get(projection(*comparison, i).sqlType);
    CHECK(type.family == TypeFamily::Boolean && type.nullability == Nullability::NotNull);
  }
  const auto implicit = roundTrip(Dialect::Oracle, "SELECT c.ROWID, ROWNUM FROM crates c");
  CHECK(projection(*implicit).value == "ORACLE_ROWID");
  CHECK(projection(*implicit, 1).value == "ORACLE_ROWNUM");
  CHECK(!generateSql(implicit->model, Dialect::PostgreSQL).ok());
  const auto national = roundTrip(Dialect::Oracle, "SELECT NQ'[don't; split 你好]', n'甲''乙' FROM dual");
  CHECK(projection(*national).extraOrEmpty().unicodeString && projection(*national).value == "don't; split 你好");
  const auto multibyte = roundTrip(Dialect::Oracle, "SELECT q'éa';bé', NQ'界你好;界', q'😀甲😀' FROM dual");
  CHECK(projection(*multibyte).value == "a';b");
  CHECK(projection(*multibyte, 1).extraOrEmpty().unicodeString && projection(*multibyte, 1).value == "你好;");
  CHECK(projection(*multibyte, 2).value == "甲");
  CHECK(projection(*national, 1).extraOrEmpty().unicodeString && projection(*national, 1).value == "甲'乙");
  const auto invalid = compile(Dialect::SQLServer, "SELECT 1 OPTION (MAXRECURSION 32768)");
  CHECK(!invalid->syntaxValid && !invalid->diagnostics.empty());
  CHECK(invalid->source.slice(invalid->diagnostics.front().range) == "32768");
  const auto table = roundTrip(Dialect::MySQL, "ALTER TABLE parcel ADD COLUMN code INT, COMMENT='owner''s; log'");
  CHECK(table->model.front().ddl->tableComment == "owner's; log");
  NameResolutionContext names{"app", "app", Dialect::MySQL};
  ScriptContext context(Dialect::MySQL, nullptr, names);
  for (const auto &sql : {"CREATE TABLE parcel(id INT) COMMENT='draft'", "ALTER TABLE parcel COMMENT='final'"}) {
    auto ddl = compile(Dialect::MySQL, sql, {}, &context, names);
    success(*ddl);
    CHECK(!context.observe(ddl->model, ddl->model.roots.front()));
  }
  auto current = context.findTable(names, {"parcel"});
  CHECK(current && current->comment == "final" && current->columns.size() == 1);
  const auto add = roundTrip(Dialect::SQLServer, "ALTER TABLE dbo.parcel ADD units INT, fee DECIMAL(9,2)");
  CHECK(add->model.front().ddl->actions.size() == 2);
  const auto hinted = roundTrip(Dialect::SQLServer,
      "SELECT id FROM dbo.parcel OPTION (MAXDOP 2, RECOMPILE, USE HINT('DISABLE_OPTIMIZER_ROWGOAL'))");
  const auto &hints = hinted->model.front().ext().sqlServerQueryHints;
  CHECK(hints.size() == 3 && hints[0].argument == 2);
  CHECK(hints[1].kind == SqlServerQueryHintKind::Recompile);
  CHECK(hints[2].names.size() == 1 && hints[2].names.front() == "DISABLE_OPTIMIZER_ROWGOAL");
  CHECK(dumpAST(*hinted).find("sqlServerQueryHints") != std::string::npos);
  CHECK(dumpModel(*hinted).find("MAXDOP") != std::string::npos);
  const auto foreign = generateSql(hinted->model, Dialect::PostgreSQL);
  CHECK(!foreign.ok() && foreign.sql.empty());
}

void redshiftSuperSessionSettings() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::Redshift;
  const std::string sql = "CREATE TABLE events (payload SUPER); "
      "SELECT payload.Attributes.Items[0].EventType FROM events; "
      "SET enable_case_sensitive_super_attribute TO ON; "
      "SELECT payload.Attributes.Items[0].EventType FROM events; "
      "BEGIN; SET LOCAL enable_case_sensitive_super_attribute = OFF; "
      "SELECT payload.Attributes.Items[0].EventType FROM events; "
      "ROLLBACK; SELECT payload.Attributes.Items[0].EventType FROM events; "
      "SET enable_case_sensitive_identifier = true; "
      "SELECT payload.\"Mixed\" AS \"Result\" FROM events; "
      "SET navigate_super_null_on_error = OFF; SELECT payload.Attributes FROM events; "
      "RESET ALL; SELECT payload.Attributes FROM events;";
  const auto compiled = compile(dialect, sql, options);
  success(*compiled);
  const auto checkPath = [&](std::size_t index, const char *attribute, const char *key) {
    const auto &query = compiled->model.at(index);
    const auto &projection = query.expressions.at(query.projections.front().expression);
    CHECK(projection.kind == ExprKind::Subscript && projection.value == ".");
    const auto &brackets = query.expressions.at(projection.operands.front());
    const auto &prefix = query.expressions.at(brackets.operands.front());
    CHECK(prefix.dialectOrEmpty().redshiftSuperColumnParts == 1 && prefix.name[1] == attribute);
    CHECK(query.expressions.at(projection.operands.back()).value == key);
    CHECK(query.projections.front().alias == "eventtype");
  };
  checkPath(1, "attributes", "eventtype");
  checkPath(3, "Attributes", "EventType");
  checkPath(6, "attributes", "eventtype");
  checkPath(8, "Attributes", "EventType");
  const auto &quoted = compiled->model.at(10);
  CHECK(quoted.expressions.at(quoted.projections.front().expression).name.back() == "Mixed");
  CHECK(quoted.projections.front().alias == "Result");
  CHECK(!compiled->model.at(12).context.redshiftSuperSettings->nullOnNavigationError);
  CHECK(compiled->model.at(14).context.redshiftSuperSettings->nullOnNavigationError);
  CHECK(!compiled->model.at(14).context.redshiftSuperSettings->caseSensitiveAttributes);
  const auto model = dumpModel(*compiled);
  CHECK(model.find("\"redshiftSuperOption\"") != std::string::npos);
  CHECK(model.find("\"redshiftSuperSettings\"") != std::string::npos);
  NameResolutionContext names;
  names.redshiftSuperSettings.emplace();
  names.redshiftSuperSettings->caseSensitiveAttributes = true;
  const auto reset = compile(dialect, "SET enable_case_sensitive_super_attribute TO OFF; "
      "RESET enable_case_sensitive_super_attribute; SELECT JSON_PARSE('{}').Mixed;", options, nullptr, names);
  success(*reset);
  CHECK(reset->model.at(2).context.redshiftSuperSettings->caseSensitiveAttributes);
  CHECK(reset->model.at(2).projections.front().alias == "mixed");
}

void spannerChangeReadModel() {
  using Slot = SpannerReadArgument;
  LanguageOptions language;
  language.extension = SqlExtension::SpannerPostgres;
  const std::string source = "CREATE CHANGE STREAM \"Clicks\" FOR ALL; "
      "SELECT * FROM spanner.\"read_json_Clicks\"(heartbeat_milliseconds => $2, start_timestamp => $1);";
  const auto compiled = compile(Dialect::PostgreSQL, source, language);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto &table = query.tables.front();
  const auto &read = *table.spannerChangeRead;
  CHECK(read.stream == "Clicks" && read.streamKnown && read.arguments.size() == 2);
  CHECK(read.arguments.front().slot == Slot::HeartbeatMilliseconds && read.arguments.front().association == "=>");
  CHECK(compiled->source.slice(read.arguments.front().origin) == "heartbeat_milliseconds => $2");
  CHECK(compiled->model.types.get(query.expressions.at(read.arguments.front().expression).sqlType).bits == 64);
  const auto &timestamp = compiled->model.types.get(query.expressions.at(read.arguments.back().expression).sqlType);
  CHECK(timestamp.family == TypeFamily::Timestamp && timestamp.timeZone == TimeZoneKind::With);
  CHECK(table.definition->columns.front().name == "read_json_Clicks");
  CHECK(table.definition->columns.front().sqlType->opaqueName == std::vector<std::string>{"jsonb"});
  CHECK(dumpAST(*compiled).find("\"spannerChangeRead\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"streamKnown\":true") != std::string::npos);
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());

  language.extension = SqlExtension::Spanner;
  const std::string google = "SELECT ChangeRecord FROM READ_tracking(@start, NULL, NULL, @interval);";
  const auto googleModel = compile(Dialect::GoogleSql, google, language);
  success(*googleModel);
  const auto &googleTable = googleModel->model.at(0).tables.front();
  const auto &type = *googleTable.definition->columns.front().sqlType;
  CHECK(type.arrayDimensions == 1 && type.structured && type.structured->names.size() == 3);
  CHECK(type.structured->fields[0].structured->names.front() == "commit_timestamp");
  CHECK(type.structured->fields[0].structured->fields[5].structured->names.back() == "ordinal_position");
  CHECK(type.structured->fields[2].arrayDimensions == 1);
}

void spannerChangeStreamModel() {
  LanguageOptions language;
  language.extension = SqlExtension::SpannerPostgres;
  const std::string source = "CREATE CHANGE STREAM reporting FOR events(), other_events "
      "WITH (retention_period = '36h', value_capture_type = 'NEW_VALUES', exclude_insert = true);";
  const auto compiled = compile(Dialect::PostgreSQL, source, language);
  success(*compiled);
  const auto &model = *compiled->model.at(0).ext().spannerChangeStream;
  CHECK(model.name.size() == 2 && model.name[0] == "public");
  CHECK(model.action == SpannerStreamAction::Create && model.tracking == SpannerStreamTracking::Tables);
  CHECK(model.targets.size() == 2 && model.targets[0].columns && model.targets[0].columns->empty());
  CHECK(!model.targets[1].columns);
  CHECK(compiled->source.slice(model.targets[0].origin) == "events()");
  CHECK(model.options.size() == 3);
  CHECK(std::get<SpannerStreamDuration>(model.options[0].value).seconds == 129600);
  CHECK(std::get<SpannerStreamCapture>(model.options[1].value) == SpannerStreamCapture::NewValues);
  CHECK(std::get<bool>(model.options[2].value));
  CHECK(dumpAST(*compiled).find("\"spannerChangeStream\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"seconds\":129600") != std::string::npos);
  const auto outline = outlineSql(Dialect::PostgreSQL, source, language);
  CHECK(outline.roots.size() == 1 && outline.roots[0].label == "CREATE CHANGE STREAM reporting");

  MemoryCatalog catalog;
  TableDefinition view;
  view.schema = "public";
  view.name = "event_view";
  view.kindKnown = true;
  view.kind = ObjectKind::View;
  catalog.tables.push_back(std::move(view));
  const auto invalid = compile(Dialect::PostgreSQL, "CREATE CHANGE STREAM reporting FOR event_view;", language, &catalog);
  CHECK(has(*invalid, DiagnosticCode::UnknownTable));

  language.extension = SqlExtension::Spanner;
  TableDefinition backing;
  backing.database = "fixture";
  backing.schema = "analytics";
  backing.name = "demand";
  backing.columns = {{"id", ValueType::Integer}, {"units", ValueType::Integer}};
  backing.primaryKey = {"id"};
  backing.primaryKeyKnown = true;
  catalog.tables.push_back(std::move(backing));
  const std::string google = "CREATE CHANGE STREAM reporting FOR ANALYTICS.DEMAND(Units) "
      "OPTIONS (retention_period = '36h', exclude_update = NULL, value_capture_type = 'OLD_AND_NEW_VALUES');";
  const auto stream = compile(Dialect::GoogleSql, google, language, &catalog,
                              {"fixture", "", Dialect::GoogleSql});
  success(*stream);
  const auto &typed = *stream->model.at(0).ext().spannerChangeStream;
  CHECK(typed.name == std::vector<std::string>{"reporting"});
  CHECK(typed.targets[0].table == (std::vector<std::string>{"analytics", "demand"}));
  CHECK(typed.targets[0].columns == std::vector<std::string>{"units"});
  CHECK(std::get<SpannerStreamDuration>(typed.options[0].value).seconds == 129600);
  CHECK(std::holds_alternative<std::monostate>(typed.options[1].value));
  CHECK(stream->source.slice(typed.targets[0].origin) == "ANALYTICS.DEMAND(Units)");
}

void spannerViewSecurityModel() {
  LanguageOptions options;
  options.extension = SqlExtension::SpannerPostgres;
  const auto pg = compile(Dialect::PostgreSQL, "CREATE VIEW report WITH (security_invoker = false) "
      "SQL SECURITY DEFINER AS SELECT 1 AS id;", options);
  success(*pg);
  const auto &model = *pg->model.at(0).ddl->getExt<SpannerViewSecurity>();
  CHECK(model.explicitClause && model.postgresInvokerOption == false);
  CHECK(model.mode == SpannerViewSecurityMode::Definer);
  CHECK(pg->source.slice(model.origin) == "WITH (security_invoker = false) SQL SECURITY DEFINER");
  CHECK(dumpAST(*pg).find("\"spannerViewSecurity\"") != std::string::npos);
  CHECK(dumpModel(*pg).find("\"postgresInvokerOption\":false") != std::string::npos);

  options.extension = SqlExtension::Spanner;
  const std::string source = "CREATE OR REPLACE VIEW report SQL SECURITY INVOKER AS SELECT 1 AS id;";
  const auto google = compile(Dialect::GoogleSql, source, options);
  success(*google);
  CHECK(google->model.at(0).ddl->getExt<SpannerViewSecurity>()->mode == SpannerViewSecurityMode::Invoker);
  FormatOptions formatOptions;
  formatOptions.language = options;
  const auto formatted = formatSql(Dialect::GoogleSql, source, {}, formatOptions);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(Dialect::GoogleSql, formatted.sql, options));
}

void spannerViewDependencyModel() {
  constexpr auto dialect = Dialect::GoogleSql;
  LanguageOptions options;
  options.extension = SqlExtension::Spanner;
  const NameResolutionContext names{"fixture", "", dialect};
  const auto compiled = compile(dialect, "CREATE TABLE events (id INT64 NOT NULL, kind STRING(MAX), extra STRING(MAX)) "
      "PRIMARY KEY (id); CREATE VIEW report SQL SECURITY INVOKER AS "
      "SELECT e.id FROM events e WHERE e.kind IS NOT NULL;", options, nullptr, names);
  success(*compiled);
  const auto &report = compiled->model.at(1);
  CHECK(report.ext().spannerViewReferences && report.ext().spannerViewReferences->size() == 1);
  const auto &reference = report.ext().spannerViewReferences->front();
  CHECK(reference.relation == "events");
  CHECK(reference.columns == (std::vector<std::string>{"id", "kind"}));
  CHECK(reference.projectedColumns == std::vector<std::string>{"id"});
  CHECK(compiled->source.slice(reference.origin) == "events");
  CHECK(dumpModel(*compiled).find("\"spannerViewReferences\"") != std::string::npos);
  ScriptContext outer(dialect, nullptr, names);
  for (const auto root : compiled->model.roots) CHECK(!outer.observe(compiled->model, root));
  const auto blocked = compile(dialect, "ALTER TABLE events DROP COLUMN kind;", options, &outer, names);
  CHECK(has(*blocked, DiagnosticCode::InvalidQueryShape));
  const auto released = compile(dialect, "DROP VIEW report; ALTER TABLE events DROP COLUMN kind;", options, &outer, names);
  success(*released);
}

void redshiftSuperRowSourceModel() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::Redshift;
  MemoryCatalog catalog;
  const auto superType = catalogTypeFromText({dialect, options.extension}, "SUPER");
  CHECK(superType && superType->flavor == "redshift-super");
  catalog.tables.push_back({{}, {}, "events", {{"payload", valueCategory(*superType),
      std::make_shared<const SqlType>(*superType)}}, true, true});
  const std::string sql = "SELECT u.item.kind, u.offset_col, attr FROM events e, "
      "UNNEST(e.payload) WITH OFFSET AS u(item), UNPIVOT u.item AS entry AT attr;";
  const auto compiled = compile(dialect, sql, options, &catalog);
  success(*compiled);
  const auto &query = compiled->model.at(0);
  CHECK(query.tables.size() == 3);
  const auto &unnest = *query.tables[1].redshiftSuperSource;
  const auto &unpivot = *query.tables[2].redshiftSuperSource;
  CHECK(unnest.syntax.kind == RedshiftSuperSourceKind::Unnest && unnest.syntax.withOffset);
  CHECK(unnest.syntax.valueName == "item" && unnest.syntax.keyName == "offset_col");
  CHECK(unpivot.syntax.kind == RedshiftSuperSourceKind::ObjectUnpivot && unpivot.syntax.keyName == "attr");
  CHECK(unnest.argumentTables.size() == 1 && unnest.argumentTables[0] == 0);
  const auto &arrayBinding = query.expressions.at(unnest.syntax.input).binding;
  const auto &objectBinding = query.expressions.at(unpivot.syntax.input).binding;
  CHECK(arrayBinding && arrayBinding->table == 0);
  CHECK(objectBinding && objectBinding->table == 1);
  CHECK(query.tables[1].definition->columns[0].sqlType->flavor == "redshift-super");
  CHECK(query.tables[1].definition->columns[1].type == ValueType::Integer);
  CHECK(query.tables[2].definition->columns[1].type == ValueType::String);
  CHECK(compiled->source.slice(unnest.syntax.origin) == "UNNEST(e.payload) WITH OFFSET AS u(item)");
  CHECK(dumpAST(*compiled).find("\"redshiftSuperSource\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"kind\":\"object-unpivot\"") != std::string::npos);
}

void edbPublicPackageTypeBindings() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::EdbAdvancedServer;
  const NameResolutionContext names{"app", "public", dialect};
  const auto specification = compile(dialect, "CREATE PACKAGE public.inventory AS "
      "TYPE stock_row IS RECORD (quantity integer NOT NULL DEFAULT 2); "
      "TYPE stock_cursor IS REF CURSOR RETURN stock_row; END;", options, nullptr, names);
  success(*specification);
  const auto &type = specification->model.at(0).package->declarations.front();
  CHECK(type.kind == PackageDeclarationKind::RecordType && type.recordFields.size() == 1);
  CHECK(type.recordFields.front().notNull && type.recordFields.front().initializer != 0);
  CHECK(dumpModel(*specification).find("\"kind\":\"ref-cursor-type\"") != std::string::npos);
  CHECK(dumpAST(*specification).find("\"kind\":\"record-type\"") != std::string::npos);

  ScriptContext catalog(dialect, nullptr, names);
  CHECK(!catalog.observe(specification->model, specification->model.roots.front()));
  const auto types = catalog.findEdbPackageTypes(names, {"public", "inventory"});
  CHECK(types.size() == 2 && types.front().recordFields.front().initializer == 0 &&
        types.front().recordFields.front().catalogDefault);
  const auto block = compileRoutine(dialect, "DECLARE row_value public.inventory.stock_row; "
      "handle public.inventory.stock_cursor; BEGIN row_value.quantity := 4; END;", options, &catalog, names);
  if (!block.ok()) throw std::runtime_error(block.diagnostics.empty() ? "EDB block incomplete" : block.diagnostics.front().message);
  const auto row = std::find_if(block.model.symbols.begin(), block.model.symbols.end(),
                                [](const auto &symbol) { return symbol.name == "row_value"; });
  const auto handle = std::find_if(block.model.symbols.begin(), block.model.symbols.end(),
                                   [](const auto &symbol) { return symbol.name == "handle"; });
  CHECK(row != block.model.symbols.end() && row->oracleRecordType != 0);
  CHECK(handle != block.model.symbols.end() && handle->oracleRefCursorType != 0);
  CHECK(block.records.at(row->id)->columns.front().name == "quantity");
  CHECK(block.model.oracleRefCursorTypes.at(handle->oracleRefCursorType).resultRecord == row->oracleRecordType);
}

void compatibleProductFrontends() {
  for (const auto *product : {"dolt", "greatsql", "polardb-mysql", "selectdb",
                              "timescaledb", "turso", "cloudflare-d1", "rqlite"}) {
    const auto profile = parseDialectProfile(product);
    CHECK(profile && profile->extension != SqlExtension::None);
    CHECK(dialectProfileName(*profile) == product);
  }
  LanguageOptions language;
  language.extension = SqlExtension::Dolt;
  const std::string source = "SELECT a.id FROM orders AS OF 'release' AS a "
      "JOIN orders AS OF 'main' AS b ON a.id = b.id;";
  const auto snapshot = compile(Dialect::MySQL, source, language);
  success(*snapshot);
  const auto &query = snapshot->model.at(snapshot->model.roots.front() - 1);
  CHECK(query.tables.size() == 2);
  CHECK(query.tables[0].doltRevision && query.tables[1].doltRevision);
  const auto &left = *query.tables[0].doltRevision;
  const auto &right = *query.tables[1].doltRevision;
  CHECK(query.expressions.at(left.expression).value == "release" && !left.ignoredOnCte);
  CHECK(query.expressions.at(right.expression).value == "main" && !right.ignoredOnCte);
  CHECK(snapshot->source.slice(left.origin) == "AS OF 'release'");
  CHECK(!query.catalogChecked);
  CHECK(dumpModel(*snapshot).find("\"doltRevision\"") != std::string::npos);
  CHECK(!compile(Dialect::MySQL, source)->ok());

  const auto cte = compile(Dialect::MySQL,
      "WITH v AS (SELECT 1 AS id) SELECT id FROM v AS OF 'absent';", language);
  success(*cte);
  const auto &read = cte->model.at(cte->model.roots.front() - 1).tables.front();
  CHECK(read.query && read.doltRevision && read.doltRevision->ignoredOnCte);
  CHECK(read.definition && read.definition->columns.front().name == "id");

  language.extension = SqlExtension::TimescaleDb;
  const auto aggregate = compile(Dialect::PostgreSQL,
      "CREATE MATERIALIZED VIEW totals WITH (timescaledb.continuous, timescaledb.materialized_only = false) "
      "AS SELECT time_bucket(INTERVAL '1 hour', ts) AS bucket, SUM(value) FROM readings "
      "GROUP BY bucket WITH NO DATA;", language);
  success(*aggregate);
  const auto &root = aggregate->model.at(aggregate->model.roots.front() - 1);
  CHECK(root.ddl);
  const auto &view = *root.ddl;
  CHECK(view.withNoData && view.timescaleContinuousAggregate &&
        view.timescaleContinuousAggregate->materializedOnly == false);
  CHECK(dumpModel(*aggregate).find("\"timescaleContinuousAggregate\"") != std::string::npos);
  const auto bucket = compile(Dialect::PostgreSQL,
      "SELECT time_bucket(INTERVAL '1 hour', TIMESTAMPTZ '2026-01-01 01:30:00+00'), "
      "time_bucket(10::bigint, 27::integer);", language);
  success(*bucket);
  const auto bucketTime = bucket->model.types.get(projection(*bucket).sqlType);
  const auto bucketIndex = bucket->model.types.get(projection(*bucket, 1).sqlType);
  CHECK(bucketTime.family == TypeFamily::Timestamp && bucketTime.timeZone == TimeZoneKind::With);
  CHECK(bucketIndex.family == TypeFamily::Integer && bucketIndex.bits == 64);

  language.extension = SqlExtension::Turso;
  const auto vector = compile(Dialect::SQLite,
      "SELECT vector32('[1,0,0]'), vector_distance_cos(vector('[1,0,0]'), vector('[1,0,0]'));", language);
  success(*vector);
  CHECK(vector->model.types.get(projection(*vector).sqlType).family == TypeFamily::Binary);
  CHECK(vector->model.types.get(projection(*vector, 1).sqlType).family == TypeFamily::Floating);

  language.extension = SqlExtension::CloudflareD1;
  const auto d1 = compile(Dialect::SQLite, "SELECT ?2, '?3';", language);
  success(*d1);
  CHECK(d1->tokens.at(1).kind == TokenKind::Parameter && d1->tokens.at(1).value == "?2");
  CHECK(d1->tokens.at(3).kind == TokenKind::String);
  const auto named = compile(Dialect::SQLite, "SELECT :named;", language);
  CHECK(has(*named, DiagnosticCode::UnsupportedSyntax));
  CHECK(named->source.slice(named->diagnostics.front().range) == ":named");
}

void warehouseSqlFrontends() {
  const auto spark = compile(Dialect::SparkSql,
      "SELECT t.id FROM (SELECT 3 AS id) t DISTRIBUTE BY t.id SORT BY t.id DESC NULLS LAST;");
  success(*spark);
  const auto &query = spark->model.at(spark->model.roots.front() - 1);
  CHECK(query.ext().sparkPartitioning && query.orderBy.empty());
  const auto &partitioning = *query.ext().sparkPartitioning;
  CHECK(!partitioning.cluster && partitioning.keys.size() == 1 && partitioning.localOrder.size() == 1);
  CHECK(query.expressions.at(partitioning.keys.front()).binding);
  CHECK(partitioning.localOrder.front().descending && partitioning.localOrder.front().nulls == "LAST");
  CHECK(spark->source.slice(partitioning.origin) == "DISTRIBUTE BY t.id SORT BY t.id DESC NULLS LAST");
  CHECK(dumpModel(*spark).find("\"sparkPartitioning\"") != std::string::npos);
  const auto formatted = formatSql(Dialect::SparkSql, "select :threshold as minimum, :group as category;");
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find(":threshold") != std::string::npos);
  CHECK(formatted.sql.find(":group") != std::string::npos);
  const auto rebound = compile(Dialect::SparkSql, formatted.sql);
  success(*rebound);
  CHECK(projection(*rebound, 1).value == ":group");

  LanguageOptions options;
  options.extension = SqlExtension::BigQuery;
  const auto google = compile(Dialect::GoogleSql,
      "SELECT ['a', r'\\d+'], CAST(42 AS INT64), @minimum, [1,2.5] FROM `demo.analytics.events`;", options);
  success(*google);
  const auto &read = google->model.at(google->model.roots.front() - 1);
  CHECK((read.tables.front().name == std::vector<std::string>{"demo", "analytics", "events"}));
  const auto &array = projection(*google);
  CHECK(array.kind == ExprKind::ArrayConstructor && array.operands.size() == 2);
  CHECK(read.expressions.at(array.operands.back()).value == "\\d+");
  const auto &integer = google->model.types.get(projection(*google, 1).sqlType);
  CHECK(integer.family == TypeFamily::Integer && integer.bits == 64);
  CHECK(projection(*google, 2).kind == ExprKind::Parameter && projection(*google, 2).value == "@minimum");
  const auto &widened = google->model.types.get(projection(*google, 3).sqlType);
  CHECK(widened.family == TypeFamily::Floating && widened.bits == 64 && widened.arrayDimensions == 1);
  CHECK(google->source.slice(read.expressions.at(array.operands.back()).origin) == "r'\\d+'");

  const auto literals = compile(Dialect::GoogleSql,
      R"sql(SELECT '\xE9\U0001F600', b'\000' /* joined */ B'\377', r'\u00E9',
                   DATE '20\x32\x36' '-12-05', '\u0000';)sql", options);
  success(*literals);
  CHECK(projection(*literals, 0).value == "é😀");
  const auto &bytes = projection(*literals, 1);
  CHECK(bytes.kind == ExprKind::BinaryLiteral && bytes.value == "00FF");
  CHECK(literals->source.slice(bytes.origin) == R"sql(b'\000' /* joined */ B'\377')sql");
  const auto &bytesType = literals->model.types.get(bytes.sqlType);
  CHECK(bytesType.family == TypeFamily::Bytes && bytesType.length == 2 && bytesType.lengthUnit == LengthUnit::Bytes);
  CHECK(projection(*literals, 2).value == R"(\u00E9)");
  CHECK(projection(*literals, 3).value == "2026-12-05");
  CHECK(projection(*literals, 4).value == std::string(1, '\0'));

  const auto arrayConstructors = compile(Dialect::GoogleSql,
      "SELECT ARRAY<INT64>[], ARRAY<STRUCT<id INT64, label STRING>>[(1,'x')], "
      "STRUCT(1 AS id, 'x'), ARRAY(SELECT STRUCT(2 AS id));", options);
  success(*arrayConstructors);
  const auto &empty = arrayConstructors->model.types.get(projection(*arrayConstructors, 0).sqlType);
  CHECK(empty.family == TypeFamily::Integer && empty.bits == 64 && empty.arrayDimensions == 1);
  const auto &declared = projection(*arrayConstructors, 1);
  CHECK(declared.kind == ExprKind::ArrayConstructor && declared.castType);
  CHECK(arrayConstructors->source.slice(declared.origin) == "ARRAY<STRUCT<id INT64, label STRING>>[(1,'x')]");
  const auto &records = arrayConstructors->model.types.get(declared.sqlType);
  CHECK(records.arrayDimensions == 1 && records.structured);
  CHECK((records.structured->names == std::vector<std::string>{"id", "label"}));
  CHECK(records.structured->fields.at(0).family == TypeFamily::Integer);
  CHECK(records.structured->fields.at(1).family == TypeFamily::String);
  const auto &row = arrayConstructors->model.types.get(projection(*arrayConstructors, 2).sqlType);
  CHECK(row.structured && (row.structured->names == std::vector<std::string>{"id", ""}));
  const auto &subquery = arrayConstructors->model.types.get(projection(*arrayConstructors, 3).sqlType);
  CHECK(subquery.arrayDimensions == 1 && subquery.structured && subquery.structured->names.front() == "id");
  CHECK(dumpAST(*arrayConstructors).find("\"arrayType\":") != std::string::npos);
  CHECK(dumpModel(*arrayConstructors).find("\"arrayType\":") != std::string::npos);

  const auto integerLiterals = compile(Dialect::GoogleSql,
      "SELECT 0x5e2, - /* minimum */ 0x8000000000000000, 5e2;", options);
  success(*integerLiterals);
  const auto &hex = projection(*integerLiterals, 0);
  const auto &minimum = projection(*integerLiterals, 1);
  CHECK(hex.kind == ExprKind::Number && hex.value == "0x5e2");
  CHECK(minimum.kind == ExprKind::Number && minimum.value == "-0x8000000000000000");
  CHECK(integerLiterals->source.slice(minimum.origin) == "- /* minimum */ 0x8000000000000000");
  CHECK(integerLiterals->model.types.get(hex.sqlType).family == TypeFamily::Integer);
  CHECK(integerLiterals->model.types.get(minimum.sqlType).bits == 64);
  CHECK(integerLiterals->model.types.get(projection(*integerLiterals, 2).sqlType).family == TypeFamily::Floating);

  options.extension = SqlExtension::Spanner;
  const auto spanner = compile(Dialect::GoogleSql,
      "CREATE TABLE Accounts (id INT64, region STRING(12) NOT NULL) PRIMARY KEY (id DESC, region ASC); "
      "SELECT id, region FROM Accounts;", options);
  success(*spanner);
  const auto &ddl = *spanner->model.at(spanner->model.roots.at(0) - 1).ddl;
  CHECK(ddl.constraints.size() == 1);
  const auto &key = ddl.constraints.front();
  CHECK(key.kind == ConstraintKind::PrimaryKey && (key.columns == std::vector<std::string>{"id", "region"}));
  CHECK((key.spannerKeyDescending == std::vector<std::optional<bool>>{true, false}));
  CHECK(spanner->source.slice(key.origin) == "PRIMARY KEY (id DESC, region ASC)");
  CHECK(dumpAST(*spanner).find("\"spannerKeyDescending\":[true,false]") != std::string::npos);
  CHECK(dumpModel(*spanner).find("\"spannerKeyDescending\":[true,false]") != std::string::npos);
  const auto &readSpanner = spanner->model.at(spanner->model.roots.at(1) - 1);
  CHECK(readSpanner.tables.front().definition && readSpanner.projections.size() == 2);
  const auto &types = spanner->model.types;
  CHECK(types.get(readSpanner.expressions.at(readSpanner.projections[0].expression).sqlType).nullability == Nullability::Nullable);
  CHECK(types.get(readSpanner.expressions.at(readSpanner.projections[1].expression).sqlType).nullability == Nullability::NotNull);
}

void athenaExternalTables() {
  LanguageOptions options;
  options.extension = SqlExtension::Athena;
  const auto compiled = compile(Dialect::Trino, R"sql(
    CREATE EXTERNAL TABLE `_source` (
      amount FLOAT, payload BINARY, items MAP<STRING,ARRAY<STRUCT<label:STRING,quantity:INT>>>
    )
    PARTITIONED BY (region STRING)
    ROW FORMAT DELIMITED FIELDS TERMINATED BY '\001' ESCAPED BY '\\'
    STORED AS TEXTFILE LOCATION 's3://example/data/'
    TBLPROPERTIES ('classification'='tsv');
    SELECT amount, payload, items, region, 'b\t' AS pattern FROM "_source";
  )sql", options);
  success(*compiled);
  const auto &ddl = *compiled->model.at(compiled->model.roots.front() - 1).ddl;
  CHECK(ddl.athenaTable && ddl.definitions.size() == 4);
  const auto &table = *ddl.athenaTable;
  CHECK(table.external && table.dataColumns == 3 && table.partitions.size() == 1);
  CHECK(table.partitions.front().column == "region");
  CHECK(table.delimiters.size() == 2 && table.delimiters.front().value == std::string(1, '\1'));
  CHECK(table.delimiters.at(1).value == "\\");
  CHECK(table.storageFormat == "TEXTFILE" && table.tableProperties.at(0).key == "classification");
  CHECK(compiled->source.slice(table.locationOrigin) == "'s3://example/data/'");
  const auto &read = compiled->model.at(compiled->model.roots.at(1) - 1);
  const auto &columns = read.tables.at(0).definition->columns;
  CHECK(columns.size() == 4 && columns.at(3).name == "region");
  CHECK(columns.at(0).sqlType->family == TypeFamily::Floating && columns.at(0).sqlType->bits == 32);
  CHECK(valueCategory(*columns.at(1).sqlType) == ValueType::Binary);
  const auto &map = *columns.at(2).sqlType->structured;
  CHECK(map.kind == StructuredTypeKind::Map && map.fields.at(1).arrayDimensions == 1);
  CHECK((map.fields.at(1).structured->names == std::vector<std::string>{"label", "quantity"}));
  CHECK(read.expressions.at(read.projections.back().expression).value == "b\\t");
  CHECK(dumpAST(*compiled).find("\"athenaTable\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"athenaTable\":") != std::string::npos);
}

void auroraDsqlIndexesAndReads() {
  const auto profile = parseDialectProfile("aurora-dsql");
  CHECK(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::AuroraDsql);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  options.describeQueryOutput = true;
  const auto index = compile(profile->dialect,
      "CREATE UNIQUE INDEX ASYNC IF NOT EXISTS by_key ON app.jobs ((lower(label)) NULLS FIRST) "
      "INCLUDE (category) NULLS NOT DISTINCT WHERE enabled;", options);
  success(*index);
  const auto &ddl = index->model.at(index->model.roots.front() - 1).ddl;
  CHECK(ddl && ddl->auroraDsqlAsync && ddl->unique && ddl->ifNotExists);
  CHECK(index->source.slice(*ddl->auroraDsqlAsync) == "ASYNC");
  CHECK(ddl->keys.at(0).nulls == "FIRST" && ddl->postgresIndexNullsDistinct == false);
  CHECK(ddl->includeColumns == std::vector<std::string>{"category"});
  CHECK(index->queryOutput && index->queryOutput->columns.size() == 1);
  CHECK(index->queryOutput->columns.front().name == "job_id");
  CHECK(index->queryOutput->columns.front().type == ValueType::String);
  CHECK(dumpAST(*index).find("\"auroraDsqlAsync\":") != std::string::npos);
  CHECK(dumpModel(*index).find("\"auroraDsqlAsync\":") != std::string::npos);
  const auto read = compile(profile->dialect,
      "CREATE TABLE app.jobs (id INT PRIMARY KEY, state TEXT); "
      "SELECT j.id FROM app.jobs AS j FOR KEY SHARE OF j;", options);
  success(*read);
  const auto &query = read->model.at(read->model.roots.back() - 1);
  CHECK(query.rowLocks.size() == 1 && query.rowLocks.front().strength == RowLockStrength::KeyShare);
  CHECK(query.rowLocks.front().checkAtCommit);
  CHECK(query.rowLocks.front().targets == std::vector<std::vector<std::string>>{{"j"}});
  CHECK(dumpAST(*read).find("\"checkAtCommit\":true") != std::string::npos);
  CHECK(dumpModel(*read).find("\"checkAtCommit\":true") != std::string::npos);
}

void auroraDsqlColumnStorageAndFacets() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  const auto compiled = compile(Dialect::PostgreSQL, R"sql(
    CREATE TABLE app.jobs (id UUID STORAGE PLAIN, label TEXT STORAGE EXTERNAL, price NUMERIC);
    ALTER TABLE app.jobs ADD COLUMN discount DECIMAL;
    SELECT price, discount, CAST(9.5 AS NUMERIC) FROM app.jobs;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  const auto &table = *compiled->model.at(roots.front() - 1).ddl;
  const auto &storage = table.definitions.at(1).auroraDsqlStorage;
  CHECK(storage && storage->mode == AuroraDsqlStorageMode::External);
  CHECK(compiled->source.slice(storage->origin) == "STORAGE EXTERNAL");
  const auto &read = compiled->model.at(roots.back() - 1);
  const auto columnType = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(read.expressions.at(read.projections.at(i).expression).sqlType);
  };
  CHECK(columnType(0).precision == 18 && columnType(0).scale == 6);
  CHECK(columnType(1).precision == 18 && columnType(1).scale == 6);
  CHECK(!columnType(2).precision && !columnType(2).scale);
  CHECK(dumpAST(*compiled).find("\"auroraDsqlStorage\":{\"mode\":\"EXTERNAL\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"auroraDsqlStorage\":{\"mode\":\"EXTERNAL\"") != std::string::npos);
}

void auroraDsqlSequenceOptionsAndIdentity() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  const auto compiled = compile(Dialect::PostgreSQL, R"sql(
    CREATE TABLE app.jobs (
      id BIGINT GENERATED BY DEFAULT AS IDENTITY
        (SEQUENCE NAME app.job_ids CACHE 65536 START WITH 99 INCREMENT 2 NO CYCLE)
    );
    CREATE SEQUENCE app.batch_ids CACHE 1 AS BIGINT OWNED BY app.jobs.id;
    ALTER SEQUENCE app.batch_ids RESTART;
    SELECT id FROM app.jobs;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  const auto &ddl = *compiled->model.at(roots.front() - 1).ddl;
  const auto &column = ddl.definitions.front();
  CHECK(column.identity == IdentityKind::GeneratedByDefault);
  const auto &identity = column.auroraDsqlIdentity;
  CHECK(identity && (identity->identitySequenceName == std::vector<std::string>{"app", "job_ids"}));
  CHECK(identity->identityOptions.size() == 4 && column.identityStart && column.identityIncrement);
  const auto &table = compiled->model.at(roots.back() - 1).tables.front().definition;
  CHECK(table && table->columns.front().sqlType->nullability == Nullability::NotNull);
  const auto &sequence = *compiled->model.at(roots.at(1) - 1).ddl;
  CHECK(sequence.auroraDsqlSequence && sequence.auroraDsqlSequence->explicitBigint);
  CHECK((sequence.auroraDsqlSequence->ownedBy == std::vector<std::string>{"app", "jobs", "id"}));
  const auto &alter = *compiled->model.at(roots.at(2) - 1).ddl;
  CHECK((alter.sequenceOptions == SequenceOptions{{SequenceOptionKind::Restart, 0}}));
  CHECK(dumpAST(*compiled).find("\"auroraDsqlIdentity\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"auroraDsqlSequence\":") != std::string::npos);
}

void auroraDsqlConstraintValidationJobs() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  options.describeQueryOutput = true;
  ScriptContext session(Dialect::PostgreSQL, nullptr, {});
  const auto apply = [&](std::string sql) {
    auto changed = compile(Dialect::PostgreSQL, std::move(sql), options, &session);
    success(*changed);
    for (const auto root : changed->model.roots) CHECK(!session.observe(changed->model, root));
    return changed;
  };
  apply("CREATE TABLE app.jobs (id BIGINT, label TEXT);");
  const auto pending = apply("ALTER TABLE app.jobs ADD CONSTRAINT positive CHECK(id>0) NOT VALID;");
  const auto &created = pending->model.at(pending->model.roots.front() - 1).ddl->actions.front();
  CHECK(created.kind == AlterKind::AddConstraint && created.constraint && created.constraint->auroraDsql);
  CHECK(pending->source.slice(*created.constraint->auroraDsql->notValid) == "NOT VALID");
  const auto known = session.findTable({}, {"app", "jobs"});
  CHECK(known && known->auroraDsqlConstraintsComplete);
  CHECK(known->auroraDsqlConstraints && known->auroraDsqlConstraints->size() == 1);
  CHECK(known->auroraDsqlConstraints->front().validated == false);
  const auto async = apply("ALTER TABLE ASYNC ONLY app.jobs VALIDATE CONSTRAINT positive;");
  const auto &request = *async->model.at(async->model.roots.front() - 1).ddl;
  CHECK(request.auroraDsqlAsync && request.postgresAlterScope == PgAlterTableScope::Only);
  CHECK(request.actions.front().kind == AlterKind::ValidateConstraint);
  CHECK(request.actions.front().name == "positive");
  CHECK(async->queryOutput && async->queryOutput->columns.front().name == "job_id");
  const auto submitted = session.findTable({}, {"app", "jobs"});
  CHECK(submitted && !submitted->auroraDsqlConstraints->front().validated);
  CHECK(dumpAST(*pending).find("\"notValid\":") != std::string::npos);
  CHECK(dumpModel(*async).find("\"auroraDsqlAsync\":") != std::string::npos);
}

void auroraDsqlTransactionState() {
  LanguageOptions options;
  options.extension = SqlExtension::AuroraDsql;
  const auto read = compile(Dialect::PostgreSQL,
      "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY; SET CONSTRAINTS app.known, other_key IMMEDIATE; COMMIT;",
      options);
  success(*read);
  const auto &roots = read->model.roots;
  const auto &begin = *read->model.at(roots.front() - 1).transaction;
  CHECK(begin.snapshotAtBegin && begin.isolation == TransactionIsolation::RepeatableRead);
  const auto &setting = *read->model.at(roots.at(1) - 1).transaction;
  CHECK(setting.action == TransactionAction::SetConstraintTiming && setting.constraintsDeferred == false);
  CHECK((setting.constraintNames == std::vector<std::vector<std::string>>{{"app", "known"}, {"other_key"}}));
  CHECK(dumpAST(*read).find("\"snapshotAtBegin\":true") != std::string::npos);
  CHECK(dumpModel(*read).find("\"constraintMode\":\"immediate\"") != std::string::npos);

  ScriptContext session(Dialect::PostgreSQL, nullptr, {});
  const auto submit = [&](std::string sql) {
    const auto parsed = compile(Dialect::PostgreSQL, std::move(sql), options);
    success(*parsed);
    return session.observe(parsed->model, parsed->model.roots.front());
  };
  CHECK(!submit("BEGIN;"));
  CHECK(!submit("CREATE TABLE app.rollback_test(id INT);"));
  const auto rejected = submit("INSERT INTO app.rollback_test VALUES (1);");
  CHECK(rejected && rejected->code == DiagnosticCode::InvalidQueryShape);
  CHECK(!submit("COMMIT;"));
  CHECK(!session.findTable({}, {"app", "rollback_test"}));
  CHECK(!submit("BEGIN;"));
  CHECK(!submit("CREATE TABLE app.committed(id INT);"));
  CHECK(!submit("COMMIT;"));
  CHECK(session.findTable({}, {"app", "committed"}));
}

void couchbaseSqlJsonAndProjection() {
  const auto profile = parseDialectProfile("couchbase");
  CHECK(profile && profile->dialect == Dialect::CouchbaseSql && analysisOnlyProfile(*profile));
  CHECK(parseDialectProfile("n1ql") == profile && parseDialectProfile("couchbase-sql++") == profile);
  const auto result = compile(profile->dialect, R"sql(
    SELECT DISTINCT VALUE {
      "item": [{"field": 1}, MISSING][0].field,
      "absent": MISSING IS NOT NULL,
      "head": [1,2,3][:2],
      "label": '\u4e2d\uD83D\uDE80'
    } OFFSET 0 LIMIT 4;
  )sql");
  success(*result);
  const auto &query = result->model.at(result->model.roots.front() - 1);
  CHECK(query.ext().couchbaseProjection == CouchbaseProjectionMode::Value && query.distinct);
  CHECK(query.limit && query.offset);
  const auto &object = query.expressions.at(query.projections.front().expression);
  CHECK(object.kind == ExprKind::CouchbaseObject && object.operands.size() == 8);
  const auto &field = query.expressions.at(object.operands.at(1));
  CHECK(field.kind == ExprKind::CouchbaseField && field.name == std::vector<std::string>{"field"});
  const auto &missingTest = query.expressions.at(object.operands.at(3));
  CHECK(missingTest.kind == ExprKind::CouchbasePresenceTest && missingTest.value == "IS NOT NULL");
  const auto &missing = query.expressions.at(missingTest.operands.front());
  CHECK(missing.kind == ExprKind::CouchbaseMissing && result->model.types.get(missing.sqlType).flavor == "missing");
  const auto &slice = query.expressions.at(object.operands.at(5));
  CHECK(slice.kind == ExprKind::CouchbaseSlice && slice.value == "[:end]" && slice.operands.size() == 2);
  const auto &literal = query.expressions.at(object.operands.at(7));
  CHECK(literal.value == "中🚀");
  CHECK(dumpAST(*result).find("\"couchbaseProjection\":\"value\"") != std::string::npos);
  CHECK(dumpModel(*result).find("\"couchbaseProjection\":\"value\"") != std::string::npos);
}

void couchbaseSqlDocumentScope() {
  MemoryCatalog catalog;
  catalog.tables.push_back({"probe", "catalog", "products", {{"Name", ValueType::String}}});
  const auto compiled = compile(Dialect::CouchbaseSql, R"sql(
    SELECT p.Name, p.absent, part.sku
    FROM default:`probe`.`catalog`.products p USE KEYS ["p1"]
    LEFT OUTER FLATTEN p.parts AS part;
  )sql", {}, &catalog);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.tables.size() == 2);
  const auto &keyspace = query.tables.front();
  CHECK(keyspace.couchbaseSource && keyspace.couchbaseSource->keys && keyspace.couchbaseSource->nameSpace == "default");
  CHECK(keyspace.definition && !keyspace.definition->complete);
  const auto &unnest = *query.tables.back().couchbaseSource;
  CHECK(unnest.kind == CouchbaseSourceKind::Unnest && unnest.flatten && unnest.expression);
  CHECK(query.relations.back().join == JoinKind::Left && query.relations.back().implicitLateral);
  const auto expression = [&](std::size_t index) -> const ModelExpression & {
    return query.expressions.at(query.projections.at(index).expression);
  };
  CHECK(expression(0).binding && expression(0).binding->table == 0 && expression(0).type == ValueType::String);
  CHECK(!expression(1).binding && expression(1).dialectOrEmpty().couchbaseName && expression(1).dialectOrEmpty().couchbaseName->firstField == 1);
  CHECK(expression(2).dialectOrEmpty().couchbaseName && expression(2).dialectOrEmpty().couchbaseName->firstField == 1 &&
        expression(2).dialectOrEmpty().couchbaseName->index == 1);
  const auto relative = compile(Dialect::CouchbaseSql,
      "SELECT RAW P.Name FROM `probe`.`catalog`.products p;", {}, &catalog);
  success(*relative);
  const auto &single = relative->model.at(relative->model.roots.front() - 1);
  const auto &field = single.expressions.at(single.projections.front().expression);
  CHECK(field.dialectOrEmpty().couchbaseName && field.dialectOrEmpty().couchbaseName->firstField == 0 && !field.binding);
  CHECK(dumpAST(*compiled).find("\"couchbaseSource\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"couchbaseFieldBinding\":") != std::string::npos);
}

void couchbaseSqlGroupingScope() {
  const auto lexical = compile(Dialect::CouchbaseSql, R"sql(
    SELECT RAW (SELECT base AS b, tax AS t)
    LET base=1, tax=base+2;
  )sql");
  success(*lexical);
  const auto &root = lexical->model.at(lexical->model.roots.front() - 1);
  CHECK(root.ext().couchbaseBindings.size() == 2);
  CHECK(root.ext().couchbaseBindings[0].kind == CouchbaseBindingKind::Let);
  CHECK(lexical->source.slice(root.ext().couchbaseBindings[0].origin) == "base=1");
  const auto &projection = root.expressions.at(root.projections.front().expression);
  CHECK(projection.query);
  CHECK(lexical->model.types.get(projection.sqlType).flavor == "json-array");
  const auto &nested = lexical->model.at(projection.query - 1);
  const auto &base = nested.expressions.at(nested.projections.front().expression);
  CHECK(base.dialectOrEmpty().couchbaseName && base.dialectOrEmpty().couchbaseName->kind == CouchbaseNameBinding::Kind::Variable);
  CHECK(base.dialectOrEmpty().couchbaseName->scope == root.id && base.dialectOrEmpty().couchbaseName->index == 0);
  CHECK(lexical->model.types.get(base.sqlType).family == TypeFamily::Integer);
  CHECK(dumpAST(*lexical).find("\"couchbaseBindings\":") != std::string::npos);
  CHECK(dumpModel(*lexical).find("\"couchbaseVariableBinding\":") != std::string::npos);

  const auto grouped = compile(Dialect::CouchbaseSql, R"sql(
    SELECT key_number, row_group, count_rows FROM [1,2] AS n
    WHERE count_rows IS MISSING
    GROUP BY n AS key_number GROUP AS row_group
    LETTING count_rows=COUNT(*) HAVING count_rows>0 ORDER BY 99;
  )sql");
  success(*grouped);
  const auto &query = grouped->model.at(grouped->model.roots.front() - 1);
  CHECK(query.ext().couchbaseBindings.size() == 3);
  CHECK(query.ext().couchbaseBindings[0].kind == CouchbaseBindingKind::GroupKey);
  CHECK(query.ext().couchbaseBindings[0].value == query.groupBy.at(0));
  CHECK(query.ext().couchbaseBindings[1].kind == CouchbaseBindingKind::GroupRows);
  CHECK(query.ext().couchbaseBindings[2].kind == CouchbaseBindingKind::Letting);
  const auto &where = query.expressions.at(query.expressions.at(query.where).operands.front());
  CHECK(where.dialectOrEmpty().couchbaseName && where.dialectOrEmpty().couchbaseName->kind == CouchbaseNameBinding::Kind::Document);
  CHECK(where.dialectOrEmpty().couchbaseName->firstField == 0);
  const auto &rows = query.expressions.at(query.projections.at(1).expression);
  CHECK(grouped->model.types.get(rows.sqlType).arrayDimensions == 1);
  CHECK(!query.expressions.at(query.orderBy.front().expression).outputColumn);
}

void couchbaseDocumentInserts() {
  const auto compiled = compile(Dialect::CouchbaseSql, R"sql(
    UPSERT INTO default:`bucket`.`scope`.documents d (PRIMARY KEY docid, VALUE payload, OPTIONS opt)
    SELECT "s-1" AS docid, {"n":1} AS payload, {"expiration":0} AS opt
    RETURNING RAW d.n;
  )sql");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.kind == StatementKind::Insert && query.insertSource == InsertSource::Query);
  CHECK(query.ext().couchbaseInsert && query.ext().couchbaseInsert->upsert && query.ext().couchbaseInsert->primaryKeyword);
  CHECK(query.target && query.target->couchbaseSource &&
        query.target->couchbaseSource->nameSpace == "default");
  CHECK(query.returning.size() == 1 && query.ext().couchbaseReturning == CouchbaseProjectionMode::Raw);
  const auto &command = *query.ext().couchbaseInsert;
  CHECK(command.key && command.value && command.options);
  const auto &key = query.expressions.at(command.key);
  CHECK(key.binding && key.binding->scope == query.id);
  CHECK(query.tables.at(key.binding->table).query == query.source);
  CHECK(compiled->model.types.get(key.sqlType).family == TypeFamily::String);
  const auto &readBack = query.expressions.at(query.returning.front().expression);
  CHECK(readBack.dialectOrEmpty().couchbaseName && readBack.dialectOrEmpty().couchbaseName->index == query.targetTable);
  CHECK(dumpAST(*compiled).find("\"couchbaseInsert\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"couchbaseReturning\":\"raw\"") != std::string::npos);
}

void couchbaseDocumentUpdates() {
  const auto compiled = compile(Dialect::CouchbaseSql, R"sql(
    UPDATE default:`bucket`.`scope`.documents d USE PRIMARY KEYS ["d-1"]
    SET part.note=position FOR position:item IN d.items FOR part WITHIN item.children WHEN part.valid END
    UNSET d.old_field
    WHERE part IS MISSING RETURNING RAW part;
  )sql");
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.kind == StatementKind::Update && query.target && query.target->couchbaseSource);
  CHECK(query.target->couchbaseSource->keys && query.target->couchbaseSource->primaryKeysKeyword);
  CHECK(query.ext().couchbaseUpdates.size() == 2);
  const auto &set = query.ext().couchbaseUpdates.front();
  CHECK(set.kind == CouchbaseUpdateKind::Set && set.iterators.size() == 2 && set.when);
  CHECK(set.iterators[0].position && set.iterators[1].within && set.iterators[1].startsGroup);
  const auto &secondInput = query.expressions.at(set.iterators[1].input);
  CHECK(secondInput.dialectOrEmpty().couchbaseName && secondInput.dialectOrEmpty().couchbaseName->index == set.iterators[0].item);
  const auto &position = query.expressions.at(set.value);
  CHECK(position.dialectOrEmpty().couchbaseName && position.dialectOrEmpty().couchbaseName->kind == CouchbaseNameBinding::Kind::Variable &&
        position.dialectOrEmpty().couchbaseName->index == *set.iterators[0].position);
  CHECK(query.ext().couchbaseUpdates.back().kind == CouchbaseUpdateKind::Unset);
  const auto &returned = query.expressions.at(query.returning.front().expression);
  CHECK(returned.dialectOrEmpty().couchbaseName && returned.dialectOrEmpty().couchbaseName->kind == CouchbaseNameBinding::Kind::Document);
  CHECK(dumpAST(*compiled).find("\"iterationPosition\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"iterators\":[") != std::string::npos);
}

void couchbaseCollectionCatalog() {
  const auto dialect = Dialect::CouchbaseSql;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "testing", "old_doc", {{"sku", ValueType::Integer}}});
  catalog.tables.push_back({"other_app", "testing", "old_doc", {{"sku", ValueType::Integer}}});
  const NameResolutionContext context{"app", "testing", dialect};
  const auto compiled = compile(dialect, R"sql(
    DROP SCOPE app.testing IF EXISTS;
    CREATE SCOPE IF NOT EXISTS app.testing;
    CREATE COLLECTION new_docs WITH {"maxTTL":0};
    SELECT RAW d.new_field FROM app.testing.new_docs AS d;
    SELECT RAW d.sku FROM other_app.testing.old_doc AS d;
  )sql", {}, &catalog, context);
  success(*compiled);
  const auto &scope = *compiled->model.at(compiled->model.roots.at(1) - 1).ddl;
  CHECK(scope.couchbaseNamespace->object == CouchbaseNamespaceObject::Scope);
  CHECK(scope.couchbaseNamespace->guard == CouchbaseExistencePlacement::Prefix);
  CHECK(compiled->source.slice(scope.couchbaseNamespace->nameOrigin) == "app.testing");
  const auto &collection = *compiled->model.at(compiled->model.roots.at(2) - 1).ddl;
  CHECK(collection.couchbaseNamespace->options);
  CHECK(compiled->model.at(compiled->model.roots.at(2) - 1).transactionEffect == TransactionEffect::ForbiddenInTransaction);
  const auto &read = compiled->model.at(compiled->model.roots.at(3) - 1);
  CHECK(read.tables.at(0).definition && !read.tables.at(0).definition->arityKnown);
  CHECK(dumpAST(*compiled).find("\"couchbaseNamespace\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"existenceGuard\":\"prefix\"") != std::string::npos);

  const auto stale = compile(dialect, R"sql(
    DROP SCOPE app.testing IF EXISTS;
    CREATE SCOPE app.testing;
    SELECT RAW sku FROM app.testing.old_doc;
  )sql", {}, &catalog, context);
  CHECK(has(*stale, DiagnosticCode::UnknownTable));
  const auto duplicate = compile(dialect,
      "CREATE COLLECTION app.testing.new_docs; CREATE COLLECTION app.testing.new_docs;");
  CHECK(has(*duplicate, DiagnosticCode::InvalidQueryShape));
  const auto dropped = compile(dialect,
      "DROP COLLECTION app.testing.old_doc IF EXISTS; SELECT RAW d.sku FROM app.testing.old_doc d;");
  CHECK(has(*dropped, DiagnosticCode::UnknownTable));
  LanguageOptions older;
  older.nativeProductVersion = parseEngineVersion("7.2");
  CHECK(has(*compile(dialect,
      "CREATE COLLECTION app.testing.new_docs WITH {\"maxTTL\":0};", older), DiagnosticCode::UnsupportedVersion));
}

void couchbaseIndexCatalog() {
  const auto dialect = Dialect::CouchbaseSql;
  const auto compiled = compile(dialect, R"sql(
    CREATE SCOPE app.test_space;
    CREATE COLLECTION app.test_space.items;
    CREATE COLLECTION app.test_space.other_items;
    CREATE INDEX shared_idx IF NOT EXISTS ON default:app.test_space.items
      (items.price DESC INCLUDE MISSING) PARTITION BY HASH(META().id)
      WHERE price>0 USING GSI WITH {"defer_build":true};
    CREATE INDEX shared_idx ON app.test_space.other_items (price);
    BUILD INDEX ON app.test_space.items (["shared_idx"], shared_idx) USING GSI;
    DROP INDEX shared_idx ON app.test_space.items;
    DROP COLLECTION app.test_space.items;
    CREATE COLLECTION app.test_space.items;
    CREATE INDEX shared_idx ON app.test_space.items (price);
    SELECT RAW p.price FROM app.test_space.items p USE INDEX (shared_idx, USING FTS) WHERE p.price>1;
  )sql");
  success(*compiled);
  const auto &create = compiled->model.at(compiled->model.roots.at(3) - 1);
  CHECK(create.ddl && create.ddl->couchbaseIndex);
  const auto &index = *create.ddl->couchbaseIndex;
  CHECK(index.action == CouchbaseIndexAction::Create && index.nameSpace == "default");
  CHECK(index.includeMissing.size() == 1 && index.includeMissing.front().first == 0 && index.options);
  CHECK(index.hashPartitionKeys.size() == 1 && create.ddl->predicate);
  CHECK(create.ddl->keys.front().descending);
  const auto &key = create.expressions.at(create.ddl->keys.front().expression);
  CHECK(key.dialectOrEmpty().couchbaseName && key.dialectOrEmpty().couchbaseName->kind == CouchbaseNameBinding::Kind::Document);
  const auto &build = compiled->model.at(compiled->model.roots.at(5) - 1).ddl->couchbaseIndex;
  CHECK(build->build.size() == 2 && std::holds_alternative<ExprId>(build->build.front().value));
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto &hints = *query.tables.at(0).couchbaseSource->indexes;
  CHECK(hints[0].name == "shared_idx" && !hints[1].name && hints[1].engine == CouchbaseIndexEngine::Fts);
  CHECK(dumpAST(*compiled).find("\"hashPartitionKeys\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"useIndexes\":") != std::string::npos);
  const auto stale = compile(dialect,
      "DROP INDEX old_idx IF EXISTS ON app.test_space.items; "
      "BUILD INDEX ON app.test_space.items (old_idx);");
  CHECK(has(*stale, DiagnosticCode::InvalidQueryShape));
}

void vitessRoutingAndBindParameters() {
  const auto profile = parseDialectProfile("vitess");
  CHECK(profile && profile->dialect == Dialect::MySQL && profile->extension == SqlExtension::Vitess);
  CHECK(parseDialectProfile("vtgate") == profile && analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"commerce", "commerce", "records",
                            {{"record_id", ValueType::Integer}, {"label", ValueType::String}}});
  const auto source = R"sql(
    USE `commerce:80-@replica|west-az.1-42`;
    SELECT record_id, :label.value, :1 FROM records WHERE record_id IN ::ids;
    USE `commerce[AB-cd]@primary`;
    INSERT INTO records(record_id,label) VALUES ::rows;
  )sql";
  const auto compiled = compile(profile->dialect, source, options, &catalog);
  success(*compiled);
  const auto &route = compiled->model.at(compiled->model.roots.at(0) - 1);
  CHECK(route.ext().vitessTarget && route.ext().vitessTarget->destination == VitessDestination::Shard);
  CHECK(route.ext().vitessTarget->shard == "80-" && route.ext().vitessTarget->tablet == VitessTablet::Replica);
  CHECK(route.ext().vitessTarget->tabletCell == "west-az.1" && route.ext().vitessTarget->tabletUid == 42);
  const auto &select = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(select.context.vitessTarget == route.ext().vitessTarget && select.context.database == "commerce");
  const auto &column = select.expressions.at(select.projections.at(0).expression);
  const auto &parameter = select.expressions.at(select.projections.at(1).expression);
  const auto &offset = select.expressions.at(select.projections.at(2).expression);
  CHECK(column.binding && parameter.kind == ExprKind::Parameter && parameter.value == ":label.value");
  CHECK(offset.kind == ExprKind::VitessOffset && offset.value == "1");
  const auto &predicate = select.expressions.at(select.where);
  CHECK(predicate.kind == ExprKind::In && select.expressions.at(predicate.operands.back()).value == "::ids");
  const auto &insert = compiled->model.at(compiled->model.roots.at(3) - 1);
  CHECK(insert.ext().vitessRows && insert.rows.empty() && insert.insertSource == InsertSource::Values);
  CHECK(insert.expressions.at(insert.ext().vitessRows).value == "::rows");
  CHECK(insert.context.vitessTarget->destination == VitessDestination::KeyRange);
  CHECK(insert.context.vitessTarget->low == "ab" && insert.context.vitessTarget->high == "cd");
  CHECK(dumpAST(*compiled).find("\"vitessRows\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"vitessSessionTarget\":") != std::string::npos);

  const auto transaction = compile(profile->dialect,
      "USE commerce; BEGIN; USE `commerce:0@replica|zone1-100`; ROLLBACK; SELECT 1;", options);
  CHECK(transaction->syntaxValid && has(*transaction, DiagnosticCode::InvalidQueryShape));
  CHECK(transaction->model.at(transaction->model.roots.back() - 1).context.vitessTarget->written == "commerce");
  const auto wrongRoute = compile(profile->dialect,
      "USE `commerce@rdonly`; DELETE FROM records WHERE record_id=1;", options);
  CHECK(wrongRoute->syntaxValid && has(*wrongRoute, DiagnosticCode::InvalidQueryShape));
  const auto conflictingBind = compile(profile->dialect,
      "SELECT :id, (SELECT 1 WHERE 1 IN ::id);", options);
  CHECK(conflictingBind->syntaxValid && has(*conflictingBind, DiagnosticCode::InvalidQueryShape));
  success(*compile(profile->dialect, "SELECT :id; SELECT 1 WHERE 1 IN ::id;", options));
  CHECK(!compile(Dialect::MySQL, "SELECT 1 WHERE 1 IN ::ids;")->ok());
}

void vitessVSchemaLifecycle() {
  const auto profile = *parseDialectProfile("vitess");
  LanguageOptions options;
  options.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"commerce", "commerce", "records",
                            {{"tenant_id", ValueType::Integer}, {"name", ValueType::String}}});
  const auto source = R"sql(
    USE commerce;
    ALTER VSCHEMA CREATE VINDEX search_by_tenant USING xxhash WITH threshold=2, source=product.keys;
    ALTER VSCHEMA ON records ADD VINDEX search_by_tenant (TENANT_ID);
    ALTER VSCHEMA ADD SEQUENCE product.id_seq;
    ALTER VSCHEMA ON records ADD AUTO_INCREMENT tenant_id USING product.id_seq;
  )sql";
  const auto compiled = compile(profile.dialect, source, options, &catalog);
  success(*compiled);
  const auto &index = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(index.ext().vitessVSchema && index.ext().vitessVSchema->action == VitessVSchemaAction::CreateVindex);
  CHECK(index.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(index.context.database == "commerce" && index.ext().vitessVSchema->indexType == "xxhash");
  CHECK(index.ext().vitessVSchema->parameters.size() == 2);
  CHECK(index.ext().vitessVSchema->parameters.at(0).kind == VitessVindexValueKind::Integer);
  const auto &identifier = index.ext().vitessVSchema->parameters.at(1);
  CHECK(identifier.kind == VitessVindexValueKind::Identifier);
  CHECK(identifier.identifier == (std::vector<std::string>{"product", "keys"}));
  CHECK(compiled->source.slice(identifier.origin) == "source=product.keys");
  const auto &mapping = compiled->model.at(compiled->model.roots.at(4) - 1);
  CHECK(mapping.ext().vitessVSchema->sequence == (std::vector<std::string>{"product", "id_seq"}));
  CHECK(dumpAST(*compiled).find("\"vitessVSchema\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"action\":\"add-auto-increment\"") != std::string::npos);

  const auto missingColumn = compile(profile.dialect,
      "USE commerce; ALTER VSCHEMA ON records ADD VINDEX old_index (typo);", options, &catalog);
  CHECK(missingColumn->syntaxValid && has(*missingColumn, DiagnosticCode::UnknownColumn));
  CHECK(missingColumn->source.slice(missingColumn->diagnostics.front().range) == "typo");
  success(*compile(profile.dialect,
      "USE commerce; ALTER VSCHEMA ON future_table ADD VINDEX provisioned_index (tenant_id);", options, &catalog));
  const auto mismatch = compile(profile.dialect, R"sql(
    USE commerce;
    ALTER VSCHEMA CREATE VINDEX route_key USING xxhash;
    USE product;
    ALTER VSCHEMA CREATE VINDEX route_key USING numeric;
    USE commerce;
    ALTER VSCHEMA ON records ADD VINDEX route_key (tenant_id) USING numeric;
    ALTER VSCHEMA ON records ADD VINDEX route_key (tenant_id) USING xxhash;
  )sql", options, &catalog);
  CHECK(mismatch->syntaxValid && mismatch->diagnostics.size() == 1);
  CHECK(has(*mismatch, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::MySQL, "ALTER VSCHEMA ADD TABLE commerce.records;")->ok());
}

void vitessInspectionAndExplain() {
  const auto profile = *parseDialectProfile("vitess");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto source = R"sql(
    USE commerce;
    SHOW VSCHEMA VINDEXES ON commerce.orders;
    SHOW VITESS_TABLETS WHERE intentionally_unresolved='PRIMARY';
    SHOW VITESS_MIGRATIONS FROM commerce WHERE MIGRATION_STATUS='ready' AND rows_copied>10;
    VEXPLAIN KEYS DELETE FROM orders WHERE id=1;
    VEXPLAIN /*vt+ EXECUTE_DML_QUERIES */ QUERIES DELETE FROM orders WHERE id=1;
    VEXPLAIN TRACE DELETE FROM orders WHERE id=1;
  )sql";
  const auto compiled = compile(profile.dialect, source, options);
  success(*compiled);
  const auto query = [&](std::size_t root) -> const ModelStatement & {
    return compiled->model.at(compiled->model.roots.at(root) - 1);
  };
  const auto &vindexes = query(1);
  CHECK(vindexes.ext().vitessShow && vindexes.ext().vitessShow->kind == VitessShowKind::VSchemaVindexes);
  CHECK(vindexes.ext().vitessShow->table == (std::vector<std::string>{"commerce", "orders"}));
  CHECK(vindexes.tables.front().definition->columns.front().name == "Columns");
  const auto &tablets = query(2);
  CHECK(tablets.ext().vitessShow->filterIgnored && tablets.ext().vitessShow->filter && !tablets.where);
  const auto &migration = query(3);
  CHECK(migration.ext().vitessShow->route->keyspace == "commerce");
  CHECK(migration.where && migration.ext().vitessShow->filter == migration.where);
  CHECK(std::count_if(migration.expressions.begin(), migration.expressions.end(),
      [](const auto &expression) { return expression.kind == ExprKind::Name && expression.binding; }) == 2);
  const auto &keys = query(4);
  CHECK(keys.ext().vitessExplain && keys.ext().vitessExplain->mode == VitessExplainMode::Keys && !keys.ext().vitessExplain->executes());
  CHECK(keys.tables.front().definition->columns.front().name == "ColumnUsage");
  CHECK(compiled->model.at(keys.source - 1).kind == StatementKind::Delete);
  const auto &queries = query(5);
  CHECK(queries.ext().vitessExplain->allowDml && queries.ext().vitessExplain->executes());
  CHECK(queries.transactionEffect == TransactionEffect::Dynamic);
  CHECK(queries.tables.front().definition->columns.size() == 4);
  CHECK(compiled->source.slice(*queries.ext().vitessExplain->executeDmlDirective) == "/*vt+ EXECUTE_DML_QUERIES */");
  CHECK(query(6).ext().vitessExplain->executes() && !query(6).ext().vitessExplain->allowDml);
  CHECK(dumpModel(*compiled).find("\"filterIgnored\":true") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"mode\":\"QUERIES\"") != std::string::npos);
  CHECK(!compile(Dialect::MySQL, "VEXPLAIN PLAN SELECT 1;")->ok());
}

void vitessSequenceAllocation() {
  const auto profile = *parseDialectProfile("vitess");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto sql = R"sql(
    ALTER VSCHEMA ADD SEQUENCE product.orders_seq;
    SELECT SQL_NO_CACHE NEXT :batch.count VALUES FOR product.orders_seq;
    VEXPLAIN PLAN SELECT NEXT VALUE FROM product.orders_seq;
    VEXPLAIN QUERIES SELECT NEXT 2 VALUES FROM product.orders_seq;
  )sql";
  const auto compiled = compile(profile.dialect, sql, options);
  success(*compiled);
  const auto &read = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(read.ext().vitessSequence && read.ext().vitessSequence->cache == VitessSequenceCache::NoCache);
  CHECK(read.ext().vitessSequence->forSpelling && !read.ext().vitessSequence->implicitCount);
  CHECK(read.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  const auto &count = read.expressions.at(read.ext().vitessSequence->count);
  CHECK(count.kind == ExprKind::Parameter && count.value == ":batch.count");
  const auto &countType = compiled->model.types.get(count.sqlType);
  CHECK(countType.family == TypeFamily::Integer && countType.bits == 64 && countType.unsignedInteger == false);
  const auto &nextval = read.expressions.at(read.projections.front().expression);
  CHECK(nextval.kind == ExprKind::VitessSequenceValue && nextval.operands.front() == read.ext().vitessSequence->count);
  CHECK(compiled->source.slice(nextval.origin) == "NEXT :batch.count VALUES");
  const auto &plan = compiled->model.at(compiled->model.roots.at(2) - 1);
  CHECK(!plan.ext().vitessExplain->executes() && plan.transactionEffect == TransactionEffect::PreservesTransaction);
  CHECK(compiled->model.at(plan.source - 1).ext().vitessSequence->implicitCount);
  const auto &observed = compiled->model.at(compiled->model.roots.back() - 1);
  CHECK(observed.ext().vitessExplain->executes() && observed.transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(dumpModel(*compiled).find("\"kind\":\"vitessSequenceValue\"") != std::string::npos);
  const auto wrongTable = compile(profile.dialect,
      "ALTER VSCHEMA ADD TABLE product.items; VEXPLAIN PLAN SELECT NEXT VALUE FROM product.items;", options);
  CHECK(wrongTable->syntaxValid && has(*wrongTable, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::MySQL, "SELECT NEXT VALUE FROM product.orders_seq;")->ok());
}

void db2iSystemAndSqlNames() {
  const auto profile = *parseDialectProfile("db2i");
  const auto system = *parseDialectProfile("db2i-system");
  CHECK(profile.dialect == Dialect::Db2 && profile.extension == SqlExtension::Db2ForI);
  CHECK(system.dialect == Dialect::Db2 && system.extension == SqlExtension::Db2ForISystem);
  CHECK(parseDialectProfile("ibmi") == profile && analysisOnlyProfile(system));
  LanguageOptions options;
  options.extension = system.extension;
  const auto sql = R"sql(
    CREATE TABLE APP/ORDER_ACTIVITY_HISTORY FOR SYSTEM NAME @ORDHIST (
      CUSTOMER_IDENTIFIER FOR COLUMN CUST_ID BIGINT NOT NULL,
      ORDER_TOTAL FOR COLUMN TOTAL DECIMAL(12, 2)
    ) RCDFMT "ORDERFMT" NOT VOLATILE;
    SELECT x.CUSTOMER_IDENTIFIER, x.CUST_ID, TOTAL / 2 FROM APP/@ORDHIST AS x;
    SELECT ORDER_TOTAL FROM APP/ORDER_ACTIVITY_HISTORY;
  )sql";
  const auto compiled = compile(system.dialect, sql, options);
  success(*compiled);
  const auto &ddl = *compiled->model.at(compiled->model.roots.front() - 1).ddl;
  CHECK(ddl.db2iObject && ddl.db2iObject->systemName->name == "@ORDHIST");
  CHECK(ddl.db2iObject->recordFormat->name == "ORDERFMT");
  CHECK(ddl.db2iObject->recordFormat->delimited && ddl.db2iObject->volatileTable == false);
  CHECK(compiled->source.slice(ddl.db2iObject->recordFormat->origin) == "\"ORDERFMT\"");
  CHECK(ddl.definitions.front().db2iSystemColumn->name == "CUST_ID");
  const auto &query = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(query.tables.front().name == (std::vector<std::string>{"APP", "@ORDHIST"}));
  CHECK(query.tables.front().definition->name == "ORDER_ACTIVITY_HISTORY");
  const auto &longName = query.expressions.at(query.projections.at(0).expression);
  const auto &physicalName = query.expressions.at(query.projections.at(1).expression);
  CHECK(longName.binding && physicalName.binding && longName.binding->column == physicalName.binding->column);
  CHECK(query.expressions.at(query.projections.at(2).expression).value == "/");
  CHECK(dumpAST(*compiled).find("\"db2iSystemColumn\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"recordFormat\":") != std::string::npos);
  options.extension = profile.extension;
  CHECK(!compile(profile.dialect, "SELECT ID FROM APP/ORDERS;", options)->ok());
  CHECK(!compile(Dialect::Db2,
      "CREATE TABLE APP.ORDER_ACTIVITY_HISTORY FOR SYSTEM NAME ORDHIST (ID INT);")->ok());
}

void db2iRecordNumbersAndLibraryList() {
  const auto profile = *parseDialectProfile("db2i-system");
  LanguageOptions options;
  options.extension = profile.extension;
  NameResolutionContext context;
  context.database = "IBMIRDB";
  context.db2iLibraryList = std::make_shared<const std::vector<std::string>>(
      std::vector<std::string>{"WEST", "EAST"});
  context.db2iCurrentLibrary = "EAST";
  MemoryCatalog catalog;
  catalog.tables.push_back({"IBMIRDB", "WEST", "ORDERS", {{"WEST_CODE", ValueType::Integer}}});
  catalog.tables.push_back({"IBMIRDB", "EAST", "ORDERS", {{"EAST_CODE", ValueType::Integer}}});
  const auto sql = R"sql(
    SELECT RRN(o), WEST_CODE FROM ORDERS o;
    SET CURRENT SCHEMA EAST;
    SELECT EAST_CODE FROM ORDERS;
    SET CURRENT SCHEMA DEFAULT;
    SELECT WEST_CODE FROM ORDERS;
    CREATE TABLE ORDER_LINE_HISTORY FOR SYSTEM NAME HIST (ROW_ID INT);
    SELECT RRN(HIST), ROW_ID FROM HIST;
  )sql";
  const auto compiled = compile(profile.dialect, sql, options, &catalog, context);
  success(*compiled);
  const auto query = [&](std::size_t index) -> const ModelStatement & {
    return compiled->model.at(compiled->model.roots.at(index) - 1);
  };
  CHECK(query(0).context.db2iLibraryLookup && query(0).tables.front().definition->schema == "WEST");
  const auto &record = query(0).expressions.at(query(0).projections.front().expression);
  CHECK(record.kind == ExprKind::Db2iRelativeRecordNumber && record.extraOrEmpty().rowBinding);
  CHECK(record.extraOrEmpty().rowBinding->scope == query(0).id && record.extraOrEmpty().rowBinding->table == 0);
  const auto &recordType = compiled->model.types.get(record.sqlType);
  CHECK(recordType.family == TypeFamily::Decimal && recordType.precision == 15 && recordType.scale == 0);
  CHECK(recordType.nullability == Nullability::Nullable);
  CHECK(!query(2).context.db2iLibraryLookup && query(2).tables.front().definition->schema == "EAST");
  CHECK(query(3).ext().db2Schema->kind == Db2SchemaValueKind::Default && query(3).ext().db2Schema->value == "*LIBL");
  CHECK(query(4).context.db2iLibraryLookup && query(4).tables.front().definition->schema == "WEST");
  CHECK(query(6).tables.front().definition->name == "ORDER_LINE_HISTORY");
  CHECK(query(6).tables.front().definition->schema == "EAST");
  CHECK(dumpModel(*compiled).find("\"db2iLibraryLookup\":true") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"kind\":\"db2iRelativeRecordNumber\"") != std::string::npos);

  const auto stale = compile(profile.dialect, R"sql(
    CREATE TABLE ORDER_LINE_HISTORY FOR SYSTEM NAME HIST (ROW_ID INT);
    DROP TABLE HIST;
    SELECT ROW_ID FROM EAST/HIST;
  )sql", options, &catalog, context);
  CHECK(stale->syntaxValid && has(*stale, DiagnosticCode::UnknownTable));
  const auto unknown = compile(profile.dialect, "SELECT WEST_CODE FROM ORDERS;", options, &catalog);
  success(*unknown);
  CHECK(!unknown->model.at(unknown->model.roots.front() - 1).tables.front().definition);

  options.extension = SqlExtension::Db2ForI;
  context.db2iDefaultSchema = "WEST";
  const auto defaultSql = compile(profile.dialect, "SET SCHEMA EAST; SET SCHEMA DEFAULT; SELECT WEST_CODE FROM ORDERS;",
                                  options, &catalog, context);
  success(*defaultSql);
  CHECK(defaultSql->model.at(defaultSql->model.roots.back() - 1).context.schema == "WEST");
}

void db2iLabelMetadata() {
  const auto profile = *parseDialectProfile("db2-for-i-system");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto sql = R"sql(
    CREATE TABLE APP/ORDER_ACTIVITY_HISTORY FOR SYSTEM NAME ORDHIST (
      CUSTOMER_IDENTIFIER FOR COLUMN CUST_ID BIGINT,
      ORDER_AMOUNT FOR COLUMN ORDAMT DECIMAL(12, 2)
    );
    LABEL ON TABLE APP/ORDHIST IS 'Orders';
    LABEL ON APP/ORDHIST (CUST_ID IS 'Customer', ORDAMT TEXT IS 'Order total');
  )sql";
  const auto compiled = compile(profile.dialect, sql, options);
  success(*compiled);
  const auto &object = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(object.ext().db2iLabel && object.ext().db2iLabel->entries.front().style == Db2iLabelStyle::ObjectText);
  const auto &label = *compiled->model.at(compiled->model.roots.at(2) - 1).ext().db2iLabel;
  CHECK(label.table == (std::vector<std::string>{"APP", "ORDHIST"}));
  CHECK(label.entries.size() == 2);
  const auto &first = label.entries.front();
  CHECK(first.style == Db2iLabelStyle::ColumnHeading && first.column == "CUST_ID");
  CHECK(first.resolvedColumn == "CUSTOMER_IDENTIFIER");
  CHECK(compiled->source.slice(first.columnOrigin) == "CUST_ID");
  CHECK(compiled->source.slice(first.textOrigin) == "'Customer'");
  CHECK(label.entries.back().style == Db2iLabelStyle::ColumnText);
  CHECK(label.entries.back().resolvedColumn == "ORDER_AMOUNT");
  CHECK(dumpAST(*compiled).find("\"db2iLabel\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"resolvedColumn\":\"ORDER_AMOUNT\"") != std::string::npos);

  MemoryCatalog catalog;
  catalog.tables.push_back({{}, "SESSION", "TEMP_ORDERS", {{"ID", ValueType::Integer}}});
  catalog.tables.back().sessionTemporary = true;
  const auto rejected = compile(profile.dialect, "LABEL ON TABLE SESSION/TEMP_ORDERS IS 'Temporary';", options, &catalog);
  CHECK(rejected->syntaxValid && has(*rejected, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::Db2, "LABEL ON TABLE APP.ORDERS IS 'Orders';")->ok());
}

void db2zStorageProfile() {
  const auto profile = parseDialectProfile("db2-for-zos");
  CHECK(profile && profile->dialect == Dialect::Db2 && profile->extension == SqlExtension::Db2ForZos);
  CHECK(parseDialectProfile("db2zos") == profile);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  const auto sql = R"sql(
    CREATE STOGROUP storage_group VOLUMES ('ABC001') VCAT CAT;
    CREATE DATABASE #WRK AS WORKFILE FOR DB2A BUFFERPOOL BP32K STOGROUP storage_group;
    ALTER DATABASE APPS CCSID 1140;
  )sql";
  const auto compiled = compile(profile->dialect, sql, options);
  success(*compiled);
  const auto &model = *compiled->model.at(compiled->model.roots.at(1) - 1).ext().db2zStorage;
  CHECK(model.name.name == "#WRK");
  CHECK(model.origin.end > model.origin.begin);
  const auto &workFile = std::get<Db2zDatabaseOptions>(model.options);
  CHECK(workFile.workFile && workFile.storageGroup->name == "STORAGE_GROUP");
  CHECK(compiled->source.slice(workFile.member->origin) == "DB2A");
  CHECK(workFile.bufferPool->name == "BP32K");
  CHECK(std::get<Db2zDatabaseOptions>(compiled->model.at(2).ext().db2zStorage->options).ccsid->number == 1140);
  CHECK(dumpAST(*compiled).find("\"object\":\"stogroup\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"ccsid\":{\"number\":1140") != std::string::npos);
  CHECK(!compile(Dialect::Db2, "CREATE DATABASE WRK AS WORKFILE FOR DB2A;")->ok());
  CHECK(!compile(profile->dialect, "CREATE STOGROUP SG ON '/var/app';", options)->ok());
}

void db2zTableSpaceProfile() {
  LanguageOptions options;
  options.extension = SqlExtension::Db2ForZos;
  const auto sql = R"sql(
    CREATE TABLESPACE ORDERS IN COMMERCE USING STOGROUP HISTSTORE PRIQTY 8000 NUMPARTS 2
        (PARTITION 2 DSSIZE 6G TRACKMOD NO COMPRESS YES HUFFMAN)
        SEGSIZE 8 PAGENUM RELATIVE LOCKMAX SYSTEM;
    ALTER TABLESPACE COMMERCE.ORDERS ALTER PARTITION 2 DSSIZE 12 G;
  )sql";
  const auto compiled = compile(Dialect::Db2, sql, options);
  success(*compiled);
  const auto &first = *compiled->model.at(compiled->model.roots.at(0) - 1).ext().db2zStorage;
  const auto &space = std::get<Db2zTableSpaceOptions>(first.options);
  CHECK(first.name.name == "ORDERS" && space.database->name == "COMMERCE");
  CHECK(space.layout == Db2zSpaceLayout::Range && space.pageNumbering->value == Db2zPageNumbering::Relative);
  CHECK(space.lockMax && !space.lockMax->value);
  CHECK(space.tuning.allocation->target.name == "HISTSTORE");
  CHECK(space.tuning.primaryKilobytes->value == 8000);
  CHECK(space.partitions.size() == 1 && space.partitions.front().number.value == 2);
  const auto &tuning = space.partitions.front().tuning;
  CHECK(compiled->source.slice(tuning.dataSetGigabytes->origin) == "6G");
  CHECK(tuning.compression->value == Db2zCompression::Huffman && !tuning.trackMod->value);
  const auto &second = *compiled->model.at(compiled->model.roots.at(1) - 1).ext().db2zStorage;
  const auto &altered = std::get<Db2zTableSpaceOptions>(second.options).partitions.front().tuning;
  CHECK(compiled->source.slice(altered.dataSetGigabytes->origin) == "12 G");
  CHECK(dumpModel(*compiled).find("\"layout\":\"range\"") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"dataSetGigabytes\":{\"value\":6") != std::string::npos);

  options.nativeProductVersion = EngineVersion{12};
  const auto unsupported = compile(Dialect::Db2, "CREATE TABLESPACE TMP IN DSNDB07 FOR DGTT;", options);
  CHECK(has(*unsupported, DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(Dialect::Db2, "CREATE TABLESPACE TMP IN DSNDB07 FOR DGTT;")->ok());
}

void db2zTablePlacement() {
  LanguageOptions options;
  options.extension = SqlExtension::Db2ForZos;
  const auto compiled = compile(Dialect::Db2, R"sql(
    CREATE DATABASE SALESD;
    CREATE TABLESPACE SALESTS IN SALESD CCSID UNICODE;
    CREATE TABLE APP.ORDERS (ID INT) IN SALESD.SALESTS CCSID UNICODE
        DATA CAPTURE CHANGES WITH RESTRICT ON DROP;
    ALTER TABLE APP.ORDERS DROP RESTRICT ON DROP;
    SELECT ID FROM APP.ORDERS;
    DROP TABLESPACE SALESD.SALESTS;
  )sql", options);
  success(*compiled);
  const auto &created = *compiled->model.at(compiled->model.roots.at(2) - 1).ddl->db2zTable;
  CHECK(created.location->kind == Db2zTableLocation::Kind::TableSpace);
  CHECK(created.location->database->name == "SALESD" && created.location->target->name == "SALESTS");
  CHECK(compiled->source.slice(created.location->origin) == "IN SALESD.SALESTS");
  CHECK(created.dataCapture->value && created.restrictOnDrop->value);
  const auto &select = compiled->model.at(compiled->model.roots.at(4) - 1);
  const auto &bound = *select.tables.front().definition;
  CHECK(bound.schema == "APP" && bound.name == "ORDERS");
  CHECK(bound.db2zTable && !bound.db2zTable->restrictOnDrop->value);
  CHECK(dumpAST(*compiled).find("\"db2zTable\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"restrictOnDrop\":{\"value\":false") != std::string::npos);
}

void mariaDbOracleQueryProfile() {
  const auto profile = parseDialectProfile("mariadb-oracle");
  CHECK(profile && profile->dialect == Dialect::MariaDB && profile->extension == SqlExtension::MariaDbOracle);
  CHECK(parseDialectProfile("mariadb-oracle-mode") == profile);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  auto compiled = compile(profile->dialect,
      R"sql(SELECT 1||2-3 AS "answer", 'x'||NULL, NULL||NULL, '' IS NULL FROM DUAL;)sql", options);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(query.tables.empty() && query.ext().mariaDbDual && compiled->source.slice(*query.ext().mariaDbDual) == "DUAL");
  CHECK(query.projections.front().alias == "answer");
  const auto &difference = projection(*compiled);
  CHECK(difference.kind == ExprKind::Binary && difference.value == "-");
  CHECK(query.expressions.at(difference.operands.front()).value == "CONCAT");
  const auto &concatText = compiled->model.types.get(projection(*compiled, 1).sqlType);
  CHECK(concatText.family == TypeFamily::VarCharacter && concatText.nullability == Nullability::NotNull);
  CHECK(compiled->model.types.get(projection(*compiled, 2).sqlType).nullability == Nullability::Nullable);

  compiled = compile(profile->dialect, "SELECT 1 UNION SELECT 2 INTERSECT SELECT 2;", options);
  success(*compiled);
  const auto &set = *compiled->model.at(compiled->model.roots.front() - 1).setOperation;
  CHECK(set.kind == SetKind::Intersect);
  CHECK(compiled->model.at(set.left - 1).setOperation->kind == SetKind::Union);
  compiled = compile(profile->dialect, "SELECT 1 MINUS ALL SELECT 2;", options);
  success(*compiled);
  const auto &minus = *compiled->model.at(compiled->model.roots.front() - 1).setOperation;
  CHECK(minus.kind == SetKind::Except && minus.all);

  auto base = compile(Dialect::MariaDB, R"sql(SELECT "answer", 1||2;)sql");
  success(*base);
  CHECK(projection(*base).kind == ExprKind::String);
  CHECK(projection(*base, 1).value == "OR");
  options.nativeProductVersion = EngineVersion{10, 5};
  CHECK(has(*compile(profile->dialect, "SELECT 1 MINUS SELECT 2;", options), DiagnosticCode::UnsupportedVersion));
}

void mariaDbOracleDeclaredTypes() {
  const auto profile = *parseDialectProfile("mariadb-oracle");
  LanguageOptions options;
  options.extension = profile.extension;
  const auto compiled = compile(profile.dialect, R"sql(
    CREATE TABLE tt (n NUMBER, n2 NUMBER(65,38), ts DATE, v VARCHAR2(16),
                     bin RAW(4), big_text CLOB, big_blob BLOB, tiny BLOB(100),
                     wide RAW(65536), empty_width NUMBER(0,0));
    ALTER TABLE tt ADD COLUMN modified_at DATE;
    SELECT n, n2, ts, v, bin, big_text, big_blob, tiny, wide, empty_width, CAST(ts AS DATE), modified_at FROM tt;
  )sql", options);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto type = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(query.expressions.at(query.projections.at(i).expression).sqlType);
  };
  CHECK(type(0).family == TypeFamily::Floating && type(0).bits == 64);
  CHECK(type(1).family == TypeFamily::Decimal && type(1).precision == 65 && type(1).scale == 38);
  CHECK(type(2).family == TypeFamily::Timestamp && type(2).flavor == "datetime");
  CHECK(type(3).family == TypeFamily::VarCharacter && type(3).length == 16);
  CHECK(type(4).family == TypeFamily::VarBinary && type(4).length == 4);
  CHECK(type(5).flavor == "LONGTEXT" && type(6).flavor == "LONGBLOB");
  CHECK(type(7).flavor == "TINYBLOB" && type(8).flavor == "MEDIUMBLOB");
  CHECK(type(9).precision == 10 && type(9).scale == 0);
  CHECK(type(10).family == TypeFamily::Date);
  CHECK(type(11).family == TypeFamily::Timestamp && type(11).flavor == "datetime");
}

void babelfishQueryProfile() {
  const auto profile = parseDialectProfile("babelfish");
  CHECK(profile && profile->dialect == Dialect::SQLServer && profile->extension == SqlExtension::Babelfish);
  CHECK(parseDialectProfile("babelfish-tsql") == profile);
  CHECK(analysisOnlyProfile(*profile));
  LanguageOptions options;
  options.extension = profile->extension;
  options.nativeProductVersion = parseEngineVersion("5.4.0");
  const auto compiled = compile(profile->dialect, R"sql(
    CREATE TABLE dbo.accounts ([primary id] INT NOT NULL, balance DECIMAL(12,2));
    SET BABELFISH_SHOWPLAN_ALL ON;
    SELECT TOP (CAST(12.5 AS DECIMAL(4,1))) PERCENT "primary id" FROM dbo.accounts;
    SET BABELFISH_SHOWPLAN_ALL OFF;
    SET BABELFISH_STATISTICS PROFILE ON;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 5);
  const auto &estimated = *compiled->model.at(roots.at(1) - 1).ext().sqlServerSet;
  CHECK(estimated.enabled && estimated.options == std::vector{SqlServerSetOption::BabelfishShowplanAll});
  const auto &top = compiled->model.at(roots.at(2) - 1);
  CHECK(top.limitSyntax == LimitSyntax::Top && top.limitUnit == RowLimitUnit::Percent);
  const auto &bound = top.expressions.at(top.limit);
  CHECK(bound.kind == ExprKind::Cast && compiled->model.types.get(bound.sqlType).precision == 4);
  CHECK(compiled->source.slice(bound.origin) == "CAST(12.5 AS DECIMAL(4,1))");
  CHECK(top.tables.front().definition && top.tables.front().definition->columns.size() == 2);
  const auto &actual = *compiled->model.at(roots.back() - 1).ext().sqlServerSet;
  CHECK(actual.enabled && actual.options == std::vector{SqlServerSetOption::BabelfishStatisticsProfile});
  CHECK(dumpAST(*compiled).find("\"limitUnit\":\"percent\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"limitUnit\":\"percent\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("BABELFISH_STATISTICS PROFILE") != std::string::npos);
}

void babelfishBatchContext() {
  const DialectProfile profile{Dialect::SQLServer, SqlExtension::Babelfish};
  LanguageOptions options;
  options.extension = profile.extension;
  ScriptContext session(profile.dialect, nullptr, {});
  const auto configure = compile(profile.dialect,
      "EXEC sys.sp_babelfish_configure @option_value='IGNORE', @option_name='escape_hatch_rowversion';",
      options, &session);
  success(*configure);
  const auto root = configure->model.roots.front();
  const auto &execution = configure->model.at(root - 1).ext().sqlServerExecute;
  CHECK(execution && execution->babelfishRowversion);
  const auto &setting = *execution->babelfishRowversion;
  CHECK(setting.mode == BabelfishRowversionMode::Ignore && !setting.serverScope);
  CHECK(configure->source.slice(setting.origin) == "'IGNORE'");
  CHECK(dumpAST(*configure).find("\"babelfishRowversion\":{\"mode\":\"ignore\"") != std::string::npos);
  CHECK(dumpModel(*configure).find("\"babelfishRowversion\":{\"mode\":\"ignore\"") != std::string::npos);
  CHECK(!session.observe(configure->model, root));
  const auto early = compile(profile.dialect, "SELECT CAST(1 AS TIMESTAMP);", options, &session);
  CHECK(early->syntaxValid && !early->ok());
  session.sqlServerBatchBoundary();
  const auto typed = compile(profile.dialect, R"sql(
    CREATE TABLE dbo.events (id INT, revision SYS.ROWVERSION);
    DECLARE @revision [ROWVERSION];
    SELECT r.revision, CAST(1 AS TIMESTAMP), @revision FROM dbo.events AS r;
  )sql", options, &session);
  success(*typed);
  const auto &query = typed->model.at(typed->model.roots.back() - 1);
  CHECK(query.tables.front().definition && query.tables.front().definition->columns.size() == 2);
  CHECK(!query.tables.front().definition->columns.back().writable);
  for (const auto &projection : query.projections) {
    const auto &type = typed->model.types.get(query.expressions.at(projection.expression).sqlType);
    CHECK(type.family == TypeFamily::Binary && type.length == 8 && type.lengthUnit == LengthUnit::Bytes);
    CHECK(type.flavor == "rowversion");
  }
}

void sapIqTypesAndStorage() {
  const auto profile = parseDialectProfile("sap-iq");
  CHECK(profile && profile->dialect == Dialect::SqlAnywhere && profile->extension == SqlExtension::SapIq);
  CHECK(parseDialectProfile("sybase-iq") == profile);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto compiled = compile(profile->dialect, R"sql(
    CREATE TABLE owner.products (
      [order id] UNSIGNED BIGINT NOT NULL,
      category VARCHAR(30) IQ UNIQUE (40000000),
      estimate DECIMAL, amount NUMERIC(110,49),
      source_value LONG BINARY, created_at SMALLDATETIME
    ) DISABLE RLV STORE IN [analytic store];
    SELECT TOP 5 START AT 2 [order id], category, estimate, amount, source_value, created_at
    FROM owner.products ORDER BY [order id];
  )sql", options);
  success(*compiled);
  CHECK(compiled->model.roots.size() == 2);
  const auto &table = *compiled->model.at(compiled->model.roots.front() - 1).ddl;
  CHECK(table.sapIqRlvStore == false && table.tablespace == "analytic store");
  CHECK(table.definitions.at(1).sapIqCardinality && table.definitions.at(1).constraints.empty());
  CHECK(table.definitions.at(1).sapIqCardinality->distinctValues == 40000000);
  CHECK(compiled->source.slice(table.definitions.at(1).sapIqCardinality->origin) == "IQ UNIQUE (40000000)");
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  CHECK(query.limitSyntax == LimitSyntax::SqlAnywhereTop && query.ext().sqlAnywhereStartAt);
  const auto columnType = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(query.expressions.at(query.projections.at(i).expression).sqlType);
  };
  CHECK(columnType(0).bits == 64 && columnType(0).unsignedInteger == true);
  CHECK(columnType(1).length == 30 && columnType(1).lengthUnit == LengthUnit::Bytes);
  CHECK(columnType(2).precision == 126 && columnType(2).scale == 38);
  CHECK(columnType(3).precision == 110 && columnType(3).scale == 49);
  CHECK(columnType(4).family == TypeFamily::Bytes && columnType(4).flavor == "LONG BINARY");
  CHECK(columnType(5).family == TypeFamily::Timestamp && columnType(5).precision == 6);
  CHECK(dumpAST(*compiled).find("\"sapIqCardinality\":{\"distinctValues\":40000000") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sapIqRlvStore\":false") != std::string::npos);
}

void sapIqIndexDescriptor() {
  LanguageOptions options;
  options.extension = SqlExtension::SapIq;
  const auto compiled = compile(Dialect::SqlAnywhere, R"sql(
    CREATE TABLE owner.products (sku INTEGER, label VARCHAR(128));
    CREATE WD INDEX words ON owner.products (label) IN [keyword store]
      NOTIFY 0 DELIMITED BY ' .' LIMIT 80 DELIMITED BY ', ' LIMIT 20;
    CREATE UNIQUE INDEX product_sku ON owner.products (sku);
  )sql", options);
  success(*compiled);
  const auto &word = compiled->model.at(compiled->model.roots.at(1) - 1);
  CHECK(word.ddl && word.ddl->sapIqIndex);
  const auto &index = *word.ddl->sapIqIndex;
  CHECK(index.kind == SapIqIndexKind::Word && index.explicitKind);
  CHECK(index.notifyRows == 0 && index.wordLimit == 20 && index.delimiters == ", ");
  CHECK(word.ddl->tablespace == "keyword store");
  CHECK(compiled->source.slice(index.origin).find("WD INDEX words") == 0);
  const auto &column = word.expressions.at(word.ddl->keys.front().expression);
  CHECK(column.binding && column.binding->column == 1);
  const auto &implicit = *compiled->model.at(compiled->model.roots.back() - 1).ddl;
  CHECK(implicit.unique && implicit.sapIqIndex && implicit.sapIqIndex->kind == SapIqIndexKind::HighGroup);
  CHECK(!implicit.sapIqIndex->explicitKind);
  CHECK(dumpAST(*compiled).find("\"sapIqIndex\":{\"kind\":\"WD\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"wordLimit\":20") != std::string::npos);
}

void yellowbrickPartitionLayout() {
  LanguageOptions options;
  options.extension = SqlExtension::Yellowbrick;
  const auto compiled = compile(Dialect::PostgreSQL, R"sql(
    CREATE TABLE events (
      sale_id BIGINT NOT NULL, event_date DATE NOT NULL, customer_id INT, sales_region VARCHAR(8)
    ) DISTRIBUTE ON (sale_id) CLUSTER ON (event_date)
    PARTITION BY (RANGE (event_date BETWEEN DATE '2020-01-01' AND DATE '2020-12-31' EACH INTERVAL '1 day'),
                  HASH (customer_id WITH 120 PARTITIONS, IS NULL));
    CREATE TABLE summarized (buyer, region) AS SELECT customer_id, sales_region FROM events WITH NO DATA
      PARTITION BY (HASH (buyer WITH 100 PARTITIONS, IS NULL));
    SELECT buyer, region FROM summarized;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 3);
  const auto &create = compiled->model.at(roots.front() - 1);
  const auto &layout = *create.ddl->yellowbrickLayout;
  CHECK(layout.partitions.size() == 2);
  const auto &range = layout.partitions.at(0);
  CHECK(range.column == "event_date" && !range.buckets && !range.nulls && !range.outside);
  CHECK(create.expressions.at(range.start).kind == ExprKind::TypedLiteral);
  CHECK(create.expressions.at(range.start).value == "2020-01-01");
  CHECK(create.expressions.at(range.step).kind == ExprKind::Interval);
  CHECK(compiled->source.slice(create.expressions.at(range.step).origin) == "INTERVAL '1 day'");
  const auto &hash = layout.partitions.at(1);
  CHECK(hash.column == "customer_id" && hash.buckets == 120 && hash.nulls);
  CHECK(compiled->source.slice(hash.origin) == "HASH (customer_id WITH 120 PARTITIONS, IS NULL)");
  const auto &ctas = compiled->model.at(roots.at(1) - 1);
  CHECK(ctas.ddl->yellowbrickLayout->partitions.front().column == "buyer");
  const auto &read = compiled->model.at(roots.back() - 1);
  CHECK(read.tables.at(0).definition->columns.at(0).sqlType->bits == 32);
  CHECK(dumpAST(*compiled).find("\"partitions\":[{") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"partitions\":[{") != std::string::npos);
}

void yellowbrickTableLayout() {
  const auto profile = parseDialectProfile("yellowbrick");
  CHECK(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::Yellowbrick);
  LanguageOptions options;
  options.extension = profile->extension;
  const auto compiled = compile(profile->dialect, R"sql(
    CREATE TABLE sales (
      id BIGINT PRIMARY KEY, account VARCHAR(ANY) UNIQUE, shipped DATE, amount DECIMAL
    ) DISTRIBUTE ON (id) CLUSTER ON (account, shipped);
    CREATE TEMP TABLE recent_sales (sales_id, buyer, recent_amount) ON COMMIT DELETE ROWS AS
      SELECT id, account, amount FROM sales WITH NO DATA DISTRIBUTE ON (sales_id) SORT ON (buyer);
    SELECT sales_id, buyer, recent_amount FROM recent_sales;
  )sql", options);
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 3);
  const auto &ddl = *compiled->model.at(roots.front() - 1).ddl;
  CHECK(ddl.yellowbrickLayout && ddl.yellowbrickLayout->placement == MppPlacement::Hash);
  CHECK(ddl.yellowbrickLayout->distributionColumn == "id" && ddl.yellowbrickLayout->clustered);
  CHECK((ddl.yellowbrickLayout->orderColumns == std::vector<std::string>{"account", "shipped"}));
  CHECK(ddl.definitions.at(0).constraints.front().notEnforced);
  CHECK(ddl.definitions.at(1).constraints.front().notEnforced);
  CHECK(compiled->source.slice(ddl.yellowbrickLayout->distributionOrigin) == "DISTRIBUTE ON (id)");

  const auto &ctas = compiled->model.at(roots.at(1) - 1);
  CHECK(ctas.source && ctas.ddl->temporary && ctas.ddl->onCommit == "DELETE ROWS");
  CHECK(ctas.ddl->withNoData && ctas.ddl->yellowbrickLayout->withData == false);
  CHECK(ctas.ddl->yellowbrickLayout->distributionColumn == "sales_id");
  const auto &read = compiled->model.at(roots.back() - 1);
  const auto &table = *read.tables.front().definition;
  CHECK(table.columns.size() == 3 && table.columns.at(1).name == "buyer");
  CHECK(table.columns.at(1).sqlType->length == 64'000);
  CHECK(table.columns.at(1).sqlType->lengthUnit == LengthUnit::Bytes);
  CHECK(table.columns.at(2).sqlType->precision == 18 && table.columns.at(2).sqlType->scale == 0);
  CHECK(dumpAST(*compiled).find("\"yellowbrickLayout\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"yellowbrickLayout\":") != std::string::npos);
}
