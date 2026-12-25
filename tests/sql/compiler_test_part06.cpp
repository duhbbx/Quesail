#include "compiler_test_common.hpp"

void sqlServerExactPercentiles() {
  constexpr auto ss = Dialect::SQLServer;
  LanguageOptions supported;
  supported.sqlServerMajor = 11;
  supported.sqlServerCompatibilityLevel = 110;
  const std::string query =
      "SELECT PERCENTILE_CONT(.95) WITHIN GROUP (ORDER BY CAST(price AS decimal(12,2)) DESC)"
      " OVER (PARTITION BY category) AS c, "
      "PERCENTILE_DISC(5e-1) WITHIN GROUP (ORDER BY CAST(price AS decimal(12,2))) OVER () AS d FROM orders;";
  const auto parsed = compile(ss, query, supported);
  success(*parsed);
  const auto &root = parsed->model.front();
  const auto &c = root.expressions.at(root.projections.at(0).expression);
  const auto &d = root.expressions.at(root.projections.at(1).expression);
  CHECK(c.kind == ExprKind::Window && c.extraOrEmpty().window && c.extraOrEmpty().window->partitions == 1 && c.extraOrEmpty().window->ordering.empty());
  CHECK(d.kind == ExprKind::Window && d.extraOrEmpty().window && d.extraOrEmpty().window->partitions == 0);
  const auto &call = root.expressions.at(c.operands.front());
  CHECK(call.extraOrEmpty().withinGroup && call.extraOrEmpty().withinGroup->descending && call.operands.size() == 2);
  CHECK(callKind(call, ss) == RoutineKind::Window && callVolatility(call, ss) == FunctionVolatility::Volatile);
  const auto ct = parsed->model.types.get(c.sqlType);
  const auto dt = parsed->model.types.get(d.sqlType);
  CHECK(ct.family == TypeFamily::Floating && ct.bits == 64);
  CHECK(dt.family == TypeFamily::Decimal && dt.precision == 12 && dt.scale == 2 &&
        dt.nullability == Nullability::Nullable);
  const auto text = compile(ss,
      "SELECT PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST('x' AS varchar(30))) OVER ()", supported);
  success(*text);
  const auto &result = text->model.types.get(projection(*text).sqlType);
  CHECK(result.family == TypeFamily::VarCharacter && result.length == 30);
  const auto generated = generateSql(parsed->model,ss);
  CHECK(generated.ok() && generated.sql.find("OVER (PARTITION BY") != std::string::npos);
  success(*compile(ss, generated.sql, supported));
  CHECK(!generateSql(parsed->model,Dialect::PostgreSQL).ok());
  ConversionOptions conversion;
  conversion.language = supported;
  CHECK(convertSql(ss,ss,query,conversion).ok());
  const auto x = convertSql(ss,Dialect::PostgreSQL,query,conversion);
  CHECK(!x.ok() && x.sql.empty());
  FormatOptions format;
  format.language = supported;
  const auto formatted = formatSql(ss,query,{},format);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(ss,formatted.sql,supported));
  CHECK(formatSql(ss,formatted.sql,{},format).sql == formatted.sql);
  auto old = supported;
  old.sqlServerMajor = 10;
  CHECK(has(*compile(ss,query,old),DiagnosticCode::UnsupportedVersion));
  old = supported;
  old.sqlServerCompatibilityLevel = 100;
  CHECK(has(*compile(ss,query,old),DiagnosticCode::UnsupportedVersion));
  conversion.targetLanguage = old;
  CHECK(!convertSql(ss,ss,query,conversion).ok());
  for (const auto *sql : {
      "SELECT PERCENTILE_CONT(.5) OVER ()",
      "SELECT PERCENTILE_DISC(.5) WITHIN GROUP (ORDER BY 1)",
      "SELECT PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY 1,2) OVER ()",
      "SELECT PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY 1 NULLS FIRST) OVER ()",
      "SELECT PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY CAST('x' AS varchar(2))) OVER ()",
      "SELECT PERCENTILE_DISC(.5) WITHIN GROUP (ORDER BY CAST('<x/>' AS XML)) OVER ()",
      "SELECT PERCENTILE_CONT(1.000000000000000000000000001) WITHIN GROUP (ORDER BY 1) OVER ()",
      "SELECT PERCENTILE_CONT(@f) WITHIN GROUP (ORDER BY 1) OVER ()",
      "SELECT PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY 1) OVER (ORDER BY a) FROM t",
      "SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY 1) OVER (ROWS CURRENT ROW)",
      "SELECT PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY 1) OVER named FROM t",
      "SELECT 1 WHERE PERCENTILE_CONT(.5) WITHIN GROUP (ORDER BY 1) OVER () > 1"})
    CHECK(!compile(ss,sql,supported)->ok());
}

void sqlServerApproximatePercentiles() {
  constexpr auto ss = Dialect::SQLServer;
  LanguageOptions current;
  current.sqlServerMajor = 16;
  current.sqlServerCompatibilityLevel = 110;
  const std::string query =
      "SELECT APPROX_PERCENTILE_CONT(.95) WITHIN GROUP (ORDER BY CAST(10 AS decimal(12,2)) DESC) AS c, "
      "APPROX_PERCENTILE_DISC(5e-1) WITHIN GROUP (ORDER BY CAST(12 AS bigint) ASC) AS d;";
  const auto parsed = compile(ss, query, current);
  success(*parsed);
  const auto &root = parsed->model.front();
  const auto &continuous = root.expressions.at(root.projections.at(0).expression);
  const auto &discrete = root.expressions.at(root.projections.at(1).expression);
  CHECK(continuous.extraOrEmpty().withinGroup && continuous.extraOrEmpty().withinGroup->descending && discrete.extraOrEmpty().withinGroup);
  const auto &continuousType = parsed->model.types.get(continuous.sqlType);
  const auto &discreteType = parsed->model.types.get(discrete.sqlType);
  CHECK(continuousType.family == TypeFamily::Floating && continuousType.bits == 64);
  CHECK(discreteType.family == TypeFamily::Integer && discreteType.bits == 64);
  CHECK(discreteType.nullability == Nullability::Nullable);

  auto legacy = current;
  legacy.sqlServerMajor = 15;
  auto compatibility = current;
  compatibility.sqlServerCompatibilityLevel = 100;
  CHECK(has(*compile(ss, query, legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(ss, query, compatibility), DiagnosticCode::UnsupportedVersion));
  const auto native = generateSql(parsed->model, ss);
  CHECK(native.ok() && native.sql.find("WITHIN GROUP") != std::string::npos);
  success(*compile(ss, native.sql, current));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  ConversionOptions conversion;
  conversion.language = current;
  CHECK(convertSql(ss, ss, query, conversion).ok());
  CHECK(!convertSql(ss, Dialect::PostgreSQL, query, conversion).ok());
  conversion.targetLanguage = legacy;
  CHECK(!convertSql(ss, ss, query, conversion).ok());
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(ss, query, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(ss, formatted.sql, current));
  CHECK(formatSql(ss, formatted.sql, {}, format).sql == formatted.sql);

  for (const auto *fraction : {"0", "1", "0.5", "+0.5", "-0", "1.0e0", "1.0e-2"}) {
    const auto sql = "SELECT APPROX_PERCENTILE_DISC(" + std::string(fraction) +
                     ") WITHIN GROUP (ORDER BY CAST(7 AS money))";
    success(*compile(ss, sql, current));
  }
  for (const auto *fraction : {"1.01", "-0.001", "@p", "'0.5'", "1/2", "NULL", "1, 2", "DISTINCT 0.5"})
    CHECK(!compile(ss, "SELECT APPROX_PERCENTILE_CONT(" + std::string(fraction) +
                    ") WITHIN GROUP (ORDER BY CAST(7 AS int))", current)->ok());
  for (const auto *sql : {
      "SELECT APPROX_PERCENTILE_DISC(0.5)",
      "SELECT APPROX_PERCENTILE_DISC(0.5) OVER ()",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS int)) OVER ()",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS int), CAST(8 AS int))",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS int) NULLS LAST)",
      "SELECT APPROX_PERCENTILE_DISC(0.5) WITHIN GROUP (ORDER BY CAST(7 AS decimal(10,2)))",
      "SELECT APPROX_PERCENTILE_CONT(0.5) WITHIN GROUP (ORDER BY CAST('a' AS varchar(8)))"})
    CHECK(!compile(ss, sql, current)->ok());
}

void tiDbHistoricalQueries() {
  constexpr auto ti = Dialect::TiDB;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "records", {{"current_data", ValueType::String}}});
  const NameResolutionContext names{"app", "", ti};
  const std::string sql = "SELECT r.old_total FROM records AS r AS OF TIMESTAMP NOW(3) - INTERVAL 5 SECOND;";
  const auto read = compile(ti, sql, {}, &catalog, names);
  success(*read);
  CHECK(read->model.front().tables.front().tiDbSnapshot);
  CHECK(!read->model.front().tables.front().definition);
  CHECK(dumpAST(*read).find("\"tiDbSnapshot\":") != std::string::npos);
  CHECK(dumpModel(*read).find("\"tiDbSnapshot\":") != std::string::npos);
  const auto native = generateSql(read->model, ti);
  CHECK(native.ok() && native.sql.find("AS `r` AS OF TIMESTAMP") != std::string::npos);
  success(*compile(ti, native.sql, {}, &catalog, names));
  CHECK(formatSql(ti, sql).ok());
  CHECK(!generateSql(read->model, Dialect::MySQL).ok());
  CHECK(!compile(Dialect::MySQL, sql)->syntaxValid);
  success(*compile(ti, "SELECT old_total FROM old_records AS OF TIMESTAMP '2026-10-18 14:15:16';", {},
                   &catalog, names));
  CHECK(has(*compile(ti, "SELECT current_data FROM records AS OF TIMESTAMP current_data;", {}, &catalog, names),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(ti, "SELECT * FROM records AS OF TIMESTAMP SUM(1);"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(ti, "SELECT * FROM records AS OF TIMESTAMP TIDB_BOUNDED_STALENESS(NOW());"),
            DiagnosticCode::RoutineArgumentCount));
}

void oracleQualifiedUpdateAndTransactions() {
  constexpr auto oracle = Dialect::Oracle;
  LanguageOptions modern;
  modern.oracleMajor = 23;
  const std::string joined = "UPDATE target t SET t.amount=s.amount FROM source s WHERE s.id=t.id";
  const auto modernUpdate = compile(oracle, joined, modern);
  success(*modernUpdate);
  const auto &update = modernUpdate->model.at(modernUpdate->model.roots.front() - 1);
  CHECK(update.sourceFrom && update.target && update.target->alias == "T");
  CHECK(update.expressions.at(update.assignments.front().targets.front()).name ==
        (std::vector<std::string>{"T", "AMOUNT"}));
  CHECK(generateSql(modernUpdate->model, oracle).ok());
  const auto inlineUpdate = compile(oracle, "UPDATE (SELECT id,amount FROM sales) t SET t.amount=9 WHERE t.id=7", modern);
  success(*inlineUpdate);
  const auto inlineSql = generateSql(inlineUpdate->model, oracle);
  CHECK(inlineSql.ok());
  success(*compile(oracle, inlineSql.sql, modern));
  CHECK(!convertSql(oracle, Dialect::PostgreSQL, joined).ok());
  LanguageOptions legacy;
  legacy.oracleMajor = 19;
  CHECK(has(*compile(oracle, joined, legacy), DiagnosticCode::UnsupportedVersion));
  CHECK(convertSql(oracle, Dialect::PostgreSQL, "UPDATE sales t SET t.amount=t.amount+1 WHERE t.id=7").ok());
  const auto transaction = compile(oracle, "SET TRANSACTION READ ONLY NAME N'report''ing'; SELECT 1 FROM DUAL; COMMIT;");
  success(*transaction);
  const auto &control = transaction->model.at(transaction->model.roots.front() - 1).transaction;
  CHECK(control && control->action == TransactionAction::OracleSet && control->access == TransactionAccess::ReadOnly);
  CHECK(control->oracleNationalName && control->oracleTransactionName == "report'ing");
  CHECK(dumpAST(*transaction).find("\"oracleTransactionName\":\"report'ing\"") != std::string::npos);
  const auto emitted = generateSql(transaction->model, oracle);
  CHECK(emitted.ok() && emitted.sql.find("NAME N'report''ing'") != std::string::npos);
  CHECK(!generateSql(transaction->model, Dialect::PostgreSQL).ok());
  CHECK(has(*compile(oracle, "SET TRANSACTION NAME '" + std::string(256, 'a') + "'"), DiagnosticCode::InvalidQueryShape));
  const auto formatted = formatSql(oracle, "set transaction read only name N'R';\nselect 1 from dual;");
  CHECK(formatted.ok() && formatted.sql.find("N'R'") != std::string::npos);
}

void oracleSessionSettings() {
  constexpr auto oracle = Dialect::Oracle;
  MemoryCatalog catalog;
  catalog.tables = {
      {"", "MAIN", "RECORDS", {{"MAIN_VALUE", ValueType::Integer}}},
      {"", "Reporting", "RECORDS", {{"REPORT_VALUE", ValueType::Integer}}}
  };
  const NameResolutionContext names{"", "MAIN", oracle};
  const std::string script = "SELECT main_value FROM records; "
      "ALTER SESSION SET CURRENT_SCHEMA = \"Reporting\" NLS_DATE_FORMAT = q'[YYYY-MM-DD]'; "
      "COMMIT; SELECT report_value FROM records;";
  const auto compilation = compile(oracle, script, {}, &catalog, names);
  success(*compilation);
  CHECK(compilation->model.at(compilation->model.roots.back() - 1).context.schema == "Reporting");
  CHECK(dumpAST(*compilation).find("\"parameter\":\"NLS_DATE_FORMAT\"") != std::string::npos);
  CHECK(dumpModel(*compilation).find("\"value\":\"YYYY-MM-DD\"") != std::string::npos);
  const auto emitted = generateSql(compilation->model, oracle);
  CHECK(emitted.ok());
  success(*compile(oracle, emitted.sql, {}, &catalog, names));
  CHECK(!generateSql(compilation->model, Dialect::PostgreSQL).ok());
  const auto tz = compile(oracle, "SELECT SESSIONTIMEZONE, DBTIMEZONE FROM dual");
  success(*tz);
  const auto emittedTimeZone = generateSql(tz->model, oracle);
  CHECK(emittedTimeZone.ok() && emittedTimeZone.sql.find("SESSIONTIMEZONE, DBTIMEZONE") != std::string::npos);
  CHECK(!generateSql(tz->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(oracle, script);
  CHECK(formatted.ok());
  success(*compile(oracle, formatted.sql, {}, &catalog, names));
  const auto failed = compile(oracle, "ALTER SESSION SET CURRENT_SCHEMA = \"Reporting\" "
      "NLS_LENGTH_SEMANTICS = INVALID; SELECT main_value FROM records;", {}, &catalog, names);
  CHECK(has(*failed, DiagnosticCode::InvalidQueryShape));
  CHECK(failed->model.at(failed->model.roots.back() - 1).context.schema == "MAIN");
}

void mysqlFamilyAlterIndexes() {
  constexpr auto mysql = Dialect::MySQL, maria = Dialect::MariaDB, tidb = Dialect::TiDB, ocean = Dialect::OceanBase;
  const auto basic = "ALTER TABLE jobs ADD KEY ix_contact (contact(8)), ADD UNIQUE INDEX ix_number (number DESC);";
  const auto change = "ALTER TABLE jobs RENAME KEY ix_contact TO ix_current; ALTER TABLE jobs DROP INDEX ix_current;";
  for (const auto dialect : {mysql, maria, tidb, ocean}) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "app", "jobs", {{"contact", ValueType::String}, {"number", ValueType::Integer}}});
    const NameResolutionContext names{"app", "app", dialect};
    const auto parsed = compile(dialect, basic, {}, &catalog, names);
    success(*parsed);
    const auto &actions = parsed->model.front().ddl->actions;
    CHECK(actions.size() == 2 && actions[0].kind == AlterKind::AddIndex && actions[1].kind == AlterKind::AddIndex);
    CHECK(actions[0].index->keys.front().prefixLength && actions[1].index->unique);
    CHECK(actions[1].index->keys.front().descending);
    const auto emitted = generateSql(parsed->model, dialect);
    CHECK(emitted.ok() && emitted.sql.find("UNIQUE KEY") != std::string::npos);
    success(*compile(dialect, emitted.sql, {}, &catalog, names));
    auto ddl = compile(dialect, change);
    success(*ddl);
    CHECK(ddl->model.front().ddl->actions.front().kind == AlterKind::RenameIndex);
    CHECK(ddl->model.at(ddl->model.roots.back() - 1).ddl->actions.front().kind == AlterKind::DropIndex);
    CHECK(convertSql(dialect, dialect, change).ok());
    CHECK(!convertSql(dialect, Dialect::PostgreSQL, basic).ok());
    const auto formatted = formatSql(dialect, change, {});
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(dialect, formatted.sql, {}, &catalog, names));
    CHECK(has(*compile(dialect, "ALTER TABLE jobs ADD INDEX ix_missing (misspelled);", {}, &catalog, names),
              DiagnosticCode::UnknownColumn));
    const std::string sameStatement =
        "ALTER TABLE jobs ADD INDEX ix_priority (priority), ADD COLUMN priority INT;";
    if (dialect == tidb)
      CHECK(has(*compile(dialect, sameStatement, {}, &catalog, names), DiagnosticCode::UnknownColumn));
    else
      success(*compile(dialect, sameStatement, {}, &catalog, names));
  }
  const std::string addGuard = "ALTER TABLE jobs ADD INDEX IF NOT EXISTS idx (number);";
  for (auto d : {maria, tidb}) {
    const auto parsed = compile(d, addGuard);
    success(*parsed);
    CHECK(parsed->model.front().ddl->actions.front().ifNotExists);
    success(*compile(d, "ALTER TABLE jobs DROP KEY IF EXISTS idx;"));
    CHECK(convertSql(d, d, addGuard).ok());
  }
  for (auto d : {mysql, ocean}) CHECK(has(*compile(d, addGuard), DiagnosticCode::UnsupportedSyntax));
  success(*compile(maria, "ALTER TABLE jobs ADD UNIQUE INDEX IF NOT EXISTS idx (number), RENAME INDEX IF EXISTS old TO newer;"));
  CHECK(has(*compile(tidb, "ALTER TABLE jobs ADD UNIQUE INDEX IF NOT EXISTS idx (number);"), DiagnosticCode::UnsupportedSyntax));
  CHECK(has(*compile(tidb, "ALTER TABLE jobs RENAME INDEX IF EXISTS idx TO newer;"), DiagnosticCode::UnsupportedSyntax));
}

void mysqlIndexScriptContext() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "app", "jobs", {{"number", ValueType::Integer}}});
    catalog.tables.push_back({"app", "app", "archive", {{"number", ValueType::Integer}}});
    catalog.objects.push_back({CatalogObjectKind::Index, "app", "app", "Ix_Original", "jobs", "", {"number"}});
    catalog.objects.push_back({CatalogObjectKind::Index, "app", "app", "Ix_Original", "archive", "", {"number"}});
    const NameResolutionContext names{"app", "app", dialect};
    ScriptContext context(dialect, &catalog, names);
    const auto observe = [&](std::string sql) {
      const auto compiled = compile(dialect, std::move(sql), {}, &context, names);
      success(*compiled);
      CHECK(compiled->model.roots.size() == 1);
      CHECK(!context.observe(compiled->model, compiled->model.roots.front()));
    };
    const std::vector<std::string> original{"Ix_Original"}, number{"number"}, priority{"priority"};
    observe("ALTER TABLE jobs ADD COLUMN priority INT;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10) == original);
    observe("ALTER TABLE jobs RENAME INDEX ix_original TO Ix_New;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10) == std::vector<std::string>{"Ix_New"});
    CHECK(context.tableIndexKeys(names, {"jobs"}, "ix_new") == number);
    CHECK(context.listTableIndexes(names, {"archive"}, 10) == original);
    if (dialect == Dialect::MariaDB || dialect == Dialect::TiDB) {
      observe("ALTER TABLE jobs ADD INDEX IF NOT EXISTS IX_NEW (missing_column);");
      CHECK(context.tableIndexKeys(names, {"jobs"}, "Ix_New") == number);
      CHECK(has(*compile(dialect, "ALTER TABLE jobs ADD INDEX IF NOT EXISTS ix_absent (missing_column);",
                         {}, &context, names), DiagnosticCode::UnknownColumn));
    }
    observe("ALTER TABLE jobs ADD INDEX Ix_Extra (priority);");
    CHECK(context.tableIndexKeys(names, {"jobs"}, "ix_extra") == priority);
    observe("ALTER TABLE jobs DROP INDEX IX_NEW;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10) == std::vector<std::string>{"Ix_Extra"});
    observe("ALTER TABLE jobs DROP COLUMN priority;");
    CHECK(context.listTableIndexes(names, {"jobs"}, 10).empty());
    CHECK(context.tableIndexKeys(names, {"jobs"}, "ix_extra").empty());
    observe("CREATE TABLE fresh (number INT, KEY ix_inline (number));");
    CHECK(context.tableIndexKeys(names, {"fresh"}, "IX_INLINE") == number);
    observe("DROP TABLE fresh;");
    CHECK(context.listTableIndexes(names, {"fresh"}, 10).empty());
    for (const auto &object : context.listObjects(names, CatalogObjectKind::Index, 10))
      CHECK(object.parent != "fresh");
    observe("CREATE TABLE fresh (other INT, KEY ix_second (other));");
    CHECK(context.listTableIndexes(names, {"fresh"}, 10) == std::vector<std::string>{"ix_second"});
  }
}

void mysqlFunctionalIndexKeys() {
  const std::string inlineDdl =
      "CREATE TABLE jobs (qty INT, note VARCHAR(40), KEY ix_calc ((qty + 1) DESC, note(4)));";
  const std::string standaloneDdl = "CREATE INDEX ix_calc ON jobs ((qty + 1) DESC, note(4));";
  const std::string alterDdl = "ALTER TABLE jobs ADD UNIQUE INDEX ix_calc ((qty + 1), note);";
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "jobs", {{"qty", ValueType::Integer},
      {"note", ValueType::String}, {"payload", ValueType::Unknown}}});
  for (const auto dialect : {Dialect::MySQL, Dialect::TiDB, Dialect::OceanBase}) {
    const NameResolutionContext names{"app", "app", dialect};
    for (const auto &sql : {inlineDdl, standaloneDdl, alterDdl}) {
      const auto parsed = compile(dialect, sql, {}, &catalog, names);
      success(*parsed);
      CHECK(dumpAST(*parsed).find("\"mysqlExpressionKey\":true") != std::string::npos);
      CHECK(dumpModel(*parsed).find("\"mysqlExpressionKey\":true") != std::string::npos);
      const auto emitted = generateSql(parsed->model, dialect);
      CHECK(emitted.ok() && emitted.sql.find("((") != std::string::npos);
      CHECK(emitted.sql.find("(((") == std::string::npos);
      success(*compile(dialect, emitted.sql, {}, &catalog, names));
      const auto formatting = formatSql(dialect, sql);
      CHECK(formatting.ok() && formatting.syntaxSupported);
      CHECK(formatSql(dialect, formatting.sql).sql == formatting.sql);
      success(*compile(dialect, formatting.sql, {}, &catalog, names));
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    }
    success(*compile(dialect, "CREATE INDEX ix_json ON jobs ((JSON_LENGTH(payload)));", {}, &catalog, names));
    const auto plain = compile(dialect, "CREATE INDEX ix_calc ON jobs (qty + 1);");
    CHECK(!plain->syntaxValid);
    CHECK(has(*compile(dialect, "CREATE INDEX ix_calc ON jobs ((qty));", {}, &catalog, names),
              DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(dialect, "CREATE INDEX ix_calc ON jobs ((typo + 1));", {}, &catalog, names),
              DiagnosticCode::UnknownColumn));
    for (const auto *sql : {"CREATE INDEX ix ON jobs ((RAND() + qty));",
                            "ALTER TABLE jobs ADD INDEX ix ((qty + @delta));",
                            "CREATE TABLE x (qty INT, KEY ix ((SUM(qty))));",
                            "CREATE INDEX ix ON jobs (((SELECT 1)));"})
      CHECK(has(*compile(dialect, sql, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  }
  CHECK(has(*compile(Dialect::MariaDB, standaloneDdl), DiagnosticCode::UnsupportedSyntax));
  LanguageOptions legacy;
  legacy.mySqlVersion = MySqlVersion{8, 0, 12};
  CHECK(has(*compile(Dialect::MySQL, standaloneDdl, legacy), DiagnosticCode::UnsupportedVersion));
  ConversionOptions options;
  options.targetLanguage = legacy;
  const auto downgraded = convertSql(Dialect::MySQL, Dialect::MySQL, standaloneDdl, options);
  CHECK(!downgraded.ok());
  CHECK(std::any_of(downgraded.diagnostics.begin(), downgraded.diagnostics.end(), [](const auto &diagnostic) {
    return diagnostic.code == DiagnosticCode::UnsupportedVersion;
  }));
}

void mysqlIndexVisibility() {
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
    const bool maria = dialect == Dialect::MariaDB;
    const std::string off = maria ? "ignored" : "invisible", on = maria ? "not ignored" : "visible";
    const std::string change = "alter table jobs alter index ix_value " + off + ";";
    const auto parsed = compile(dialect, change);
    success(*parsed);
    const auto &action = parsed->model.front().ddl->actions.front();
    CHECK(action.kind == AlterKind::SetIndexVisibility && action.indexVisibility && !action.indexVisibility->visible);
    CHECK(parsed->source.slice(action.indexVisibility->origin) == off);
    CHECK(dumpAST(*parsed).find("\"indexVisibility\":{\"visible\":false") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"indexVisibility\":{\"visible\":false") != std::string::npos);
    const auto inlineDdl = "create table jobs (id int primary key, value int, key ix_value (value) " + off + ");";
    const auto standalone = "create index ix_value on jobs (value) " + on + ";";
    for (const auto &sql : {change, inlineDdl, standalone}) {
      const auto once = formatSql(dialect, sql);
      CHECK(once.ok() && once.syntaxSupported && formatSql(dialect, once.sql).sql == once.sql);
      const auto spelling = sql == standalone ? (maria ? "NOT IGNORED" : "VISIBLE")
                                              : (maria ? "IGNORED" : "INVISIBLE");
      CHECK(once.sql.find(spelling) != std::string::npos);
      success(*compile(dialect, once.sql));
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    }
    const auto add = compile(dialect, "alter table jobs add index ix_value (value) " + off + ";");
    if (dialect == Dialect::OceanBase)
      CHECK(has(*add, DiagnosticCode::UnsupportedSyntax));
    else success(*add);
    CHECK(has(*compile(dialect, "alter table jobs alter index `PRIMARY` " + off + ";"),
              DiagnosticCode::InvalidQueryShape));
    success(*compile(dialect, "alter table jobs alter index ix_value " + on + ";"));
  }
  success(*compile(Dialect::MariaDB, "ALTER TABLE jobs ALTER KEY IF EXISTS ix NOT IGNORED;"));
  CHECK(!compile(Dialect::MySQL, "ALTER TABLE jobs ALTER KEY ix INVISIBLE")->ok());
  CHECK(!compile(Dialect::TiDB, "ALTER TABLE jobs ALTER INDEX IF EXISTS ix INVISIBLE")->ok());
  LanguageOptions my5, maria10;
  my5.mySqlVersion = MySqlVersion{5, 7, 44};
  maria10.mariaDbVersion = std::pair{10, 5};
  CHECK(has(*compile(Dialect::MySQL, "CREATE INDEX ix ON jobs (id) INVISIBLE", my5),
            DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(Dialect::MariaDB, "ALTER TABLE jobs ALTER INDEX ix IGNORED", maria10),
            DiagnosticCode::UnsupportedVersion));
  ConversionOptions legacy;
  legacy.targetLanguage = my5;
  CHECK(!convertSql(Dialect::MySQL, Dialect::MySQL, "CREATE INDEX ix ON jobs (id) INVISIBLE", legacy).ok());
}

void mysqlOnlineAlterDirectives() {
  constexpr auto mysql = Dialect::MySQL, maria = Dialect::MariaDB;
  const std::string sql = "alter table jobs algorithm inplace, add column priority int, lock=none;";
  for (auto dialect : {mysql, maria}) {
    const auto parsed = compile(dialect, sql);
    success(*parsed);
    const auto &ddl = *parsed->model.front().ddl;
    CHECK(ddl.actions.size() == 1 && ddl.actions.front().kind == AlterKind::AddColumn);
    CHECK(ddl.mysqlAlterDirectives.size() == 2);
    CHECK(std::get<MySqlAlterAlgorithm>(ddl.mysqlAlterDirectives.front().value) == MySqlAlterAlgorithm::Inplace);
    CHECK(std::get<MySqlAlterLock>(ddl.mysqlAlterDirectives.back().value) == MySqlAlterLock::None);
    CHECK(parsed->source.slice(ddl.mysqlAlterDirectives.front().origin) == "algorithm inplace");
    CHECK(dumpModel(*parsed).find("\"algorithm\":\"INPLACE\"") != std::string::npos);
    const auto generated = generateSql(parsed->model, dialect);
    CHECK(generated.ok() && generated.sql.find("ALGORITHM = INPLACE, LOCK = NONE") != std::string::npos);
    success(*compile(dialect, generated.sql));
    const auto formatted = formatSql(dialect, sql, {});
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("ALGORITHM INPLACE") != std::string::npos);
    CHECK(formatted.sql.find("LOCK = NONE") != std::string::npos);
    CHECK(formatSql(dialect, formatted.sql, {}).sql == formatted.sql);
    CHECK(convertSql(dialect, dialect, sql).ok());
    CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    CHECK(!compile(dialect, "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM='INPLACE';")->ok());
    success(*compile(dialect, "ALTER TABLE jobs ALGORITHM=INPLACE;"));
    success(*compile(dialect, "ALTER TABLE jobs ADD COLUMN v INT, LOCK=NONE, "
                                     "ALGORITHM=INSTANT, LOCK=DEFAULT;"));
    CHECK(checkSqlScript(dialect, "CREATE TABLE jobs (id INT PRIMARY KEY); "
             "ALTER TABLE jobs ALGORITHM=INPLACE, ADD COLUMN priority INT, LOCK=NONE; "
             "SELECT priority FROM jobs;").ok());
  }
  CHECK(has(*compile(mysql, "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=NOCOPY;"), DiagnosticCode::UnsupportedSyntax));
  success(*compile(maria, "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=NOCOPY, LOCK=NONE;"));
  const std::string instant = "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=INSTANT, LOCK=NONE;";
  const auto invalid = compile(mysql, instant);
  CHECK(has(*invalid, DiagnosticCode::InvalidQueryShape));
  CHECK(invalid->source.slice(invalid->diagnostics.front().range) == "LOCK=NONE");
  success(*compile(maria, instant));
  LanguageOptions oldMySql;
  oldMySql.mySqlVersion = MySqlVersion{8, 0, 11};
  const std::string instantDefault = "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=INSTANT, LOCK=DEFAULT;";
  const auto old = compile(mysql, instantDefault, oldMySql);
  CHECK(has(*old, DiagnosticCode::UnsupportedVersion));
  CHECK(old->source.slice(old->diagnostics.front().range) == "INSTANT");
  ConversionOptions target;
  target.targetLanguage = oldMySql;
  const auto downgraded = convertSql(mysql, mysql, instantDefault, target);
  CHECK(!downgraded.ok() && downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  success(*compile(Dialect::TiDB, instantDefault));
  const std::string copyNone = "ALTER TABLE jobs ADD COLUMN v INT, ALGORITHM=COPY, LOCK=NONE;";
  CHECK(has(*compile(mysql, copyNone), DiagnosticCode::InvalidQueryShape));
  success(*compile(maria, copyNone));
  LanguageOptions oldMaria;
  oldMaria.mariaDbVersion = std::pair{11, 1};
  CHECK(has(*compile(maria, copyNone, oldMaria), DiagnosticCode::UnsupportedVersion));
  CHECK(!convertSql(maria, mysql, copyNone).ok());

  for (const auto *partition : {
         "ALTER TABLE jobs ALGORITHM=INPLACE, LOCK=NONE, ADD PARTITION (PARTITION p1 VALUES LESS THAN MAXVALUE);",
         "ALTER TABLE jobs ALGORITHM=INPLACE, LOCK=NONE, DROP PARTITION p0;",
         "ALTER TABLE jobs ALGORITHM=COPY, LOCK=SHARED REMOVE PARTITIONING;",
         "ALTER TABLE jobs ALGORITHM=DEFAULT, LOCK=DEFAULT PARTITION BY HASH (id) PARTITIONS 2;"}) {
    const auto parsed = compile(mysql, partition);
    success(*parsed);
    const auto generated = generateSql(parsed->model, mysql);
    CHECK(generated.ok());
    success(*compile(mysql, generated.sql));
  }
}

void tiDbOnlineAlterAssertions() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions current;
  current.tiDbVersion = parseEngineVersion("v8.5.7");
  CHECK(current.tiDbVersion && current.tiDbVersion->couldMeet(8, 5, 7));
  CHECK(!current.tiDbVersion->couldMeet(8, 5, 8));
  const auto oceanbase = parseEngineVersion("4.3.5.5");
  CHECK(oceanbase && oceanbase->revision == 5 && !oceanbase->couldMeet(4, 3, 5, 6));
  CHECK(!parseEngineVersion("0.1") && !parseEngineVersion("4..3"));
  CHECK(!parseEngineVersion("4.3.5.5.1") && !parseEngineVersion("8.5.999999999999999999"));
  CHECK(parseEngineVersion("8")->couldMeet(8, 5, 7) && !parseEngineVersion("8")->couldMeet(9));
  const auto source = "alter table jobs algorithm inplace, add index ix_value(value), lock = exclusive;";
  const auto compiled = compile(tidb, source, current);
  success(*compiled);
  const auto &ddl = *compiled->model.front().ddl;
  CHECK(ddl.actions.front().kind == AlterKind::AddIndex && ddl.mysqlAlterDirectives.size() == 2);
  CHECK(std::get<MySqlAlterAlgorithm>(ddl.mysqlAlterDirectives.front().value) == MySqlAlterAlgorithm::Inplace);
  CHECK(std::get<MySqlAlterLock>(ddl.mysqlAlterDirectives.back().value) == MySqlAlterLock::Exclusive);
  CHECK(dumpModel(*compiled).find("\"algorithm\":\"INPLACE\"") != std::string::npos);
  const auto emitted = generateSql(compiled->model, tidb);
  CHECK(emitted.ok() && emitted.sql.find("ALGORITHM = INPLACE, LOCK = EXCLUSIVE") != std::string::npos);
  success(*compile(tidb, emitted.sql, current));
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(tidb, source, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("LOCK = EXCLUSIVE") != std::string::npos);
  CHECK(formatSql(tidb, formatted.sql, {}, format).sql == formatted.sql);
  ConversionOptions conversion;
  conversion.language = current;
  CHECK(convertSql(tidb, tidb, source, conversion).ok());
  CHECK(!convertSql(tidb, Dialect::MySQL, source, conversion).ok());
  auto legacy = current;
  legacy.tiDbVersion = parseEngineVersion("2.1.19");
  CHECK(has(*compile(tidb, source, legacy), DiagnosticCode::UnsupportedVersion));
  conversion.targetLanguage = legacy;
  const auto downgrade = convertSql(tidb, tidb, source, conversion);
  CHECK(!downgrade.ok() && downgrade.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  success(*compile(tidb, "ALTER TABLE jobs ADD INDEX ix_value(value), ALGORITHM=COPY, LOCK=NONE;", current));
  success(*compile(tidb, "ALTER TABLE jobs ALGORITHM=INSTANT, ADD INDEX ix_value(value), ALGORITHM=INPLACE;", current));
  const auto rejected = compile(tidb, "ALTER TABLE jobs ALGORITHM=INPLACE, ADD INDEX ix_value(value), ALGORITHM=INSTANT;", current);
  CHECK(rejected->syntaxValid && has(*rejected, DiagnosticCode::InvalidQueryShape));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "ALGORITHM=INSTANT");
  CHECK(has(*compile(tidb, "ALTER TABLE jobs ADD COLUMN q INT, ALGORITHM=NOCOPY;", current), DiagnosticCode::UnsupportedSyntax));
}

void tiDbTableTtl() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions native;
  native.tiDbVersion = parseEngineVersion("8.5.7");
  const std::string table = "CREATE TABLE events(id int, created_at TIMESTAMP, expired_on DATE)";
  const std::string rule = " TTL = created_at + INTERVAL 3 DAY TTL_ENABLE='OFF'";
  const std::string source = table + rule + " TTL_JOB_INTERVAL='1d1.5h30m'; "
      "ALTER TABLE events TTL = expired_on + INTERVAL 0 DAY TTL_ENABLE = 'OFF'; "
      "ALTER TABLE events TTL_JOB_INTERVAL = '2h'; "
      "ALTER TABLE events RENAME COLUMN expired_on TO expires_at; "
      "ALTER TABLE events REMOVE TTL; ALTER TABLE events DROP COLUMN expires_at;";
  const auto parsed = compile(tidb, source, native);
  success(*parsed);
  const auto &first = parsed->model.at(parsed->model.roots.front() - 1);
  const auto &ttl = *first.ddl->tiDbTtl;
  CHECK(ttl.rule && ttl.rule->column == "created_at" && ttl.rule->unit == IntervalUnit::Day);
  CHECK(ttl.enabled == false && first.expressions.at(ttl.jobInterval).value == "1d1.5h30m");
  CHECK(dumpModel(*parsed).find("\"tiDbTtl\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, tidb);
  CHECK(generated.ok() && generated.sql.find("REMOVE TTL") != std::string::npos);
  success(*compile(tidb, generated.sql, native));
  const auto comment = table +
      " /*T![ttl] ttl=created_at + interval _utf8mb4'1:30' minute_second */ "
      "/*T![ttl] ttl_enable='OFF' */ /*T![ttl] ttl_job_interval='1h' */;";
  success(*compile(tidb, comment, native));
  const auto inert = compile(Dialect::MySQL, comment);
  success(*inert);
  CHECK(!inert->model.at(inert->model.roots.front() - 1).ddl->tiDbTtl);
  FormatOptions formatter;
  formatter.language = native;
  const std::string lowerCase = table + " ttl=created_at+interval 2 day ttl_enable='Off';";
  const auto formatted = formatSql(tidb, lowerCase, {}, formatter);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("TTL_ENABLE") != std::string::npos);
  success(*compile(tidb, formatted.sql, native));
  CHECK(formatted.sql == formatSql(tidb, formatted.sql, {}, formatter).sql);
  for (const auto *suffix : {" TTL = id + INTERVAL 1 HOUR;", " TTL = missing + INTERVAL 1 DAY;",
                             " TTL = created_at + INTERVAL NULL DAY;", " TTL = created_at + INTERVAL 'bad' DAY;",
                             " TTL_ENABLE='OFF';",
                             " TTL_JOB_INTERVAL='2h';", " TTL = created_at + INTERVAL -1 DAY;",
                             " TTL = created_at + INTERVAL (1+2) DAY;",
                             " TTL = events.created_at + INTERVAL 1 DAY;",
                             " TTL = created_at + INTERVAL 1 BOGUS;",
                             " TTL = created_at + INTERVAL 1 HOUR TTL_ENABLE='false';",
                             " TTL = created_at + INTERVAL 1 HOUR TTL_JOB_INTERVAL='30s';"})
    CHECK(!compile(tidb, table + suffix, native)->ok());
  for (const auto *alter : {"ALTER TABLE events DROP COLUMN created_at;",
                            "ALTER TABLE events MODIFY created_at int;",
                            "ALTER TABLE events RENAME COLUMN created_at TO renamed; ALTER TABLE events DROP COLUMN renamed;",
                            "ALTER TABLE events REMOVE TTL; ALTER TABLE events TTL_ENABLE='OFF';",
                            "ALTER TABLE events TTL=created_at+INTERVAL 0 DAY, TTL_ENABLE='OFF';"})
    CHECK(!compile(tidb, table + rule + "; " + alter, native)->ok());
  CHECK(!compile(tidb, "CREATE TEMPORARY TABLE events(created_at DATE)" + rule + ";", native)->ok());
  success(*compile(tidb, "ALTER TABLE external_table TTL_ENABLE='OFF';", native));
  success(*compile(tidb, table + rule + ", TTL=expired_on+INTERVAL 1 DAY;", native));
  LanguageOptions earlier;
  earlier.tiDbVersion = parseEngineVersion("6.4");
  CHECK(has(*compile(tidb, table + rule + ";", earlier), DiagnosticCode::UnsupportedVersion));
  earlier.tiDbVersion = parseEngineVersion("6.5.0");
  success(*compile(tidb, table + rule + ";", earlier));
  CHECK(has(*compile(tidb, source, earlier), DiagnosticCode::UnsupportedVersion));
  ConversionOptions convert;
  convert.language = native;
  convert.targetLanguage = earlier;
  CHECK(!convertSql(tidb, tidb, source, convert).ok());
  CHECK(!convertSql(tidb, Dialect::MySQL, table + rule + ";", convert).ok());
  CHECK(convertSql(tidb, tidb, table + rule + ";", convert).ok());
}

void tiDbPartialIndexes() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions language;
  language.tiDbVersion = parseEngineVersion("8.5.7");
  auto previous = language;
  previous.tiDbVersion = parseEngineVersion("8.5.6");
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "jobs",
      {{"id", ValueType::Integer}, {"score", ValueType::Integer}, {"label", ValueType::String}}});
  const NameResolutionContext names{"app", "app", tidb};
  const std::vector<std::string> statements{
      "CREATE UNIQUE INDEX ix ON jobs (label) WHERE score > 10 INVISIBLE;",
      "ALTER TABLE jobs ADD INDEX ix (label) INVISIBLE WHERE 10 < jobs.score;",
      "CREATE TABLE jobs (id INT PRIMARY KEY, label VARCHAR(20), INDEX ix (label) WHERE score IS NOT NULL, score INT);",
      "CREATE INDEX ix ON jobs ((LOWER(label))) WHERE score <> 10;"
  };
  for (const auto &statement : statements) {
    const auto compiled = compile(tidb, statement, language, &catalog, names);
    success(*compiled);
    const auto &query = compiled->model.front();
    const auto &ddl = *query.ddl;
    const auto predicate = ddl.predicate ? ddl.predicate :
        !ddl.tableIndexes.empty() ? ddl.tableIndexes.front().predicate : ddl.actions.front().index->predicate;
    CHECK(predicate && !query.expressions.at(predicate).operands.empty());
    CHECK(std::any_of(query.expressions.at(predicate).operands.begin(), query.expressions.at(predicate).operands.end(),
        [&](auto child) { return query.expressions.at(child).binding.has_value(); }));
    CHECK(has(*compile(tidb, statement, previous, &catalog, names), DiagnosticCode::UnsupportedVersion));
    CHECK(!compile(Dialect::MySQL, statement)->ok());
    const auto output = generateSql(compiled->model, tidb);
    CHECK(output.ok() && output.sql.find(" WHERE ") != std::string::npos);
    success(*compile(tidb, output.sql, language, &catalog, names));
    CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
    FormatOptions format;
    format.language = language;
    const auto formatted = formatSql(tidb, statement, {}, format);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(tidb, formatted.sql, language, &catalog, names));
    CHECK(formatSql(tidb, formatted.sql, {}, format).sql == formatted.sql);
    ConversionOptions conversion;
    conversion.language = language;
    conversion.catalog = &catalog;
    conversion.names = names;
    CHECK(convertSql(tidb, tidb, statement, conversion).ok());
    conversion.targetLanguage = previous;
    const auto rejected = convertSql(tidb, tidb, statement, conversion);
    CHECK(!rejected.ok() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  }
  for (const auto &predicate : {"score > -1", "score > 1 AND id > 0", "(score > 1)", "score = NULL",
                                "score > id", "ABS(score) > 1", "score IN (1, 2)"})
    CHECK(!compile(tidb, std::string("CREATE INDEX ix ON jobs(label) WHERE ") + predicate, language)->ok());
  const auto unknown = compile(tidb, "CREATE INDEX ix ON jobs(label) WHERE missing > 1", language, &catalog, names);
  CHECK(has(*unknown, DiagnosticCode::UnknownColumn));
  const auto wrong = compile(tidb, "CREATE INDEX ix ON jobs(label) WHERE score > '10'", language, &catalog, names);
  CHECK(has(*wrong, DiagnosticCode::InvalidQueryShape));
  CHECK(wrong->source.slice(wrong->diagnostics.front().range) == "'10'");
  CHECK(!checkSqlScript(tidb, "CREATE TABLE jobs(id INT PRIMARY KEY, label VARCHAR(20)); "
      "ALTER TABLE jobs ADD COLUMN score INT, ADD INDEX ix (label) WHERE score > 0;", language).ok());
}

void tiDbIndexCatalogOptions() {
  constexpr auto tidb = Dialect::TiDB;
  LanguageOptions language;
  language.tiDbVersion = parseEngineVersion("8.5.7");
  const std::string predicate = "WHERE score > 5";
  const auto standalone = "CREATE INDEX ix USING HASH ON jobs (id) COMMENT 'old' " +
      predicate + " COMMENT 'worker''s queue' INVISIBLE";
  const auto compiled = compile(tidb, standalone, language);
  success(*compiled);
  const auto &index = *compiled->model.front().ddl;
  CHECK(index.mysqlIndexMethod == TableIndexMethod::Hash);
  CHECK(index.mysqlIndexComment && *index.mysqlIndexComment == "worker's queue");
  CHECK(index.mysqlIndexVisibility && !index.mysqlIndexVisibility->visible && index.predicate);
  const auto dumped = dumpModel(*compiled);
  CHECK(dumped.find("\"mysqlIndexMethod\":\"HASH\"") != std::string::npos);
  CHECK(dumped.find("worker's queue") != std::string::npos);
  const auto generated = generateSql(compiled->model, tidb);
  CHECK(generated.ok() && generated.sql.find("COMMENT 'worker''s queue'") != std::string::npos);
  success(*compile(tidb, generated.sql, language));

  const std::string native = "CREATE TABLE `jobs` (`id` int NOT NULL, `score` int DEFAULT NULL, "
      "PRIMARY KEY (`id`) /*T![clustered_index] CLUSTERED */, "
      "KEY `ix` (`id`) WHERE `score` > 5 /*!80000 INVISIBLE */ COMMENT 'worker''s queue') "
      "ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;";
  const auto table = compile(tidb, native, language);
  success(*table);
  const auto &inlineIndex = table->model.front().ddl->tableIndexes.front();
  CHECK(inlineIndex.comment && *inlineIndex.comment == "worker's queue");
  CHECK(inlineIndex.predicate && inlineIndex.visibility && !inlineIndex.visibility->visible);
  const auto reconstructed = generateSql(table->model, tidb);
  CHECK(reconstructed.ok() && reconstructed.sql.find("INVISIBLE") != std::string::npos);
  success(*compile(tidb, reconstructed.sql, language));
  FormatOptions format;
  format.language = language;
  const auto formatted = formatSql(tidb, native, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("/*!80000 INVISIBLE */") != std::string::npos);
  success(*compile(tidb, formatted.sql, language));
  CHECK(!compile(tidb, "SELECT /*!80000 1 + 2 */")->ok());
}

void mySqlSpecialIndexes() {
  constexpr auto mysql = Dialect::MySQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "articles",
      {{"id", ValueType::Integer}, {"body", ValueType::String}}});
  const NameResolutionContext names{"app", "app", mysql};
  const auto standalone = "CREATE FULLTEXT INDEX keyword_idx ON articles (body) WITH PARSER ngram;";
  const auto parsed = compile(mysql, standalone, {}, &catalog, names);
  success(*parsed);
  CHECK(parsed->model.front().ddl->mysqlSpecialIndex->kind == MySqlIndexKind::FullText);
  CHECK(parsed->model.front().ddl->mysqlSpecialIndex->parser == "ngram");
  CHECK(dumpModel(*parsed).find("\"kind\":\"FULLTEXT\"") != std::string::npos);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  CHECK(!convertSql(mysql, Dialect::PostgreSQL, standalone).ok());
  CHECK(convertSql(mysql, mysql, standalone).ok());
  for (const auto *sql : {
         standalone,
         "CREATE TABLE messages (body TEXT, FULLTEXT KEY lookup (body(10)) WITH PARSER ngram);",
         "CREATE TABLE messages (body TEXT, FULLTEXT (body));",
         "CREATE TABLE locations (shape GEOMETRY NOT NULL, SPATIAL INDEX shape_idx (shape));",
         "CREATE SPATIAL INDEX shape_idx ON locations (shape);",
         "CREATE TABLE locations (shape POINT NOT NULL, SPATIAL KEY (shape));"}) {
    const auto compiled = compile(mysql, sql);
    success(*compiled);
    const auto &ddl = *compiled->model.front().ddl;
    CHECK(ddl.mysqlSpecialIndex || (!ddl.tableIndexes.empty() && ddl.tableIndexes.front().mysqlSpecialIndex));
    const auto generated = generateSql(compiled->model, mysql);
    CHECK(generated.ok());
    success(*compile(mysql, generated.sql));
    const auto formatted = formatSql(mysql, sql, {});
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(mysql, formatted.sql, {}).sql == formatted.sql);
    success(*compile(mysql, formatted.sql));
  }
  for (const auto *bad : {
        "CREATE FULLTEXT INDEX keyword_idx ON articles (id);",
        "CREATE TABLE invalid (body BLOB, FULLTEXT INDEX lookup (body));",
        "CREATE TABLE invalid (shape POINT, SPATIAL INDEX lookup (shape));",
        "CREATE TABLE invalid (shape INT NOT NULL, SPATIAL KEY lookup (shape));",
        "CREATE TABLE invalid (shape POINT NOT NULL, SPATIAL INDEX lookup (shape(10)));",
        "CREATE FULLTEXT INDEX keyword_idx ON articles (body DESC);",
        "CREATE SPATIAL INDEX lookup ON locations (a,b);"}) {
    CHECK(has(*compile(mysql, bad, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  }
  CHECK(!compile(Dialect::TiDB, standalone)->ok());
  success(*compile(Dialect::MariaDB, "CREATE FULLTEXT INDEX lookup ON articles (body);"));
  success(*compile(Dialect::MariaDB, "CREATE SPATIAL INDEX lookup ON geo (point_column DESC);"));

  catalog.tables.push_back({"app", "app", "surveys",
      {{"id", ValueType::Integer}, {"shape", ValueType::String}}});
  for (const auto dialect : {mysql, Dialect::MariaDB}) {
    for (const auto *sql : {
           "ALTER TABLE articles ADD FULLTEXT KEY search_idx (body) WITH PARSER ngram;",
           "ALTER TABLE surveys ADD SPATIAL INDEX loc_idx (location), ADD COLUMN location POINT NOT NULL;",
           "ALTER TABLE surveys MODIFY shape POINT NOT NULL, ADD SPATIAL KEY loc_idx (shape);",
           "ALTER TABLE surveys ADD FULLTEXT (abstract), ADD COLUMN abstract TEXT;",
           "ALTER TABLE surveys ADD COLUMN abstract TEXT, ADD FULLTEXT (abstract);"}) {
      const auto compiled = compile(dialect, sql, {}, &catalog, names);
      success(*compiled);
      const auto &statement = compiled->model.front();
      const auto &actions = statement.ddl->actions;
      const auto action = std::find_if(actions.begin(), actions.end(),
                                       [](const auto &entry) { return entry.kind == AlterKind::AddIndex; });
      CHECK(action != actions.end() && action->index && action->index->mysqlSpecialIndex);
      CHECK(statement.expressions.at(action->index->keys.front().expression).binding);
      CHECK(dumpModel(*compiled).find("\"mysqlSpecialIndex\"") != std::string::npos);
      const auto generated = generateSql(compiled->model, dialect);
      CHECK(generated.ok());
      success(*compile(dialect, generated.sql, {}, &catalog, names));
      const auto formatted = formatSql(dialect, sql, {});
      CHECK(formatted.ok() && formatted.syntaxSupported);
      CHECK(formatSql(dialect, formatted.sql, {}).sql == formatted.sql);
      success(*compile(dialect, formatted.sql, {}, &catalog, names));
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
    }
  }
  for (const auto *sql : {
         "ALTER TABLE surveys ADD SPATIAL INDEX p(location), ADD COLUMN location POINT;",
         "ALTER TABLE surveys ADD SPATIAL INDEX p(location), ADD COLUMN location INT NOT NULL;"}) {
    CHECK(has(*compile(mysql, sql, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
  }
  CHECK(has(*compile(mysql, "ALTER TABLE articles ADD FULLTEXT KEY i(body), ADD FULLTEXT KEY i(body);",
                     {}, &catalog, names), DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(mysql, "ALTER TABLE articles ADD FULLTEXT KEY i(body), DROP COLUMN body;",
                     {}, &catalog, names), DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::TiDB, "ALTER TABLE articles ADD FULLTEXT KEY i(body);")->ok());
  success(*compile(mysql, "CREATE TABLE article_archive (id INT PRIMARY KEY, body TEXT); "
                          "ALTER TABLE article_archive ADD FULLTEXT KEY lookup (body); "
                          "SELECT id FROM article_archive;"));
}

void mySqlFullTextSearches() {
  using Mode = MySqlFullTextMode;
  for (const auto dialect : {Dialect::MySQL, Dialect::MariaDB}) {
    MemoryCatalog catalog;
    catalog.tables.push_back({"app", "app", "articles",
        {{"id", ValueType::Integer}, {"title", ValueType::String}, {"body", ValueType::String}}});
    catalog.tables.push_back({"app", "app", "notes", {{"body", ValueType::String}}});
    const NameResolutionContext names{"app", "app", dialect};
    const std::pair<Mode,const char *> examples[] = {
      {Mode::Default, "select match(a.title) against(?) from articles a"},
      {Mode::NaturalLanguage, "select match(title) against('forest' in natural language mode) from articles"},
      {Mode::Boolean, "select match(title,body) against(lower('+FOREST') in boolean mode) from articles"},
      {Mode::QueryExpansion, "select match(title) against((select 'forest') with query expansion) from articles"},
      {Mode::NaturalLanguageExpansion, "select match(a.title, a.body) against(@word "
          "in natural language mode with query expansion) from articles a"},
      {Mode::Default, "select match(title) against(('forest' = 'forest')) from articles"},
      {Mode::Default, "select match(title) against(NULL) from articles"},
      {Mode::Default, "select match(title,title) against(123) from articles"},
    };
    for (const auto &[mode, sql] : examples) {
      const auto compiled = compile(dialect, sql, {}, &catalog, names);
      success(*compiled);
      const auto &search = projection(*compiled);
      CHECK(search.mysqlOrEmpty().fullText == mode && search.type == ValueType::Decimal);
      CHECK(compiled->model.types.get(search.sqlType).family == TypeFamily::Floating);
      CHECK(compiled->model.types.get(search.sqlType).bits == 64);
      CHECK(compiled->model.front().expressions.at(search.operands.front()).binding);
      CHECK(dumpAST(*compiled).find("\"mySqlFullText\"") != std::string::npos);
      CHECK(dumpModel(*compiled).find("\"mySqlFullText\"") != std::string::npos);
      const auto generated = generateSql(compiled->model, dialect);
      CHECK(generated.ok());
      const auto roundTrip = compile(dialect, generated.sql, {}, &catalog, names);
      success(*roundTrip);
      CHECK(projection(*roundTrip).mysqlOrEmpty().fullText == mode);
      const auto formatted = formatSql(dialect, sql, {});
      CHECK(formatted.ok() && formatted.syntaxSupported);
      CHECK(formatSql(dialect, formatted.sql, {}).sql == formatted.sql);
      const auto formattedParsed = compile(dialect, formatted.sql, {}, &catalog, names);
      success(*formattedParsed);
      CHECK(projection(*formattedParsed).mysqlOrEmpty().fullText == mode);
      CHECK(convertSql(dialect, dialect, sql).ok());
      CHECK(!convertSql(dialect, Dialect::PostgreSQL, sql).ok());
      CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
    }
    for (const auto *bad : {
           "select match(id) against('x') from articles",
           "select match(a.title, n.body) against('x') from articles a cross join notes n",
           "select match(title) against(lower(body)) from articles"})
      CHECK(has(*compile(dialect, bad, {}, &catalog, names), DiagnosticCode::InvalidQueryShape));
    for (const auto *bad : {
           "select match() against('forest') from articles",
           "select match(title) against('forest' = 'forest') from articles",
           "select match(title) against('forest' in boolean mode with query expansion) from articles",
           "select match(title) against('forest') over() from articles"})
      CHECK(!compile(dialect, bad)->syntaxValid);
  }
  CHECK(!compile(Dialect::TiDB, "SELECT MATCH(title) AGAINST('forest') FROM articles")->ok());
}

void oracleRoutineExistenceGuards() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 19;
  current.oracleReleaseUpdate = 28;
  auto older = current;
  older.oracleReleaseUpdate = 27;
  const std::string function = "CREATE FUNCTION IF NOT EXISTS safe_value(a NUMBER) RETURN NUMBER AS "
                               "BEGIN RETURN a + 2; END;";
  const std::string procedure = "CREATE PROCEDURE IF NOT EXISTS safe_update(a NUMBER) AS "
                                "seen NUMBER; BEGIN seen := a; INSERT INTO work_log VALUES(a); END;";
  for (const auto &sql : {function, procedure}) {
    const auto parsed = compileRoutine(ora, sql, current);
    CHECK(parsed.ok() && parsed.model.ifNotExists && parsed.model.ifNotExistsOrigin);
    const auto range = *parsed.model.ifNotExistsOrigin;
    CHECK(sql.substr(range.begin, range.end - range.begin) == "IF NOT EXISTS");
    CHECK(dumpRoutineModel(parsed).find("\"ifNotExistsRange\"") != std::string::npos);
    const auto unsupported = compileRoutine(ora, sql, older);
    CHECK(!unsupported.ok() && unsupported.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
    const auto oldRange = unsupported.diagnostics.front().range;
    CHECK(sql.substr(oldRange.begin, oldRange.end - oldRange.begin) == "IF");
    auto compatibility = current;
    compatibility.extension = SqlExtension::OceanBaseOracle;
    const auto job = compileRoutine(ora, sql, compatibility);
    CHECK(!job.ok() && job.diagnostics.front().code == DiagnosticCode::UnsupportedSyntax);
    ConversionOptions options;
    options.language = current;
    const auto same = convertSql(ora, ora, sql, options);
    CHECK(same.ok() && same.sql.find("IF NOT EXISTS") != std::string::npos);
    CHECK(compileRoutine(ora, same.sql, current).ok());
    options.targetLanguage = older;
    const auto rejected = convertSql(ora, ora, sql, options);
    CHECK(!rejected.ok() && rejected.sql.empty() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
    CHECK(rejected.diagnostics.front().range.begin == range.begin);
    CHECK(!convertSql(ora, Dialect::PostgreSQL, sql, options).ok());
    FormatOptions formatting;
    formatting.language = current;
    const auto formatted = formatSql(ora, sql, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported && compileRoutine(ora, formatted.sql, current).ok());
  }
  CHECK(!compileRoutine(ora, "CREATE OR REPLACE " + function.substr(7), current).ok());
  CHECK(!compileRoutine(ora, "CREATE PROCEDURE IF EXISTS p AS BEGIN NULL; END;", current).ok());
  const auto transaction = checkSqlScript(ora,
      "INSERT INTO work_log VALUES(1);\n" + procedure +
      "\n/\nSET TRANSACTION READ ONLY;\nSELECT 1 FROM dual;", current);
  CHECK(transaction.ok());
  const auto unchanged = checkSqlScript(ora,
      "CREATE FUNCTION safe_value(a NUMBER) RETURN NUMBER AS BEGIN RETURN a; END;\n/\n"
      "CREATE FUNCTION IF NOT EXISTS safe_value(a NUMBER, b NUMBER) RETURN NUMBER AS "
      "BEGIN RETURN b; END;\n/\nSELECT safe_value(1) FROM dual;", current);
  CHECK(unchanged.ok());
  const auto wrongSignature = checkSqlScript(ora,
      "CREATE FUNCTION safe_value(a NUMBER) RETURN NUMBER AS BEGIN RETURN a; END;\n/\n"
      "CREATE FUNCTION IF NOT EXISTS safe_value(a NUMBER, b NUMBER) RETURN NUMBER AS "
      "BEGIN RETURN b; END;\n/\nSELECT safe_value(1,2) FROM dual;", current);
  CHECK(!wrongSignature.ok());
}

void oracleRoutineCompilation() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions version;
  version.oracleMajor = 19;
  version.oracleReleaseUpdate = 28;
  FormatOptions formatting;
  formatting.language = version;
  const auto statement = "alter function if exists reporting.f_score compile plsql_optimize_level=3 "
      "plsql_code_type=interpreted reuse settings;";
  const auto compiled = compile(ora, statement, version);
  success(*compiled);
  const auto &feature = *compiled->model.front().oracleRoutineAlter;
  CHECK(feature.object == OracleRoutineObject::Function && feature.compile && feature.ifExists && feature.reuseSettings);
  CHECK(feature.settings.size() == 2 && compiled->source.slice(feature.settings[0].valueOrigin) == "3");
  CHECK(compiled->model.front().transactionEffect == TransactionEffect::ImplicitCommit);
  CHECK(dumpAST(*compiled).find("\"oracleRoutineAlter\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"parameter\":\"PLSQL_CODE_TYPE\"") != std::string::npos);
  const auto fmt = formatSql(ora, statement, {}, formatting);
  CHECK(fmt.ok() && fmt.syntaxSupported && fmt.sql.find("COMPILE PLSQL_OPTIMIZE_LEVEL") != std::string::npos);
  CHECK(formatSql(ora, fmt.sql, {}, formatting).sql == fmt.sql);
  const auto emitted = generateSql(compiled->model, ora);
  CHECK(emitted.ok() && emitted.sql.find("REUSE SETTINGS") != std::string::npos);
  success(*compile(ora, emitted.sql, version));
  ConversionOptions conversion;
  conversion.language = version;
  CHECK(convertSql(ora, ora, statement, conversion).ok());
  CHECK(!convertSql(ora, Dialect::PostgreSQL, statement, conversion).ok());
  auto old = version;
  old.oracleReleaseUpdate = 27;
  CHECK(has(*compile(ora, statement, old), DiagnosticCode::UnsupportedVersion));
  conversion.targetLanguage = old;
  CHECK(!convertSql(ora, ora, statement, conversion).ok());
  auto compatibility = version;
  compatibility.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*compile(ora, statement, compatibility), DiagnosticCode::UnsupportedSyntax));
  const auto package = compile(ora, "ALTER PACKAGE reporting.pkg COMPILE DEBUG BODY REUSE SETTINGS;", version);
  success(*package);
  CHECK(package->model.front().oracleRoutineAlter->part == OraclePackageCompilePart::Body);
  CHECK(package->model.front().oracleRoutineAlter->debug);
  success(*compile(ora, "ALTER PROCEDURE p_job NONEDITIONABLE;", version));
  for (const auto *sql : {"ALTER FUNCTION fn COMPILE PLSQL_OPTIMIZE_LEVEL=4;",
                          "ALTER FUNCTION fn COMPILE PLSQL_CODE_TYPE='NATIVE';",
                          "ALTER FUNCTION fn COMPILE PLSQL_DEBUG=FALSE PLSQL_DEBUG=TRUE;"})
    CHECK(has(*compile(ora, sql, version), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(ora, "ALTER PACKAGE PK COMPILE BODY DEBUG;", version)->syntaxValid);

  MemoryCatalog catalog;
  catalog.routines.push_back({"database", "REPORTING", "F_SCORE", 1, 1});
  catalog.routines.push_back({"database", "REPORTING", "F_OTHER", 1, 1});
  catalog.tables.push_back({"database", "REPORTING", "AUDIT_LOG", {{"ID", ValueType::Decimal}}});
  const NameResolutionContext names{"database", "REPORTING", ora};
  ScriptContext context(ora, &catalog, names);
  const auto observe = [&](std::string sql) {
    const auto result = compile(ora, std::move(sql), version, &context, names);
    success(*result);
    CHECK(!context.observe(result->model, result->model.roots.front()));
  };
  observe("ALTER FUNCTION F_SCORE COMPILE PLSQL_OPTIMIZE_LEVEL=3 REUSE SETTINGS;");
  CHECK(context.findRoutines(names, {"F_SCORE"}, false).size() == 1);
  observe("ALTER FUNCTION F_SCORE COMPILE PLSQL_CCFLAGS='NEW_API:TRUE' REUSE SETTINGS;");
  CHECK(context.findRoutines(names, {"F_SCORE"}, false).empty());
  CHECK(!context.routineLookupComplete(names, {"F_SCORE"}, false));
  CHECK(context.findRoutines(names, {"F_OTHER"}, false).size() == 1);
  CHECK(context.findTable(names, {"AUDIT_LOG"}));
  const auto definition = compileRoutine(ora, "CREATE OR REPLACE FUNCTION F_SCORE RETURN NUMBER AS BEGIN RETURN 0; END;", version);
  CHECK(definition.ok() && !context.observe(definition));
  const auto replacement = context.findRoutines(names, {"F_SCORE"}, false);
  CHECK(replacement.size() == 1 && replacement.front().minArguments == 0);
  CHECK(checkSqlScript(ora, "INSERT INTO AUDIT_LOG VALUES(1); ALTER FUNCTION IF EXISTS F_SCORE COMPILE; "
      "SET TRANSACTION READ ONLY; SELECT ID FROM AUDIT_LOG;", version, &catalog, names).ok());
}

void oracleExistenceGuards() {
  constexpr auto oracle = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 19;
  current.oracleReleaseUpdate = 28;
  auto older = current;
  older.oracleReleaseUpdate = 27;
  FormatOptions formatting;
  formatting.language = current;
  for (const auto *sql : {
         "create table if not exists sample_table (id NUMBER);",
         "alter table if exists sample_table add (label VARCHAR2(20));",
         "create view if not exists sample_view as select 1 id from dual;",
         "create index if not exists sample_idx on sample_table (id);",
         "create sequence if not exists sample_seq start with 10;",
         "alter sequence if exists sample_seq increment by 10;",
         "drop table if exists sample_table purge;",
         "drop view if exists sample_view;",
         "drop function if exists sample_fn;",
         "drop procedure if exists sample_proc;"}) {
    const auto compiled = compile(oracle, sql, current);
    success(*compiled);
    CHECK(compiled->model.front().ddl->ifNotExists || compiled->model.front().ddl->ifExists);
    const auto prior = compile(oracle, sql, older);
    CHECK(has(*prior, DiagnosticCode::UnsupportedVersion));
    CHECK(prior->source.slice(prior->diagnostics.front().range) == "if");
    const auto emitted = generateSql(compiled->model, oracle);
    CHECK(emitted.ok());
    success(*compile(oracle, emitted.sql, current));
    const auto formatted = formatSql(oracle, sql, {}, formatting);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(oracle, formatted.sql, {}, formatting).sql == formatted.sql);
    success(*compile(oracle, formatted.sql, current));
  }
  auto compatibility = current;
  compatibility.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*compile(oracle, "CREATE TABLE IF NOT EXISTS small_t(id NUMBER)", compatibility),
            DiagnosticCode::UnsupportedSyntax));
  CHECK(!compile(oracle, "CREATE OR REPLACE VIEW IF NOT EXISTS v AS SELECT 1 id FROM dual", current)->ok());
  ConversionOptions conversion;
  conversion.language = current;
  conversion.targetLanguage = older;
  const auto rejected = convertSql(oracle, oracle, "CREATE TABLE IF NOT EXISTS sample_table (id NUMBER)", conversion);
  CHECK(!rejected.ok() && rejected.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  conversion.targetLanguage = current;
  CHECK(convertSql(oracle, oracle, "CREATE TABLE IF NOT EXISTS sample_table (id NUMBER)", conversion).ok());
}

void oracleFlashbackQueries() {
  constexpr auto dialect = Dialect::Oracle;
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "APP", "EVENTS", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
  LanguageOptions options;
  options.describeQueryOutput = true;
  const NameResolutionContext scope{"", "APP", dialect};
  const auto sql = "SELECT e.VERSIONS_XID, e.VERSIONS_STARTTIME, e.ID "
                   "FROM events AS OF SCN :snapshot VERSIONS BETWEEN SCN MINVALUE AND MAXVALUE e";
  const auto compiled = compile(dialect, sql, options, &catalog, scope);
  success(*compiled);
  const auto &q = compiled->model.front();
  const auto &table = q.tables.front();
  CHECK(table.oracleFlashback && table.oracleFlashback->asOf && table.oracleFlashback->versions);
  CHECK(table.oracleFlashback->versions->lower == 0 && table.oracleFlashback->versions->upper == 0);
  CHECK(q.expressions.at(table.oracleFlashback->asOf->value).kind == ExprKind::Parameter);
  CHECK(compiled->model.types.get(q.expressions.at(q.projections[0].expression).sqlType).length == 8);
  CHECK(compiled->model.types.get(q.expressions.at(q.projections[1].expression).sqlType).family == TypeFamily::Timestamp);
  CHECK(dumpAST(*compiled).find("\"oracleFlashback\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"versions\":{\"unit\":\"SCN\",\"lower\":0,\"upper\":0}") != std::string::npos);
  const auto printed = generateSql(compiled->model, dialect);
  CHECK(printed.ok());
  success(*compile(dialect, printed.sql, options, &catalog, scope));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto star = compile(dialect, "SELECT e.* FROM events VERSIONS BETWEEN SCN 10 AND 10 e",
                            options, &catalog, scope);
  success(*star);
  CHECK(star->queryOutput && star->queryOutput->columns.size() == 2);
  auto view = catalog.tables.front();
  view.name = "EVENT_VIEW";
  view.kind = ObjectKind::View;
  catalog.tables.push_back(std::move(view));
  auto temporary = catalog.tables.front();
  temporary.name = "EVENT_TEMP";
  temporary.sessionTemporary = true;
  catalog.tables.push_back(std::move(temporary));
  for (const auto *name : {"event_view", "event_temp"}) {
    const auto checked = compile(dialect, std::string("SELECT id FROM ") + name +
                                 " VERSIONS BETWEEN SCN 10 AND 20", {}, &catalog, scope);
    CHECK(has(*checked, DiagnosticCode::InvalidQueryShape));
  }
}

void mysqlJsonValue() {
  constexpr auto dialect = Dialect::MySQL;
  LanguageOptions options;
  options.mySqlVersion = parseMySqlVersion("8.4.11");
  const auto input = "SELECT JSON_VALUE('{}',N'$.code' RETURNING DECIMAL(8,2) "
                     "DEFAULT -1.25 ON EMPTY ERROR ON ERROR);";
  const auto parsed = compile(dialect, input, options);
  success(*parsed);
  const auto &value = projection(*parsed);
  const auto &type = parsed->model.types.get(value.sqlType);
  CHECK(value.mysqlOrEmpty().jsonValue->pathIntroducer == "N");
  CHECK(value.mysqlOrEmpty().jsonValue->onEmpty == JsonValueResponse::Default);
  CHECK(value.mysqlOrEmpty().jsonValue->onError == JsonValueResponse::Error);
  CHECK(value.argumentCount() == 2 && value.operands.size() == 3);
  CHECK(type.family == TypeFamily::Decimal && type.precision == 8 && type.scale == 2);
  CHECK(type.nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find(R"("returnType":)") != std::string::npos);
  CHECK(dumpModel(*parsed).find(R"("onEmpty":"default")") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("DEFAULT -1.25 ON EMPTY") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::MariaDB).ok());
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("N'$.code'") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);

  const auto defaults = compile(dialect, "SELECT JSON_VALUE('{}','$')", options);
  success(*defaults);
  const auto &text = defaults->model.types.get(projection(*defaults).sqlType);
  CHECK(text.family == TypeFamily::VarCharacter && text.length == 512 &&
        text.collation == std::vector<std::string>{"utf8mb4_0900_bin"});
  const auto bytes = compile(dialect, "SELECT JSON_VALUE('{}','$' RETURNING CHAR(12) CHARACTER SET binary)");
  success(*bytes);
  const auto &binary = bytes->model.types.get(projection(*bytes).sqlType);
  CHECK(binary.family == TypeFamily::VarBinary && binary.length == 12);
  for (const auto *invalid : {
          "SELECT JSON_VALUE('{}','$.missing' RETURNING DECIMAL(5) DEFAULT 1.01 ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING CHAR(1) DEFAULT 'abcd' ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING UNSIGNED DEFAULT '-1' ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING SIGNED DEFAULT 9223372036854775808 ON EMPTY)",
          "SELECT JSON_VALUE('{}','$.missing' RETURNING SIGNED DEFAULT 'bad' ON EMPTY)",
          "SELECT JSON_VALUE('{}','$[1to2]')",
          "SELECT JSON_VALUE('{}','$...')",
          "SELECT JSON_VALUE(3, '$')",
          "SELECT JSON_VALUE('{}',_binary'$.x')"})
    CHECK(has(*compile(dialect, invalid), DiagnosticCode::InvalidQueryShape));
  for (const auto *sql : {
           "SELECT JSON_VALUE('{}','$[last - 2 to last]')",
           "SELECT JSON_VALUE('{}','$' '.*')",
           "SELECT JSON_VALUE('{}','$.商品')",
           "SELECT JSON_VALUE('{}','$.x' DEFAULT x'31' ON EMPTY)",
           "SELECT JSON_VALUE('{}','$.x' DEFAULT DATE '2026-12-02' ON EMPTY)",
           "SELECT JSON_VALUE('{}','$' RETURNING UNSIGNED DEFAULT 18446744073709551615 ON EMPTY)"}) {
    const auto compilation = compile(dialect, sql);
    success(*compilation);
    const auto emitted = generateSql(compilation->model, dialect);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql));
  }
  options.mySqlVersion = parseMySqlVersion("8.0.20");
  CHECK(has(*compile(dialect, input, options), DiagnosticCode::UnsupportedVersion));
  options.mySqlVersion = parseMySqlVersion("8.0.21");
  CHECK(has(*compile(dialect, "SELECT JSON_VALUE('{}','$' RETURNING YEAR)", options), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, "SELECT JSON_VALUE('{}','$')", options));
  success(*compile(Dialect::MariaDB, "SELECT JSON_VALUE('{}',CONCAT('$','.id'))"));
  CHECK(!compile(Dialect::MariaDB, input)->syntaxValid);
}

void postgresJsonOperators() {
  constexpr auto pg = Dialect::PostgreSQL;
  const auto sql = "SELECT '{\"a\":1}'::json -> 'a', '{\"a\":1}'::jsonb#>'{a}', "
                   "'{\"a\":1}'::jsonb ->> 'a', '{\"a\":1}'::jsonb #>> ARRAY['a'], "
                   "'{\"a\":1}'::jsonb ? 'a', '{\"a\":1}'::jsonb ?| ARRAY['a','b'], "
                   "'{\"a\":1}'::jsonb ?& ARRAY['a'], '[1]'::jsonb @> '[1]', '[1]'::jsonb <@ '[1,2]', "
                   "'{}'::jsonb @? '$.a', '{}'::jsonb @@ '$.a == 1', '{}'::jsonb #- ARRAY['a'];";
  const auto parsed = compile(pg, sql);
  success(*parsed);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return parsed->model.types.get(projection(*parsed, index).sqlType);
  };
  CHECK(postgresNativeType(type(0), "json"));
  CHECK(postgresNativeType(type(1), "jsonb"));
  CHECK(type(2).flavor == "TEXT" && type(3).nullability == Nullability::Nullable);
  for (std::size_t i = 4; i < 11; ++i) CHECK(type(i).family == TypeFamily::Boolean);
  CHECK(type(10).nullability == Nullability::Nullable);
  CHECK(postgresNativeType(type(11), "jsonb"));
  for (const auto &token : parsed->tokens) CHECK(token.kind != TokenKind::Parameter);

  const auto formatted = formatSql(pg, sql, {});
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(pg, formatted.sql, {}).sql == formatted.sql);
  success(*compile(pg, formatted.sql));
  const auto sameDialect = convertSql(pg, pg, sql);
  CHECK(sameDialect.ok());
  success(*compile(pg, sameDialect.sql));
  CHECK(!convertSql(pg, Dialect::MySQL, "SELECT payload -> 'id' FROM events").ok());
  CHECK(!generateSql(parsed->model, Dialect::SQLite).ok());

  const auto chain = compile(pg, "SELECT '{}'::jsonb || '{}'::jsonb -> 'a' ->> -1");
  success(*chain);
  const auto &root = projection(*chain);
  const auto &expressions = chain->model.front().expressions;
  CHECK(root.value == "->>" && expressions.at(root.operands.front()).value == "->");
  CHECK(expressions.at(expressions.at(root.operands.front()).operands.front()).value == "CONCAT");
  const auto rightNested = compile(pg, "SELECT '{}'::jsonb || ('{}'::jsonb -> 'a')");
  success(*rightNested);
  GenerationOptions compact;
  compact.compactExpressions = true;
  const auto generated = generateSql(rightNested->model, pg, compact);
  CHECK(generated.ok());
  const auto roundTrip = compile(pg, generated.sql);
  success(*roundTrip);
  CHECK(projection(*roundTrip).value == "CONCAT");

  const auto overloaded = compile(pg,
      "SELECT ARRAY[1] @> ARRAY[1], numrange(1,2) @> 1::numeric, to_tsvector('a') @@ to_tsquery('a')");
  success(*overloaded);
  CHECK(overloaded->model.types.get(projection(*overloaded).sqlType).family == TypeFamily::Boolean);
  LanguageOptions old;
  old.postgresMajor = 11;
  success(*compile(pg, "SELECT to_tsvector('a') @@ to_tsquery('a')", old));
  CHECK(has(*compile(pg, "SELECT '{}'::jsonb @? '$'", old), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(pg, "SELECT '{}'::jsonb @@ '$.a == 1'", old), DiagnosticCode::UnsupportedVersion));
  success(*compile(pg, "SELECT '{}'::jsonb -> 1::smallint, '{}'::jsonb ?| ARRAY['a'::varchar]"));
  for (const auto *bad : {"SELECT '{}'::jsonb -> 1::bigint", "SELECT '{}'::json ? 'a'",
                          "SELECT '{}'::jsonb ? 1", "SELECT '{}'::jsonb #- ARRAY[1]",
                          "SELECT '{}'::jsonb @> '{}'::text", "SELECT '{}'::jsonb @? '$'::text"})
    CHECK(has(*compile(pg, bad), DiagnosticCode::InvalidQueryShape));

  const auto binds = compile(pg, "SELECT '{}'::jsonb -> $1, '{}'::jsonb ?| $2, '{}'::jsonb @? $3, '{}'::jsonb @> $4");
  success(*binds);
  const auto argument = [&](std::size_t index) -> const SqlType & {
    const auto &parameter = binds->model.front().expressions.at(projection(*binds, index).operands.back());
    CHECK(parameter.kind == ExprKind::Parameter);
    return binds->model.types.get(parameter.sqlType);
  };
  CHECK(argument(0).flavor == "TEXT");
  CHECK(argument(1).flavor == "TEXT" && argument(1).arrayDimensions == 1);
  CHECK(postgresNativeType(argument(2), "jsonpath") && postgresNativeType(argument(3), "jsonb"));
}

void postgresJsonTableSources() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions options;
  options.postgresMajor = 17;
  options.describeQueryOutput = true;
  const auto input = "SELECT jt.* FROM (VALUES ('{\"x\":[2],\"label\":\"ok\"}', 1)) d(doc, n) "
                     "LEFT JOIN LATERAL JSON_TABLE(d.doc, '$' AS root PASSING d.n AS threshold "
                     "COLUMNS(NESTED PATH '$.x[*]' COLUMNS(child FOR ORDINALITY, item integer PATH '$'), "
                     "parent FOR ORDINALITY, label text, yes integer EXISTS PATH '$.label' FALSE ON ERROR)) jt "
                     "ON jt.label IS NOT NULL";
  auto old = options;
  old.postgresMajor = 16;
  CHECK(has(*compile(pg, input, old), DiagnosticCode::UnsupportedVersion));
  const auto c = compile(pg, input, options);
  success(*c);
  const auto &q = c->model.front();
  const auto &table = q.tables.at(1);
  CHECK(table.postgresJsonTable && table.postgresJsonTable->columns.size() == 4);
  CHECK(table.postgresJsonTable->argumentTables == std::vector<std::size_t>{0});
  CHECK(q.expressions.at(table.postgresJsonTable->document).binding.has_value());
  CHECK(q.expressions.at(table.postgresJsonTable->passing.front().value).binding.has_value());
  CHECK(table.definition && table.definition->columns.size() == 5);
  CHECK(table.definition->columns[0].name == "parent" && table.definition->columns[0].sqlType->bits == 32);
  CHECK(table.definition->columns[3].name == "child" && table.definition->columns[3].sqlType->nullability == Nullability::Nullable);
  CHECK(dumpAST(*c).find("\"postgresJsonTable\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"pathName\":\"root\"") != std::string::npos);
  const auto emitted = generateSql(c->model, pg);
  CHECK(emitted.ok());
  success(*compile(pg, emitted.sql, options));
  CHECK(!generateSql(c->model, Dialect::MySQL).ok());
}

void postgresSqlJsonQuery() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions version;
  version.postgresMajor = 16;
  CHECK(has(*compile(pg, "SELECT JSON_EXISTS('{}', '$.n')", version), DiagnosticCode::UnsupportedVersion));
  version.postgresMajor = 17;
  const auto c = compile(pg,
      "SELECT JSON_QUERY(v.doc FORMAT JSON, v.path PASSING v.n AS n, 4 AS \"Other\" "
      "RETURNING text FORMAT JSON WITHOUT WRAPPER OMIT QUOTES ON SCALAR STRING "
      "DEFAULT '[1]' ON EMPTY DEFAULT '[2]' ON ERROR) "
      "FROM (VALUES ('{}', '$.n', 1)) v(doc, path, n)", version);
  success(*c);
  const auto &call = projection(*c);
  CHECK(call.postgresOrEmpty().json);
  CHECK(call.postgresOrEmpty().json->function == PostgresJsonFunction::Query);
  CHECK(call.postgresOrEmpty().json->quotes == PostgresJsonQuotes::Omit);
  CHECK(call.postgresOrEmpty().json->passing.size() == 2);
  CHECK(call.postgresOrEmpty().json->passing[0].name == "n");
  CHECK(call.postgresOrEmpty().json->passing[1].name == "Other");
  CHECK(call.operands.size() == 6 && call.argumentCount() == 2);
  CHECK(call.type == ValueType::String);
  CHECK(dumpAST(*c).find("\"postgresJson\":{\"function\":\"JSON_QUERY\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"passing\":[{\"name\":\"n\"") != std::string::npos);
  const auto generated = generateSql(c->model, pg);
  CHECK(generated.ok());
  success(*compile(pg, generated.sql, version));
  CHECK(!generateSql(c->model, Dialect::MySQL).ok());
  const auto testType = [&](const std::string &sql) {
    const auto typed = compile(pg, sql, version);
    success(*typed);
    return typed->model.types.get(projection(*typed).sqlType);
  };
  CHECK(testType("SELECT JSON_EXISTS('{}', '$')").family == TypeFamily::Boolean);
  CHECK(testType("SELECT JSON_VALUE('{}', '$')").family == TypeFamily::String);
  CHECK(testType("SELECT JSON_QUERY('{}', '$')").opaqueName == std::vector<std::string>{"jsonb"});
  CHECK(testType("SELECT JSON_VALUE('{}', '$' RETURNING decimal(8,2))").precision == 8);
  CHECK(testType("SELECT JSON_VALUE('{}', '$' RETURNING integer[])").arrayDimensions == 1);
  const auto missing = compile(pg, "SELECT JSON_EXISTS('{}', '$' PASSING v.missing AS n) "
                                   "FROM (VALUES (1)) v(n)");
  CHECK(has(*missing, DiagnosticCode::UnknownColumn));
}

void postgresJsonPredicates() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions version;
  version.postgresMajor = 16;
  const auto c = compile(pg, "SELECT '{\"x\":1,\"x\":2}' IS NOT JSON OBJECT WITH UNIQUE KEYS", version);
  success(*c);
  const auto &predicate = projection(*c);
  CHECK(predicate.kind == ExprKind::PostgresJsonPredicate && predicate.postgresOrEmpty().jsonPredicate);
  CHECK(predicate.postgresOrEmpty().jsonPredicate->kind == PostgresJsonPredicateKind::Object);
  CHECK(predicate.postgresOrEmpty().jsonPredicate->keys == PostgresJsonKeys::WithUnique);
  CHECK(predicate.postgresOrEmpty().jsonPredicate->negated);
  CHECK(dumpAST(*c).find("\"postgresJsonPredicate\":{\"kind\":\"OBJECT\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"keys\":\"withUnique\"") != std::string::npos);
  CHECK(c->model.types.get(predicate.sqlType).family == TypeFamily::Boolean);
  const auto nullable = compile(pg, "SELECT NULL IS NOT JSON", version);
  success(*nullable);
  CHECK(nullable->model.types.get(projection(*nullable).sqlType).nullability == Nullability::Nullable);
  const auto generated = generateSql(c->model, pg);
  CHECK(generated.ok());
  success(*compile(pg, generated.sql, version));
  CHECK(!generateSql(c->model, Dialect::Oracle).ok());
  version.postgresMajor = 15;
  CHECK(has(*compile(pg, "SELECT '[]' IS JSON ARRAY", version), DiagnosticCode::UnsupportedVersion));
}

void mySqlValuesRowAndRecursiveLimit() {
  constexpr auto mysql = Dialect::MySQL;
  const std::string insert = "INSERT INTO events VALUES ROW(1, DEFAULT), ROW(2, 'done')";
  const auto rows = compile(mysql, insert);
  success(*rows);
  CHECK(rows->model.front().insertSource == InsertSource::Values);
  CHECK(rows->model.front().rows.size() == 2);
  const auto normalized = generateSql(rows->model, mysql);
  CHECK(normalized.ok());
  success(*compile(mysql, normalized.sql));
  const auto query = compile(mysql, "INSERT INTO events VALUES ROW(1, 'x') LIMIT 1");
  success(*query);
  CHECK(query->model.front().insertSource == InsertSource::Query);

  const std::string recursive = "WITH RECURSIVE r(n) AS "
      "(SELECT 1 UNION ALL SELECT n + 1 FROM r LIMIT 3 OFFSET 1) SELECT n FROM r";
  for (const auto dialect : {mysql, Dialect::TiDB}) {
    const auto compiled = compile(dialect, recursive);
    success(*compiled);
    const auto &body = compiled->model.at(compiled->model.front().ctes.front().query - 1);
    CHECK(body.setOperation && body.setOperation->recursive && body.limit && body.offset);
    const auto emitted = generateSql(compiled->model, dialect);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql));
    CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  }
  LanguageOptions old;
  old.mySqlVersion = MySqlVersion{8, 0, 18};
  CHECK(has(*compile(mysql, insert, old), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(mysql, recursive, old), DiagnosticCode::UnsupportedVersion));
  const auto locked = compile(mysql, "(SELECT id FROM jobs) UNION ALL (SELECT id FROM claims) "
      "LIMIT 1 FOR UPDATE OF claims");
  success(*locked);
  const auto &set = locked->model.front();
  CHECK(set.setOperation && set.rowLocks.empty() && set.limit);
  CHECK(locked->model.at(set.setOperation->left - 1).rowLocks.empty());
  CHECK(locked->model.at(set.setOperation->right - 1).rowLocks.size() == 1);
  const auto lockedSql = generateSql(locked->model, mysql);
  CHECK(lockedSql.ok());
  success(*compile(mysql, lockedSql.sql));

}

void mySqlLiteralsAndJsonPaths() {
  constexpr auto my = Dialect::MySQL;
  for (const auto dialect : {my, Dialect::MariaDB, Dialect::TiDB}) {
    const auto bits = compile(dialect, "SELECT b'101', 0xF, X''");
    success(*bits);
    const auto &bitType = bits->model.types.get(projection(*bits).sqlType);
    CHECK(bitType.family == TypeFamily::VarBinary && bitType.length == 1);
    CHECK(bitType.characterSet == std::vector<std::string>{"binary"});
    const auto tagged = compile(dialect, "SELECT _utf8mb4 'a' 'b', _latin1 0x41, N'xyz'");
    success(*tagged);
    CHECK(projection(*tagged).value == (dialect == Dialect::TiDB ? "a" : "ab"));
    CHECK(projection(*tagged).mysqlOrEmpty().literalIntroducer == "_utf8mb4");
    CHECK(tagged->model.types.get(projection(*tagged).sqlType).characterSet == std::vector<std::string>{"utf8mb4"});
    CHECK(dumpModel(*tagged).find("\"mySqlLiteralIntroducer\":\"_latin1\"") != std::string::npos);
    CHECK(!generateSql(tagged->model, Dialect::PostgreSQL).ok());
    auto formatted = formatSql(dialect, "select N'xyz', _binary'x', x'4a';");
    CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("N'xyz'") != std::string::npos);
    CHECK(generateSql(tagged->model, dialect).ok());
  }
  for (const auto dialect : {my, Dialect::TiDB}) {
    const auto c = compile(dialect, "SELECT d.payload->'$.a' AS j, d.payload->>'$.n' AS s "
                                    "FROM (SELECT '{\"a\":1}' AS payload) d");
    success(*c);
    CHECK(projection(*c).kind == ExprKind::Binary && projection(*c).value == "->");
    CHECK(c->model.types.get(projection(*c).sqlType).opaqueName == std::vector<std::string>{"json"});
    CHECK(!generateSql(c->model, Dialect::PostgreSQL).ok());
    const auto generated = generateSql(c->model, dialect);
    CHECK(generated.ok());
    success(*compile(dialect, generated.sql));
    CHECK(has(*compile(dialect, "SELECT j->'$.a' FROM (SELECT 1 AS j) d"), DiagnosticCode::InvalidQueryShape));
    CHECK(has(*compile(dialect, "SELECT j->>'$.' FROM (SELECT '{}' AS j) d"), DiagnosticCode::InvalidQueryShape));
    CHECK(!compile(dialect, "SELECT '{}'->'$.a'")->syntaxValid);
    CHECK(!compile(dialect, "SELECT (j)->'$.a' FROM (SELECT '{}' AS j) d")->syntaxValid);
  }
  LanguageOptions old;
  old.mySqlVersion = parseMySqlVersion("5.7.8");
  CHECK(has(*compile(my, "SELECT j->'$.a' FROM (SELECT '{}' AS j) d", old), DiagnosticCode::UnsupportedVersion));
  old.mySqlVersion = parseMySqlVersion("5.7.12");
  success(*compile(my, "SELECT j->'$.a' FROM (SELECT '{}' AS j) d", old));
  CHECK(has(*compile(my, "SELECT j->>'$.a' FROM (SELECT '{}' AS j) d", old), DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(Dialect::MariaDB, "SELECT j->'$.a' FROM (SELECT '{}' AS j) d")->syntaxValid);
}

void mysqlJsonMembership() {
  constexpr auto mysql = Dialect::MySQL, tidb = Dialect::TiDB;
  CHECK(parseMySqlVersion("8.0.16-commercial")->patch == 16);
  CHECK(!parseMySqlVersion("8.0")->patch);
  CHECK(!parseMySqlVersion("8..3") && !parseMySqlVersion("8.0.11.2"));
  LanguageOptions oldMysql;
  oldMysql.mySqlVersion = parseMySqlVersion("8.0.16");
  CHECK(has(*compile(mysql, "SELECT 1 MEMBER OF ('[1]')", oldMysql), DiagnosticCode::UnsupportedVersion));
  oldMysql.mySqlVersion = parseMySqlVersion("8.0.17");
  success(*compile(mysql, "SELECT 1 MEMBER OF ('[1]')", oldMysql));
  for (const auto dialect : {mysql, tidb}) {
    for (const auto *sql : {
           "SELECT 2 = 1 MEMBER OF (JSON_ARRAY(1));",
           "SELECT NOT 1 MEMBER OF ('[1]') AND 1;",
           "SELECT (1 MEMBER OF ('[1]')) + 1;",
           "SELECT 1+1 MEMBER OF (JSON_ARRAY(2));",
           "SELECT 1 MEMBER OF ((SELECT JSON_ARRAY(1)));",
           "SELECT JSON_ARRAY(1,2) MEMBER OF (JSON_ARRAY(JSON_ARRAY(1,2)));",
           "SELECT 1 MEMBER OF ('[1]') IS TRUE;"}) {
      const auto parsed = compile(dialect, sql);
      success(*parsed);
      const auto generated = generateSql(parsed->model, dialect);
      CHECK(generated.ok());
      success(*compile(dialect, generated.sql));
      const auto formatted = formatSql(dialect, sql);
      CHECK(formatted.ok() && formatted.syntaxSupported);
      success(*compile(dialect, formatted.sql));
      CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
    }
    for (const auto *sql : {
           "SELECT 1 MEMBER OF (1 + 2)",
           "SELECT 1 MEMBER OF ('[1]') + 1",
           "SELECT 1 MEMBER OF ('[1]') IN (1)",
           "SELECT 1 MEMBER OF (SELECT JSON_ARRAY(1))",
           "SELECT 1 NOT MEMBER OF ('[1]')"})
      CHECK(!compile(dialect, sql)->syntaxValid);
    for (const auto *sql : {"SELECT 1 MEMBER OF (2)", "SELECT 1 MEMBER OF ((1,2))"})
      CHECK(has(*compile(dialect, sql), DiagnosticCode::InvalidQueryShape));
  }
  success(*compile(mysql, "SELECT 1 MEMBER ('[1]'), 1 MEMBER OF (NULL)"));
  CHECK(!compile(tidb, "SELECT 1 MEMBER ('[1]')")->syntaxValid);
  CHECK(has(*compile(tidb, "SELECT 1 MEMBER OF (NULL)"), DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::MariaDB, "SELECT 1 MEMBER OF ('[1]')")->syntaxValid);
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "app", "events", {{"id", ValueType::Integer}}});
  const auto withCatalog = compile(mysql, "SELECT id MEMBER OF (JSON_ARRAY(id)) FROM events",
                                   {}, &catalog, {"app", "app", mysql});
  success(*withCatalog);
  const auto &document = withCatalog->model.front().expressions.at(projection(*withCatalog).operands.back());
  CHECK(withCatalog->model.types.get(document.sqlType).opaqueName == std::vector<std::string>{"json"});
  const auto model = compile(mysql, "SELECT 2 = 1 MEMBER OF ('[1]')");
  success(*model);
  const auto &statement = model->model.front();
  const auto &comparison = projection(*model);
  const auto &predicate = statement.expressions.at(comparison.operands.back());
  CHECK(comparison.value == "=" && predicate.value == "MEMBER OF");
  CHECK(model->model.types.get(predicate.sqlType).family == TypeFamily::Boolean);
  CHECK(!generateSql(model->model, tidb).ok());
  CHECK(!generateSql(model->model, Dialect::PostgreSQL).ok());
}

void mysqlLockingReads() {
  const auto dialect = Dialect::MySQL;
  auto c = compile(dialect,
      "select o.id from orders o join items i on i.id=o.id "
      "order by o.id limit 1 for update of o skip locked for share of i nowait;");
  success(*c);
  const auto &locks = c->model.front().rowLocks;
  CHECK(locks.size() == 2);
  CHECK(locks[0].strength == RowLockStrength::Update);
  CHECK(locks[0].wait == RowLockWait::SkipLocked);
  CHECK(locks[0].targets.front().front() == "o");
  CHECK(locks[1].strength == RowLockStrength::Share);
  CHECK(locks[1].wait == RowLockWait::NoWait);
  CHECK(dumpAST(*c).find("\"rowLocks\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"rowLocks\"") != std::string::npos);
  const auto generated = generateSql(c->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(c->model, Dialect::SQLite).ok());
  const auto formatted = formatSql(dialect, c->source.text());
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("FOR UPDATE OF o SKIP LOCKED") != std::string::npos);
  success(*compile(dialect, formatted.sql));

  const auto set = compile(dialect,
      "(SELECT id FROM orders FOR UPDATE) UNION ALL (SELECT id FROM items LOCK IN SHARE MODE);");
  success(*set);
  const auto setSql = generateSql(set->model, dialect);
  CHECK(setSql.ok());
  success(*compile(dialect, setSql.sql));
}

void postgresLockingReads() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto parsed = compile(dialect,
      "select i.id from invoice i join customers c on c.id = i.customer_id "
      "order by i.id for no key update of i skip locked for key share of c nowait limit 5;");
  success(*parsed);
  const auto &locks = parsed->model.front().rowLocks;
  CHECK(locks.size() == 2);
  CHECK(locks[0].strength == RowLockStrength::NoKeyUpdate);
  CHECK(locks[0].targets == std::vector<std::vector<std::string>>{{"i"}});
  CHECK(locks[1].strength == RowLockStrength::KeyShare);
  CHECK(locks[1].wait == RowLockWait::NoWait);
  CHECK(dumpAST(*parsed).find("NO KEY UPDATE") != std::string::npos);
  CHECK(dumpModel(*parsed).find("KEY SHARE") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("FOR NO KEY UPDATE") != std::string::npos);
  const auto roundTrip = compile(dialect, generated.sql);
  success(*roundTrip);
  CHECK(roundTrip->model.front().rowLocks.size() == locks.size());
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("\nFOR NO KEY UPDATE OF i SKIP LOCKED") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}

void oraclePaginationExpressions() {
  constexpr auto dialect = Dialect::Oracle;
  const auto input = "WITH bounds AS (SELECT 25 AS n FROM DUAL) "
      "SELECT 1 FROM DUAL ORDER BY 1 OFFSET ABS(-1) ROWS "
      "FETCH NEXT (SELECT n FROM bounds) PERCENT ROWS WITH TIES;";
  const auto parsed = compile(dialect, input);
  success(*parsed);
  const auto &root = parsed->model.at(parsed->model.roots.front() - 1);
  CHECK(parsed->statements.front().limit.unit == RowLimitUnit::Percent);
  CHECK(root.limitUnit == RowLimitUnit::Percent && root.limitWithTies);
  CHECK(root.expressions.at(root.limit).kind == ExprKind::Subquery);
  CHECK(root.expressions.at(root.offset).kind == ExprKind::Call);
  CHECK(dumpAST(*parsed).find(R"("unit":"percent")") != std::string::npos);
  CHECK(dumpModel(*parsed).find(R"("limitUnit":"percent")") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("PERCENT ROWS WITH TIES") != std::string::npos);
  const auto replayed = compile(dialect, generated.sql);
  success(*replayed);
  CHECK(replayed->model.at(replayed->model.roots.front() - 1).limitUnit == RowLimitUnit::Percent);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  const auto set = compile(dialect, "SELECT 1 FROM DUAL UNION ALL SELECT 2 FROM DUAL FETCH FIRST 25 PERCENT ROWS ONLY");
  success(*set);
  CHECK(set->model.at(set->model.roots.front() - 1).limitUnit == RowLimitUnit::Percent);
  LanguageOptions eleven;
  eleven.oracleMajor = 11;
  CHECK(has(*compile(dialect, input, eleven), DiagnosticCode::UnsupportedVersion));
  LanguageOptions nineteen;
  nineteen.oracleMajor = 19;
  CHECK(has(*compile(dialect, "SELECT 1 FROM DUAL FETCH FIRST (1=1) ROWS ONLY", nineteen),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(dialect, "SELECT 1 FROM DUAL FETCH FIRST DATE '2026-01-01' ROWS ONLY"),
            DiagnosticCode::InvalidQueryShape));
}

void oracleLockingReads() {
  constexpr auto dialect = Dialect::Oracle;
  const auto parsed = compile(dialect, "select j.id from jobs j for update of j.owner_id wait 0;");
  success(*parsed);
  const auto &lock = parsed->model.front().rowLocks.at(0);
  CHECK(lock.waitSeconds == "0");
  CHECK(lock.targets.size() == 1 && lock.targets.front().front() == "J");
  CHECK(dumpAST(*parsed).find("\"waitSeconds\":\"0\"") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("WAIT 0") != std::string::npos);
  const auto roundTrip = compile(dialect, generated.sql);
  success(*roundTrip);
  CHECK(roundTrip->model.front().rowLocks.at(0).targets == lock.targets);
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("\nFOR UPDATE OF j.owner_id WAIT 0") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  const std::string explicitWait = "select j.id from jobs j for update of j.owner_id wait 3 milliseconds;";
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  const auto timed = compile(dialect, explicitWait, current);
  success(*timed);
  const auto &duration = timed->model.front().rowLocks.front().explicitWait;
  CHECK(duration && duration->interval == "3" && duration->unit == RowLockWaitUnit::Milliseconds);
  CHECK(dumpAST(*timed).find(R"("waitUnit":"MILLISECONDS")") != std::string::npos);
  CHECK(dumpModel(*timed).find(R"("waitInterval":"3")") != std::string::npos);
  const auto timedSql = generateSql(timed->model, dialect);
  CHECK(timedSql.ok() && timedSql.sql.find("WAIT 3 MILLISECONDS") != std::string::npos);
  success(*compile(dialect, timedSql.sql, current));
  CHECK(!generateSql(timed->model, Dialect::PostgreSQL).ok());
  const auto styled = formatSql(dialect, explicitWait);
  CHECK(styled.ok() && styled.syntaxSupported && styled.sql.find("WAIT 3 MILLISECONDS") != std::string::npos);
  CHECK(formatSql(dialect, styled.sql).sql == styled.sql);

  const std::string indefinite = "SELECT id FROM jobs FOR UPDATE WAIT FOREVER;";
  const auto forever = compile(dialect, indefinite, current);
  success(*forever);
  CHECK(forever->model.front().rowLocks.front().wait == RowLockWait::Forever);
  const auto foreverSql = generateSql(forever->model, dialect);
  CHECK(foreverSql.ok() && foreverSql.sql.find("WAIT FOREVER") != std::string::npos);
  auto previous = current;
  previous.oracleReleaseUpdate = 9;
  CHECK(has(*compile(dialect, explicitWait, previous), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(dialect, indefinite, previous), DiagnosticCode::UnsupportedVersion));
  success(*compile(dialect, parsed->source.text(), previous));
}

void mysqlCompatibleLockingReads() {
  const std::vector<std::pair<Dialect, std::string>> cases{
      {Dialect::MariaDB, "SELECT id FROM jobs UNION SELECT id FROM old_jobs LOCK IN SHARE MODE WAIT 1.9;"},
      {Dialect::TiDB, "SELECT id FROM jobs FOR UPDATE OF jobs WAIT 10;"},
      {Dialect::OceanBase, "SELECT id FROM jobs FOR UPDATE WAIT 0.125;"}};
  for (const auto &[dialect, sql] : cases) {
    const auto parsed = compile(dialect, sql);
    success(*parsed);
    const auto &locks = parsed->model.queries.at(parsed->model.roots.front() - 1).rowLocks;
    CHECK(locks.size() == 1 && locks.front().waitSeconds);
    const auto generated = generateSql(parsed->model, dialect);
    CHECK(generated.ok());
    CHECK(generated.sql.find("WAIT " + *locks.front().waitSeconds) != std::string::npos);
    success(*compile(dialect, generated.sql));
    CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok());
    success(*compile(dialect, formatted.sql));
  }
}

void postgresDistinctOn() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto c = compile(dialect,
      "select distinct on (account_id, 2) id, status as current_status "
      "from jobs order by current_status, account_id, updated_at desc;");
  success(*c);
  const auto &q = c->model.front();
  CHECK(q.distinct && q.distinctOn.size() == 2);
  CHECK(q.expressions.at(q.distinctOn.at(1)).outputColumn == std::size_t{1});
  CHECK(dumpAST(*c).find("\"distinctOn\":[") != std::string::npos);
  CHECK(dumpModel(*c).find("\"distinctOn\":[") != std::string::npos);
  const auto generated = generateSql(c->model, dialect);
  CHECK(generated.ok() && generated.sql.find("DISTINCT ON (") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(c->model, Dialect::Oracle).ok());
  const auto formatted = formatSql(dialect, c->source.text());
  CHECK(formatted.ok() && formatted.sql.find("DISTINCT ON (") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}

void oracleHierarchyQueries() {
  constexpr auto dialect = Dialect::Oracle;
  const auto parsed = compile(dialect,
      "select level, connect_by_root id, connect_by_iscycle, prior id, sys_connect_by_path(label, '/') "
      "from nodes connect by nocycle prior id = parent_id start with id = 1 order siblings by id;");
  success(*parsed);
  const auto &q = parsed->model.front();
  CHECK(q.hierarchy && q.hierarchy->startWith && q.hierarchy->connectBy && q.hierarchy->noCycle);
  CHECK(q.hierarchy->connectByRange.begin < q.hierarchy->startWithRange.begin);
  const auto &level = q.expressions.at(q.projections.at(0).expression);
  CHECK(level.kind == ExprKind::HierarchyValue);
  CHECK(parsed->model.types.get(level.sqlType).family == TypeFamily::Decimal);
  const auto &parent = q.expressions.at(q.projections.at(3).expression);
  CHECK(parsed->model.types.get(parent.sqlType).nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"hierarchy\":{") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"orderSiblings\":true") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok());
  CHECK(generated.sql.find("CONNECT BY NOCYCLE") < generated.sql.find("START WITH"));
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok() && formatted.sql.find("\nORDER SIBLINGS BY") != std::string::npos);
  success(*compile(dialect, formatted.sql));
}

void postgresIdentityOverridesAndInference() {
  constexpr auto dialect = Dialect::PostgreSQL;
  const auto parsed = compile(dialect,
      "insert into t (id, email) overriding user value values (99,'a') "
      "on conflict ((t.email) collate pg_catalog.\"C\" pg_catalog.text_ops (scale = -1, mode = 'fast')) "
      "do nothing returning id;");
  success(*parsed);
  const auto &query = parsed->model.front();
  CHECK(query.identityOverride == IdentityOverride::User);
  const auto &target = query.conflicts.at(0).targets.at(0);
  CHECK(target.parenthesized && target.collation == (std::vector<std::string>{"pg_catalog", "C"}));
  CHECK(target.operatorClass == (std::vector<std::string>{"pg_catalog", "text_ops"}));
  CHECK(target.operatorClassOptions.at(0).argument.value == "-1");
  CHECK(target.operatorClassOptions.at(1).argument.kind == TokenKind::String);
  CHECK(dumpAST(*parsed).find("\"identityOverride\":\"user\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"operatorClassOptions\":[") != std::string::npos);
  const auto generated = generateSql(parsed->model, dialect);
  CHECK(generated.ok() && generated.sql.find("OVERRIDING USER VALUE") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto formatted = formatSql(dialect, parsed->source.text());
  CHECK(formatted.ok());
  success(*compile(dialect, formatted.sql));
}

void mysqlVersionedPartitionComments() {
  constexpr auto dialect = Dialect::MySQL;
  const std::string payload = "/*!50100 PARTITION BY RANGE (id)\n"
      "(PARTITION archived VALUES LESS THAN (10) COMMENT='历史;区间', "
      "PARTITION recent VALUES LESS THAN MAXVALUE) */";
  const std::string sql = "CREATE TABLE sales (id INT) ENGINE=InnoDB\n" + payload + ";\nSELECT 1;";
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find(payload) != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  for (const auto &source : {sql, formatted.sql}) {
    const auto parsed = compile(dialect, source);
    success(*parsed);
    CHECK(parsed->model.roots.size() == 2);
    const auto &ddl = parsed->model.front().ddl;
    CHECK(ddl && ddl->partition && ddl->partition->method == PartitionMethod::Range);
    const auto &parts = ddl->partition->definitions;
    CHECK(parts.size() == 2 && parts.front().comment == std::optional<std::string>{"历史;区间"});
    CHECK(parts.front().origin.begin == source.find("PARTITION archived"));
    CHECK(parts.back().origin.end == source.find(") */"));
    CHECK(parsed->model.at(1).origin.begin == source.find("SELECT 1"));
  }
  const auto inert = compile(dialect, "CREATE TABLE sales (id INT) /* PARTITION BY HASH(id) PARTITIONS 4 */");
  success(*inert);
  CHECK(!inert->model.front().ddl->partition);
  LanguageOptions limited;
  limited.limits.tokens = 10;
  CHECK(has(*compile(dialect, sql, limited), DiagnosticCode::ResourceLimit));
  CHECK(!compile(Dialect::MariaDB, sql)->syntaxValid);
  CHECK(!compile(Dialect::TiDB, sql)->syntaxValid);
  CHECK(!compile(dialect, "SELECT /*!50100 1+1 */")->syntaxValid);
}
