#include "compiler_test_common.hpp"

void mariaDbRoutineAnchors() {
  constexpr auto dialect = Dialect::MariaDB;
  MemoryCatalog catalog;
  TableDefinition table{"warehouse", "", "ledger",
                        {{"Amount", ValueType::Decimal, std::make_shared<const SqlType>(
                             *catalogTypeFromText(dialect, "decimal(9,3)"))},
                         {"internal", ValueType::Integer, std::make_shared<const SqlType>(
                             *catalogTypeFromText(dialect, "smallint unsigned"))}}, true, true};
  table.columns.back().hidden = true;
  catalog.tables.push_back(table);
  table.database = "app";
  table.columns.front().sqlType = std::make_shared<const SqlType>(*catalogTypeFromText(dialect, "decimal(20,7)"));
  catalog.tables.push_back(table);
  const NameResolutionContext names{"app", "", dialect};
  const std::string source = "CREATE PROCEDURE warehouse.inspect_ledger() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; DECLARE price TYPE OF ledger.amount; "
      "SELECT Amount, internal INTO rec FROM ledger; SET rec.AMOUNT=7.500; "
      "SELECT price, REC.amount, rec.internal; END;";
  const auto parsed = compileRoutine(dialect, source, {}, &catalog, names);
  if (!parsed.ok()) throw std::runtime_error(parsed.diagnostics.front().message);
  CHECK(parsed.runtimeDiagnostics.empty());
  const auto record = parsed.records.at(1);
  CHECK(record && record->database == "warehouse" && record->columns.size() == 2 && record->columns.back().hidden);
  const auto select = std::find_if(parsed.model.nodes.begin(), parsed.model.nodes.end(), [](const auto &node) {
    return !node.code.empty() && node.code.front().projections.size() == 3;
  });
  CHECK(select != parsed.model.nodes.end());
  const auto &query = select->code.front();
  const auto type = [&](std::size_t ordinal) -> const SqlType & {
    return select->code.types.get(query.expressions.at(query.projections.at(ordinal).expression).sqlType);
  };
  CHECK(type(0).precision == 9 && type(0).scale == 3 && type(1).precision == 9 && type(1).scale == 3);
  CHECK(type(2).bits == 16 && type(2).unsignedInteger == true);
  CHECK(dumpRoutineModel(parsed).find("\"typeAnchor\":\"ROW TYPE OF\"") != std::string::npos);
  const std::string star = "CREATE PROCEDURE warehouse.all_ledger() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; SELECT * INTO rec FROM ledger; END;";
  const auto width = compileRoutine(dialect, star, {}, &catalog, names);
  CHECK(width.ok() && width.runtimeDiagnostics.size() == 1 &&
        width.runtimeDiagnostics.front().message.find("output width") != std::string::npos);
  const auto converted = convertSql(dialect, dialect, source);
  CHECK(converted.ok() && converted.sql.find("ROW TYPE OF ") != std::string::npos);
  CHECK(checkSqlScript(dialect, converted.sql, {}, &catalog, names).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source).ok());
  const std::string oneField = "CREATE PROCEDURE warehouse.read_field() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; SELECT 7 INTO rec.Amount; END;";
  const std::string twoFields = "CREATE PROCEDURE warehouse.read_field() BEGIN "
      "DECLARE rec ROW TYPE OF ledger; SELECT 7, 9 INTO rec.Amount; END;";
  LanguageOptions versions;
  versions.mariaDbVersion = {11, 4};
  CHECK(!compileRoutine(dialect, oneField, versions, &catalog, names).ok());
  versions.mariaDbVersion = {12, 3};
  CHECK(compileRoutine(dialect, oneField, versions, &catalog, names).ok());
  ConversionOptions versioned;
  versioned.language = versions;
  versioned.targetLanguage = versions;
  const auto nativeOne = convertSql(dialect, dialect, oneField, versioned);
  CHECK(nativeOne.ok() && checkSqlScript(dialect, nativeOne.sql, versions, &catalog, names).ok());
  versions.mariaDbVersion = {13, 0};
  CHECK(!compileRoutine(dialect, oneField, versions, &catalog, names).runtimeDiagnostics.empty());
  CHECK(compileRoutine(dialect, twoFields, versions, &catalog, names).ok());
  versioned.language = versions;
  versioned.targetLanguage = versions;
  CHECK(convertSql(dialect, dialect, twoFields, versioned).ok());
}

void mariaDbOracleRoutineScope() {
  constexpr auto dialect = Dialect::MariaDB;
  LanguageOptions options;
  options.extension = SqlExtension::MariaDbOracle;
  options.mariaDbVersion = {11, 8};
  const std::string source =
      "CREATE FUNCTION scoped_amount(p NUMBER) RETURN NUMBER AS "
      "  CURSOR amounts(value DECIMAL(12,2)) IS SELECT value AS amount; "
      "  amount_row amounts%ROWTYPE; "
      "  day DATE := CAST('2025-01-01' AS DATE); "
      "  total p%TYPE := p; "
      "BEGIN "
      "  OPEN amounts(total); "
      "  FETCH amounts INTO amount_row; "
      "  CLOSE amounts; "
      "  FOR element IN amounts(amount_row.amount) LOOP "
      "    total := total + element.amount; "
      "  END LOOP; "
      "  RETURN total; "
      "EXCEPTION WHEN TOO_MANY_ROWS THEN RETURN 0; END;";
  const auto parsed = compileRoutine(dialect, source, options);
  if (!parsed.ok()) throw std::runtime_error(parsed.diagnostics.front().message);
  if (!parsed.runtimeDiagnostics.empty()) throw std::runtime_error(parsed.runtimeDiagnostics.front().message);
  CHECK(parsed.model.extension == SqlExtension::MariaDbOracle);
  const auto &symbols = parsed.model.symbols;
  const auto &cursor = parsed.model.cursors.at(1);
  CHECK(cursor.name == "amounts" && cursor.parameters.size() == 1);
  CHECK(symbols.at(cursor.parameters.front().symbol).kind == SymbolKind::CursorParameter);
  const auto record = std::find_if(symbols.begin(), symbols.end(), [](const auto &symbol) {
    return symbol.name == "amount_row";
  });
  CHECK(record != symbols.end() && record->typeCursor == cursor.id);
  CHECK(parsed.records.at(record->id)->columns.size() == 1);
  const auto &precision = *parsed.records.at(record->id)->columns.front().sqlType;
  CHECK(precision.precision == 12 && precision.scale == 2);
  const auto loop = std::find_if(parsed.model.nodes.begin(), parsed.model.nodes.end(), [](const auto &node) {
    return node.syntax.kind == ProceduralKind::QueryForSource;
  });
  CHECK(loop != parsed.model.nodes.end() && loop->syntax.cursor->cursor == cursor.id);
  CHECK(parsed.queryLoopRecords.at(loop->syntax.loopBodyScope).second->columns.front().name == "amount");
  const auto handler = std::find_if(parsed.model.nodes.begin(), parsed.model.nodes.end(), [](const auto &node) {
    return node.syntax.kind == ProceduralKind::ExceptionHandler;
  });
  CHECK(handler != parsed.model.nodes.end());
  CHECK(handler->syntax.conditions.front().errorCode == 1172);
  auto invalid = source;
  invalid.replace(invalid.find("element.amount"), std::string_view("element.amount").size(), "element.missing");
  const auto unknown = compileRoutine(dialect, invalid, options);
  CHECK(std::any_of(unknown.diagnostics.begin(), unknown.diagnostics.end(), [](const auto &error) {
    return error.code == DiagnosticCode::UnknownColumn && error.message.find("record: missing") != std::string::npos;
  }));
  CHECK(!compileRoutine(dialect, source).ok());
}

void routineScopeLookupPrecedence() {
  const auto shadowed = compileRoutine(Dialect::MariaDB,
      "CREATE PROCEDURE scope_fixture() BEGIN DECLARE seed INT; "
      "BEGIN DECLARE seed BIGINT; DECLARE inner_copy TYPE OF seed; END; "
      "BEGIN DECLARE outer_copy TYPE OF SEED; END; END;");
  CHECK(shadowed.ok());
  const auto &symbols = shadowed.model.symbols;
  CHECK(symbols.size() == 5 && symbols.at(3).name == "inner_copy" && symbols.at(3).typeSource == 2);
  CHECK(symbols.at(4).name == "outer_copy" && symbols.at(4).typeSource == 1);
  const auto duplicate = compileRoutine(Dialect::SQLServer,
      "CREATE PROCEDURE dbo.scope_fixture AS BEGIN DECLARE @seed int; BEGIN DECLARE @seed bigint; END; END;");
  CHECK(!duplicate.ok() && std::any_of(duplicate.diagnostics.begin(), duplicate.diagnostics.end(), [](const auto &error) {
    return error.code == DiagnosticCode::DuplicateAlias;
  }));
  const auto implicit = compileRoutine(Dialect::PostgreSQL,
      "CREATE FUNCTION scope_fixture(found integer) RETURNS boolean LANGUAGE plpgsql "
      "AS $$ DECLARE saved found%TYPE; BEGIN RETURN saved; END $$;");
  CHECK(implicit.ok());
  const auto &saved = implicit.model.symbols.back();
  CHECK(saved.name == "saved" && saved.typeSource &&
        implicit.model.symbols.at(saved.typeSource).kind == SymbolKind::Implicit);
}

void mariaDbExplicitRowShapes() {
  constexpr auto dialect = Dialect::MariaDB;
  const std::string source = "CREATE PROCEDURE shape_fixture(input_row ROW (units SMALLINT UNSIGNED)) "
      "BEGIN DECLARE item ROW (Caption VARCHAR(12) CHARACTER SET utf8mb4 COLLATE utf8mb4_bin, Price DECIMAL(9,3)); "
      "DECLARE copied TYPE OF item; SET copied = ROW('example', 1.2346); "
      "SELECT input_row.UNITS, copied.caption, copied.PRICE; END;";
  const auto parsed = compileRoutine(dialect, source);
  CHECK(parsed.ok() && parsed.runtimeDiagnostics.empty());
  CHECK(parsed.records.size() == 3 && parsed.records.at(2) == parsed.records.at(3));
  const auto shape = parsed.records.at(2);
  CHECK(shape && shape->columns.size() == 2 && shape->columns.front().name == "Caption");
  CHECK(shape->columns.front().sqlType->characterSet == std::vector<std::string>{"utf8mb4"});
  CHECK(shape->columns.front().sqlType->collation == std::vector<std::string>{"utf8mb4_bin"});
  CHECK(shape->columns.back().sqlType->precision == 9 && shape->columns.back().sqlType->scale == 3);
  const auto roundTrip = convertSql(dialect, dialect, source);
  CHECK(roundTrip.ok() && checkSqlScript(dialect, roundTrip.sql).ok());
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && checkSqlScript(dialect, formatted.sql).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source).ok());
  const std::string result = "CREATE FUNCTION row_fixture() RETURNS ROW (n INT, amount DECIMAL(9,3)) "
      "DETERMINISTIC RETURN ROW(7,1.2346);";
  ConversionOptions versions;
  versions.language.mariaDbVersion = {12, 3};
  versions.targetLanguage = versions.language;
  CHECK(compileRoutine(dialect, result, versions.language).model.mariaDbRowResult);
  CHECK(convertSql(dialect, dialect, result, versions).ok());
  versions.targetLanguage->mariaDbVersion = {11, 4};
  CHECK(!convertSql(dialect, dialect, result, versions).ok());
}

void embeddedSqlLocalBindingsSurviveMacroScope() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  NameResolutionContext names{"app", "main", dialect};
  names.locals = {
      {{"Written_Value"}, 51, ValueType::Integer},
      {{"written_value"}, 52, ValueType::String}};
  const auto compiled = compile(dialect,
      "SELECT written_value; CREATE MACRO scoped(written_value) AS written_value + 1; SELECT WRITTEN_VALUE;",
      language, nullptr, names);
  success(*compiled);
  CHECK(compiled->model.roots.size() == 3);
  for (const auto index : {0u, 2u}) {
    const auto &query = compiled->model.at(compiled->model.roots.at(index) - 1);
    const auto &binding = query.expressions.at(query.projections.front().expression);
    CHECK(binding.localSymbol == 51 && binding.type == ValueType::Integer);
  }
  const auto &macro = compiled->model.at(compiled->model.roots.at(1) - 1);
  const auto &body = compiled->model.at(macro.source - 1);
  const auto &value = body.expressions.at(body.projections.front().expression);
  CHECK(body.expressions.at(value.operands.front()).localSymbol == 1);
}

void mariaDbSequenceValues() {
  constexpr auto dialect = Dialect::MariaDB;
  const std::string source = "SELECT NEXT VALUE FOR app.invoice_seq, PREVIOUS VALUE FOR app.invoice_seq, "
      "NEXTVAL(invoice_seq), LASTVAL(invoice_seq), SETVAL(invoice_seq,-7,FALSE);";
  const auto result = compile(dialect, source);
  success(*result);
  for (std::size_t i = 0; i < 5; ++i) {
    const auto &value = projection(*result, i);
    CHECK(value.kind == ExprKind::SequenceValue && value.routineVolatility == FunctionVolatility::Volatile);
    const auto &type = result->model.types.get(value.sqlType);
    CHECK(type.family == TypeFamily::Integer && type.bits == 64 && type.unsignedInteger == false);
    CHECK(type.nullability == Nullability::Nullable);
  }
  CHECK(projection(*result).name == (std::vector<std::string>{"app", "invoice_seq"}));
  const auto sql = generateSql(result->model, dialect);
  CHECK(sql.ok() && sql.sql.find("SETVAL(`invoice_seq`, -7, FALSE)") != std::string::npos);
  success(*compile(dialect, sql.sql));
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, source).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source).ok());
  LanguageOptions legacy;
  legacy.mariaDbVersion = {10, 2};
  CHECK(has(*compile(dialect, source, legacy), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.targetLanguage = legacy;
  const auto downgraded = convertSql(dialect, dialect, source, conversion);
  CHECK(!downgraded.ok() && downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
}

void mariaDbSequenceDdl() {
  constexpr auto dialect = Dialect::MariaDB;
  LanguageOptions language;
  language.mariaDbVersion = {13, 0};
  const std::string source = "CREATE OR REPLACE SEQUENCE app.invoice_seq START=10 AS SMALLINT SIGNED "
      "MINVALUE=1 MAXVALUE=999 INCREMENT=3 NOCACHE ENGINE=InnoDB COMMENT='invoice range'; "
      "ALTER SEQUENCE IF EXISTS app.invoice_seq RESTART WITH 25;";
  const auto result = compile(dialect, source, language);
  success(*result);
  const auto &ddl = *result->model.front().ddl;
  CHECK(ddl.mariaDbSequenceType && ddl.mariaDbSequenceType->name == std::vector<std::string>{"SMALLINT"});
  CHECK(ddl.mariaDbSequenceType->modifiers == std::vector<std::string>{"SIGNED"});
  CHECK(ddl.engine == "InnoDB" && ddl.tableComment == "invoice range");
  CHECK(result->model.at(1).ddl->sequenceOptions.front().first == SequenceOptionKind::Restart);
  const auto generated = generateSql(result->model, dialect);
  CHECK(generated.ok() && generated.sql.find("AS SMALLINT SIGNED") != std::string::npos);
  CHECK(generated.sql.find("NOCACHE ENGINE=") != std::string::npos);
  CHECK(generated.sql.find("RESTART WITH 25") != std::string::npos);
  success(*compile(dialect, generated.sql, language));
  ConversionOptions conversion;
  conversion.language = language;
  auto older = language;
  older.mariaDbVersion = {11, 4};
  conversion.targetLanguage = older;
  CHECK(!convertSql(dialect, dialect, source, conversion).ok());
  CHECK(!convertSql(dialect, Dialect::MySQL, source, conversion).ok());
}

void mariaDbSequenceContextTypes() {
  constexpr auto dialect = Dialect::MariaDB;
  LanguageOptions language;
  language.mariaDbVersion = {13, 0};
  const NameResolutionContext names{"app", "app", dialect};
  MemoryCatalog catalog;
  catalog.objects.push_back({CatalogObjectKind::Sequence, "app", "app", "cached_seq", {}, "smallint unsigned"});
  const auto result = compile(dialect,
      "SELECT NEXTVAL(cached_seq); CREATE SEQUENCE IF NOT EXISTS cached_seq AS INT; "
      "SELECT LASTVAL(cached_seq); "
      "CREATE SEQUENCE local_seq AS TINYINT UNSIGNED; SELECT NEXT VALUE FOR local_seq; "
      "ALTER SEQUENCE local_seq AS INTEGER SIGNED; SELECT PREVIOUS VALUE FOR local_seq; "
      "DROP SEQUENCE local_seq; SELECT NEXTVAL(local_seq); "
      "CREATE SEQUENCE IF NOT EXISTS conditional_seq AS TINYINT UNSIGNED; SELECT NEXTVAL(conditional_seq); ",
      language, &catalog, names);
  success(*result);
  const auto type = [&](std::size_t statement) -> const SqlType & {
    const auto &query = result->model.queries.at(result->model.roots.at(statement) - 1);
    return result->model.types.get(query.expressions.at(query.projections.front().expression).sqlType);
  };
  for (const auto index : {0u, 2u, 4u, 6u, 8u, 10u})
    CHECK(type(index).family == TypeFamily::Integer && type(index).bits == 64);
  CHECK(type(0).unsignedInteger == true && type(2).unsignedInteger == true);
  CHECK(type(4).unsignedInteger == true);
  CHECK(type(6).unsignedInteger == false);
  CHECK(!type(8).unsignedInteger && !type(10).unsignedInteger);
}

void openGaussProfileAndCompatibility() {
  const auto profile = parseDialectProfile("openGauss");
  CHECK(profile && profile->dialect == Dialect::PostgreSQL && profile->extension == SqlExtension::OpenGauss);
  CHECK(dialectProfileName(*profile) == "opengauss");
  CHECK(parseOpenGaussMode("pg") == OpenGaussMode::PostgreSql);
  CHECK(parseOpenGaussMode("M") == OpenGaussMode::GaussMySql);
  CHECK(parseOpenGaussMode("m") == OpenGaussMode::GaussMySql);
  CHECK(openGaussModeName(OpenGaussMode::GaussMySql) == "M");
  CHECK(!parseOpenGaussMode("postgres"));
  const std::string text = "SELECT 5 / 2 AS ratio, '' AS empty, TRIM(BOTH 'a' FROM 'aaa') AS trimmed;";
  LanguageOptions language;
  language.extension = profile->extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  auto unknown = compile(profile->dialect, text, language);
  success(*unknown);
  CHECK(unknown->model.types.get(projection(*unknown, 1).sqlType).nullability == Nullability::Unknown);
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::GaussMySql,
                          OpenGaussMode::Teradata, OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    auto checked = compile(profile->dialect, text, language);
    success(*checked);
    const auto type = [&](std::size_t index) -> const SqlType & {
      return checked->model.types.get(projection(*checked, index).sqlType);
    };
    CHECK(type(0).family == TypeFamily::Floating && type(0).bits == 64);
    CHECK((type(1).family == TypeFamily::Null) == (mode == OpenGaussMode::Oracle));
    CHECK((type(2).nullability == Nullability::Nullable) == (mode == OpenGaussMode::Oracle));
    CHECK(dumpModel(*checked).find("\"dialectProfile\":\"opengauss\"") != std::string::npos);
    CHECK(generateSql(checked->model, *profile).ok());
    CHECK(!generateSql(checked->model, Dialect::PostgreSQL).ok());
    ConversionOptions conversion;
    conversion.language = language;
    conversion.targetLanguage = language;
    CHECK(convertSql(profile->dialect, profile->dialect, text, conversion).ok());
    conversion.targetLanguage->openGaussMode = mode == OpenGaussMode::Oracle
        ? OpenGaussMode::PostgreSql : OpenGaussMode::Oracle;
    CHECK(!convertSql(profile->dialect, profile->dialect, text, conversion).ok());
    conversion.targetLanguage->extension = SqlExtension::None;
    CHECK(!convertSql(profile->dialect, profile->dialect, text, conversion).ok());
  }
  const auto postgres = compile(Dialect::PostgreSQL, text);
  success(*postgres);
  CHECK(postgres->model.types.get(projection(*postgres).sqlType).family == TypeFamily::Integer);
  const auto locked = compile(profile->dialect, "SELECT * FROM sales FOR UPDATE OF sales WAIT 0;", language);
  success(*locked);
  CHECK(locked->model.front().rowLocks.front().waitSeconds == "0");
  const auto emitted = generateSql(locked->model, *profile);
  CHECK(emitted.ok() && emitted.sql.find("WAIT 0") != std::string::npos);
  CHECK(!compile(Dialect::PostgreSQL, "SELECT * FROM sales FOR UPDATE WAIT 0;")->ok());
}

void damengSpecialIndexModel() {
  for (const auto kind : {DamengIndexKind::Spatial, DamengIndexKind::Bitmap}) {
    LanguageOptions language;
    language.extension = SqlExtension::Dameng;
    const std::string clause = kind == DamengIndexKind::Spatial ? "SPATIAL INDEX" : "BITMAP INDEX";
    const auto parsed = compile(Dialect::Oracle, "CREATE " + clause + " idx ON roads (path)", language);
    success(*parsed);
    CHECK(parsed->model.front().ddl->damengIndexKind == kind);
    const auto generated = generateSql(parsed->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
    CHECK(generated.ok() && generated.sql.find(clause) != std::string::npos);
    success(*compile(Dialect::Oracle, generated.sql, language));
    CHECK(!generateSql(parsed->model, DialectProfile{Dialect::Oracle}).ok());
  }
}

void damengStorageClauseModel() {
  LanguageOptions language;
  language.extension = SqlExtension::Dameng;
  const std::string ddlSql = R"SQL(
CREATE TABLE "testaaa"."AAA"
(
"ID" NUMBER(10,0) NOT NULL,
"NAME" VARCHAR2(30) NOT NULL,
"AGE" NUMBER(4,0),
NOT CLUSTER PRIMARY KEY("ID")) STORAGE(ON "MAIN", CLUSTERBTR) ;
)SQL";
  const auto parsed = compile(Dialect::Oracle, ddlSql, language);
  success(*parsed);
  CHECK(parsed->model.size() == 1);
  const auto &ddl = *parsed->model.front().ddl;
  CHECK(ddl.constraints.size() == 1);
  CHECK(ddl.constraints.front().clustering == PrimaryKeyClustering::Nonclustered);
  CHECK(ddl.damengStorage && ddl.damengStorage->tablespace == std::optional<std::string>("MAIN"));
  CHECK(ddl.damengStorage->clusterBtr);
  const auto generated = generateSql(parsed->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  CHECK(generated.ok());
  CHECK(generated.sql.find("NOT CLUSTER PRIMARY KEY") != std::string::npos);
  CHECK(generated.sql.find("STORAGE(ON \"MAIN\", CLUSTERBTR)") != std::string::npos);
  success(*compile(Dialect::Oracle, generated.sql, language));
  CHECK(!generateSql(parsed->model, DialectProfile{Dialect::Oracle}).ok());
  CHECK(!compile(Dialect::Oracle, ddlSql)->ok());

  const std::string fullSql =
      "CREATE TABLE t_full (id INT PRIMARY KEY) STORAGE(INITIAL 2, NEXT 4, MINEXTENTS 1, ON MAIN, "
      "FILLFACTOR 85, BRANCH(32, 32), CLUSTERBTR, WITHOUT COUNTER, USING LONG ROW, SECTION(8), "
      "FILESIZE(64), HASHPARTMAP(4), CACHE 10, STAT NONE);";
  const auto fullParsed = compile(Dialect::Oracle, fullSql, language);
  success(*fullParsed);
  const auto &fullStorage = *fullParsed->model.front().ddl->damengStorage;
  CHECK(fullStorage.initial == 2 && fullStorage.next == 4 && fullStorage.minExtents == 1);
  CHECK(fullStorage.tablespace == std::optional<std::string>("MAIN"));
  CHECK(fullStorage.fillFactor == 85);
  CHECK(fullStorage.branch == (std::optional<std::pair<std::uint64_t, std::uint64_t>>{{32, 32}}));
  CHECK(fullStorage.clusterBtr && fullStorage.withCounter == false && fullStorage.usingLongRow == true);
  CHECK(fullStorage.section == 8 && fullStorage.fileSize == 64 && fullStorage.hashPartMap == 4);
  CHECK(fullStorage.cache == 10 && fullStorage.statNone);
  const auto fullGenerated = generateSql(fullParsed->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  CHECK(fullGenerated.ok());
  success(*compile(Dialect::Oracle, fullGenerated.sql, language));

  const auto indexParsed = compile(Dialect::Oracle,
                                   "CREATE INDEX ix_aaa ON \"testaaa\".\"AAA\" (\"NAME\") STORAGE(ON \"MAIN\", CLUSTERBTR);",
                                   language);
  success(*indexParsed);
  CHECK(indexParsed->model.front().ddl->damengStorage &&
        indexParsed->model.front().ddl->damengStorage->clusterBtr &&
        indexParsed->model.front().ddl->damengStorage->tablespace == std::optional<std::string>("MAIN"));
  const auto indexGenerated = generateSql(indexParsed->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  CHECK(indexGenerated.ok() && indexGenerated.sql.find("STORAGE(ON \"MAIN\", CLUSTERBTR)") != std::string::npos);
  success(*compile(Dialect::Oracle, indexGenerated.sql, language));

  const std::string mvSql =
      "CREATE MATERIALIZED VIEW TEST.NEW_MATERIALIZED_VIEW STORAGE(ON \"MAIN\", CLUSTERBTR)\n"
      "REFRESH FORCE ON DEMAND WITH PRIMARY KEY DISABLE QUERY REWRITE\n"
      "AS\n"
      " SELECT 1 AS  \"ID\" FROM DUAL;";
  const auto mvParsed = compile(Dialect::Oracle, mvSql, language);
  success(*mvParsed);
  const auto &mvDdl = *mvParsed->model.front().ddl;
  CHECK(mvDdl.damengStorage && mvDdl.damengStorage->tablespace == std::optional<std::string>("MAIN") &&
        mvDdl.damengStorage->clusterBtr);
  CHECK(mvDdl.oracleView &&
        mvDdl.oracleView->refresh == OracleMaterializedRefresh::Force &&
        mvDdl.oracleView->timing == OracleRefreshTiming::Demand &&
        mvDdl.oracleView->refreshIdentity == OracleMaterializedIdentity::PrimaryKey &&
        mvDdl.oracleView->queryRewrite == false);
  const auto mvGenerated = generateSql(mvParsed->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  CHECK(mvGenerated.ok() && mvGenerated.sql.find("STORAGE(ON \"MAIN\", CLUSTERBTR)") != std::string::npos);
  success(*compile(Dialect::Oracle, mvGenerated.sql, language));
  const auto mvFormatted = formatSql(Dialect::Oracle, mvSql, FormatStyle{}, FormatOptions{language});
  CHECK(mvFormatted.ok() && mvFormatted.sql.find("STORAGE") != std::string::npos);

  const auto alterParsed = compile(Dialect::Oracle, "ALTER TABLE t_full STORAGE(STAT NONE);", language);
  success(*alterParsed);
  CHECK(alterParsed->model.front().ddl->damengStorage &&
        alterParsed->model.front().ddl->damengStorage->statNone);
  const auto alterGenerated = generateSql(alterParsed->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  CHECK(alterGenerated.ok() && alterGenerated.sql.find("STORAGE(STAT NONE)") != std::string::npos);
  success(*compile(Dialect::Oracle, alterGenerated.sql, language));

  const std::string oracleStorageCases[] = {
      "CREATE INDEX idx_o ON emp (dept_id) TABLESPACE users STORAGE(INITIAL 64K);",
      "ALTER INDEX idx_o REBUILD STORAGE(INITIAL 64K);",
      "CREATE TABLE emp_pk (id NUMBER, CONSTRAINT pk_emp PRIMARY KEY (id) USING INDEX TABLESPACE users STORAGE(INITIAL 64K));",
      "CREATE TABLE emp_part (id NUMBER) PARTITION BY RANGE (id) (PARTITION p1 VALUES LESS THAN (100) STORAGE(INITIAL 64K));",
      "ALTER TABLE emp_part ADD PARTITION p2 VALUES LESS THAN (200) STORAGE(INITIAL 64K);",
      "CREATE MATERIALIZED VIEW LOG ON emp TABLESPACE users STORAGE(INITIAL 64K) WITH PRIMARY KEY;",
  };
  for (const auto &sql : oracleStorageCases) {
    success(*compile(Dialect::Oracle, sql));
  }
}

void alterTableMaintenanceModel() {
  struct Example {
    DialectProfile profile;
    std::string_view source;
    std::string_view expectedClause;
  };
  const Example examples[] = {
      {{Dialect::PostgreSQL}, "ALTER TABLE items CLUSTER ON items_idx, DROP CONSTRAINT IF EXISTS unused",
       "CLUSTER ON \"items_idx\", DROP CONSTRAINT IF EXISTS \"unused\""},
      {{Dialect::PostgreSQL}, "ALTER TABLE items SET WITHOUT CLUSTER", "SET WITHOUT CLUSTER"},
      {{Dialect::PostgreSQL}, "ALTER TABLE items SET UNLOGGED", "SET UNLOGGED"},
      {{Dialect::PostgreSQL}, "ALTER TABLE items SET LOGGED", "SET LOGGED"},
      {{Dialect::PostgreSQL}, "ALTER TABLE items SET ACCESS METHOD heap", "SET ACCESS METHOD \"heap\""},
      {{Dialect::PostgreSQL}, "ALTER TABLE items SET ACCESS METHOD DEFAULT", "SET ACCESS METHOD DEFAULT"},
      {{Dialect::PostgreSQL}, "ALTER TABLE items SET TABLESPACE pg_default", "SET TABLESPACE \"pg_default\""},
      {{Dialect::Oracle}, "ALTER TABLE items DROP CONSTRAINT item_ck ONLINE", "DROP CONSTRAINT \"ITEM_CK\" ONLINE"},
      {{Dialect::MySQL}, "ALTER TABLE items DROP FOREIGN KEY parent_fk", "DROP FOREIGN KEY `parent_fk`"},
      {{Dialect::Oracle}, "ALTER TABLE items DROP UNIQUE (tenant_id, item_id) CASCADE KEEP INDEX",
       "DROP UNIQUE (\"TENANT_ID\", \"ITEM_ID\") CASCADE KEEP INDEX"},
      {{Dialect::Oracle}, "ALTER TABLE items MODIFY CONSTRAINT item_ck INITIALLY IMMEDIATE NORELY DISABLE NOVALIDATE",
       "MODIFY CONSTRAINT \"ITEM_CK\" INITIALLY IMMEDIATE NORELY DISABLE NOVALIDATE"},
      {{Dialect::Oracle}, "ALTER TABLE items MODIFY PRIMARY KEY INITIALLY DEFERRED",
       "MODIFY PRIMARY KEY INITIALLY DEFERRED"},
      {{Dialect::Oracle}, "ALTER TABLE items MODIFY UNIQUE (item_id) DISABLE NOVALIDATE CASCADE",
       "MODIFY UNIQUE (\"ITEM_ID\") DISABLE NOVALIDATE CASCADE"},
      {{Dialect::Oracle, SqlExtension::Dameng}, "ALTER TABLE items MODIFY CONSTRAINT item_key TO UNIQUE (item_id) RESTRICT",
       "MODIFY CONSTRAINT \"ITEM_KEY\" TO UNIQUE (\"ITEM_ID\") RESTRICT"},
      {{Dialect::Oracle, SqlExtension::Dameng}, "ALTER TABLE items ALTER COLUMN item_key SET DEFAULT ON NULL 17",
       "ALTER COLUMN \"ITEM_KEY\" SET DEFAULT ON NULL 17"},
      {{Dialect::Oracle, SqlExtension::Dameng}, "ALTER TABLE items ALTER COLUMN note SET NOT VISIBLE",
       "ALTER COLUMN \"NOTE\" SET NOT VISIBLE"},
      {{Dialect::Oracle, SqlExtension::Dameng}, "ALTER TABLE items ALTER COLUMN note SET NULL",
       "ALTER COLUMN \"NOTE\" SET NULL"},
      {{Dialect::Oracle, SqlExtension::Dameng}, "ALTER TABLE items MODIFY CONSTRAINT item_key ENABLE VALIDATE",
       "MODIFY CONSTRAINT \"ITEM_KEY\" ENABLE VALIDATE"},
      {{Dialect::Oracle, SqlExtension::Dameng}, "ALTER TABLE items DROP CONSTRAINT item_key CASCADE DROP INDEX",
       "DROP CONSTRAINT \"ITEM_KEY\" CASCADE DROP INDEX"},
      {{Dialect::SQLServer}, "ALTER TABLE items DROP CONSTRAINT IF EXISTS ck, ck_required, COLUMN old_id, old_name",
       "DROP CONSTRAINT IF EXISTS [ck], CONSTRAINT [ck_required], COLUMN [old_id], COLUMN [old_name]"},
  };
  for (const auto &example : examples) {
    LanguageOptions language;
    language.extension = example.profile.extension;
    const auto original = compile(example.profile.dialect, std::string(example.source), language);
    success(*original);
    const auto sql = generateSql(original->model, example.profile);
    CHECK(sql.ok() && sql.sql.find(example.expectedClause) != std::string::npos);
    const auto reread = compile(example.profile.dialect, sql.sql, language);
    success(*reread);
    const auto &before = original->model.front().ddl->actions;
    const auto &after = reread->model.front().ddl->actions;
    CHECK(before.size() == after.size());
    for (std::size_t i = 0; i < before.size(); ++i) {
      CHECK(before[i].kind == after[i].kind && before[i].name == after[i].name);
      CHECK(before[i].dropBehavior == after[i].dropBehavior && before[i].ifExists == after[i].ifExists);
      CHECK(before[i].constraintIndexDrop == after[i].constraintIndexDrop);
      CHECK(before[i].oracleConstraintDropOnline == after[i].oracleConstraintDropOnline);
      CHECK(before[i].defaultOnNull == after[i].defaultOnNull);
      if (before[i].defaultOnNull) CHECK(!generateSql(original->model, Dialect::PostgreSQL).ok());
      CHECK(bool(before[i].constraintModification) == bool(after[i].constraintModification));
      if (before[i].constraintModification) {
        const auto &state = *before[i].constraintModification;
        const auto &actual = *after[i].constraintModification;
        CHECK(state.initiallyDeferred == actual.initiallyDeferred && state.rely == actual.rely);
        CHECK(state.enabled == actual.enabled && state.validateExisting == actual.validateExisting);
        CHECK(!generateSql(original->model, Dialect::PostgreSQL).ok());
      }
      CHECK(bool(before[i].constraint) == bool(after[i].constraint));
      if (before[i].constraint) {
        CHECK(before[i].constraint->kind == after[i].constraint->kind);
        CHECK(before[i].constraint->columns == after[i].constraint->columns);
      }
    }
  }
}

void postgresTableInheritance() {
  constexpr auto pg = Dialect::PostgreSQL;
  const NameResolutionContext names{"app", "public", pg};
  ScriptContext session(pg, nullptr, names);
  const auto apply = [&](std::string sql) {
    auto compilation = compile(pg, std::move(sql), {}, &session, names);
    success(*compilation);
    for (const auto root : compilation->model.roots) CHECK(!session.observe(compilation->model, root));
    return compilation;
  };
  apply("CREATE TABLE public.entry_base (entry_id INTEGER NOT NULL, tag TEXT);");
  const auto child = apply("CREATE TABLE entry_child (own_id BIGINT) INHERITS (public.entry_base);");
  const auto &inheritance = *child->model.front().ddl->postgresInheritance;
  CHECK(inheritance.parents.size() == 1);
  CHECK((inheritance.parents.front().name == std::vector<std::string>{"public", "entry_base"}));
  CHECK(child->source.slice(inheritance.parents.front().origin) == "public.entry_base");
  const auto shape = session.findTable(names, {"entry_child"});
  CHECK(shape && shape->complete && shape->arityKnown);
  CHECK(shape->columns.size() == 3 && shape->columns[0].name == "entry_id" && shape->columns[2].name == "own_id");
  CHECK(shape->columns[0].nonNullKnown && shape->columns[0].sqlType->bits == 32);
  CHECK(shape->postgresInheritedParents && shape->postgresInheritedParents->size() == 1);
  const auto parent = session.findTable(names, {"entry_base"});
  CHECK(parent && !parent->noDescendantsKnown);
  CHECK(shape->postgresInheritedParents->front() == parent->postgresTableIdentity);
  CHECK(dumpAST(*child).find("\"postgresInheritance\"") != std::string::npos);
  CHECK(dumpModel(*child).find("\"postgresInheritance\"") != std::string::npos);
  const auto emitted = generateSql(child->model, pg);
  CHECK(emitted.ok());
  CHECK(emitted.sql.find("INHERITS (") != std::string::npos);
  success(*compile(pg, emitted.sql, {}, &session, names));
  CHECK(!generateSql(child->model, Dialect::MySQL).ok());
}

void postgresBulkTablespaceMove() {
  constexpr auto pg = Dialect::PostgreSQL;
  const auto original = compile(pg, "ALTER TABLE ALL IN TABLESPACE archive OWNED BY analyst, CURRENT_USER "
                                    "SET TABLESPACE pg_default NOWAIT;");
  success(*original);
  const auto &move = *original->model.front().ddl->postgresTablespaceMove;
  CHECK(move.from == "archive" && move.to == "pg_default" && move.nowait);
  CHECK(move.owners.size() == 2 && move.owners[0].name == "analyst");
  CHECK(move.owners[1].kind == PgRoleReferenceKind::CurrentUser);
  CHECK(dumpModel(*original).find("\"postgresTablespaceMove\"") != std::string::npos);
  const auto emitted = generateSql(original->model, pg);
  CHECK(emitted.ok());
  success(*compile(pg, emitted.sql));
  CHECK(!generateSql(original->model, Dialect::MySQL).ok());
}

void mySqlInnoDbTablespaces() {
  constexpr auto mysql = Dialect::MySQL;
  const auto original = compile(mysql,
      "CREATE TABLESPACE shop_space ADD DATAFILE 'shop_space.ibd' AUTOEXTEND_SIZE=4M "
      "FILE_BLOCK_SIZE=16384 ENGINE=InnoDB; "
      "CREATE UNDO TABLESPACE shop_undo ADD DATAFILE 'shop_undo.ibu'; "
      "ALTER UNDO TABLESPACE shop_undo SET INACTIVE;");
  success(*original);
  CHECK(original->model.roots.size() == 3);
  const auto &general = *original->model.front().ddl->mySqlTablespace;
  CHECK(!general.undo && general.file == "shop_space.ibd" && general.engineWritten);
  CHECK(general.autoextend == 4 * 1024 * 1024 && general.blockSize == 16384);
  const auto &mark = *original->model.at(original->model.roots.back() - 1).ddl->mySqlTablespace;
  CHECK(mark.undo && mark.active == false);
  CHECK(original->model.front().transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(dumpModel(*original).find("\"mySqlInnoDbTablespace\"") != std::string::npos);
  const auto formatted = formatSql(mysql, original->source.text());
  CHECK(formatted.ok());
  success(*compile(mysql, formatted.sql));
  const auto emitted = generateSql(original->model, mysql);
  CHECK(emitted.ok());
  success(*compile(mysql, emitted.sql));
  CHECK(!generateSql(original->model, Dialect::PostgreSQL).ok());
  const auto selection = compile(mysql, "USE `shop records`;");
  success(*selection);
  CHECK(selection->model.front().useSchema == "shop records");
  CHECK(selection->model.front().transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  const auto regenerated = generateSql(selection->model, mysql);
  CHECK(regenerated.ok() && regenerated.sql.find("USE `shop records`") != std::string::npos);
  CHECK(!generateSql(selection->model, Dialect::PostgreSQL).ok());
}

void sqlServerTopExpressions() {
  constexpr auto ms = Dialect::SQLServer;
  const auto source = compile(ms, "SELECT TOP (SELECT 25) PERCENT 17; "
                                  "DELETE TOP (40.5) PERCENT FROM orders WHERE id = 1;");
  success(*source);
  CHECK(source->model.roots.size() == 2);
  const auto &select = source->model.at(source->model.roots.front() - 1);
  CHECK(select.limitSyntax == LimitSyntax::Top && select.limitUnit == RowLimitUnit::Percent);
  CHECK(select.expressions.at(select.limit).kind == ExprKind::Subquery);
  const auto sql = generateSql(source->model, ms);
  CHECK(sql.ok() && sql.sql.find(" PERCENT") != std::string::npos);
  success(*compile(ms, sql.sql));
  CHECK(!generateSql(source->model, Dialect::PostgreSQL).ok());
}

void sqlServerPartitionSwitchModel() {
  constexpr auto ms = Dialect::SQLServer;
  const auto source = compile(ms, "ALTER TABLE dbo.staging SWITCH PARTITION 1 + 2 TO dbo.history PARTITION 4 "
                                  "WITH (WAIT_AT_LOW_PRIORITY (MAX_DURATION = 5 MINUTES, ABORT_AFTER_WAIT = SELF));");
  success(*source);
  const auto &statement = source->model.front();
  CHECK(statement.ddl && statement.ddl->sqlServerTableSwitch);
  CHECK(statement.transactionEffect == TransactionEffect::TransactionalDdl);
  const auto &action = *statement.ddl->sqlServerTableSwitch;
  const std::vector<std::string> target{"dbo", "history"};
  CHECK(action.target == target && action.sourcePartition && action.targetPartition);
  CHECK(action.wait && action.wait->duration == 5 && action.wait->abort == SqlServerIndexWaitAbort::Self);
  CHECK(source->source.slice(action.targetOrigin) == "dbo.history");
  const auto sql = generateSql(source->model, ms);
  CHECK(sql.ok());
  CHECK(sql.sql.find("TO [dbo].[history] PARTITION 4") != std::string::npos);
  const auto reread = compile(ms, sql.sql);
  success(*reread);
  CHECK(reread->model.front().ddl->sqlServerTableSwitch->target == action.target);
  CHECK(!generateSql(source->model, Dialect::PostgreSQL).ok());
}

void mysqlTableStorageModel() {
  constexpr auto dialect = Dialect::MySQL;
  const auto script = compile(dialect,
      "CREATE TABLE labels (caption VARCHAR(20)); "
      "ALTER TABLE labels DEFAULT CHARACTER SET latin1; "
      "SELECT caption FROM labels; "
      "ALTER TABLE labels CONVERT TO CHARACTER SET BINARY; "
      "SELECT caption FROM labels;");
  success(*script);
  const auto columnTypeAt = [&](std::size_t root) {
    const auto &query = script->model.at(script->model.roots.at(root) - 1);
    return query.expressions.at(query.projections.front().expression).type;
  };
  CHECK(columnTypeAt(2) == ValueType::String);
  CHECK(columnTypeAt(4) == ValueType::Binary);
  const auto conversion = compile(dialect, "ALTER TABLE labels CONVERT TO CHARACTER SET DEFAULT COLLATE latin1_bin;");
  success(*conversion);
  const auto &options = *conversion->model.front().ddl->actions.front().mysqlTableCharacterSet;
  CHECK(options.convertsColumns && options.databaseDefault && options.collation == "latin1_bin");
  const auto emitted = generateSql(conversion->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("CONVERT TO CHARACTER SET DEFAULT COLLATE `latin1_bin`") != std::string::npos);
  success(*compile(dialect, emitted.sql));
}

void sqlServerPartitionDdlModel() {
  constexpr auto dialect = Dialect::SQLServer;
  const auto source = compile(dialect, "CREATE PARTITION FUNCTION events_by_id (int) AS RANGE RIGHT FOR VALUES (10, 20); "
                                      "CREATE PARTITION SCHEME events_by_id_ps AS PARTITION events_by_id ALL TO ([PRIMARY]);");
  success(*source);
  const auto &function = *source->model.front().ext().sqlServerPartitionDdl;
  CHECK(function.name == "events_by_id" && function.rangeRight == true && function.boundaries.size() == 2);
  CHECK(function.parameterType && function.parameterType->name == std::vector<std::string>{"int"});
  const auto &scheme = *source->model.at(source->model.roots.back() - 1).ext().sqlServerPartitionDdl;
  CHECK(scheme.function == function.name && scheme.allFilegroups && scheme.filegroups == std::vector<std::string>{"PRIMARY"});
  CHECK(dumpModel(*source).find("\"sqlServerPartitionDdl\"") != std::string::npos);
  const auto emitted = generateSql(source->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(source->model, Dialect::PostgreSQL).ok());
}

void sqlServerTablePlacementAndLookup() {
  constexpr auto dialect = Dialect::SQLServer;
  const auto original = compile(dialect,
      "CREATE TABLE dbo.events (id INT NOT NULL) ON [ps_day](id); "
      "SELECT [master].$partition.[pf_day](id) AS part FROM dbo.events;");
  success(*original);
  const auto &placement = *original->model.front().ddl->sqlServerTablePlacement;
  CHECK(placement.dataSpace == "ps_day" && placement.partitionColumn == "id");
  const auto &query = original->model.at(original->model.roots.back() - 1);
  const auto &value = query.expressions.at(query.projections.front().expression);
  CHECK(value.kind == ExprKind::SqlServerPartitionValue && value.type == ValueType::Integer);
  CHECK(original->model.types.get(value.sqlType).bits == 32);
  const std::vector<std::string> name{"master", "pf_day"};
  CHECK(value.name == name && value.operands.size() == 1);
  const auto sql = generateSql(original->model, dialect);
  CHECK(sql.ok() && sql.sql.find("[master].$PARTITION.[pf_day](") != std::string::npos);
  success(*compile(dialect, sql.sql));
  CHECK(!generateSql(original->model, Dialect::PostgreSQL).ok());
}

void openGaussDatabaseProperties() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  language.openGaussMode = OpenGaussMode::PostgreSql;
  const std::string source = "create database app_b with encoding 'UTF8' dbcompatibility='b' connection limit 15;";
  const auto parsed = compile(dialect, source, language);
  success(*parsed);
  const auto &root = parsed->model.front();
  CHECK(root.transactionEffect == TransactionEffect::ForbiddenInTransaction);
  CHECK(root.ddl && root.ddl->postgresNamespace);
  const auto &option = root.ddl->postgresNamespace->options.at(1);
  CHECK(option.kind == PgDatabaseOptionKind::OpenGaussCompatibility);
  CHECK(std::get<OpenGaussMode>(option.value) == OpenGaussMode::MySql);
  CHECK(parsed->source.slice(option.origin) == "dbcompatibility='b'");
  CHECK(!checkSqlScript(dialect, "BEGIN; " + source + " ROLLBACK;", language).ok());
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok() && emitted.sql.find("DBCOMPATIBILITY 'B'") != std::string::npos);
  success(*compile(dialect, emitted.sql, language));
  FormatOptions formatting;
  formatting.language = language;
  const auto formatted = formatSql(dialect, source, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("DBCOMPATIBILITY") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK(!compile(dialect, source)->ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  conversion.language.openGaussVersion = parseEngineVersion("7.0");
  const auto downgraded = convertSql(dialect, dialect, "CREATE DATABASE IF NOT EXISTS app DBCOMPATIBILITY 'PG';", conversion);
  CHECK(!downgraded.ok() && downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  const auto parsedM = compile(dialect, "CREATE DATABASE app_m DBCOMPATIBILITY 'm';", language);
  success(*parsedM);
  const auto &optionM = parsedM->model.front().ddl->postgresNamespace->options.at(0);
  CHECK(optionM.kind == PgDatabaseOptionKind::OpenGaussCompatibility);
  CHECK(std::get<OpenGaussMode>(optionM.value) == OpenGaussMode::GaussMySql);
  const auto emittedM = generateSql(parsedM->model, profile);
  CHECK(emittedM.ok() && emittedM.sql.find("DBCOMPATIBILITY 'M'") != std::string::npos);
  success(*compile(dialect, emittedM.sql, language));
}

void openGaussUpsert() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "stats", {{"id", ValueType::Integer}, {"qty", ValueType::Integer}}});
  catalog.tables.front().primaryKeyKnown = true;
  catalog.tables.front().primaryKey = {"id"};
  const NameResolutionContext names{"app", "public", dialect};
  const std::string insert = "INSERT INTO stats AS s (id, qty) VALUES(1, 2) ON DUPLICATE KEY UPDATE ";
  const auto checked = [&](const std::string &suffix) { return compile(dialect, insert + suffix, language, &catalog, names); };
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::GaussMySql,
                          OpenGaussMode::Teradata, OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto source = insert + "qty=VALUES(qty) WHERE qty < 9;";
    const auto parsed = compile(dialect, source, language, &catalog, names);
    success(*parsed);
    const auto &root = parsed->model.front();
    const auto &arm = root.conflicts.front();
    const auto &incoming = root.expressions.at(arm.assignments.front().value);
    CHECK(arm.action == ConflictAction::DuplicateKey && arm.where);
    CHECK(incoming.postgresOrEmpty().openGaussIncomingValue && parsed->model.types.get(incoming.sqlType).family == TypeFamily::Integer);
    CHECK(dumpAST(*parsed).find("\"openGaussIncomingValue\":true") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"openGaussIncomingValue\":true") != std::string::npos);
    const auto emitted = generateSql(parsed->model, profile);
    CHECK(emitted.ok() && emitted.sql.find("VALUES(") != std::string::npos);
    success(*compile(dialect, emitted.sql, language, &catalog, names));
    const auto nothing = checked("NOTHING;");
    success(*nothing);
    CHECK(nothing->model.front().conflicts.front().action == ConflictAction::DuplicateKeyNothing);
    CHECK(!checked("NOTHING RETURNING id;")->syntaxValid);
    CHECK(!compile(dialect, "WITH w AS (SELECT 1) " + source, language)->syntaxValid);
    CHECK(has(*checked("qty=VALUES(unavailable);"), DiagnosticCode::UnknownColumn));
    CHECK(checked("qty=VALUES(qty)+1;")->ok() == isMySqlOpenGaussMode(mode));
    CHECK(checked("id=3;")->ok() == isMySqlOpenGaussMode(mode));
    CHECK(checked("qty=EXCLUDED.qty+1;")->ok() == !isMySqlOpenGaussMode(mode));
  }
  const std::string conflict = "INSERT INTO stats VALUES(1, 2) ON CONFLICT (id) DO UPDATE SET qty=EXCLUDED.qty;";
  CHECK(has(*compile(dialect, conflict, language), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.targetLanguage = language;
  language.openGaussVersion = parseEngineVersion("7.0");
  conversion.language = language;
  success(*compile(dialect, conflict, language, &catalog, names));
  const auto invalid = convertSql(dialect, dialect, conflict, conversion);
  CHECK(!invalid.ok() && invalid.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
}

void oracleSqlMacroDescriptors() {
  constexpr auto dialect = Dialect::Oracle;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "METRICS", {{"ID", ValueType::Integer}}});
  const NameResolutionContext names{"app", "APP", dialect};
  ScriptContext script(dialect, &catalog, names);
  const auto macro = compileRoutine(dialect,
      "CREATE FUNCTION select_rows(p_rows DBMS_TF.TABLE_T, p_attrs DBMS_TF.COLUMNS_T) "
      "RETURN VARCHAR2 SQL_MACRO(TABLE) AS BEGIN RETURN 'SELECT * FROM p_rows'; END;");
  CHECK(macro.ok());
  CHECK(!script.observe(macro));
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, {}, &script, names); };
  const auto cte = run("WITH s AS (SELECT 7 id FROM sys.dual) "
      "SELECT id FROM select_rows(p_attrs=>COLUMNS(id,unused), p_rows=>s)");
  success(*cte);
  const auto &root = cte->model.at(cte->model.roots.front()-1);
  const auto &call = root.expressions.at(root.tables.front().oracleRowSource->syntax.value);
  const auto &columns = root.expressions.at(root.expressions.at(call.operands.at(0)).operands.front());
  const auto &relation = root.expressions.at(root.expressions.at(call.operands.at(1)).operands.front());
  CHECK(columns.oracleOrEmpty().macroOperand && columns.oracleOrEmpty().macroOperand->kind == OracleMacroOperandKind::ColumnNames);
  CHECK(relation.oracleOrEmpty().macroOperand && relation.oracleOrEmpty().macroOperand->relation &&
        relation.oracleOrEmpty().macroOperand->relation->columns.front().name == "ID");
  const auto generated = generateSql(cte->model, dialect);
  CHECK(generated.ok() && generated.sql.find("COLUMNS(") != std::string::npos);
  success(*run(generated.sql));
  const auto converted = convertSql(dialect, dialect,
      "CREATE FUNCTION select_rows(p_rows DBMS_TF.TABLE_T, p_attrs DBMS_TF.COLUMNS_T) "
      "RETURN VARCHAR2 SQL_MACRO(TABLE) AS BEGIN RETURN 'SELECT * FROM p_rows'; END;\n/\n"
      "WITH s AS (SELECT 7 id FROM dual) SELECT id FROM select_rows(s,COLUMNS(id,unused));");
  CHECK(converted.ok());
  success(*run("SELECT id FROM select_rows(APP.METRICS,COLUMNS(id))"));
  CHECK(has(*run("SELECT id FROM select_rows('APP.METRICS',COLUMNS(id))"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT id FROM select_rows(METRICS,COLUMNS(METRICS.id))"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT id FROM select_rows(METRICS,COLUMNS())"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT id FROM select_rows(METRICS,1)"), DiagnosticCode::InvalidQueryShape));
}

void cteLexicalScopes() {
  const std::string sql = "WITH visible_data(id) AS (SELECT 1), "
      "inner_data(id) AS (WITH \"VISIBLE_DATA\"(id) AS (SELECT 2) SELECT id FROM visible_data), "
      "sibling_data(id) AS (SELECT id FROM visible_data) "
      "SELECT inner_data.id, sibling_data.id FROM inner_data CROSS JOIN sibling_data;";
  for (const auto profile : {DialectProfile{Dialect::PostgreSQL}, DialectProfile{Dialect::SQLite},
                             DialectProfile{Dialect::PostgreSQL, SqlExtension::DuckDb}}) {
    LanguageOptions language;
    language.extension = profile.extension;
    const bool caseSensitive = profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::None;
    const auto parsed = compile(profile.dialect, sql, language);
    success(*parsed);
    const auto &root = parsed->model.front();
    const auto outer = root.ctes.front().query;
    const auto &inner = parsed->model.at(root.ctes[1].query-1);
    const auto &sibling = parsed->model.at(root.ctes[2].query-1);
    CHECK(inner.tables.front().query == (caseSensitive ? outer : inner.ctes.front().query));
    CHECK(sibling.tables.front().query == outer);
    const auto duplicate = compile(profile.dialect, "WITH a AS (SELECT 1), \"A\" AS (SELECT 2) SELECT * FROM a;", language);
    CHECK(duplicate->ok() == caseSensitive);
    if (!caseSensitive) CHECK(has(*duplicate, DiagnosticCode::DuplicateAlias));
  }
}

void longCteTypeDependencies() {
  for (const auto profile : {DialectProfile{Dialect::PostgreSQL}, DialectProfile{Dialect::SQLite},
                             DialectProfile{Dialect::MySQL}, DialectProfile{Dialect::PostgreSQL, SqlExtension::DuckDb},
                             DialectProfile{Dialect::PostgreSQL, SqlExtension::OpenGauss}}) {
    const int last = profile.dialect == Dialect::MySQL ? 40 : 160;
    std::string sql = "WITH step0 AS (SELECT 1 AS amount)";
    for (int i = 1; i <= last; ++i)
      sql += ", step" + std::to_string(i) + " AS (SELECT amount+1 AS amount FROM step" + std::to_string(i-1) + ")";
    sql += " SELECT amount FROM step" + std::to_string(last) + ";";
    LanguageOptions language;
    language.extension = profile.extension;
    const auto parsed = compile(profile.dialect, sql, language);
    success(*parsed);
    CHECK(parsed->model.front().ctes.size() == std::size_t(last+1));
    CHECK(parsed->model.types.get(projection(*parsed).sqlType).family == TypeFamily::Integer);
  }
}

void mySqlExpandedSelectNesting() {
  std::string prefix = "WITH step0 AS (SELECT 1 AS amount)";
  for (int i = 1; i < 64; ++i)
    prefix += ", step" + std::to_string(i) + " AS (SELECT amount+1 AS amount FROM step" + std::to_string(i-1) + ")";
  constexpr auto mysql = Dialect::MySQL;
  success(*compile(mysql, prefix + " SELECT 1;"));
  success(*compile(mysql, prefix + " SELECT amount FROM step62;"));
  const auto direct = prefix + " SELECT amount FROM step63;";
  const auto expanded = compile(mysql, direct);
  CHECK(expanded->syntaxValid && has(*expanded, DiagnosticCode::InvalidQueryShape));
  CHECK(expanded->source.slice(expanded->diagnostics.front().range) == "step63");
  CHECK(has(*compile(mysql, prefix + " SELECT (SELECT amount FROM step62);"), DiagnosticCode::InvalidQueryShape));
  success(*compile(Dialect::PostgreSQL, direct));
  const auto converted = convertSql(Dialect::PostgreSQL, mysql, direct);
  CHECK(!converted.ok() && converted.sql.empty());
  CHECK(converted.diagnostics.front().message.find("63 nested SELECT") != std::string::npos);
}

void openGaussJsonOperatorCapabilities() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::OpenGauss};
  LanguageOptions language;
  language.extension = profile.extension;
  language.openGaussVersion = parseEngineVersion("5.0.3");
  const std::string read = R"sql(SELECT '{"a": 2}'::jsonb -> 'a' AS doc,
     '{"a":{"b":2}}'::json #>> ARRAY['a','b'] AS value,
     'hello:1'::tsvector @@ 'hello'::tsquery AS matched,
     '[1,2,3]'::jsonb -> -1 AS trailing)sql";
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::GaussMySql,
                          OpenGaussMode::Teradata, OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto parsed = compile(dialect, read, language);
    success(*parsed);
    CHECK(postgresNativeType(parsed->model.types.get(projection(*parsed).sqlType), "jsonb"));
    CHECK(valueCategory(parsed->model.types.get(projection(*parsed, 1).sqlType)) == ValueType::String);
    CHECK(parsed->model.types.get(projection(*parsed, 2).sqlType).family == TypeFamily::Boolean);
    CHECK(parsed->model.types.get(projection(*parsed, 3).sqlType).nullability == Nullability::Nullable);
    const auto emitted = generateSql(parsed->model, profile);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql, language));
    for (const auto *statement : {
           "SELECT '{}'::jsonb @? '$.a';", "SELECT '{}'::jsonb @@ '$.a == 1';",
           "SELECT '{}'::jsonb || '{}'::jsonb;", "SELECT '{}'::jsonb - 'key';",
           "SELECT '{}'::jsonb #- ARRAY['a'];", "SELECT ('{}'::jsonb)['a'];"}) {
      const auto invalid = compile(dialect, statement, language);
      CHECK(invalid->syntaxValid && has(*invalid, DiagnosticCode::UnsupportedSyntax));
      success(*compile(dialect, statement));
    }
  }
  LanguageOptions old;
  old.postgresMajor = 13;
  CHECK(has(*compile(dialect, "SELECT ('{}'::jsonb)['a'];", old), DiagnosticCode::UnsupportedVersion));
}

void oraclePackageSqlMacros() {
  constexpr auto dialect = Dialect::Oracle;
  const std::string specification =
      "CREATE PACKAGE reporting AS "
      "FUNCTION scale_score(p NUMBER) RETURN VARCHAR2 sql_macro(scalar); "
      "FUNCTION input_rows(t DBMS_TF.TABLE_T, cols DBMS_TF.COLUMNS_T) RETURN VARCHAR2 SQL_MACRO(TABLE); "
      "END reporting;";
  const std::string body =
      "CREATE PACKAGE BODY reporting AS "
      "FUNCTION scale_score(p NUMBER) RETURN VARCHAR2 AS BEGIN RETURN 'scale_score.p * 2'; END; "
      "FUNCTION input_rows(t DBMS_TF.TABLE_T, cols DBMS_TF.COLUMNS_T) RETURN VARCHAR2 sql_macro(TABLE) AS "
      "BEGIN RETURN 'SELECT * FROM t'; END; END reporting;";
  const auto spec = compile(dialect, specification);
  success(*spec);
  CHECK(spec->model.front().package->declarations.front().oracleSqlMacro->kind == OracleSqlMacroKind::Scalar);
  CHECK(dumpAST(*spec).find("\"oracleSqlMacro\":\"table\"") != std::string::npos);
  const auto packageBody = compileRoutine(dialect, body);
  CHECK(packageBody.ok());
  CHECK(dumpRoutineModel(packageBody).find("\"oracleSqlMacro\":\"table\"") != std::string::npos);
  const auto prefix = specification + "\n/\n" + body + "\n/\n";
  const auto sql = prefix +
      "SELECT reporting.scale_score(7) FROM sys.dual; "
      "SELECT dummy FROM reporting.input_rows(sys.dual,COLUMNS(dummy,unused));";
  const auto script = checkSqlScript(dialect, sql);
  CHECK(script.ok() && script.oracleSqlMacroAttributes.size() == 3);
  const auto converted = convertSql(dialect, dialect, sql);
  CHECK(converted.ok() && converted.sql.find("COLUMNS(") != std::string::npos);
  CHECK(checkSqlScript(dialect, converted.sql).ok());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  CHECK(!checkSqlScript(dialect, prefix + "SELECT * FROM reporting.scale_score(7);").ok());
  CHECK(!checkSqlScript(dialect, prefix + "SELECT reporting.input_rows(sys.dual,COLUMNS(dummy)) FROM sys.dual;").ok());
  const auto invalid = compile(dialect, "CREATE PACKAGE bad AUTHID CURRENT_USER AS "
      "FUNCTION f RETURN VARCHAR2 SQL_MACRO; END;");
  CHECK(has(*invalid, DiagnosticCode::InvalidQueryShape));
  const auto invalidType = compile(dialect, "CREATE PACKAGE bad AS FUNCTION f RETURN NUMBER SQL_MACRO; END;");
  CHECK(has(*invalidType, DiagnosticCode::InvalidQueryShape));
  LanguageOptions old;
  old.oracleMajor = 19;
  old.oracleReleaseUpdate = 7;
  CHECK(has(*compile(dialect, specification, old), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "CREATE PACKAGE legacy AS FUNCTION f RETURN VARCHAR2 SQL_MACRO; END;", old));
}

void cockroachNativeUpsert() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items",
      {{"id", ValueType::Integer}, {"qty", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const std::string upsert = "upsert into items as i(id,qty) values(1,2) returning nothing;";
  const auto parsed = compile(dialect, upsert, language, &catalog, names);
  success(*parsed);
  const auto &root = parsed->model.front();
  CHECK(root.kind == StatementKind::Insert && root.ext().cockroachUpsert && root.ext().cockroachReturningNothing);
  CHECK(parsed->source.slice(*root.ext().cockroachUpsert) == "upsert");
  CHECK(root.conflicts.empty() && root.returning.empty());
  CHECK(dumpAST(*parsed).find("\"cockroachUpsert\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"cockroachReturningNothing\"") != std::string::npos);
  CHECK(!generateSql(parsed->model, dialect).ok());
  FormatOptions formatting;
  formatting.language = language;
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  for (const auto &source : {upsert,
         std::string("UPSERT INTO items DEFAULT VALUES RETURNING id;"),
         std::string("WITH batch AS (SELECT 1 AS id, 2 AS qty) UPSERT INTO items(id,qty) SELECT id,qty FROM batch;"),
         std::string("WITH r AS (UPSERT INTO items(id,qty) VALUES(1,2) RETURNING qty) SELECT qty FROM r;"),
         std::string("DELETE FROM items WHERE id=1 RETURNING NOTHING;")}) {
    const auto compiled = compile(dialect, source, language, &catalog, names);
    success(*compiled);
    const auto printed = generateSql(compiled->model, profile);
    CHECK(printed.ok());
    success(*compile(dialect, printed.sql, language, &catalog, names));
    CHECK(convertSql(dialect, dialect, source, conversion).ok());
    const auto formatted = formatSql(dialect, source, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  }
  CHECK(!compile(dialect, upsert)->ok());
  CHECK(!compile(dialect, "UPSERT INTO items VALUES(1,2) ON CONFLICT DO NOTHING;", language)->syntaxValid);
  CHECK(!compile(dialect, "UPSERT INTO items(id,qty) OVERRIDING SYSTEM VALUE VALUES(1,2);", language)->syntaxValid);
  conversion.targetLanguage = LanguageOptions{};
  CHECK(!convertSql(dialect, dialect, upsert, conversion).ok());
}

void cockroachHistoricalReads() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"new_qty", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, language, &catalog, names); };
  CHECK(has(*run("SELECT old_qty FROM items"), DiagnosticCode::UnknownColumn));
  const std::string read = "WITH s AS (SELECT old_qty FROM previous_items) "
      "SELECT old_qty FROM s AS OF SYSTEM TIME 1710000000000000000.000";
  const auto parsed = run(read);
  success(*parsed);
  CHECK(parsed->model.front().context.cockroachHistoricalRead && parsed->model.front().systemTime);
  const auto &cte = parsed->model.at(parsed->model.front().ctes.front().query - 1);
  CHECK(cte.context.cockroachHistoricalRead && !cte.tables.front().definition && !cte.catalogChecked);
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok() && emitted.sql.find("AS OF SYSTEM TIME") != std::string::npos);
  success(*run(emitted.sql));
  CHECK(!generateSql(parsed->model, dialect).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(dialect, dialect, read, conversion).ok());
  const auto joined = convertSql(dialect, dialect, "SELECT i.old_qty FROM items AS i JOIN other o "
      "ON o.id = i.id AS OF SYSTEM TIME 100", conversion);
  CHECK(joined.ok());
  success(*run(joined.sql));
  success(*run("SELECT * FROM (SELECT old_qty FROM items AS OF SYSTEM TIME 100.0) s AS OF SYSTEM TIME 100"));
  CHECK(has(*run("SELECT * FROM (SELECT old_qty FROM items AS OF SYSTEM TIME 100) s"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT * FROM (SELECT old_qty FROM items AS OF SYSTEM TIME 100) s AS OF SYSTEM TIME 101"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT * FROM items AS OF SYSTEM TIME 100 UNION ALL SELECT 1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME 100 FOR UPDATE"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME 100 LIMIT 1 FOR UPDATE"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME $1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT old_qty FROM items AS OF SYSTEM TIME TRUE"), DiagnosticCode::InvalidQueryShape));
}

void cockroachSnapshotTransactions() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"new_qty", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, language, &catalog, names); };
  const std::string script =
      "BEGIN PRIORITY LOW READ ONLY AS OF SYSTEM TIME 100.000;"
      "SELECT 1; SAVEPOINT keep; SELECT old_qty FROM items;"
      "ROLLBACK TO keep; SELECT old_qty FROM items AS OF SYSTEM TIME 100;"
      "RELEASE keep; COMMIT; SELECT new_qty FROM items;";
  const auto parsed = run(script);
  success(*parsed);
  CHECK(parsed->model.front().transaction->cockroachTimestamp);
  CHECK(parsed->model.front().transaction->cockroachPriority == TransactionPriority::Low);
  const auto &inside = parsed->model.at(parsed->model.roots.at(3) - 1);
  const auto &after = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(inside.context.cockroachHistoricalRead && !inside.catalogChecked);
  CHECK(*inside.context.cockroachTransactionTimestamp == "100");
  CHECK(!after.context.cockroachHistoricalRead && after.catalogChecked);
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(parsed->model, dialect).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(dialect, dialect, script, conversion).ok());
  conversion.targetLanguage = {};
  CHECK(!convertSql(dialect, dialect, script, conversion).ok());
  success(*run("BEGIN; SET TRANSACTION AS OF SYSTEM TIME 100; SELECT old_qty FROM items; ROLLBACK;"
               "SELECT new_qty FROM items"));
  success(*run("SET TRANSACTION AS OF SYSTEM TIME 100; SELECT new_qty FROM items"));
  CHECK(has(*run("SET TRANSACTION AS OF SYSTEM TIME 100; SELECT old_qty FROM items"), DiagnosticCode::UnknownColumn));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; UPDATE items SET old_qty=8; ROLLBACK"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SELECT old_qty FROM items FOR UPDATE; ROLLBACK"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SELECT old_qty FROM items AS OF SYSTEM TIME 101; ROLLBACK"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SELECT * FROM (SELECT 1 FROM items AS OF SYSTEM TIME 100) s"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN READ WRITE AS OF SYSTEM TIME 100"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME 100; SET TRANSACTION READ WRITE"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME with_max_staleness('1 second')"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME $1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("BEGIN AS OF SYSTEM TIME FALSE"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("COMMIT AND CHAIN"), DiagnosticCode::ExpectedToken));
  CHECK(!compile(dialect, "BEGIN AS OF SYSTEM TIME 100")->ok());
  const auto lock = run("SELECT i.new_qty FROM items i FOR KEY SHARE OF i SKIP LOCKED LIMIT 1");
  success(*lock);
  CHECK(lock->model.front().rowLocks.front().strength == RowLockStrength::KeyShare);
  const auto lockSql = generateSql(lock->model, profile);
  CHECK(lockSql.ok());
  success(*run(lockSql.sql));
  CHECK(!generateSql(lock->model, dialect).ok());
  CHECK(has(*run("SELECT i.new_qty FROM items i FOR UPDATE OF public.items"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*run("SELECT i.new_qty FROM items i FOR UPDATE OF items"), DiagnosticCode::InvalidQueryShape));
  CHECK(!run("SELECT new_qty FROM items FOR UPDATE WAIT 1")->syntaxValid);
}

void cockroachExplainModes() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const DialectProfile profile{dialect, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  language.describeQueryOutput = true;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"id", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const auto run = [&](const std::string &sql) { return compile(dialect, sql, language, &catalog, names); };
  for (const auto *sql : {
           "EXPLAIN (SELECT 1)",
           "EXPLAIN (OPT, MEMO, VERBOSE) SELECT id FROM items",
           "EXPLAIN (VEC, TYPES) SELECT id FROM items",
           "EXPLAIN (DISTSQL, JSON) SELECT id FROM items",
           "EXPLAIN (PLAN, REDACT) UPSERT INTO items(id) VALUES(1)",
           "EXPLAIN (DDL) CREATE INDEX i ON items(id)",
           "EXPLAIN ANALYSE (PLAN, TYPES) UPDATE items SET id = 2 WHERE id = 1",
           "EXPLAIN (\"analyze\", \"PLAN\") DELETE FROM items",
           "EXPLAIN SELECT old_id FROM dropped_table AS OF SYSTEM TIME 100",
       }) {
    const auto parsed = run(sql);
    success(*parsed);
    CHECK(parsed->model.front().source && parsed->model.front().ext().cockroachExplain);
    const auto emitted = generateSql(parsed->model, profile);
    CHECK(emitted.ok());
    success(*run(emitted.sql));
    CHECK(!generateSql(parsed->model, dialect).ok());
  }
  const auto executed = run("EXPLAIN (\"analyze\") DELETE FROM items");
  success(*executed);
  CHECK(executed->model.front().ext().cockroachExplain->analyze);
  const auto distributed = run("EXPLAIN (DISTSQL) SELECT id FROM items");
  success(*distributed);
  CHECK(distributed->queryOutput && !distributed->queryOutput->arityKnown);
  const auto normal = run("EXPLAIN (PLAN) SELECT id FROM items");
  success(*normal);
  CHECK(normal->queryOutput->columns.front().name == "info");
  const std::string fingerprint = "EXPLAIN (FINGERPRINT) SELECT id FROM items WHERE id = 3";
  auto old = language;
  old.nativeProductVersion = parseEngineVersion("25.4.0");
  const auto rejected = compile(dialect, fingerprint, old);
  CHECK(has(*rejected, DiagnosticCode::UnsupportedVersion));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "FINGERPRINT");
  auto current = language;
  current.nativeProductVersion = parseEngineVersion("26.1.0");
  const auto typed = compile(dialect, fingerprint, current);
  success(*typed);
  CHECK(typed->model.front().ext().cockroachExplain->mode == CockroachExplainMode::Fingerprint);
  const auto emittedFingerprint = generateSql(typed->model, profile);
  CHECK(emittedFingerprint.ok() && emittedFingerprint.sql == fingerprint + ";");
  const auto absent = compile(dialect, "EXPLAIN (FINGERPRINT) SELECT old_column FROM absent_table",
                              current, &catalog, names);
  success(*absent);
  CHECK(!absent->model.at(absent->model.front().source - 1).catalogChecked);
  CHECK(has(*compile(dialect, "EXPLAIN SELECT old_column FROM absent_table", current, &catalog, names),
            DiagnosticCode::UnknownTable));
  ConversionOptions conversion;
  conversion.language = current;
  conversion.targetLanguage = current;
  CHECK(convertSql(dialect, dialect, fingerprint, conversion).ok());
  conversion.targetLanguage = old;
  CHECK(!convertSql(dialect, dialect, fingerprint, conversion).ok());
  for (const auto *text : {
           "EXPLAIN (FORMAT JSON) SELECT 1", "EXPLAIN (ANALYZE) SELECT 1",
           "EXPLAIN (PLAN, OPT) SELECT 1", "EXPLAIN (DEBUG) SELECT 1",
           "EXPLAIN (JSON) SELECT 1", "EXPLAIN ANALYZE (DISTSQL, JSON) SELECT 1",
           "EXPLAIN (OPT, REDACT, ENV) SELECT 1", "EXPLAIN (DDL) SELECT 1"})
    CHECK(!run(text)->ok());
}

void sqlServerSelectInto() {
  constexpr auto tsql = Dialect::SQLServer;
  const auto compiled = compile(tsql, R"sql(
    CREATE TABLE dbo.items(id BIGINT PRIMARY KEY, label NVARCHAR(40));
    WITH inventory AS (SELECT id, label FROM dbo.items)
    SELECT TOP (1) id AS sku, label, CAST(1 AS DECIMAL(10,2)) AS price
      INTO [#stage] FROM inventory ORDER BY id;
    SELECT s.sku, s.label FROM #stage s;
  )sql");
  success(*compiled);
  const auto &roots = compiled->model.roots;
  CHECK(roots.size() == 3);
  const auto &create = compiled->model.at(roots.at(1) - 1);
  CHECK(create.kind == StatementKind::Create && create.ddl && create.ddl->sqlServerSelectInto && create.source);
  CHECK(create.ddl->temporary && !create.ddl->globalTemporary);
  CHECK(compiled->source.slice(*create.ddl->sqlServerSelectInto) == "INTO [#stage]");
  CHECK(dumpAST(*compiled).find("\"sqlServerSelectInto\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"sqlServerSelectInto\":") != std::string::npos);
  const auto &source = compiled->model.at(create.source - 1);
  CHECK(source.ctes.size() == 1 && source.limitSyntax == LimitSyntax::Top && !source.ddl);
  const auto &table = compiled->model.at(roots.back() - 1).tables.front().definition;
  CHECK(table && table->columns.size() == 3 && table->columns[0].name == "sku");
  CHECK(table->columns[0].sqlType && table->columns[0].sqlType->bits == 64);
  CHECK(table->columns[1].sqlType && table->columns[1].sqlType->length == 40);
  CHECK(table->columns[2].sqlType && table->columns[2].sqlType->precision == 10 &&
        table->columns[2].sqlType->scale == 2);
  CHECK(table->primaryKey.empty());

  LanguageOptions sensitive;
  sensitive.sqlServerCaseSensitiveIdentifiers = true;
  success(*compile(tsql, "SELECT 1 AS price, 2 AS Price INTO #stage;", sensitive));
  const auto qualified = compile(tsql, "SELECT 1 AS sku INTO #stage; SELECT s.sku FROM tempdb..#stage s;");
  success(*qualified);
  const auto &sourceTable = qualified->model.at(qualified->model.roots.back() - 1).tables.front();
  CHECK(sourceTable.name == std::vector<std::string>({"tempdb", "", "#stage"}));
  CHECK(sourceTable.definition && sourceTable.definition->sessionTemporary);
  CHECK(sourceTable.definition->database == "tempdb" && sourceTable.definition->schema == "dbo");
  const auto roundTrip = generateSql(qualified->model, tsql);
  CHECK(roundTrip.ok() && roundTrip.sql.find("[tempdb]..[#stage]") != std::string::npos);
  success(*compile(tsql, roundTrip.sql));
  const auto global = compile(tsql, "SELECT 1 AS n INTO ##shared_stage;");
  success(*global);
  CHECK(global->model.front().ddl && global->model.front().ddl->globalTemporary);
}

void sqlServerOmittedSchema() {
  constexpr auto tsql = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "sales", "items", {{"id", ValueType::Integer}}, true, true});
  catalog.tables.push_back({"app", "dbo", "items", {{"other_id", ValueType::Integer}}, true, true});
  catalog.tables.push_back({"archive", "dbo", "items", {{"backup_id", ValueType::Integer}}, true, true});
  auto run = [&](std::string text) { return compile(tsql, text, {}, &catalog, {"app", "sales", tsql}); };
  const auto local = run("SELECT i.id FROM [app]..[items] AS i");
  success(*local);
  CHECK(projection(*local).binding);
  CHECK(local->model.front().tables.front().name == std::vector<std::string>({"app", "", "items"}));
  const auto &definition = local->model.front().tables.front().definition;
  CHECK(definition && definition->schema == "sales");
  CHECK(has(*run("SELECT i.other_id FROM app..items i"), DiagnosticCode::UnknownColumn));
  CHECK(has(*run("SELECT 1 FROM app..missing"), DiagnosticCode::UnknownTable));
  const auto remote = run("SELECT i.backup_id FROM archive..items i");
  success(*remote);
  CHECK(!remote->model.front().catalogChecked && !remote->model.front().tables.front().definition);
  CHECK(!generateSql(remote->model, Dialect::PostgreSQL).ok());
  const auto explicitSchema = run("SELECT i.backup_id FROM archive.dbo.items i");
  success(*explicitSchema);
  CHECK(projection(*explicitSchema).binding);
  for (const auto *text : {"SELECT i.id FROM app..items i", "INSERT INTO app..items(id) VALUES (7)",
                           "UPDATE app..items SET id = 7", "DELETE FROM app..items WHERE id = 7"}) {
    const auto query = run(text);
    success(*query);
    const auto printed = generateSql(query->model, tsql);
    CHECK(printed.ok() && printed.sql.find("[app]..[items]") != std::string::npos);
    success(*run(printed.sql));
    const auto formatted = formatSql(tsql, text);
    CHECK(formatted.ok() && formatted.sql.find("app..items") != std::string::npos);
    success(*run(formatted.sql));
  }
  for (const auto *invalid : {"SELECT * FROM app..", "SELECT * FROM app..items.extra",
                              "SELECT * FROM app..[]", "SELECT a..id FROM app..items a"})
    CHECK(!run(invalid)->syntaxValid);
  for (auto dialect : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle})
    CHECK(!compile(dialect, "SELECT * FROM app..items")->syntaxValid);
}

void oracleBatchAndCommentLayout() {
  constexpr auto oracle = Dialect::Oracle;
  const std::string block = "DECLARE PROCEDURE p IS BEGIN NULL; END p; BEGIN p; END;";
  for (const std::string eol : {"\n", "\r\n", "\r"}) {
    for (const auto *line : {"/ -- done;  ", "/ /* end */", "/\t-- 注释\t"}) {
      const auto script = block + eol + "  " + line + eol + "SELECT 1 FROM dual;";
      const auto checked = checkSqlScript(oracle, script);
      CHECK(checked.ok() && checked.routines == 1 && checked.statements == 2);
      const auto formatted = formatSql(oracle, script);
      CHECK(formatted.ok() && checkSqlScript(oracle, formatted.sql).ok());
      CHECK(formatted.sql.find("\n/ ") != std::string::npos);
      CHECK(formatSql(oracle, formatted.sql).sql == formatted.sql);
    }
  }
  CHECK(checkSqlScript(oracle, "SELECT 8\n/ -- divisor\n2 FROM dual;").ok());
  CHECK(!checkSqlScript(oracle, block + "\n/ 2 -- unsupported\nSELECT 1 FROM dual;").ok());
  for (auto dialect : {Dialect::Oracle, Dialect::PostgreSQL, Dialect::MySQL, Dialect::SQLite,
                       Dialect::SQLServer, Dialect::H2}) {
    const std::string sql = "-- header \t\r\nselect a, -- first  \r\n b, /* second */\r\n c from t; -- last \t";
    for (const auto *preset : {"Readable", "Compact", "Expanded"}) {
      for (auto commas : {CommaPosition::Leading, CommaPosition::Trailing}) {
        auto style = formatPreset(preset);
        style.commaPosition = commas;
        const auto formatted = formatSql(dialect, sql, style);
        CHECK(formatted.ok());
        CHECK(formatted.sql.find("-- header \t") != std::string::npos);
        CHECK(formatted.sql.find("a, -- first  ") != std::string::npos);
        CHECK(formatted.sql.find("b, /* second */") != std::string::npos);
        CHECK(formatted.sql.find("t; -- last \t") != std::string::npos);
        CHECK(formatSql(dialect, formatted.sql, style).sql == formatted.sql);
      }
    }
  }
  const auto h2 = formatSql(Dialect::H2, "SELECT 1 // note \t\n+ 2;");
  CHECK(h2.ok() && h2.sql.find("// note \t\n") != std::string::npos);
  const auto leading = formatSql(oracle, "select a -- first\n,b from t", formatPreset("Expanded"));
  CHECK(leading.ok() && leading.sql.find(", b") != std::string::npos);
}

void sqlServerBatchComments() {
  constexpr auto tsql = Dialect::SQLServer;
  for (const std::string input : {"SELECT 1\nGO\nSELECT 2", "SELECT 1\nGO -- end ;\nSELECT 2",
                                  "SELECT 'GO -- literal'\r\n  go\t-- batch\r\nSELECT 2;"}) {
    CHECK(checkSqlScript(tsql, input).ok());
    const auto formatted = formatSql(tsql, input, {});
    CHECK(formatted.ok());
    CHECK(checkSqlScript(tsql, formatted.sql).ok());
    CHECK(formatted.sql.find("\nGO") != std::string::npos || formatted.sql.find("\ngo") != std::string::npos);
    if (input.find("-- end ;") != std::string::npos)
      CHECK(formatted.sql.find("GO -- end ;") != std::string::npos);
  }
  const std::string body = "BEGIN TRY SELECT 1; SELECT 2; END TRY BEGIN CATCH SELECT ERROR_MESSAGE(); END CATCH;";
  for (const std::string tail : {"/* end */", "/* outer /* GO */ ; */", "/* a */ /* b */ -- note"}) {
    const auto input = body + "\r\n GO " + tail + "\r\nSELECT 3;";
    const auto checked = checkSqlScript(tsql, input);
    CHECK(checked.ok() && checked.sqlServerControlBatches == 1);
    const auto formatted = formatSql(tsql, input, {});
    CHECK(formatted.ok() && formatted.sql.find("GO " + tail) != std::string::npos);
    CHECK(checkSqlScript(tsql, formatted.sql).ok());
    CHECK(formatSql(tsql, formatted.sql, {}).sql == formatted.sql);
  }
  CHECK(checkSqlScript(tsql, "SELECT N'a\nGO 2\nb';\nGO/* outer */\nSELECT 2;").ok());
  const std::string cr = "-- intro\rSELECT 1\rGO -- end\rSELECT 2;";
  const auto split = checkSqlScript(tsql, cr);
  CHECK(split.ok() && split.statements == 2);
  const auto physicalLines = formatSql(tsql, cr, {});
  CHECK(physicalLines.ok() && physicalLines.sql.find("\nGO -- end\n") != std::string::npos);
  CHECK(!checkSqlScript(tsql, "SELECT 1\nGO/* end */ 3\nSELECT 2").ok());
  CHECK(!checkSqlScript(tsql, "SELECT 1\nGO 2\nSELECT 2").ok());
  CHECK(!checkSqlScript(tsql, "SELECT 1\nGO\t2\nSELECT 2").ok());
  const auto alias = formatSql(tsql, "SELECT 1 AS go", {});
  CHECK(alias.ok() && alias.sql.find('\n') == std::string::npos);
}

void oracleDualAndAliasShadowing() {
  constexpr auto ora = Dialect::Oracle;
  MemoryCatalog catalog;
  auto query = [&](std::string text) { return compile(ora, text, {}, &catalog, {"APP","LOCAL",ora}); };
  const auto dual = query("SELECT d.dummy FROM dual d");
  success(*dual);
  CHECK(projection(*dual).binding);
  CHECK(dual->model.front().tables.front().definition->schema == "SYS");
  success(*query("SELECT dummy FROM SYS.DUAL"));
  CHECK(has(*query("SELECT missing FROM dual"), DiagnosticCode::UnknownColumn));
  CHECK(has(*query("SELECT dummy FROM other.dual"), DiagnosticCode::UnknownTable));
  CHECK(has(*query("SELECT dummy FROM \"dual\""), DiagnosticCode::UnknownTable));
  catalog.tables.push_back({"APP","LOCAL","DUAL",{{"CUSTOM",ValueType::Integer}}});
  success(*query("SELECT custom FROM dual"));
  CHECK(has(*query("SELECT dummy FROM dual"), DiagnosticCode::UnknownColumn));
  success(*query("SELECT dummy FROM sys.dual"));
  success(*query("WITH dual AS (SELECT custom AS x FROM LOCAL.dual) SELECT x FROM dual"));
  catalog.tables = {{"app","public","users",{{"id", ValueType::Integer}}},
                    {"app","public","orders",{{"amount", ValueType::Decimal}}}};
  const auto pg = Dialect::PostgreSQL;
  for (auto *field : {"id", "amount"}) {
    auto checked = compile(pg, std::string("WITH cte AS (SELECT a.") + field +
        " FROM users a) SELECT a.amount AS total FROM orders a ORDER BY total", {}, &catalog, {"app","public",pg});
    if (std::string(field) == "id") success(*checked);
    else CHECK(has(*checked, DiagnosticCode::UnknownColumn));
  }
}

void cockroachNativeBuiltinProfiles() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::CockroachDb};
  LanguageOptions language;
  language.extension = profile.extension;
  struct CompleteEmptyCatalog : CatalogSnapshot {
    std::optional<TableDefinition> findTable(const NameResolutionContext &,
                                              const std::vector<std::string> &) const override {
      return {};
    }
    bool routineLookupComplete(const NameResolutionContext &, const std::vector<std::string> &, bool) const override {
      return true;
    }
  } catalog;
  const auto native = builtinOperator(profile, {"pg_catalog", "unique_rowid"}, {}, 0);
  CHECK(native && native->nativeProfile == SqlExtension::CockroachDb &&
        native->volatility == FunctionVolatility::Volatile);
  CHECK(!builtinOperator(pg, {"unique_rowid"}, {}, 0));
  CHECK(!builtinOperator(profile, {"app", "unique_rowid"}, {}, 0));
  CHECK(!builtinOperator(profile, {"UNIQUE_ROWID"}, {true}, 0));
  const auto pgObjectAggregate = builtinOperator(pg, {"json_object_agg"}, {}, 2);
  const auto mysqlObjectAggregate = builtinOperator(Dialect::MySQL, {"json_objectagg"}, {}, 2);
  CHECK(pgObjectAggregate && pgObjectAggregate->kind == RoutineKind::Aggregate);
  CHECK(mysqlObjectAggregate && mysqlObjectAggregate->kind == RoutineKind::Aggregate);
  CHECK(!builtinOperator(Dialect::MySQL, {"json_object_agg"}, {}, 2));
  const auto compiled = compile(pg,
      "SELECT pg_catalog.follower_read_timestamp(), cluster_logical_timestamp(), unique_rowid()",
      language, &catalog);
  success(*compiled);
  const auto type = [&](std::size_t i) -> const SqlType & {
    return compiled->model.types.get(projection(*compiled, i).sqlType);
  };
  CHECK(type(0).family == TypeFamily::Timestamp && type(0).timeZone == TimeZoneKind::With);
  CHECK(type(1).family == TypeFamily::Decimal);
  CHECK(type(2).family == TypeFamily::Integer && type(2).bits == 64);
  CHECK(projection(*compiled, 2).routineResolved &&
        projection(*compiled, 2).routineVolatility == FunctionVolatility::Volatile);
  const auto aggregate = compile(pg, "SELECT json_object_agg('key',1)", language);
  success(*aggregate);
  CHECK(aggregate->model.types.get(projection(*aggregate).sqlType).opaqueName ==
        std::vector<std::string>{"jsonb"});
  CHECK(has(*compile(pg, "SELECT pg_catalog.unique_rowid(1)", language, &catalog),
            DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compile(pg, "SELECT with_max_staleness(TRUE)", language, &catalog),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(pg, "SELECT unique_rowid()", {}, &catalog), DiagnosticCode::UnknownRoutine));
  CHECK(generateSql(compiled->model, profile).ok());
  CHECK(!generateSql(compiled->model, pg).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, "SELECT unique_rowid()", conversion).ok());
  conversion.targetLanguage = LanguageOptions{};
  CHECK(!convertSql(pg, pg, "SELECT unique_rowid()", conversion).ok());
  MemoryCatalog routines;
  routines.routines.push_back({"app", "lab", "unique_rowid", 1, 1, false, false,
                               ValueType::String, RoutineKind::Scalar});
  const auto user = compile(pg, "SELECT lab.unique_rowid('user')", language, &routines, {"app", "lab", pg});
  success(*user);
  CHECK(projection(*user).extraOrEmpty().routineSchema == "lab");
  CHECK(user->model.types.get(projection(*user).sqlType).family == TypeFamily::String);

  language.extension = SqlExtension::OpenGauss;
  for (const auto mode : {OpenGaussMode::Oracle, OpenGaussMode::MySql, OpenGaussMode::GaussMySql,
                          OpenGaussMode::Teradata, OpenGaussMode::PostgreSql}) {
    language.openGaussMode = mode;
    const auto product = compile(pg, "SELECT pg_get_tabledef('t'), working_version_num(), instr('aba','a',2,1)",
                                 language, &catalog);
    success(*product);
    CHECK(product->model.types.get(projection(*product, 0).sqlType).family == TypeFamily::String);
    CHECK(product->model.types.get(projection(*product, 1).sqlType).bits == 32);
    CHECK(product->model.types.get(projection(*product, 2).sqlType).bits == 32);
    CHECK(!generateSql(product->model, pg).ok());
    success(*compile(pg, "SELECT instr(123,23), instr('abc','c',TRUE)", language, &catalog));
    CHECK(has(*compile(pg, "SELECT instr(TRUE,'t')", language, &catalog), DiagnosticCode::InvalidQueryShape));
  }
}

void mariaDbReturning() {
  constexpr auto maria = Dialect::MariaDB;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "items", {{"id", ValueType::Integer}, {"v", ValueType::Integer}}});
  catalog.tables.push_back({"app", "", "staged", {{"id", ValueType::Integer}, {"from_source", ValueType::Integer}}});
  const NameResolutionContext names{"app", "", maria};
  LanguageOptions current;
  current.mariaDbVersion = {{13, 0}};
  FormatOptions formatting;
  formatting.language = current;
  for (const auto *sql : {
         "INSERT INTO items (id, v) VALUES(1,5) RETURNING items.*, v + 1 AS plus;",
         "INSERT INTO items SELECT id, from_source FROM staged RETURNING id, v;",
         "INSERT INTO items VALUES(1,5) ON DUPLICATE KEY UPDATE v = v + 1 RETURNING id;",
         "REPLACE INTO items SET id=1, v=5 RETURNING *;",
         "DELETE FROM items AS i WHERE i.id=1 ORDER BY i.v LIMIT 1 RETURNING i.id;",
         "UPDATE items AS i SET i.v=i.v+1 WHERE i.id=1 RETURNING i.id, i.v;"}) {
    const auto parsed = compile(maria, sql, current, &catalog, names);
    success(*parsed);
    const auto &root = parsed->model.front();
    CHECK(!root.returning.empty());
    const auto generated = generateSql(parsed->model, maria);
    CHECK(generated.ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    const auto again = compile(maria, generated.sql, current, &catalog, names);
    success(*again);
    CHECK(again->model.front().returning.size() == root.returning.size());
    auto formatted = formatSql(maria, sql, FormatStyle{}, formatting);
    CHECK(formatted.ok());
    CHECK(formatSql(maria, formatted.sql, FormatStyle{}, formatting).sql == formatted.sql);
    success(*compile(maria, formatted.sql, current, &catalog, names));
  }
  for (const auto *sql : {
         "UPDATE items i JOIN staged s ON i.id=s.id SET i.v=s.from_source RETURNING i.id",
         "DELETE i FROM items i JOIN staged s ON i.id=s.id RETURNING i.id"})
    CHECK(has(*compile(maria, sql, current), DiagnosticCode::ExpectedToken));
  for (const auto *sql : {
           "INSERT INTO items SELECT id, from_source FROM staged RETURNING from_source",
           "UPDATE items SET v=v+1 RETURNING OLD.v"})
    CHECK(has(*compile(maria, sql, current, &catalog, names), DiagnosticCode::UnknownColumn));
  const auto before13 = compile(maria, "UPDATE items SET v=v+1 RETURNING v");
  CHECK(has(*before13, DiagnosticCode::UnsupportedVersion));
  CHECK(before13->source.slice(before13->diagnostics.front().range) == "RETURNING");
  LanguageOptions oldServer;
  oldServer.mariaDbVersion = {{10, 4}};
  CHECK(has(*compile(maria, "INSERT INTO items VALUES(1,5) RETURNING v", oldServer),
            DiagnosticCode::UnsupportedVersion));
  success(*compile(maria, "DELETE FROM items RETURNING id", oldServer));
  auto u = compile(Dialect::PostgreSQL, "UPDATE items SET v=v+1 RETURNING v");
  success(*u);
  CHECK(!generateSql(u->model, maria).ok());
}

void sqlServerDdlBoundaries() {
  for (const auto *sql : {"CREATE SEQUENCE dbo.audit_seq CACHE;",
                          "CREATE SEQUENCE dbo.audit_seq NO CACHE;",
                          "ALTER SEQUENCE dbo.audit_seq NO CACHE;",
                          "CREATE VIEW dbo.audit_v AS SELECT TOP(17) id FROM audit_items ORDER BY id;",
                          "CREATE VIEW audit_v AS SELECT id FROM audit_items ORDER BY id OFFSET 0 ROWS;",
                          "CREATE INDEX audit_idx ON audit_items(id DESC);"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
  }
  const auto noSize=compile(Dialect::SQLServer,"CREATE SEQUENCE audit_seq CACHE;");
  success(*noSize);
  CHECK(noSize->model.front().ddl->sequenceOptions.front().second==0);
  CHECK(!generateSql(noSize->model,Dialect::PostgreSQL).ok());
  const auto functionKey=compile(Dialect::PostgreSQL,"CREATE INDEX audit_idx ON audit_items(ABS(id));");
  success(*functionKey);
  const auto rejectedIndex=generateSql(functionKey->model,Dialect::SQLServer);
  CHECK(!rejectedIndex.ok() && rejectedIndex.sql.empty());
  const auto orderedView=compile(Dialect::PostgreSQL,"CREATE VIEW audit_v AS SELECT id FROM audit_items ORDER BY id;");
  success(*orderedView);
  const auto rejectedView=generateSql(orderedView->model,Dialect::SQLServer);
  CHECK(!rejectedView.ok() && rejectedView.sql.empty());
}

void sqlServerFilteredIndexes() {
  const auto parsed=compile(Dialect::SQLServer,
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id>CAST(17 AS INT) AND label IS NOT NULL;");
  success(*parsed);
  const auto &query=parsed->model.front();
  const auto root=query.ddl->predicate;
  CHECK(query.expressions.at(root).kind==ExprKind::Binary);
  CHECK(query.expressions.at(root).value=="AND");
  const auto comparison=query.expressions.at(root).operands[0];
  CHECK(query.expressions.at(query.expressions.at(comparison).operands[1]).kind==ExprKind::Cast);
  const auto generated=generateSql(parsed->model,Dialect::SQLServer);
  CHECK(generated.ok());
  success(*compile(Dialect::SQLServer,generated.sql));
  auto changed=parsed->model;
  changed.queries.front().expressions.at(root).value="OR";
  const auto rejected=generateSql(changed,Dialect::SQLServer);
  CHECK(!rejected.ok() && rejected.sql.empty());
  for (const auto *sql:{
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id < CAST(CAST(17 AS INT) AS INT);",
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id < CONVERT(INT,CONVERT(INT,23));",
      "CREATE INDEX audit_idx ON audit_items(id) WHERE id > @minimum;"}) {
    const auto invalid=compile(Dialect::SQLServer,sql);
    CHECK(!invalid->syntaxValid && has(*invalid,DiagnosticCode::ExpectedToken));
  }
  const auto distinct=compile(Dialect::SQLServer,
      "SELECT id FROM audit_items WHERE id IS NOT DISTINCT FROM other_id;");
  success(*distinct);
  const auto &predicate=distinct->model.front().expressions.at(distinct->model.front().where);
  CHECK(predicate.kind==ExprKind::Binary && predicate.value=="IS NOT DISTINCT FROM");
  CHECK(distinct->model.types.get(predicate.sqlType).nullability==Nullability::NotNull);
  const auto distinctSql=generateSql(distinct->model,Dialect::SQLServer);
  CHECK(distinctSql.ok());
  success(*compile(Dialect::SQLServer,distinctSql.sql));
}

void sqlServerJsonConstructors() {
  const auto parsed=compile(Dialect::SQLServer,
      "SELECT JSON_OBJECT('item':17,'label':NULL ABSENT ON NULL),JSON_ARRAY(17,NULL NULL ON NULL);");
  success(*parsed);
  const auto &object=projection(*parsed);
  const auto &array=projection(*parsed,1);
  CHECK(object.extraOrEmpty().jsonConstructor && object.extraOrEmpty().jsonConstructor->nullPolicy==JsonNullPolicy::AbsentOnNull);
  CHECK(object.operands.size()==4);
  CHECK(array.extraOrEmpty().jsonConstructor && array.extraOrEmpty().jsonConstructor->nullPolicy==JsonNullPolicy::NullOnNull);
  CHECK(array.operands.size()==2);
  const auto &q=parsed->model.front();
  CHECK(q.expressions.at(object.operands[0]).value=="item");
  CHECK(q.expressions.at(object.operands[1]).value=="17");
  CHECK(q.expressions.at(object.operands[2]).value=="label");
  CHECK(q.expressions.at(object.operands[3]).kind==ExprKind::Null);
  const auto &type=parsed->model.types.get(object.sqlType);
  CHECK(type.family==TypeFamily::VarCharacter && type.nationalCharacter==true);
  CHECK(type.flavor=="max" && type.lengthUnit==LengthUnit::Utf16CodeUnits);
  CHECK(type.nullability==Nullability::NotNull);
  const auto emitted=generateSql(parsed->model,Dialect::SQLServer);
  CHECK(emitted.ok() && emitted.sql.find(": 17")!=std::string::npos);
  const auto again=compile(Dialect::SQLServer,emitted.sql);
  success(*again);
  CHECK(projection(*again).extraOrEmpty().jsonConstructor->nullPolicy==JsonNullPolicy::AbsentOnNull);
  const auto formatted=formatSql(Dialect::SQLServer,emitted.sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(Dialect::SQLServer,formatted.sql).sql==formatted.sql);
  CHECK(dumpAST(*parsed).find("\"jsonConstructor\"")!=std::string::npos);
  CHECK(dumpModel(*parsed).find("ABSENT ON NULL")!=std::string::npos);
  auto malformed=parsed->model;
  const auto id=malformed.front().projections.front().expression;
  malformed.queries.front().expressions.at(id).operands.pop_back();
  const auto rejected=generateSql(malformed,Dialect::SQLServer);
  CHECK(!rejected.ok() && rejected.sql.empty());
  const auto native=compile(Dialect::SQLServer,"SELECT JSON_ARRAY(17 RETURNING JSON);");
  success(*native);
  const auto &nativeType=native->model.types.get(projection(*native).sqlType);
  CHECK(nativeType.opaqueName==std::vector<std::string>{"json"});
  CHECK(nativeType.nullability==Nullability::NotNull);
  const auto nativeSql=generateSql(native->model,Dialect::SQLServer);
  CHECK(nativeSql.ok() && nativeSql.sql.find("RETURNING JSON")!=std::string::npos);
  success(*compile(Dialect::SQLServer,nativeSql.sql));
}

void dialectFeatureProfiles() {
  using Status = FeatureStatus;
  CHECK(parseDialect("POSTGRES") == Dialect::PostgreSQL);
  CHECK(parseDialect("SQLServer") == Dialect::SQLServer);
  CHECK(!parseDialect("duckdb"));
  CHECK(!parseDialectProfile("unknown"));
  LanguageOptions options;
  options.mySqlVersion = MySqlVersion{8, 0, 18};
  CHECK(featureStatus(Dialect::MySQL, options, SqlFeature::MySqlValuesRow) == Status::RequiresNewerVersion);
  CHECK(featureStatus(Dialect::MariaDB, options, SqlFeature::MySqlValuesRow) == Status::Unavailable);
  CHECK(featureStatus(Dialect::TiDB, options, SqlFeature::BoundedRecursiveUnion) == Status::Available);

  options.sqlServerMajor = 16;
  CHECK(featureStatus(Dialect::SQLServer, options, SqlFeature::SqlServerJsonConstructor) == Status::Available);
  CHECK(featureStatus(Dialect::SQLServer, options, SqlFeature::SqlServerJsonAggregate) == Status::RequiresNewerVersion);

  const auto profile = parseDialectProfile("duckdb");
  CHECK(profile);
  options.extension = profile->extension;
  const auto program = compile(profile->dialect, "SELECT 1 AS n QUALIFY ROW_NUMBER() OVER () = 1", options);
  success(*program);
  CHECK(program->model.sourceProfile().extension == SqlExtension::DuckDb);
  CHECK(hasFeatureGrammar(program->model.sourceProfile(), SqlFeature::Qualify));
  CHECK(!hasFeatureGrammar({Dialect::PostgreSQL}, SqlFeature::Qualify));
}

void sqlServerJsonAggregates() {
  constexpr auto server = Dialect::SQLServer;
  LanguageOptions modern;
  modern.sqlServerMajor = 17;
  const auto parsed = compile(server, "SELECT JSON_ARRAYAGG(v ORDER BY seq DESC, id ASC NULL ON NULL RETURNING JSON) "
                                      "FROM dbo.events", modern);
  success(*parsed);
  const auto &e = projection(*parsed);
  CHECK(e.extraOrEmpty().jsonConstructor && e.extraOrEmpty().jsonConstructor->aggregate && e.extraOrEmpty().jsonConstructor->ordering);
  CHECK(e.argumentCount() == 1 && e.operands.size() == 3);
  CHECK(e.extraOrEmpty().jsonConstructor->ordering->at(0).descending);
  CHECK(e.extraOrEmpty().jsonConstructor->ordering->at(1).explicitAscending);
  CHECK(e.extraOrEmpty().jsonConstructor->nullPolicy == JsonNullPolicy::NullOnNull && e.extraOrEmpty().jsonConstructor->returningJson);
  CHECK(parsed->model.types.get(e.sqlType).opaqueName == std::vector<std::string>{"json"});
  CHECK(dumpAST(*parsed).find("\"aggregate\":true") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"ordering\":[{\"descending\":true") != std::string::npos);
  const auto sql = generateSql(parsed->model, server);
  CHECK(sql.ok());
  success(*compile(server, sql.sql, modern));
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto object = compile(server, "SELECT JSON_OBJECTAGG(k:v ABSENT ON NULL) FROM dbo.events", modern);
  success(*object);
  CHECK(projection(*object).argumentCount() == 2);
  CHECK(object->model.types.get(projection(*object).sqlType).family == TypeFamily::VarCharacter);
  auto legacy = modern;
  legacy.sqlServerMajor = 16;
  CHECK(has(*compile(server, "SELECT JSON_ARRAYAGG(id) FROM events", legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(server, "SELECT JSON_ARRAY(id RETURNING JSON) FROM events", legacy), DiagnosticCode::UnsupportedVersion));
  success(*compile(server, "SELECT JSON_ARRAY(id) FROM events", legacy));
}

void sqlServerConversions() {
  MemoryCatalog catalog;
  catalog.tables={{"audit","dbo","audit_items",{
      {"item_id",ValueType::Integer},{"label",ValueType::String},
      {"stamp",ValueType::String},{"style_code",ValueType::Integer}},true,true}};
  const auto parsed=compile(Dialect::SQLServer,
      "SELECT CONVERT(INT,item_id),TRY_CONVERT(NVARCHAR(20),label),"
      "TRY_CAST(label AS INT),CONVERT(DATETIME,stamp,style_code) FROM audit_items;",
      {},&catalog,{"audit","dbo",Dialect::SQLServer});
  success(*parsed);
  const auto &q=parsed->model.front();
  const auto &convert=projection(*parsed);
  CHECK(convert.kind==ExprKind::Convert && convert.value=="CONVERT");
  CHECK(convert.operands.size()==1 && convert.castType && convert.castType->name.size()==1);
  CHECK(convert.castType->name.front()=="INT");
  CHECK(q.expressions.at(convert.operands[0]).binding.has_value());
  CHECK(parsed->model.types.get(convert.sqlType).family==TypeFamily::Integer);
  CHECK(parsed->model.types.get(convert.sqlType).bits==32);
  CHECK(parsed->model.types.get(projection(*parsed,1).sqlType).length==20);
  CHECK(parsed->model.types.get(projection(*parsed,1).sqlType).nullability==Nullability::Nullable);
  CHECK(projection(*parsed,2).value=="TRY_CAST");
  CHECK(projection(*parsed,3).operands.size()==2);
  CHECK(q.expressions.at(projection(*parsed,3).operands[1]).binding->column==3);
  const auto generated=generateSql(parsed->model,Dialect::SQLServer);
  CHECK(generated.ok() && generated.sql.find("CONVERT(")!=std::string::npos && generated.sql.find("TRY_CAST(")!=std::string::npos);
  success(*compile(Dialect::SQLServer,generated.sql,{},&catalog,{"audit","dbo",Dialect::SQLServer}));
  const auto formatted=formatSql(Dialect::SQLServer,generated.sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(Dialect::SQLServer,formatted.sql).sql==formatted.sql);
  auto damaged=parsed->model;
  damaged.queries.front().expressions.at(damaged.front().projections.front().expression).operands.clear();
  const auto bad=generateSql(damaged,Dialect::SQLServer);
  CHECK(!bad.ok() && bad.sql.empty());
}

void postgresProjectionKeywords() {
  const auto parsed=compile(Dialect::PostgreSQL,
      "SELECT NULL ISNULL AND,17+23 OR,17 IS,23 AS FROM;");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(q.projections[0].alias=="and" && q.projections[1].alias=="or");
  CHECK(q.projections[2].alias=="is" && q.projections[3].alias=="from");
  CHECK(projection(*parsed).kind==ExprKind::IsNull);
  CHECK(projection(*parsed,1).kind==ExprKind::Binary && projection(*parsed,1).value=="+");
  CHECK(projection(*parsed,2).kind==ExprKind::Number);
  const auto emitted=generateSql(parsed->model,Dialect::PostgreSQL);
  CHECK(emitted.ok());
  const auto again=compile(Dialect::PostgreSQL,emitted.sql);
  success(*again);
  CHECK(again->model.front().projections[0].alias=="and");
  const auto formatted=formatSql(Dialect::PostgreSQL,"select 17 and;");
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(Dialect::PostgreSQL,formatted.sql).sql==formatted.sql);
  const auto named=compile(Dialect::PostgreSQL,"SELECT ESCAPE 'audit';");
  success(*named);
  CHECK(projection(*named).kind==ExprKind::TypedLiteral);
  CHECK(named->model.types.get(projection(*named).sqlType).opaqueName==std::vector<std::string>{"escape"});
  const auto literalSql=generateSql(named->model,Dialect::PostgreSQL);
  CHECK(literalSql.ok());
  success(*compile(Dialect::PostgreSQL,literalSql.sql));
}

void postgresIdentifierContexts() {
  MemoryCatalog catalog;
  catalog.tables={{"audit","public","audit_items",{
      {"analyse",ValueType::Integer},{"like",ValueType::String},
      {"exists",ValueType::Integer},{"coalesce",ValueType::Integer},
      {"filter",ValueType::Integer},{"current_date",ValueType::String}},true,true}};
  const auto parsed=compile(Dialect::PostgreSQL,
      "SELECT audit_items.analyse,audit_items.like,exists,coalesce,filter,\"current_date\",CURRENT_DATE FROM audit_items;",
      {},&catalog,{"audit","public",Dialect::PostgreSQL});
  success(*parsed);
  for (std::size_t i=0;i<6;++i) {
    CHECK(projection(*parsed,i).kind==ExprKind::Name);
    CHECK(projection(*parsed,i).binding && projection(*parsed,i).binding->column==i);
  }
  CHECK(projection(*parsed,6).kind==ExprKind::Call);
  CHECK(!projection(*parsed,6).binding);
  const auto emitted=generateSql(parsed->model,Dialect::PostgreSQL);
  CHECK(emitted.ok());
  success(*compile(Dialect::PostgreSQL,emitted.sql,{},&catalog,{"audit","public",Dialect::PostgreSQL}));
  const auto roles=compile(Dialect::PostgreSQL,
      "SELECT CURRENT_CATALOG,CURRENT_ROLE,CURRENT_SCHEMA,USER,current_schema();");
  success(*roles);
  for (std::size_t i=0;i<5;++i) {
    const auto &e=projection(*roles,i);
    CHECK(e.kind==ExprKind::Call && callKind(e,Dialect::PostgreSQL)==RoutineKind::Scalar);
    CHECK(callVolatility(e,Dialect::PostgreSQL)==FunctionVolatility::Stable);
  }
  const auto functionAndType=compile(Dialect::PostgreSQL,"SELECT like('audit'),like 'audit';");
  success(*functionAndType);
  CHECK(projection(*functionAndType).kind==ExprKind::Call);
  CHECK(projection(*functionAndType,1).kind==ExprKind::TypedLiteral);
  CHECK(functionAndType->model.types.get(projection(*functionAndType,1).sqlType).opaqueName==std::vector<std::string>{"like"});
}
