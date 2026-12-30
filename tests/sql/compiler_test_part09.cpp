#include "compiler_test_common.hpp"
#include <cstdint>

void operatorCatalogAndRoutineFacts() {
  using RK=RoutineKind;using FV=FunctionVolatility;
  CHECK(builtinOperator(Dialect::PostgreSQL,{"pg_catalog","sum"},{},1)->kind==RK::Aggregate);
  CHECK(!builtinOperator(Dialect::PostgreSQL,{"pg_catalog","SUM"},{false,true},1));
  CHECK(!builtinOperator(Dialect::PostgreSQL,{"pg_catalog","coalesce"},{},2));
  CHECK(!builtinOperator(Dialect::SQLite,{"date_add"},{},2));
  CHECK(has(*compile(Dialect::PostgreSQL,"SELECT lower(1,2);"),DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compile(Dialect::MySQL,"SELECT replace('a','b');"),DiagnosticCode::RoutineArgumentCount));
  CHECK(!builtinOperator(Dialect::PostgreSQL,{"app","sum"},{},1));
  CHECK(builtinOperator(Dialect::SQLite,{"max"},{},2)->kind==RK::Scalar);
  CHECK(builtinOperator(Dialect::SQLite,{"max"},{},1)->kind==RK::Aggregate);
  CHECK(projection(*compile(Dialect::SQLServer,"SELECT AVG(1); ")).type==ValueType::Integer);
  CHECK(projection(*compile(Dialect::PostgreSQL,"SELECT AVG(1); ")).type==ValueType::Decimal);
  MemoryCatalog catalog;TableDefinition table;table.name="t";table.columns={{"x",ValueType::Integer}};
  catalog.tables.push_back(table);
  RoutineDefinition f;f.name="own_total";f.minArguments=f.maxArguments=1;f.resultType=ValueType::Integer;
  f.kind=RK::Aggregate;f.volatility=FV::Immutable;catalog.routines.push_back(f);
  auto c=compile(Dialect::PostgreSQL,"SELECT own_total(x) FROM t;",{},&catalog);success(*c);
  CHECK(projection(*c).routineResolved);CHECK(projection(*c).routineKind==RK::Aggregate);
  CHECK(projection(*c).routineVolatility==FV::Immutable);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x,own_total(x) FROM t;",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT x FROM t WHERE own_total(x)>1;",{},&catalog)->ok());
  CHECK(!compile(Dialect::PostgreSQL,"SELECT own_total(own_total(x)) FROM t;",{},&catalog)->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT own_total(x) OVER() FROM t;",{},&catalog));
  f.name="own_window";f.kind=RK::Window;catalog.routines.push_back(f);
  CHECK(!compile(Dialect::PostgreSQL,"SELECT own_window(x) FROM t;",{},&catalog)->ok());
  success(*compile(Dialect::PostgreSQL,"SELECT own_window(x) OVER() FROM t;",{},&catalog));
  f.name="own_total";f.kind=RK::Scalar;f.volatility=FV::Volatile;catalog.routines.push_back(f);
  c=compile(Dialect::PostgreSQL,"SELECT own_total(x) FROM t;",{},&catalog);success(*c);
  CHECK(projection(*c).routineKind==RK::Unknown);CHECK(projection(*c).routineVolatility==FV::Volatile);
  f.name="own_scalar";f.kind=RK::Scalar;catalog.routines.push_back(f);
  c=compile(Dialect::PostgreSQL,"SELECT own_scalar(x) FROM t;",{},&catalog);success(*c);
  CHECK(dumpModel(*c).find("volatile")!=std::string::npos);
}

void outputAliasScopes() {
  for(auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLite}) {
    MemoryCatalog catalog; TableDefinition table;
    table.name="t"; table.columns={{"x",ValueType::Integer},{"g",ValueType::Integer}};
    catalog.tables.push_back(table);
    auto c=compile(dialect,"SELECT x+1 AS z FROM t GROUP BY z ORDER BY z;",{},&catalog);
    success(*c);
    const auto &q=c->model[0];
    CHECK(q.expressions.at(q.groupBy[0]).outputColumn==0);
    CHECK(q.expressions.at(q.orderBy[0].expression).outputColumn==0);
    c=compile(dialect,"SELECT x AS g FROM t GROUP BY g ORDER BY g;",{},&catalog);
    success(*c);
    const auto &collision=c->model[0];
    CHECK(!collision.expressions.at(collision.groupBy[0]).outputColumn);
    CHECK(collision.expressions.at(collision.groupBy[0]).binding.has_value());
    CHECK(collision.expressions.at(collision.orderBy[0].expression).outputColumn==0);
    CHECK(!compile(dialect,"SELECT SUM(x) AS z FROM t GROUP BY z;",{},&catalog)->ok());
    if(dialect==Dialect::MySQL || dialect==Dialect::SQLite) {
      success(*compile(dialect,"SELECT SUM(x) AS total FROM t HAVING total>1;",{},&catalog));
      CHECK(!compile(dialect,"SELECT ROW_NUMBER() OVER(ORDER BY x) AS rn FROM t HAVING rn>1;",{},&catalog)->ok());
    } else CHECK(has(*compile(dialect,"SELECT SUM(x) AS total FROM t HAVING total>1;",{},&catalog),DiagnosticCode::UnknownColumn));
  }
}

void sourceOutlineNavigatesNestedSql() {
  const std::string sql = u8"-- 数据 😀\n"
    "WITH recent AS (SELECT id FROM orders) "
    "SELECT r.id FROM recent r JOIN customers c ON r.id=c.id "
    "WHERE EXISTS (SELECT 1 FROM audit_log);\n"
    "CREATE TABLE owned (id INT, title VARCHAR(8), CONSTRAINT pk PRIMARY KEY(id));\n"
    "ALTER TABLE owned ADD COLUMN flag INT;\n"
    "DROP TABLE owned;";
  const auto outline = outlineSql(Dialect::PostgreSQL, sql);
  CHECK(!outline.partial && !outline.truncated && outline.roots.size() == 4);
  CHECK(outline.roots[0].range.begin == sql.find("WITH"));
  CHECK(outlineNode(outline.roots[0].children, "CTE recent"));
  CHECK(outlineNode(outline.roots[0].children, "JOIN customers"));
  CHECK(outlineNode(outline.roots[0].children, "SUBQUERY"));
  CHECK(outlineNode(outline.roots[1].children, "COLUMN title"));
  CHECK(outlineNode(outline.roots[1].children, "PRIMARY KEY pk"));
  CHECK(outlineNode(outline.roots[2].children, "ADD COLUMN flag"));
  CHECK(outline.roots.back().label == "DROP TABLE owned");
  CHECK(sql.substr(outline.roots.back().range.begin) == "DROP TABLE owned;");

  const std::string mysql =
      "DELIMITER $$\n"
      "CREATE PROCEDURE owned(IN p INT) BEGIN\n"
      "  DECLARE x INT DEFAULT 0;\n"
      "  DECLARE CONTINUE HANDLER FOR NOT FOUND SET x = 1;\n"
      "  IF p > 0 THEN SELECT '分号;' AS note; ELSE SET x = 2; END IF;\n"
      "END$$\nDELIMITER ;\nDROP TABLE owned;";
  const auto routine = outlineSql(Dialect::MySQL, mysql);
  CHECK(routine.roots.size() == 2 && !routine.truncated);
  CHECK(outlineNode(routine.roots[0].children, "HEADER"));
  CHECK(outlineNode(routine.roots[0].children, "PARAM p"));
  CHECK(outlineNode(routine.roots[0].children, "BODY"));
  CHECK(outlineNode(routine.roots[0].children, "DECLARE CONTINUE HANDLER"));
  CHECK(outlineNode(routine.roots[0].children, "IF p > 0"));
  auto *select = outlineNode(routine.roots[0].children, "SELECT '分号;'");
  CHECK(select && mysql.substr(select->range.begin, select->range.end - select->range.begin) ==
                     u8"SELECT '分号;' AS note;");
  CHECK(mysql.at(routine.roots[0].range.end) == '$');

  const std::string pg =
      "CREATE FUNCTION owned() RETURNS INT AS $runner$\n"
      "BEGIN RETURN 3; EXCEPTION WHEN OTHERS THEN RETURN 4; END;\n"
      "$runner$ LANGUAGE plpgsql;\nSELECT 2;";
  const auto function = outlineSql(Dialect::PostgreSQL, pg);
  CHECK(function.roots.size() == 2);
  auto *returned = outlineNode(function.roots[0].children, "RETURN 4");
  CHECK(returned && pg.substr(returned->range.begin, returned->range.end - returned->range.begin) == "RETURN 4;");
  CHECK(outlineNode(function.roots[0].children, "EXCEPTION"));
  CHECK(outlineNode(function.roots[0].children, "WHEN OTHERS"));

  const std::string oracle =
      "CREATE PACKAGE owned AS PROCEDURE save_value(p IN NUMBER); END owned;\n/\n"
      "CREATE OR REPLACE PACKAGE BODY owned AS\n"
      "  PROCEDURE save_value(p IN NUMBER) IS local_id NUMBER;\n"
      "  BEGIN IF p > 0 THEN local_id := p; ELSE NULL; END IF;\n"
      "  EXCEPTION WHEN OTHERS THEN NULL; END save_value;\n"
      "  FUNCTION get_value RETURN NUMBER IS BEGIN RETURN 1; END get_value;\n"
      "BEGIN NULL; END owned;\n/\nDROP PACKAGE BODY owned;";
  const auto package = outlineSql(Dialect::Oracle, oracle);
  CHECK(package.roots.size() == 3 && package.partial);
  CHECK(outlineNode(package.roots[0].children, "PARAM p"));
  CHECK(package.roots[1].label == "CREATE PACKAGE BODY owned");
  CHECK(outlineNode(package.roots[1].children, "PROCEDURE save_value"));
  CHECK(outlineNode(package.roots[1].children, "FUNCTION get_value"));
  CHECK(outlineNode(package.roots[1].children, "WHEN OTHERS"));
  CHECK(outlineNode(package.roots[1].children, "local_id := p"));
  CHECK(package.roots[2].label == "DROP PACKAGE BODY owned");
  CHECK(oracle.substr(package.roots[2].range.begin) == "DROP PACKAGE BODY owned;");

  const auto mariaPackage=outlineSql(Dialect::MariaDB,
      "CREATE DEFINER=\"fixture\"@\"localhost\" PACKAGE BODY `app`.`api` AS "
      "PROCEDURE run(p INT) AS BEGIN SELECT p; END run; END api;");
  CHECK(mariaPackage.roots.size()==1);
  CHECK(outlineNode(mariaPackage.roots[0].children,"PROCEDURE run"));
  const auto firebirdPackage=outlineSql(Dialect::Firebird,
      "CREATE PACKAGE BODY API AS BEGIN PROCEDURE run AS BEGIN END END");
  CHECK(firebirdPackage.roots.size()==1);
  CHECK(outlineNode(firebirdPackage.roots[0].children,"PROCEDURE run"));
  const auto gaussPackage=outlineSql(Dialect::PostgreSQL,
      "CREATE PACKAGE BODY api AS PROCEDURE run(p INT) AS BEGIN NULL; END run; BEGIN NULL; END api;");
  CHECK(gaussPackage.roots.size()==1);
  CHECK(outlineNode(gaussPackage.roots[0].children,"PROCEDURE run"));
  const std::string quotedPackageSql=
      "CREATE OR REPLACE NONEDITIONABLE PACKAGE BODY \"public\".\"API\" AS $quesail$\n"
      "PROCEDURE run(p INT) AS BEGIN NULL; END; BEGIN NULL; END;\n$quesail$;\nSELECT 2;";
  const auto quotedPackage=outlineSql(Dialect::PostgreSQL,quotedPackageSql);
  CHECK(quotedPackage.roots.size()==2);
  CHECK(quotedPackage.roots[0].label.find("PACKAGE BODY")!=std::string::npos);
  const auto* quotedMember=outlineNode(quotedPackage.roots[0].children,"PROCEDURE run");
  CHECK(quotedMember);
  CHECK(quotedPackageSql.substr(quotedMember->range.begin,quotedMember->range.end-quotedMember->range.begin).find("PROCEDURE run")==0);
  const auto qualifiedPackage=outlineSql(Dialect::Oracle,
      "CREATE OR REPLACE FORCE PACKAGE BODY APP.API AS PROCEDURE run(p INT) AS BEGIN NULL; END; BEGIN NULL; END APP.API;");
  CHECK(qualifiedPackage.roots.size()==1);
  CHECK(outlineNode(qualifiedPackage.roots[0].children,"PROCEDURE run"));

  const auto anonymous = outlineSql(Dialect::Oracle,
      "DECLARE value NUMBER := 2; BEGIN put_value(value); END;\n/\nSELECT 1 FROM DUAL;");
  CHECK(!anonymous.partial && anonymous.roots.size() == 2);
  CHECK(anonymous.roots[0].label == "PL/SQL block");
  CHECK(outlineNode(anonymous.roots[0].children, "put_value(value)"));
  CHECK(outlineNode(anonymous.roots[1].children, "FROM DUAL"));

  const auto trigger = outlineSql(Dialect::MySQL,
      "DELIMITER $$\nCREATE TRIGGER owned BEFORE INSERT ON src FOR EACH ROW "
      "BEGIN IF NEW.id > 10 THEN SET NEW.id = 10; END IF; END$$\nDELIMITER ;");
  CHECK(trigger.roots.size() == 1);
  CHECK(outlineNode(trigger.roots[0].children, "IF NEW.id"));
  CHECK(outlineNode(trigger.roots[0].children, "SET NEW.id"));
  const auto sqlite = outlineSql(Dialect::SQLite,
      "CREATE TRIGGER owned AFTER INSERT ON src BEGIN INSERT INTO log VALUES (NEW.id); END; SELECT 1;");
  CHECK(sqlite.roots.size() == 2 && !sqlite.partial);
  CHECK(outlineNode(sqlite.roots[0].children, "HEADER"));
  CHECK(outlineNode(sqlite.roots[0].children, "BODY"));
  CHECK(outlineNode(sqlite.roots[0].children, "INSERT INTO log"));
  const auto sqlServer = outlineSql(Dialect::SQLServer,
      "CREATE OR ALTER PROCEDURE dbo.owned AS BEGIN TRY SELECT 1; "
      "END TRY BEGIN CATCH THROW; END CATCH;\nGO\nDROP TABLE dbo.owned;");
  CHECK(sqlServer.roots.size() == 2);
  CHECK(outlineNode(sqlServer.roots[0].children, "TRY"));
  CHECK(outlineNode(sqlServer.roots[0].children, "CATCH"));
  CHECK(outlineNode(sqlServer.roots[0].children, "THROW;"));
  const auto bareSqlServer = outlineSql(Dialect::SQLServer,
      "CREATE PROC dbo.p AS SELECT 1; IF 1=1 SELECT 2 ELSE SELECT 3; "
      "SELECT 4;\nGO\nDROP TABLE dbo.items;");
  CHECK(bareSqlServer.roots.size() == 2);
  CHECK(outlineNode(bareSqlServer.roots[0].children, "SELECT 1"));
  const auto *tsqlIf = outlineNode(bareSqlServer.roots[0].children, "IF 1=1");
  CHECK(tsqlIf && outlineNode(tsqlIf->children, "SELECT 2"));
  CHECK(outlineNode(tsqlIf->children, "SELECT 3"));
  CHECK(outlineNode(bareSqlServer.roots[0].children, "SELECT 4"));
  const auto pgTrigger = outlineSql(Dialect::PostgreSQL,
      "CREATE TRIGGER owned AFTER INSERT ON src FOR EACH ROW EXECUTE FUNCTION notify_change();");
  CHECK(pgTrigger.roots.size() == 1);
  CHECK(outlineNode(pgTrigger.roots[0].children, "EXECUTE FUNCTION notify_change"));
  const auto incomplete = outlineSql(Dialect::PostgreSQL, "SELECT 1;\nSELECT (");
  CHECK(incomplete.roots.size() == 2 && incomplete.partial);
  LanguageOptions small;
  small.limits.nodes = 2;
  CHECK(outlineSql(Dialect::PostgreSQL, sql, small).truncated);
}

void sqlServerStatisticsDdl() {
  constexpr auto dialect = Dialect::SQLServer;
  const std::string input = "create statistics [active cards] on dbo.inventory (id, amount) "
      "where status IN (1, 2) and paid_at is not null with fullscan, auto_drop = on; "
      "drop statistics dbo.inventory.[active cards], warehouse..orders.old_stat;";
  const auto build = compile(dialect, input);
  success(*build);
  const auto &create = build->model.at(build->model.roots.front() - 1);
  const auto &drop = build->model.at(build->model.roots.back() - 1);
  CHECK(create.kind == StatementKind::SqlServerCreateStatistics && create.ext().sqlServerCreateStatistics);
  const auto &statistics = *create.ext().sqlServerCreateStatistics;
  CHECK(statistics.columns.size() == 2 && statistics.options.size() == 2);
  CHECK(create.expressions.at(statistics.filter).value == "AND");
  CHECK(drop.kind == StatementKind::SqlServerDropStatistics && drop.ext().sqlServerDropStatistics.size() == 2);
  CHECK(drop.ext().sqlServerDropStatistics.back().table[1].empty());
  const auto emitted = generateSql(build->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("[warehouse]..[orders].[old_stat]") != std::string::npos);
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(build->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, input);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("DROP STATISTICS") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
}

void sqlServerUpdateStatistics() {
  const std::string sql = "update statistics [warehouse]..[inventory] ([ix_items], [ix_status]) "
      "with resample on partitions (1, 3 to 5), norecompute, maxdop = 4;";
  const auto parsed = compile(Dialect::SQLServer, sql);
  success(*parsed);
  const auto &model = parsed->model.at(parsed->model.roots.front() - 1);
  CHECK(model.kind == StatementKind::SqlServerUpdateStatistics);
  CHECK(model.ext().sqlServerUpdateStatistics && model.ext().sqlServerUpdateStatistics->options.size() == 3);
  CHECK(model.ext().sqlServerUpdateStatistics->table.at(1).empty());
  const auto &ranges = std::get<SqlServerStatisticsPartitions>(model.ext().sqlServerUpdateStatistics->options.front().value);
  CHECK(ranges.size() == 2 && ranges.at(1).second == 5);
  const auto emitted = generateSql(parsed->model, Dialect::SQLServer);
  CHECK(emitted.ok() && emitted.sql.find("[warehouse]..[inventory]") != std::string::npos);
  success(*compile(Dialect::SQLServer, emitted.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(Dialect::SQLServer, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("UPDATE STATISTICS") != std::string::npos);
  CHECK(formatSql(Dialect::SQLServer, formatted.sql).sql == formatted.sql);
}

void postgresStatistics() {
  const std::string sql = "create statistics public.metrics (mcv) on a, (b + 1) from public.events; "
      "alter statistics if exists public.metrics set statistics default; "
      "drop statistics public.metrics restrict;";
  const auto parsed = compile(Dialect::PostgreSQL, sql);
  success(*parsed);
  const auto &create = parsed->model.at(parsed->model.roots.front() - 1);
  CHECK(create.kind == StatementKind::PostgresStatistics && create.ext().postgresStatistics);
  CHECK(create.ext().postgresStatistics->elements.size() == 2);
  CHECK(create.ext().postgresStatistics->kinds.front() == PostgresStatisticsKind::MostCommonValues);
  CHECK(parsed->model.roots.size() == 3);
  const auto emitted = generateSql(parsed->model, Dialect::PostgreSQL);
  CHECK(emitted.ok() && emitted.sql.find("CREATE STATISTICS") != std::string::npos);
  success(*compile(Dialect::PostgreSQL, emitted.sql));
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  const auto formatted = formatSql(Dialect::PostgreSQL, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("CREATE STATISTICS") != std::string::npos);
  CHECK(formatSql(Dialect::PostgreSQL, formatted.sql).sql == formatted.sql);
  LanguageOptions options;
  options.postgresMajor = 13;
  CHECK(!compile(Dialect::PostgreSQL, "CREATE STATISTICS s ON (a + 1) FROM t;", options)->ok());
  options.postgresMajor = 15;
  CHECK(!compile(Dialect::PostgreSQL, "CREATE STATISTICS ON a, b FROM t;", options)->ok());
  options.postgresMajor = 16;
  success(*compile(Dialect::PostgreSQL, "CREATE STATISTICS ON a, b FROM t;", options));
  CHECK(!compile(Dialect::PostgreSQL, "ALTER STATISTICS s SET STATISTICS DEFAULT;", options)->ok());
}

void dorisWildcardReplacement() {
  const std::string sql = "select * except(id) replace('open' as STATUS) from (select 1 id, 0 status) s;";
  LanguageOptions language;
  language.extension = SqlExtension::Doris;
  language.describeQueryOutput = true;
  const auto parsed = compile(Dialect::MySQL, sql, language);
  success(*parsed);
  CHECK(parsed->queryOutput && parsed->queryOutput->columns.size() == 1);
  CHECK(parsed->queryOutput->columns.front().name == "STATUS");
  CHECK(parsed->queryOutput->columns.front().type == ValueType::String);
  const auto &projection = parsed->model.at(parsed->model.roots.front() - 1).projections.front();
  CHECK(projection.replacements.size() == 1);
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  FormatOptions options;
  options.language = language;
  const auto formatted = formatSql(Dialect::MySQL, sql, {}, options);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("REPLACE (") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, formatted.sql, {}, options).sql == formatted.sql);
  success(*compile(Dialect::MySQL, formatted.sql, language));
}

void clickHouseTimeSeriesFill() {
  const std::string input = "select 1 as id, 2 as amount order by id with /* gap */ fill "
      "from 0 to 5 step 1 interpolate(amount as amount + 1);";
  LanguageOptions options;
  options.extension = SqlExtension::ClickHouse;
  const auto compiled = compile(Dialect::MySQL, input, options);
  success(*compiled);
  const auto &query = compiled->model.front();
  CHECK(query.orderBy.front().clickHouseFill && query.ext().clickHouseInterpolation);
  const auto &fill = query.orderBy.front().clickHouseFill;
  CHECK(fill && query.expressions.at(fill->step).value == "1");
  CHECK(compiled->source.slice(fill->fromKeyword) == "from");
  CHECK(query.ext().clickHouseInterpolation && query.ext().clickHouseInterpolation->items.size() == 1);
  const auto &item = query.ext().clickHouseInterpolation->items.front();
  CHECK(query.expressions.at(item.target).outputColumn == 1);
  CHECK(query.expressions.at(item.expression).kind == ExprKind::Binary);
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());

  FormatOptions formatting;
  formatting.language = options;
  const auto formatted = formatSql(Dialect::MySQL, input, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("FILL FROM 0 TO 5 STEP 1") != std::string::npos);
  CHECK(formatted.sql.find("INTERPOLATE (amount AS amount + 1)") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK(!compile(Dialect::MySQL, input)->syntaxValid);
}

void sqlServerFullTextPredicates() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs", {{"id", ValueType::Integer},
      {"title", ValueType::String}, {"body", ValueType::String}, {"attachment", ValueType::Binary}}});
  const auto datetime = catalogTypeFromText(dialect, "datetime2").value();
  catalog.tables.front().columns.push_back({"modified", ValueType::Unknown, std::make_shared<const SqlType>(datetime)});
  catalog.tables.push_back({"app", "dbo", "tags", {{"tag_id", ValueType::Integer}, {"caption", ValueType::String}}});
  const auto parse = [&](const std::string &sql) {
    return compile(dialect, sql, {}, &catalog, {"app", "dbo", dialect});
  };
  const auto input = "SELECT d.id FROM dbo.docs d WHERE NOT CONTAINS((d.title,d.body), N'a', LANGUAGE 0x409);";
  const auto parsed = parse(input);
  success(*parsed);
  const auto &q = parsed->model.front();
  const auto &call = q.expressions.at(q.expressions.at(q.where).operands.front());
  CHECK(call.sqlServerOrEmpty().fullText->target == SqlServerFullTextTarget::Columns);
  CHECK(call.type == ValueType::Boolean && call.operands.size() == 3);
  CHECK(q.expressions.at(q.expressions.at(call.operands.front()).operands.back()).binding.has_value());
  CHECK(dumpAST(*parsed).find("\"sqlServerFullText\":{\"target\":\"columns\"}") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"sqlServerFullText\":{\"target\":\"columns\"}") != std::string::npos);
  for (const auto *sql : {
         input,
         "SELECT d.id FROM dbo.docs d WHERE FREETEXT(d.*, @@LANGUAGE, LANGUAGE @lcid);",
         "SELECT d.id FROM dbo.docs d WHERE CONTAINS(PROPERTY(attachment, N'Author''s Name'), N'fox');",
         "SELECT d.id FROM dbo.docs d WHERE FREETEXT((d.title), @query, LANGUAGE N'English');",
         "SELECT d.id FROM dbo.docs d JOIN dbo.tags t ON CONTAINS(d.title, @query);",
         "SELECT CASE WHEN CONTAINS(title, @search) THEN 1 ELSE 0 END FROM dbo.docs;"}) {
    const auto compilation = parse(sql);
    success(*compilation);
    const auto generated = generateSql(compilation->model, dialect);
    CHECK(generated.ok());
    success(*parse(generated.sql));
    CHECK(!generateSql(compilation->model, Dialect::PostgreSQL).ok());
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*parse(formatted.sql));
    CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  }
  for (const auto *sql : {
         "SELECT id FROM docs WHERE CONTAINS(id, N'one');",
         "SELECT id FROM docs WHERE CONTAINS(modified, N'one');",
         "SELECT id FROM docs WHERE CONTAINS(title, N'one') = 1;",
         "SELECT ABS(CONTAINS(title, N'one')) FROM docs;",
         "SELECT CASE id WHEN CONTAINS(title, N'one') THEN 1 END FROM docs;",
         "SELECT d.id FROM docs d JOIN tags t ON CONTAINS((d.title,t.caption), N'one');"})
    CHECK(has(*parse(sql), DiagnosticCode::InvalidQueryShape));
  for (const auto *sql : {
         "SELECT id FROM docs WHERE CONTAINS(missing, N'one');",
         "SELECT id FROM docs d WHERE FREETEXT(missing.*, N'one');"})
    CHECK(has(*parse(sql), DiagnosticCode::UnknownColumn));
}

void yugabyteExplainProfiles() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::YugabyteDb};
  LanguageOptions language;
  language.extension = profile.extension;
  language.nativeProductVersion = parseEngineVersion("2026.1.3.0");
  language.describeQueryOutput = true;
  const auto run = [&](const std::string &sql) { return compile(pg, sql, language); };
  const auto distributed = run("EXPLAIN (ANALYZE, DIST, DEBUG, FORMAT JSON) SELECT 1");
  success(*distributed);
  const auto &plan = *distributed->model.front().ext().postgresExplain;
  CHECK(plan.analyze());
  CHECK(plan.enabled(PgExplainOptionKind::Dist));
  CHECK(plan.enabled(PgExplainOptionKind::Debug));
  CHECK(std::get<PgExplainFormat>(plan.options.back().value) == PgExplainFormat::Json);
  const auto emitted = generateSql(distributed->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(distributed->model, pg).ok());
  const auto disabled = run("EXPLAIN (ANALYZE OFF, DIST OFF) DELETE FROM items");
  success(*disabled);
  CHECK(!disabled->model.front().ext().postgresExplain->analyze());
  CHECK(!disabled->model.front().ext().postgresExplain->enabled(PgExplainOptionKind::Dist));
  CHECK(has(*run("EXPLAIN (DIST) SELECT 1"), DiagnosticCode::InvalidQueryShape));
  success(*run("EXPLAIN (BUFFERS) SELECT 1"));
  CHECK(!run("EXPLAIN (MEMORY) SELECT 1")->syntaxValid);
  CHECK(!run("EXPLAIN (GENERIC_PLAN) SELECT 1")->syntaxValid);
  CHECK(!compile(pg, "EXPLAIN (ANALYZE, DIST) SELECT 1")->syntaxValid);

  const std::string identified = "EXPLAIN (QUERYID, PLANID, FORMAT JSON) SELECT id+1 FROM public.items";
  const auto identifiers = run(identified);
  success(*identifiers);
  CHECK(identifiers->model.front().ext().postgresExplain->enabled(PgExplainOptionKind::QueryIdentifier));
  const auto emittedIds = generateSql(identifiers->model, profile);
  CHECK(emittedIds.ok() && emittedIds.sql.find("SELECT id+1 FROM public.items;") != std::string::npos);
  auto older = language;
  older.nativeProductVersion = parseEngineVersion("2025.2.2.0");
  const auto rejected = compile(pg, identified, older);
  CHECK(has(*rejected, DiagnosticCode::UnsupportedVersion));
  CHECK(rejected->source.slice(rejected->diagnostics.front().range) == "QUERYID");
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, identified, conversion).ok());
  conversion.targetLanguage = older;
  CHECK(!convertSql(pg, pg, identified, conversion).ok());
}

void yugabyteRowLockProfiles() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::YugabyteDb};
  LanguageOptions language;
  language.extension = profile.extension;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "items", {{"id", ValueType::Integer}}});
  catalog.tables.push_back({"app", "public", "groups", {{"id", ValueType::Integer}}});
  const auto run = [&](const std::string &sql) {
    return compile(pg, sql, language, &catalog, {"app", "public", pg});
  };
  const auto sql = "SELECT i.id FROM items i JOIN groups g ON i.id = g.id "
                   "FOR KEY SHARE OF g FOR UPDATE OF i SKIP LOCKED";
  const auto parsed = run(sql);
  success(*parsed);
  const auto &locks = parsed->model.front().rowLocks;
  CHECK(locks.size() == 2 && locks.front().strength == RowLockStrength::KeyShare);
  CHECK(locks.front().targets.front().front() == "g");
  CHECK(locks.back().wait == RowLockWait::SkipLocked);
  const auto emitted = generateSql(parsed->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(parsed->model, pg).ok());
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, sql, conversion).ok());
  conversion.targetLanguage = LanguageOptions{};
  CHECK(!convertSql(pg, pg, sql, conversion).ok());
  const auto outerJoin = "SELECT i.id FROM items i LEFT JOIN groups g ON i.id = g.id FOR UPDATE OF ";
  success(*run(std::string(outerJoin) + "i"));
  CHECK(has(*run(std::string(outerJoin) + "g"), DiagnosticCode::InvalidQueryShape));
}

void yugabyteBuiltinRowTypes() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile profile{pg, SqlExtension::YugabyteDb};
  LanguageOptions language;
  language.extension = profile.extension;
  language.describeQueryOutput = true;
  language.nativeProductVersion = parseEngineVersion("2026.1.3.0");
  const auto run = [&](const std::string &sql) { return compile(pg, sql, language); };
  const auto servers = run("SELECT s.host, s.port, s.universe_uuid, s.ordinality "
                           "FROM pg_catalog.yb_servers() WITH ORDINALITY AS s");
  success(*servers);
  const auto &output = servers->queryOutput;
  CHECK(output && output->arityKnown && output->columns.size() == 4);
  CHECK(output->columns[0].type == ValueType::String);
  CHECK(output->columns[1].sqlType && output->columns[1].sqlType->bits == 64);
  CHECK(output->columns[3].sqlType && output->columns[3].sqlType->bits == 64);
  CHECK(servers->model.front().tables.front().definition->columns.size() == 11);
  const auto emitted = generateSql(servers->model, profile);
  CHECK(emitted.ok());
  success(*run(emitted.sql));
  CHECK(!generateSql(servers->model, pg).ok());
  const auto properties = run("SELECT p.num_tablets, p.is_colocated, p.tablegroup_oid "
                              "FROM yb_table_properties(table_oid => $1) AS p");
  success(*properties);
  CHECK(properties->queryOutput && properties->queryOutput->columns[1].type == ValueType::Boolean);
  CHECK(properties->queryOutput->columns[2].sqlType &&
        properties->queryOutput->columns[2].sqlType->opaqueName == std::vector<std::string>{"oid"});
  const auto scalar = run("SELECT yb_hash_code(42), yb_server_region(), yb_get_current_transaction()");
  success(*scalar);
  CHECK(scalar->queryOutput && scalar->queryOutput->columns.size() == 3);
  CHECK(scalar->queryOutput->columns[0].sqlType && scalar->queryOutput->columns[0].sqlType->bits == 32);
  CHECK(scalar->queryOutput->columns[1].sqlType && scalar->queryOutput->columns[1].sqlType->family == TypeFamily::VarCharacter);
  CHECK(scalar->queryOutput->columns[2].sqlType &&
        scalar->queryOutput->columns[2].sqlType->opaqueName == std::vector<std::string>{"uuid"});
  CHECK(!builtinOperator({pg, SqlExtension::None}, {"yb_servers"}, {}, 0));

  auto old = language;
  old.nativeProductVersion = parseEngineVersion("2.20.0.0");
  const std::string latestField = "SELECT s.universe_uuid FROM yb_servers() AS s";
  CHECK(has(*compile(pg, latestField, old), DiagnosticCode::UnknownColumn));
  ConversionOptions conversion;
  conversion.language = language;
  conversion.targetLanguage = language;
  CHECK(convertSql(pg, pg, latestField, conversion).ok());
  conversion.targetLanguage = old;
  CHECK(!convertSql(pg, pg, latestField, conversion).ok());
  CHECK(!convertSql(pg, pg, "SELECT * FROM yb_servers()", conversion).ok());
  auto unknownRelease = language;
  unknownRelease.nativeProductVersion.reset();
  const auto unknown = compile(pg, "SELECT * FROM yb_servers()", unknownRelease);
  success(*unknown);
  CHECK(!unknown->model.front().tables.front().definition->arityKnown);
}

void postgresCompositeFields() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions options;
  options.describeQueryOutput = true;
  const std::string sql =
      "SELECT (ROW(1, ARRAY[1, 5])).f2[2]::bigint AS n, (p).price "
      "FROM (SELECT 5::bigint AS price) AS p";
  const auto parsed = compile(pg, sql, options);
  success(*parsed);
  CHECK(parsed->queryOutput && parsed->queryOutput->columns.size() == 2);
  CHECK(parsed->queryOutput->columns[0].sqlType && parsed->queryOutput->columns[0].sqlType->bits == 64);
  CHECK(parsed->queryOutput->columns[1].name == "price");
  CHECK(parsed->queryOutput->columns[1].sqlType && parsed->queryOutput->columns[1].sqlType->bits == 64);
  CHECK(dumpModel(*parsed).find("composite-field") != std::string::npos);
  const auto emitted = generateSql(parsed->model, pg);
  CHECK(emitted.ok());
  success(*compile(pg, emitted.sql, options));
  CHECK(!convertSql(pg, Dialect::MySQL, sql).ok());

  options.extension = SqlExtension::YugabyteDb;
  const auto tableProperties = compile(pg, "SELECT (yb_table_properties($1)).num_tablets", options);
  success(*tableProperties);
  const auto &field = tableProperties->queryOutput->columns.front();
  CHECK(field.name == "num_tablets" && field.sqlType && field.sqlType->bits == 64);
  CHECK(has(*compile(pg, "SELECT (yb_table_properties($1)).undocumented_column", options),
            DiagnosticCode::UnknownColumn));
  const auto expanded = compile(pg, "SELECT (yb_table_properties($1)).* ORDER BY num_tablets, 5", options);
  success(*expanded);
  CHECK(expanded->queryOutput && expanded->queryOutput->columns.size() == 5);
  CHECK(expanded->queryOutput->columns.front().sqlType && expanded->queryOutput->columns.front().sqlType->bits == 64);
  const auto &order = expanded->model.front().expressions.at(expanded->model.front().orderBy.front().expression);
  CHECK(order.extraOrEmpty().expandedOutputField == 1 && expanded->model.types.get(order.sqlType).bits == 64);
  const auto emittedExpansion = generateSql(expanded->model, DialectProfile{pg, SqlExtension::YugabyteDb});
  CHECK(emittedExpansion.ok() && emittedExpansion.sql.find(").*") != std::string::npos);
  success(*compile(pg, emittedExpansion.sql, options));
  const auto cte = compile(pg, "WITH r AS (SELECT (ROW(17::bigint, 'ok'::text)).*, TRUE AS visible) "
                               "SELECT f1, f2, visible FROM r", options);
  success(*cte);
  CHECK(cte->queryOutput && cte->queryOutput->columns[0].sqlType && cte->queryOutput->columns[0].sqlType->bits == 64);
}

void postgresDeclaredTypeContext() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions language;
  language.describeQueryOutput = true;
  const NameResolutionContext names{"app", "public", pg};
  ScriptContext script(pg, nullptr, names);
  const auto advance = [&](const std::string &sql) {
    const auto compiled = compile(pg, sql, language, &script, names);
    success(*compiled);
    for (const auto root : compiled->model.roots)
      CHECK(!script.observe(compiled->model, root));
  };
  advance("CREATE TYPE public.state AS ENUM ('New', 'Done', 'can''t')");
  advance("CREATE TYPE public.address AS (code BIGINT, city TEXT COLLATE \"C\")");
  const auto parsed = compile(pg, "SELECT (ROW(7, 'Shanghai')::address).code AS code, 'can''t'::state AS label",
                              language, &script, names);
  success(*parsed);
  CHECK(parsed->queryOutput && parsed->queryOutput->columns.front().sqlType &&
        parsed->queryOutput->columns.front().sqlType->bits == 64);
  CHECK(has(*compile(pg, "SELECT 'wrong'::state", language, &script, names), DiagnosticCode::InvalidQueryShape));
  advance("CREATE TABLE person (id INTEGER, home address)");
  const auto fromTable = compile(pg, "SELECT (p.home).city FROM person p", language, &script, names);
  success(*fromTable);
  CHECK(fromTable->queryOutput && fromTable->queryOutput->columns.front().type == ValueType::String);
  CHECK(has(*compile(pg, "SELECT (p.home).unknown_field FROM person p", language, &script, names),
            DiagnosticCode::UnknownColumn));
  advance("BEGIN; SAVEPOINT type_change");
  advance("DROP TYPE public.state");
  CHECK(!script.findPostgresType(names, {"state"}));
  advance("ROLLBACK TO SAVEPOINT type_change; COMMIT");
  CHECK(script.findPostgresType(names, {"state"}).has_value());
  const auto conversion = convertSql(pg, pg, "CREATE TYPE address AS (code BIGINT, city TEXT COLLATE \"C\");"
                                       "CREATE TYPE state AS ENUM ('can''t'); DROP TYPE IF EXISTS address, state RESTRICT;");
  CHECK(conversion.ok());
  CHECK(conversion.sql.find("'can''t'") != std::string::npos);
  CHECK(!convertSql(pg, Dialect::MySQL, "CREATE TYPE address AS (code bigint)").ok());

  advance("ALTER TYPE public.address ALTER ATTRIBUTE code TYPE smallint, ADD ATTRIBUTE apt integer");
  advance("ALTER TYPE public.address RENAME ATTRIBUTE apt TO unit");
  const auto modified = compile(pg, "SELECT (ROW(7, 'Shanghai', 1)::address).code",
                                language, &script, names);
  success(*modified);
  CHECK(modified->queryOutput->columns.front().sqlType->bits == 16);
  const auto record = script.findPostgresType(names, {"address"});
  CHECK(record->postgresType->composite->columns.back().name == "unit");

  advance("ALTER TYPE public.state ADD VALUE 'first' BEFORE 'New'");
  advance("ALTER TYPE public.state ADD VALUE IF NOT EXISTS 'New' AFTER 'missing'");
  advance("ALTER TYPE public.state RENAME VALUE 'Done' TO 'ready'");
  const auto labels = script.findPostgresType(names, {"state"});
  CHECK(labels->postgresType->enumeration->front().value == "first");
  CHECK(labels->postgresType->enumValues.count("ready"));
  CHECK(!labels->postgresType->enumValues.count("Done"));
  const auto emitted = convertSql(pg, pg, "ALTER TYPE address ALTER ATTRIBUTE code SET DATA TYPE smallint, "
                                    "DROP ATTRIBUTE IF EXISTS city CASCADE; ALTER TYPE state ADD VALUE 'A' AFTER ''");
  CHECK(emitted.ok() && emitted.sql.find("DROP ATTRIBUTE IF EXISTS") != std::string::npos);

  ConversionOptions yugabyte;
  yugabyte.language.extension = SqlExtension::YugabyteDb;
  yugabyte.language.nativeProductVersion = parseEngineVersion("2026.1.3.0");
  yugabyte.targetLanguage = yugabyte.language;
  auto transaction = convertSql(pg, pg, "CREATE TYPE state AS ENUM ('a'); BEGIN; "
      "ALTER TYPE state RENAME VALUE 'a' TO 'b'; ROLLBACK; SELECT 'b'::state;", yugabyte);
  CHECK(transaction.ok() && transaction.sql.find("ROLLBACK") != std::string::npos);
  auto legacy = yugabyte.language;
  legacy.nativeProductVersion = parseEngineVersion("2025.2.4.0");
  yugabyte.targetLanguage = legacy;
  auto downgrade = convertSql(pg, pg, "ALTER TYPE address DROP ATTRIBUTE city", yugabyte);
  CHECK(!downgrade.ok() && !downgrade.diagnostics.empty() &&
        downgrade.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);

  advance("CREATE TYPE public.postal_info AS (\"Zip Code\" bigint)");
  advance("CREATE TYPE public.shipping_point AS (destination postal_info, history postal_info[])");
  const std::string definition =
      "CREATE FUNCTION shipped(p shipping_point) RETURNS bigint LANGUAGE plpgsql AS $$ "
      "DECLARE parcel shipping_point := p; old_value bigint; BEGIN "
      "old_value := $1.destination.\"Zip Code\"; "
      "parcel.destination.\"Zip Code\" := old_value + 1; "
      "RETURN (parcel.destination).\"Zip Code\" + parcel.history[1].\"Zip Code\"; END $$";
  const auto routine = compileRoutine(pg, definition, language, &script, names);
  CHECK(routine.ok());
  CHECK(routine.records.size() >= 2);
  ConversionOptions namedTypes;
  namedTypes.names = names;
  const auto generated = convertSql(pg, pg,
      "CREATE TYPE public.postal_info AS (\"Zip Code\" bigint); "
      "CREATE TYPE public.shipping_point AS (destination postal_info, history postal_info[]); " +
      definition + ";", namedTypes);
  CHECK(generated.ok() && generated.sql.find("\"Zip Code\"") != std::string::npos);
  namedTypes.language.extension = SqlExtension::YugabyteDb;
  namedTypes.targetLanguage = namedTypes.language;
  const auto generatedYugabyte = convertSql(pg, pg,
      "CREATE TYPE public.postal_info AS (\"Zip Code\" bigint); "
      "CREATE TYPE public.shipping_point AS (destination postal_info, history postal_info[]); " +
      definition + ";", namedTypes);
  CHECK(generatedYugabyte.ok() && generatedYugabyte.sql.find("\"Zip Code\"") != std::string::npos);
  const auto invalidAssignment = compileRoutine(pg,
      "DO $$ DECLARE parcel shipping_point; BEGIN parcel.destination.missing := 1; END $$",
      language, &script, names);
  CHECK(std::any_of(invalidAssignment.diagnostics.begin(), invalidAssignment.diagnostics.end(),
      [](const auto &diagnostic) { return diagnostic.code == DiagnosticCode::UnknownColumn; }));
  const auto invalidAccess = compileRoutine(pg,
      "CREATE FUNCTION absent_field(p shipping_point) RETURNS bigint LANGUAGE plpgsql AS "
      "$$ BEGIN RETURN (p.destination).missing; END $$", language, &script, names);
  CHECK(std::any_of(invalidAccess.diagnostics.begin(), invalidAccess.diagnostics.end(),
      [](const auto &diagnostic) { return diagnostic.code == DiagnosticCode::UnknownColumn; }));
}

void yugabyteTableLayout() {
  using Order = YugabyteIndexOrder;
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions options;
  options.extension = SqlExtension::YugabyteDb;
  const auto sql = "create table sample (tenant int, stamp int, primary key (tenant desc nulls last, stamp)) "
                   "split at values ((9), (3, 2), (0, maxvalue));";
  const auto parsed = compile(dialect, sql, options);
  success(*parsed);
  const auto &ddl = *parsed->model.front().ddl;
  CHECK(ddl.yugabyteTableHasRangePrefix() && ddl.yugabyteSplitPoints.size() == 3);
  const auto &key = *ddl.yugabyteTablePrimaryKey();
  CHECK(key.yugabyteKeyOrder.front().order == Order::Descending);
  CHECK(key.yugabyteKeyOrder.front().nulls == "LAST");
  CHECK(key.yugabyteKeyOrder.back().order == Order::Implicit);
  CHECK(ddl.yugabyteSplitPoints.back().bounds.back().kind == YugabyteSplitBoundKind::Maximum);
  CHECK(dumpModel(*parsed).find("\"yugabyteKeyOrder\"") != std::string::npos);
  CHECK(!compile(dialect, sql)->ok());
  CHECK(!generateSql(parsed->model, dialect).ok());
  FormatOptions formatting;
  formatting.language = options;
  const auto formatted = formatSql(dialect, sql, FormatStyle{}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql, FormatStyle{}, formatting).sql == formatted.sql);
  success(*compile(dialect, formatted.sql, options));

  const auto hash = compile(dialect, "CREATE TABLE sample (client INT, key INT, stamp INT, "
                           "PRIMARY KEY ((client,key) HASH, stamp DESC)) SPLIT INTO 2 TABLETS", options);
  success(*hash);
  const auto &hashDdl = *hash->model.front().ddl;
  CHECK(!hashDdl.yugabyteTableHasRangePrefix() && hashDdl.tabletCount == 2);
  CHECK(hashDdl.yugabyteTablePrimaryKey()->yugabyteKeyOrder.front().hashGroupSize == 2);
  CHECK(hashDdl.yugabyteTablePrimaryKey()->yugabyteKeyOrder[1].order == Order::Hash);
}

void h2TypedTableSources() {
  constexpr auto dialect = Dialect::H2;
  LanguageOptions options;
  options.describeQueryOutput = true;
  const auto c = compile(dialect,
      "SELECT d.* FROM TABLE_DISTINCT(v INTEGER=(1,2), label VARCHAR(5)=ARRAY['a','b'], "
      "nested SMALLINT ARRAY[2]=ARRAY[ARRAY[1,2], ARRAY[3]]) d", options);
  success(*c);
  CHECK(c->queryOutput && c->queryOutput->columns.size() == 3);
  const auto &columns = c->queryOutput->columns;
  CHECK(columns[0].name == "V" && columns[0].sqlType->bits == 32);
  CHECK(columns[1].name == "LABEL" && columns[1].sqlType->length == 5);
  CHECK(columns[1].sqlType->nullability == Nullability::Nullable);
  CHECK(columns[1].sqlType->lengthUnit == LengthUnit::Utf16CodeUnits);
  CHECK(columns[2].sqlType->arrayDimensions == 1 && columns[2].sqlType->bits == 16);
  const auto &table = *c->model.front().tables.front().h2RowFunction;
  CHECK(table.kind == H2RowFunctionKind::TableDistinct && table.columns.size() == 3);
  CHECK(table.columns[2].type->h2ArrayCardinalities.front() == 2);
  CHECK(dumpAST(*c).find("\"h2ArrayCardinalities\":[2]") != std::string::npos);
  CHECK(dumpModel(*c).find("\"h2RowFunction\":{\"name\":\"TABLE_DISTINCT\"") != std::string::npos);
  const auto emitted = generateSql(c->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql));
  CHECK(!generateSql(c->model, Dialect::PostgreSQL).ok());
  const auto call = compile(dialect, "CALL TABLE(V INTEGER=ROW(1,2))", options);
  success(*call);
  CHECK(call->queryOutput && call->queryOutput->columns.front().name == "V");
  CHECK(call->model.front().ext().h2TableCall && generateSql(call->model, dialect).sql.find("CALL TABLE(") == 0);
}

void h2RowFunctions() {
  constexpr auto h2 = Dialect::H2;
  for (const auto *sql : {
         "SELECT r.v FROM PUBLIC.SYSTEM_RANGE(5,1,-2) AS r(v);",
         "SELECT SYSTEM_RANGE.X FROM GENERATE_SERIES(1,2);",
         "SELECT u.n, u.word, u.ordinal FROM UNNEST(ARRAY[1,2], ARRAY['word']) "
         "WITH ORDINALITY AS u(n,word,ordinal);",
         "SELECT * FROM UNNEST(JSON '[1,null,2]') WITH ORDINALITY;",
         "SELECT * FROM UNNEST(ARRAY(SELECT X FROM SYSTEM_RANGE(1,3)));",
         "SELECT ARRAY[ARRAY[1,2], ARRAY[3]][2][1];"}) {
    const auto parsed = compile(h2, sql);
    success(*parsed);
    const auto generated = generateSql(parsed->model, h2);
    CHECK(generated.ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    success(*compile(h2, generated.sql));
    const auto formatted = formatSql(h2, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(h2, formatted.sql).sql == formatted.sql);
    success(*compile(h2, formatted.sql));
  }
  auto typed = compile(h2, "SELECT u.c1,u.c2,u.nord FROM UNNEST(ARRAY[1,2], "
                           "ARRAY['word']) WITH ORDINALITY u");
  success(*typed);
  const auto &root = typed->model.front();
  const auto &table = root.tables.front();
  const auto &columns = table.definition->columns;
  CHECK(table.h2RowFunction->withOrdinality && columns.size() == 3);
  CHECK(columns[0].name == "C1" && columns[0].sqlType->bits == 32);
  CHECK(columns[1].name == "C2" && columns[1].sqlType->family == TypeFamily::VarCharacter);
  CHECK(columns[2].name == "NORD" && columns[2].sqlType->bits == 32);
  CHECK(projection(*typed, 0).binding);
  CHECK(typed->model.types.get(projection(*typed, 0).sqlType).nullability == Nullability::Nullable);
  CHECK(dumpModel(*typed).find("\"h2RowFunction\"") != std::string::npos);
  const auto nested = compile(h2, "SELECT u.c1 FROM UNNEST(ARRAY[ARRAY[1], ARRAY[2]]) u");
  success(*nested);
  CHECK(nested->model.types.get(projection(*nested).sqlType).arrayDimensions == 1);
  const auto sum = compile(h2, "SELECT * FROM UNNEST(ARRAY[SUM(1)])");
  CHECK(has(*sum, DiagnosticCode::InvalidQueryShape));
}

void h2Explain() {
  constexpr auto h2 = Dialect::H2;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "PUBLIC", "READINGS", {{"ID", ValueType::Integer},
      {"AMOUNT", ValueType::Integer}}});
  const NameResolutionContext names{"app", "PUBLIC", h2};
  struct Case { const char *sql; H2ExplainMode mode; StatementKind inner; };
  for (const auto &[sql, mode, inner] : {
           Case{"explain select amount from readings where id=1;", H2ExplainMode::Plain, StatementKind::Select},
           Case{"explain plan for values (17,18);", H2ExplainMode::PlanFor, StatementKind::Select},
           Case{"explain plan for (select amount from readings);", H2ExplainMode::PlanFor, StatementKind::Select},
           Case{"explain analyze table readings;", H2ExplainMode::Analyze, StatementKind::Select},
           Case{"explain analyze with t as (select amount from readings) select amount from t;",
                H2ExplainMode::Analyze, StatementKind::Select},
           Case{"explain analyze update readings set amount=amount+1;",
                H2ExplainMode::Analyze, StatementKind::Update},
           Case{"explain plan for delete from readings;", H2ExplainMode::PlanFor, StatementKind::Delete},
           Case{"explain plan for insert into readings values(1,17);", H2ExplainMode::PlanFor, StatementKind::Insert},
           Case{"explain analyze merge into readings key(id) values(1,17);",
                H2ExplainMode::Analyze, StatementKind::Merge}}) {
    const auto parsed = compile(h2, sql, {}, &catalog, names);
    success(*parsed);
    const auto &root = parsed->model.front();
    CHECK(root.kind == StatementKind::Explain && root.ext().h2Explain == mode && root.source);
    CHECK(parsed->model.at(root.source - 1).kind == inner);
    const auto generated = generateSql(parsed->model, h2);
    CHECK(generated.ok());
    CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
    const auto regenerated = compile(h2, generated.sql, {}, &catalog, names);
    success(*regenerated);
    CHECK(regenerated->model.front().ext().h2Explain == mode);
    CHECK(dumpModel(*parsed).find(mode == H2ExplainMode::Analyze ?
          "\"analyze\":true" : "\"analyze\":false") != std::string::npos);
    const auto formatted = formatSql(h2, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(h2, formatted.sql).sql == formatted.sql);
    success(*compile(h2, formatted.sql, {}, &catalog, names));
  }
  for (const auto *sql : {"EXPLAIN PLAN SELECT 1", "EXPLAIN ANALYZE PLAN FOR SELECT 1",
                          "EXPLAIN (ANALYZE FALSE) SELECT 1", "EXPLAIN EXPLAIN SELECT 1",
                          "EXPLAIN CREATE TABLE unwanted(id INT)"}) {
    CHECK(!compile(h2, sql)->syntaxValid);
  }
  success(*compile(h2, "EXPLAIN PLAN FOR SELECT unknown FROM readings", {}, &catalog, names));
  auto invalid = compile(h2, "EXPLAIN PLAN FOR SELECT \"unknown\" FROM readings", {}, &catalog, names);
  CHECK(invalid->syntaxValid && has(*invalid, DiagnosticCode::UnknownColumn));
}

void h2KeyedMerge() {
  using D = Dialect;
  CHECK(parseDialect("h2") == D::H2);
  const std::string input = "merge into PUBLIC.readings (id, \"amount\") key (id) values row(1, DEFAULT);";
  const auto compiled = compile(D::H2, input);
  success(*compiled);
  const auto &q = compiled->model.front();
  CHECK(q.kind == StatementKind::Merge && q.ext().h2MergeKeys && q.ext().h2MergeKeys->size() == 1);
  CHECK(q.ext().h2MergeKeys->front() == "ID");
  CHECK(q.columns.size() == 2 && q.columns[1] == "amount");
  const auto emitted = generateSql(compiled->model, D::H2);
  CHECK(emitted.ok());
  CHECK(emitted.sql.find(" KEY (\"ID\")") != std::string::npos);
  success(*compile(D::H2, emitted.sql));
  CHECK(!generateSql(compiled->model, D::PostgreSQL).ok());
  const auto formatted = formatSql(D::H2, input);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("MERGE INTO") != std::string::npos);
  CHECK(formatSql(D::H2, formatted.sql).sql == formatted.sql);
  const auto select = compile(D::H2, "SELECT TOP (1 + 1) id FROM readings ORDER BY id;");
  success(*select);
  const auto page = generateSql(select->model, D::H2);
  CHECK(page.ok() && page.sql.find(" LIMIT ") != std::string::npos);
  success(*compile(D::H2, page.sql));
}

void duckDbListLambdas() {
  auto language = LanguageOptions{};
  language.extension = SqlExtension::DuckDb;
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "main", "orders", {{"x", ValueType::Integer}, {"id", ValueType::Integer}}});
  const NameResolutionContext names{"app", "main", pg};
  const std::string sql = "SELECT list_transform([1,2], lambda X, i: X + x + i) AS v FROM orders;";
  const auto compiled = compile(pg, sql, language, &catalog, names);
  success(*compiled);
  const auto &query = compiled->model.front();
  const auto &call = query.expressions.at(query.projections.front().expression);
  CHECK(call.operands.size() == 2);
  const auto &lambda = query.expressions.at(call.operands.at(1));
  CHECK(lambda.kind == ExprKind::DuckDbLambda && lambda.duckDbOrEmpty().lambda);
  CHECK(lambda.duckDbOrEmpty().lambda->size() == 2 && lambda.duckDbOrEmpty().lambda->front().name == "X");
  std::size_t captures = 0, parameters = 0, indices = 0;
  for (const auto &expr : query.expressions) {
    if (expr.kind != ExprKind::Name) continue;
    if (expr.duckDbOrEmpty().lambdaSymbol) {
      ++parameters;
      if (expr.name == std::vector<std::string>{"i"}) {
        const auto &type = compiled->model.types.get(expr.sqlType);
        CHECK(type.family == TypeFamily::Integer && type.bits == 64);
        ++indices;
      }
    } else if (expr.binding) {
      CHECK(expr.name == std::vector<std::string>{"x"});
      ++captures;
    }
  }
  CHECK(captures == 1 && parameters == 2 && indices == 1);
  CHECK(compiled->model.types.get(call.sqlType).arrayDimensions == 1);
  CHECK(dumpModel(*compiled).find("\"lambdaParameters\":") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"lambdaSymbol\":") != std::string::npos);
  const auto generated = generateSql(compiled->model, pg);
  CHECK(generated.ok() && generated.sql.find("LAMBDA \"X\", \"i\":") != std::string::npos);
  success(*compile(pg, generated.sql, language, &catalog, names));
  CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());
  CHECK(!compile(pg, sql)->syntaxValid);

  const auto qualified = compile(pg, "SELECT list_transform([1,2], lambda orders: orders.id) FROM orders;",
                                 language, &catalog, names);
  success(*qualified);
  CHECK(std::any_of(qualified->model.front().expressions.begin(), qualified->model.front().expressions.end(),
      [](const auto &expr) { return expr.binding && !expr.duckDbOrEmpty().lambdaSymbol && expr.name.size() == 2; }));
  const auto aggregate = compile(pg, "SELECT list_transform([1,2], lambda x: SUM(x)) FROM orders;",
                                  language, &catalog, names);
  success(*aggregate);
  CHECK(std::any_of(aggregate->model.front().expressions.begin(), aggregate->model.front().expressions.end(),
      [](const auto &expr) { return expr.binding && !expr.duckDbOrEmpty().lambdaSymbol && expr.name.size() == 1; }));
  CHECK(has(*compile(pg, "SELECT list_filter([1], lambda X,x: X=x);", language), DiagnosticCode::DuplicateAlias));
  CHECK(has(*compile(pg, "SELECT list_reduce([1,2], lambda x: x);", language), DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compile(pg, "SELECT list_transform([1], lambda x:(SELECT 1));", language), DiagnosticCode::InvalidQueryShape));
}

void duckDbColumnsSelectors() {
  constexpr auto dialect = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  language.describeQueryOutput = true;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "sales",
      {{"id", ValueType::Integer}, {"a", ValueType::Integer}, {"b", ValueType::String}}});
  catalog.tables.push_back({"app", "public", "products",
      {{"id", ValueType::Integer}, {"a", ValueType::Integer}, {"c", ValueType::String}}});
  const auto parse = [&](std::string query) {
    return compile(dialect, std::move(query), language, &catalog, {"app", "public", dialect});
  };
  const auto names = [&](std::string query) {
    const auto compiled = parse(std::move(query));
    success(*compiled);
    CHECK(compiled->queryOutput && compiled->queryOutput->arityKnown);
    std::vector<std::string> output;
    for (const auto &column : compiled->queryOutput->columns) output.push_back(column.name);
    return output;
  };
  CHECK((names("SELECT COLUMNS(lambda name: name LIKE '%d' OR name = 'a') FROM sales") ==
         std::vector<std::string>{"id", "a"}));
  CHECK((names("SELECT COLUMNS(lambda name, i: i IN (2, 3)) FROM sales") ==
         std::vector<std::string>{"a", "b"}));
  CHECK((names("SELECT COLUMNS(lambda name, i: i % 2 = 1) AS 'picked_\\0' FROM sales") ==
         std::vector<std::string>{"picked_id", "picked_b"}));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: n = 'missing') FROM sales"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: id = 1) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(lambda n, i, extra: i = 1) FROM sales"), DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: [true]) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: true)"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(lambda n: true) + COLUMNS(lambda n: true) FROM sales"),
            DiagnosticCode::InvalidQueryShape));
  const auto lambda = parse("SELECT COLUMNS(lambda name, i: regexp_matches(name, '[0-9]') OR i = 1) FROM sales");
  success(*lambda);
  CHECK(lambda->queryOutput && !lambda->queryOutput->arityKnown);
  CHECK(dumpAST(*lambda).find("\"duckDbColumns\":{\"selection\":\"lambda\"") != std::string::npos);
  CHECK(!generateSql(lambda->model, dialect).ok());
  const auto &scope = lambda->model.at(lambda->model.roots.front() - 1);
  for (const auto &expression : scope.expressions) {
    if (!expression.duckDbOrEmpty().lambdaSymbol) continue;
    const auto &type = lambda->model.types.get(expression.sqlType);
    if (expression.name.front() == "name") CHECK(type.family == TypeFamily::String);
    else if (expression.name.front() == "i") CHECK(type.family == TypeFamily::Integer && type.bits == 64);
  }
  CHECK((names("SELECT COLUMNS(['b','a','B',]) FROM sales") == std::vector<std::string>{"a", "b"}));
  CHECK((names("SELECT COLUMNS((['a'])) FROM sales JOIN products USING (id)") == std::vector<std::string>{"a", "a"}));
  CHECK((names("SELECT COLUMNS('(?i)^(ID|B)$') FROM sales") == std::vector<std::string>{"id", "b"}));
  CHECK((names("SELECT COLUMNS(LOWER('A')) FROM sales") == std::vector<std::string>{"a"}));
  CHECK((names("SELECT COLUMNS('b' || '') FROM sales") == std::vector<std::string>{"b"}));
  CHECK((names("SELECT COLUMNS(s.* EXCLUDE a RENAME (b AS Note)) FROM sales s") ==
         std::vector<std::string>{"id", "Note"}));
  CHECK((names("SELECT q.* FROM (SELECT COLUMNS(['b','a']) AS alias FROM sales) q") ==
         std::vector<std::string>{"alias", "alias_1"}));
  CHECK((names("SELECT COLUMNS(* REPLACE (a+id AS a) RENAME (b AS Note)) AS 'prefix_\\0' FROM sales") ==
         std::vector<std::string>{"prefix_id", "prefix_\\0", "prefix_b"}));
  CHECK((names("SELECT COLUMNS(['a'])+COLUMNS(['a']), COUNT(COLUMNS(['b'])) FROM sales GROUP BY a") ==
         std::vector<std::string>{"a", "b"}));
  CHECK((names("UPDATE sales SET a=5 FROM products p WHERE sales.id=p.id RETURNING COLUMNS(*)") ==
         std::vector<std::string>{"id", "a", "b"}));
  CHECK((names("SELECT id FROM sales WHERE COLUMNS(['id','a']) > 0") == std::vector<std::string>{"id"}));
  CHECK(has(*parse("SELECT COLUMNS(['missing']) FROM sales"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT COLUMNS('^(ID|A)$') FROM sales"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT COLUMNS(s.*)+COLUMNS(S.*) FROM sales s"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(['a','id'])+COLUMNS(['id','a']) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT 1 FROM sales HAVING COLUMNS(['a']) > 1"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS([]) FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT COLUMNS(['a']) AS 'prefix_\\1' FROM sales"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*parse("SELECT (SELECT COLUMNS(['id','b']) FROM sales)"), DiagnosticCode::InvalidQueryShape));
  const auto opaque = parse("SELECT COLUMNS('(\\w+)(\\w)') AS '\\1' FROM sales");
  success(*opaque);
  CHECK(opaque->queryOutput && !opaque->queryOutput->arityKnown);
  CHECK(!generateSql(opaque->model, dialect).ok());
  const auto structured = parse("SELECT COLUMNS(* EXCLUDE b) FROM sales");
  success(*structured);
  CHECK(dumpAST(*structured).find("\"duckDbColumns\":{\"selection\":\"star\"") != std::string::npos);
  CHECK(dumpModel(*structured).find("\"duckDbColumns\":{\"selection\":\"star\"") != std::string::npos);
  FormatOptions formatting;
  formatting.language = language;
  const auto formatted = formatSql(dialect, "select columns(* exclude b rename(a as amount)) from sales", {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK((names(formatted.sql) == std::vector<std::string>{"id", "amount"}));
}

void duckDbWildcardModifiers() {
  const auto dialect = Dialect::PostgreSQL;
  LanguageOptions language;
  language.extension = SqlExtension::DuckDb;
  language.describeQueryOutput = true;
  const std::string relations =
      "WITH s AS (SELECT 7 AS a, 1 AS id, 'north' AS b), p AS (SELECT 3 AS a, 1 AS id, 'apple' AS c) ";
  const auto names = [&](const std::string &query) {
    const auto compiled = compile(dialect, query, language);
    success(*compiled);
    CHECK(compiled->queryOutput);
    std::vector<std::string> columns;
    for (const auto &column : compiled->queryOutput->columns) columns.push_back(column.name);
    return columns;
  };
  CHECK((names(relations + "SELECT * EXCLUDE (s.id) FROM s RIGHT JOIN p USING (id);") ==
         std::vector<std::string>{"a", "b", "a", "id", "c"}));
  CHECK((names(relations + "SELECT * REPLACE (9 AS A) FROM s JOIN p USING (id);") ==
         std::vector<std::string>{"A", "id", "b", "c"}));
  CHECK((names(relations + "SELECT * RENAME (s.id AS KeyId) FROM s FULL JOIN p USING (id);") ==
         std::vector<std::string>{"a", "KeyId", "b", "a", "c"}));
  CHECK((names("SELECT * FROM (SELECT 1 AS a, 2 AS A, 3 AS a_1) AS t;") ==
         std::vector<std::string>{"a", "A_1", "a_1_1"}));
  const std::string input = relations + "select s.* exclude id replace (a + 1 as A) rename (b as Area) from s;";
  const auto compiled = compile(dialect, input, language);
  success(*compiled);
  const auto &root = compiled->model.at(compiled->model.roots.front() - 1);
  CHECK(root.projections.front().renames.front().target == "Area");
  CHECK(!generateSql(compiled->model, dialect).ok());
  FormatOptions formatting;
  formatting.language = language;
  const auto formatted = formatSql(dialect, input, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("RENAME (b AS Area)") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql, {}, formatting).sql == formatted.sql);
  CHECK((names(formatted.sql) == std::vector<std::string>{"A", "Area"}));
}

void postgresVirtualGeneratedColumns() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions modern, legacy, old;
  modern.postgresMajor = 18;
  legacy.postgresMajor = 17;
  old.postgresMajor = 11;
  const std::string sql =
      "create table readings (reading int not null, "
      "display_value int generated always as (reading + 1), "
      "stored_value int generated always as (reading * 2) stored, "
      "owner oid generated always as (readings.tableoid) virtual, "
      "check (display_value > 0)); "
      "select * from readings;";
  const auto result = compile(pg, sql, modern);
  success(*result);
  const auto &definitions = result->model.front().ddl->definitions;
  CHECK(definitions[1].generated && !definitions[1].stored);
  CHECK(definitions[2].generated && definitions[2].stored);
  CHECK(definitions[3].generated && !definitions[3].stored);
  const auto &selection = result->model.at(result->model.roots.back() - 1);
  CHECK(selection.tables.front().definition->columns[1].postgresGenerated == PostgresGeneratedStorage::Virtual);
  CHECK(selection.tables.front().definition->columns[2].postgresGenerated == PostgresGeneratedStorage::Stored);
  const auto generated = generateSql(result->model, pg);
  CHECK(generated.ok() && generated.sql.find(" VIRTUAL") != std::string::npos &&
        generated.sql.find(" STORED") != std::string::npos);
  success(*compile(pg, generated.sql, modern));
  FormatOptions formatOptions;
  formatOptions.language = modern;
  const auto formatted = formatSql(pg, sql, {}, formatOptions);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("VIRTUAL") != std::string::npos);
  CHECK(formatSql(pg, formatted.sql, {}, formatOptions).sql == formatted.sql);
  success(*compile(pg, formatted.sql, modern));
  CHECK(has(*compile(pg, sql, legacy), DiagnosticCode::UnsupportedVersion));
  const std::string stored = "CREATE TABLE readings(a int, b int GENERATED ALWAYS AS (a + 1) STORED);";
  success(*compile(pg, stored, legacy));
  CHECK(has(*compile(pg, stored, old), DiagnosticCode::UnsupportedVersion));
  ConversionOptions convert;
  convert.language = modern;
  convert.targetLanguage = legacy;
  const auto downgraded = convertSql(pg, pg, sql, convert);
  CHECK(!downgraded.ok() && downgraded.sql.empty() &&
        downgraded.diagnostics.front().code == DiagnosticCode::UnsupportedVersion);
  CHECK(convertSql(pg, pg, stored, convert).ok());
  CHECK(!convertSql(pg, Dialect::MySQL, sql, convert).ok());
  for (const auto *invalid : {
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (b + 1) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1), c int GENERATED ALWAYS AS (b + 1) STORED);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS ((SELECT a)) VIRTUAL);",
      "CREATE TABLE t(a int, b double precision GENERATED ALWAYS AS (random()) VIRTUAL);",
      "CREATE TABLE t(a int, b timestamp GENERATED ALWAYS AS (CURRENT_TIMESTAMP) STORED);",
      "CREATE TABLE t(a int, b timestamp GENERATED ALWAYS AS (pg_catalog.clock_timestamp()) VIRTUAL);",
      "CREATE TABLE t(a int, b tid GENERATED ALWAYS AS (ctid) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS ($1) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (DEFAULT) VIRTUAL);",
      "CREATE TABLE t(a int, b custom.d GENERATED ALWAYS AS (a + 1) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (custom.convert(a)) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (CAST(a AS custom.d)) VIRTUAL);",
      "CREATE TABLE t(a int, b int GENERATED BY DEFAULT AS (a + 1));",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) DEFAULT 1);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) PRIMARY KEY);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1), UNIQUE (b));",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) REFERENCES p(id));",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1)); CREATE INDEX ix ON t(a) INCLUDE(b);",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1)); CREATE INDEX ix ON t(a) WHERE b>0;",
      "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1)); ALTER TABLE t ADD COLUMN c int GENERATED ALWAYS AS (b + 1);"})
    CHECK(!compile(pg, invalid, modern)->ok());
  success(*compile(pg, "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (custom.convert(a)) STORED);", modern));
  success(*compile(pg, "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (abs(a)) VIRTUAL NOT NULL);", modern));
  success(*compile(pg, "CREATE TABLE t(a int, b int GENERATED ALWAYS AS (a + 1) STORED UNIQUE); "
                      "CREATE INDEX ix ON t(b);", modern));
}

void postgresGeneratedWrites() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions version;
  version.postgresMajor = 18;
  const std::string ddl = "CREATE TABLE readings(a int PRIMARY KEY, "
      "v int GENERATED ALWAYS AS (a + 1), s int GENERATED ALWAYS AS (a + 2) STORED); ";
  for (const auto *source : {
      "INSERT INTO readings VALUES (1);",
      "INSERT INTO readings(a,v,s) VALUES (1,DEFAULT,DEFAULT),(2,DEFAULT,DEFAULT);",
      "INSERT INTO readings(a) SELECT 3;",
      "INSERT INTO readings DEFAULT VALUES;",
      "UPDATE readings SET v=DEFAULT, s=DEFAULT;",
      "UPDATE readings SET (a,v,s) = (1,DEFAULT,DEFAULT);",
      "INSERT INTO readings(a) VALUES(1) ON CONFLICT(a) DO UPDATE SET s=DEFAULT;",
      "MERGE INTO readings r USING (VALUES(1)) t(id) ON r.a=t.id "
      "WHEN MATCHED THEN UPDATE SET v=DEFAULT "
      "WHEN NOT MATCHED THEN INSERT (a,v) VALUES (t.id,DEFAULT);"})
    success(*compile(pg, ddl + source, version));
  for (const auto *source : {
      "INSERT INTO readings VALUES (1, 9);",
      "INSERT INTO readings(a,v) VALUES (1,DEFAULT),(2,NULL);",
      "INSERT INTO readings OVERRIDING USER VALUE VALUES (1,2,DEFAULT);",
      "INSERT INTO readings(v) SELECT 1;",
      "INSERT INTO readings SELECT 1, 2;",
      "UPDATE readings SET v=NULL;",
      "UPDATE readings SET (a,s) = (1,9);",
      "UPDATE readings SET (a,v) = (SELECT 1,9);",
      "INSERT INTO readings(a) VALUES(1) ON CONFLICT(a) DO UPDATE SET s=99;",
      "MERGE INTO readings r USING (VALUES(1)) t(id) ON r.a=t.id WHEN MATCHED THEN UPDATE SET v=9;",
      "MERGE INTO readings r USING (VALUES(1)) t(id) ON r.a=t.id "
      "WHEN NOT MATCHED THEN INSERT (a,v) VALUES (t.id,9);"})
    CHECK(has(*compile(pg, ddl + source, version), DiagnosticCode::InvalidQueryShape));
  MemoryCatalog catalog;
  TableDefinition partial{"app", "public", "readings", {{"v", ValueType::Integer}}};
  partial.complete = partial.arityKnown = false;
  partial.columns.front().postgresGenerated = PostgresGeneratedStorage::Virtual;
  catalog.tables.push_back(std::move(partial));
  const NameResolutionContext context{"app", "public", pg};
  CHECK(has(*compile(pg, "INSERT INTO readings(v) VALUES (1);", version, &catalog, context),
            DiagnosticCode::InvalidQueryShape));
  success(*compile(pg, "INSERT INTO readings VALUES (1);", version, &catalog, context));
  success(*compile(pg, "UPDATE readings SET v=1;", version)); // No catalog proof.
}

void postgresAlterGenerationExpression() {
  constexpr auto pg = Dialect::PostgreSQL;
  LanguageOptions native;
  native.postgresMajor = 18;
  const std::string table =
      "CREATE TABLE t(a int, s int GENERATED ALWAYS AS (a+1) STORED, v int GENERATED ALWAYS AS (a+2)); ";
  const std::string set = "alter table t alter column s set expression as (a + 3);";
  const std::string drop = "ALTER TABLE t ALTER COLUMN s DROP EXPRESSION IF EXISTS;";
  const auto parsed = compile(pg, table + set + drop + "UPDATE t SET s = 99;", native);
  success(*parsed);
  const auto &action = parsed->model.at(parsed->model.roots[1] - 1).ddl->actions.front();
  CHECK(action.kind == AlterKind::SetGenerationExpression && action.value);
  const auto regenerated = generateSql(parsed->model, pg);
  CHECK(regenerated.ok());
  success(*compile(pg, regenerated.sql, native));
  FormatOptions formatter;
  formatter.language = native;
  const auto formatted = formatSql(pg, set, {}, formatter);
  CHECK(formatted.ok() && formatted.sql.find("SET EXPRESSION AS") != std::string::npos);
  CHECK(formatSql(pg, "select expression from t;", {}, formatter).sql.find("expression") != std::string::npos);
  for (const auto *valid : {
      "ALTER TABLE t ALTER COLUMN a DROP EXPRESSION IF EXISTS;",
      "ALTER TABLE t ALTER COLUMN v SET EXPRESSION AS (a + 4);",
      "ALTER TABLE t ADD COLUMN b int, ALTER COLUMN s SET EXPRESSION AS (b + 3);",
      "ALTER TABLE t ALTER COLUMN s DROP EXPRESSION, ALTER COLUMN v SET EXPRESSION AS (s + 5);",
      "ALTER TABLE t ADD COLUMN z int GENERATED ALWAYS AS (a + 1) STORED, ADD COLUMN later int;"})
    success(*compile(pg, table + valid, native));
  for (const auto *invalid : {
      "ALTER TABLE t ALTER COLUMN a SET EXPRESSION AS (42);",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (s + 1);",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (v + 1);",
      "ALTER TABLE t ALTER COLUMN v SET EXPRESSION AS (custom.convert(a));",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (random());",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS ((SELECT 1));",
      "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (SUM(a));",
      "ALTER TABLE t ALTER COLUMN a DROP EXPRESSION;",
      "ALTER TABLE t ALTER COLUMN s SET DEFAULT 1;",
      "ALTER TABLE t ALTER COLUMN v DROP DEFAULT;",
      "ALTER TABLE t ALTER COLUMN v DROP EXPRESSION IF EXISTS;"})
    CHECK(has(*compile(pg, table + invalid, native), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(pg, table + "ALTER TABLE t ALTER COLUMN missing DROP EXPRESSION IF EXISTS;", native),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(pg, table + "ALTER TABLE t ALTER COLUMN s SET EXPRESSION AS (missing + 1);", native),
            DiagnosticCode::UnknownColumn));
  CHECK(has(*compile(pg, table + "ALTER TABLE t ADD COLUMN z int GENERATED ALWAYS AS (later+1) STORED, ADD COLUMN later int;", native),
            DiagnosticCode::UnknownColumn));
  success(*compile(pg, set, native)); // Offline conversion allows unknown table shape.
  LanguageOptions older = native;
  older.postgresMajor = 16;
  CHECK(has(*compile(pg, set, older), DiagnosticCode::UnsupportedVersion));
  older.postgresMajor = 12;
  CHECK(has(*compile(pg, drop, older), DiagnosticCode::UnsupportedVersion));
  ConversionOptions convert;
  convert.language = native;
  convert.targetLanguage = older;
  CHECK(!convertSql(pg, pg, drop, convert).ok());
  CHECK(!convertSql(pg, Dialect::MySQL, set, convert).ok());
  convert.targetLanguage->postgresMajor = 17;
  CHECK(convertSql(pg, pg, set, convert).ok());
}

void oracleDirectDelete() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions modern;
  modern.oracleMajor = 23;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "ITEMS", {{"ID", ValueType::Integer}, {"STATUS", ValueType::Integer}}});
  catalog.tables.push_back({"app", "APP", "RETIREMENTS", {{"ITEM_ID", ValueType::Integer}}});
  const NameResolutionContext names{"app", "APP", ora};
  const auto lower = [&](std::string sql, LanguageOptions language) {
    return compile(ora, std::move(sql), language, &catalog, names);
  };
  for (const auto *intro : {"FROM", "USING"}) {
    const auto sql = std::string("DELETE FROM ITEMS i ") + intro +
        " RETIREMENTS r WHERE i.ID = r.ITEM_ID AND i.STATUS > 0;";
    const auto parsed = lower(sql, modern);
    success(*parsed);
    const auto &write = parsed->model.front();
    CHECK(write.kind == StatementKind::Delete && write.targetTable == 0 &&
          write.sourceFrom && write.from != write.sourceFrom && write.tables.size() == 2);
    CHECK(write.tables[0].alias == "I" && write.tables[1].alias == "R");
    const auto &clause = write.expressions.at(write.where);
    const auto &match = write.expressions.at(clause.operands.front());
    CHECK(write.expressions.at(match.operands.front()).binding->table == 0);
    CHECK(write.expressions.at(match.operands.back()).binding->table == 1);
    const auto emitted = generateSql(parsed->model, ora);
    CHECK(emitted.ok());
    success(*lower(emitted.sql, modern));
    const auto formatted = formatSql(ora, sql);
    CHECK(formatted.sql.find(std::string("\n") + intro + " RETIREMENTS") != std::string::npos);
    success(*lower(formatted.sql, modern));
    auto legacy = modern;
    legacy.oracleMajor = 19;
    CHECK(has(*lower(sql, legacy), DiagnosticCode::UnsupportedVersion));
  }
  success(*lower("DELETE ITEMS i FROM RETIREMENTS r WHERE i.ID=r.ITEM_ID;", modern));
  CHECK(has(*lower("DELETE FROM ITEMS i USING RETIREMENTS r WHERE r.BAD=i.ID;", modern),
            DiagnosticCode::UnknownColumn));
  CHECK(!lower("DELETE FROM ITEMS AS i USING RETIREMENTS r WHERE r.ITEM_ID=i.ID;", modern)->ok());
  CHECK(!lower("DELETE FROM ITEMS i FROM ;", modern)->ok());
  modern.extension = SqlExtension::OceanBaseOracle;
  CHECK(has(*lower("DELETE FROM ITEMS i USING RETIREMENTS r WHERE r.ITEM_ID=i.ID;", modern),
            DiagnosticCode::UnsupportedSyntax));
}

void versionedSetOperators() {
  constexpr auto ora = Dialect::Oracle, ob = Dialect::OceanBase, ti = Dialect::TiDB, my = Dialect::MySQL;
  LanguageOptions modern;
  modern.oracleMajor = 23;
  const auto a = std::string("SELECT 1 FROM DUAL");
  const auto b = std::string("SELECT 2 FROM DUAL");
  for (const auto *op : {"EXCEPT", "EXCEPT ALL", "EXCEPT DISTINCT", "MINUS ALL", "INTERSECT ALL",
                         "INTERSECT DISTINCT", "UNION DISTINCT"}) {
    const auto query = compile(ora, a + " " + op + " " + b + ";", modern);
    success(*query);
    const auto generated = generateSql(query->model, ora);
    CHECK(generated.ok());
    success(*compile(ora, generated.sql, modern));
    const auto kind = query->model.front().setOperation->kind;
    CHECK((kind == SetKind::Except) == (std::string_view(op).find("EXCEPT") == 0 ||
                                       std::string_view(op).find("MINUS") == 0));
  }
  LanguageOptions older;
  older.oracleMajor = 19;
  success(*compile(ora, a + " MINUS " + b + ";", older));
  CHECK(has(*compile(ora, a + " EXCEPT " + b + ";", older), DiagnosticCode::UnsupportedVersion));
  CHECK(has(*compile(ora, a + " MINUS ALL " + b + ";", older), DiagnosticCode::UnsupportedVersion));
  LanguageOptions obOra = modern;
  obOra.extension = SqlExtension::OceanBaseOracle;
  CHECK(!compile(ora, a + " INTERSECT ALL " + b + ";", obOra)->ok());
  success(*compile(ora, a + " UNION SELECT NULL FROM DUAL;", modern));
  CHECK(has(*compile(ora, a + " MINUS SELECT 'not a number' FROM DUAL;", modern),
            DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(ora, a + " UNION ALL DISTINCT " + b + ";", modern)->ok());
  CHECK(formatSql(ora, a + " minus all " + b).sql.find("MINUS ALL") != std::string::npos);
  for (const auto dialect : {ora, ob, my, ti}) {
    const std::string one = dialect == ora ? a : "SELECT 1";
    const std::string two = dialect == ora ? b : "SELECT 2";
    const auto query = compile(dialect, one + " UNION " + two + " INTERSECT " + two + ";");
    success(*query);
    const auto kind = query->model.front().setOperation->kind;
    CHECK(kind == (dialect == ora || dialect == ob ? SetKind::Intersect : SetKind::Union));
  }
  success(*compile(ob, "SELECT 1 MINUS SELECT 2;"));
  success(*compile(ob, "SELECT 1 UNION DISTINCT SELECT 2;"));
  CHECK(!compile(ob, "SELECT 1 EXCEPT DISTINCT SELECT 2;")->ok());
  CHECK(!compile(ob, "SELECT 1 INTERSECT ALL SELECT 2;")->ok());
  CHECK(!compile(ti, "SELECT 1 EXCEPT ALL SELECT 2;")->ok());
  success(*compile(ti, "SELECT 1 EXCEPT DISTINCT SELECT 2;"));
  LanguageOptions pre;
  pre.mySqlVersion = parseMySqlVersion("8.0.30");
  CHECK(has(*compile(my, "SELECT 1 EXCEPT SELECT 2;", pre), DiagnosticCode::UnsupportedVersion));
  success(*compile(my, "SELECT 1 UNION ALL SELECT 2;", pre));
  pre.mySqlVersion = parseMySqlVersion("8.0.31");
  success(*compile(my, "SELECT 1 INTERSECT ALL SELECT 2;", pre));
}

void db2RoutinePath() {
  constexpr auto db2 = Dialect::Db2;
  struct VerifiedCatalog final : CatalogSnapshot {
    MemoryCatalog entries;
    bool systemComplete = true;
    std::optional<TableDefinition> findTable(const NameResolutionContext &context,
                                             const std::vector<std::string> &name) const override {
      return entries.findTable(context, name);
    }
    std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &context,
                                                 const std::vector<std::string> &name,
                                                 bool procedure) const override {
      return entries.findRoutines(context, name, procedure);
    }
    bool routineLookupComplete(const NameResolutionContext &, const std::vector<std::string> &name,
                               bool) const override {
      return name.size() == 2 && (name.front() != "SYSIBM" || systemComplete);
    }
  } catalog;
  catalog.entries.tables.push_back({"app", "BASE", "ITEM", {{"ID", ValueType::Integer}}});
  catalog.entries.routines.push_back({"app", "SALES", "REPRICE", 1, 1, false, false, ValueType::Decimal, RoutineKind::Scalar});
  catalog.entries.routines.push_back({"app", "LEGACY", "REPRICE", 2, 2, false, false, ValueType::String, RoutineKind::Scalar});
  catalog.entries.routines.push_back({"app", "SYSIBM", "SYSTEM_EXACT", 0, 0, false, false, ValueType::Integer, RoutineKind::Scalar});
  const NameResolutionContext names{"app", "BASE", db2};
  const auto compileHere = [&](const std::string &sql) { return compile(db2, sql, {}, &catalog, names); };
  const std::string sql =
      "set current path = SALES, 'MiXeD ', \"With,Comma\"; "
      "set current_path = current path, LEGACY; "
      "SELECT id, reprice(1), system_exact(), current package path FROM item; "
      "ROLLBACK; VALUES CURRENT PATH;";
  const auto parsed = compileHere(sql);
  success(*parsed);
  const auto &query = parsed->model.at(parsed->model.roots.at(2) - 1);
  const auto &afterRollback = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(afterRollback.context.db2RoutinePath == query.context.db2RoutinePath);
  CHECK(!afterRollback.catalogChecked);
  CHECK(query.context.schema == "BASE" && query.context.db2RoutinePath);
  CHECK((*query.context.db2RoutinePath == std::vector<std::string>{"SALES", "MiXeD", "With,Comma", "LEGACY"}));
  CHECK(query.expressions.at(query.projections[1].expression).extraOrEmpty().routineSchema == "SALES");
  CHECK(query.expressions.at(query.projections[2].expression).extraOrEmpty().routineSchema == "SYSIBM");
  const auto &packagePath = query.expressions.at(query.projections[3].expression);
  CHECK(packagePath.kind == ExprKind::Db2SpecialRegister && parsed->model.types.get(packagePath.sqlType).length == 4096);
  CHECK(dumpAST(*parsed).find("\"db2SetPath\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"db2RoutinePath\"") != std::string::npos);
  const auto output = generateSql(parsed->model, db2);
  CHECK(output.ok() && output.sql.find("SET PATH =") != std::string::npos &&
        output.sql.find("CURRENT PACKAGE PATH") != std::string::npos);
  success(*compileHere(output.sql));
  CHECK(!convertSql(db2, Dialect::PostgreSQL, "SET PATH = sales;").ok());
  CHECK(formatSql(db2, "set current_path = sales, system path;").sql.find("SYSTEM PATH") != std::string::npos);
  const auto runtime = compileHere("SET PATH = sales, USER; SET PATH = :dynamic_schema, CURRENT PACKAGE PATH; "
      "SELECT reprice(1,2,3) FROM item;");
  success(*runtime);
  CHECK(!runtime->model.at(runtime->model.roots.back() - 1).context.db2RoutinePath);
  CHECK(generateSql(runtime->model, db2).sql.find(":dynamic_schema") != std::string::npos);

  for (const auto *invalid : {"SET PATH = sales, SALES;", "SET PATH = a, 'A ';", "SET PATH = SYSPUBLIC;",
                             "SET PATH = SYSTEM PATH, SYSFUN;", "SET PATH = sales; SET PATH = CURRENT_PATH, sales;",
                             "SET PATH = USER, 'ALL', 'ALL';", "SET PATH = '  ';", "SET PATH = '';"} )
    CHECK(has(*compileHere(invalid), DiagnosticCode::InvalidQueryShape));
  std::string wide = "SET PATH = ";
  for (int i = 0; i < 16; ++i) {
    if (i) wide += ", ";
    wide += "'" + std::to_string(i) + std::string(125, 'A') + "'";
  }
  CHECK(has(*compileHere(wide + ";"), DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compileHere("SET PATH = sales; SELECT reprice(1,2) FROM item;"), DiagnosticCode::RoutineArgumentCount));
  CHECK(has(*compileHere("SET PATH = legacy; SELECT not_on_path() FROM item;"), DiagnosticCode::UnknownRoutine));
  success(*compileHere("SET PATH = sales; SELECT legacy.reprice(1,2), ABS(4) FROM item;"));
  catalog.systemComplete = false;
  success(*compileHere("SET PATH = sales; SELECT reprice(1,2), not_on_path() FROM item;"));
}

void db2SpecialRegisters() {
  constexpr auto d = Dialect::Db2;
  const std::string source =
      "select current schema, current_sqlid_alias.current_schema, current sqlid, "
      "current timestamp(12), CURRENT_TIMESTAMP, CURRENT_TIME, CURRENT DATE, "
      "current function path, current isolation, current server, current member, SESSION_USER "
      "from current_sqlid_alias;";
  const auto parsed = compile(d, source);
  success(*parsed);
  CHECK(projection(*parsed).kind == ExprKind::Db2SpecialRegister && projection(*parsed).value == "CURRENT SCHEMA");
  CHECK(projection(*parsed, 1).kind == ExprKind::Name);
  CHECK(projection(*parsed, 2).value == projection(*parsed).value);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return parsed->model.types.get(projection(*parsed, index).sqlType);
  };
  CHECK(type(0).family == TypeFamily::VarCharacter && type(0).length == 128 &&
        type(0).nullability == Nullability::NotNull);
  CHECK(type(3).family == TypeFamily::Timestamp && type(3).precision == 12 &&
        type(3).timeZone == TimeZoneKind::Without);
  CHECK(type(4).precision == 6 && type(5).family == TypeFamily::Time && type(5).precision == 0);
  CHECK(type(6).family == TypeFamily::Date);
  CHECK(type(7).length == 2048 && type(8).length == 2 && type(8).family == TypeFamily::Character);
  CHECK(type(9).length == 18 && type(10).bits == 32 && type(11).length == 128);
  CHECK(dumpAST(*parsed).find("\"db2SpecialRegister\"") != std::string::npos);
  const auto output = generateSql(parsed->model, d);
  CHECK(output.ok() && output.sql.find("CURRENT TIMESTAMP(12)") != std::string::npos &&
        output.sql.find("CURRENT PATH") != std::string::npos);
  success(*compile(d, output.sql));
  const auto format = formatSql(d, source);
  CHECK(format.ok() && format.syntaxSupported && format.sql.find("CURRENT SERVER") != std::string::npos);
  CHECK(formatSql(d, format.sql).sql == format.sql);
  CHECK(convertSql(d, d, source).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, source).ok());
  success(*compile(d, "VALUES CURRENT SCHEMA;"));
  success(*compile(d, "VALUES CURRENT TIMESTAMP(0), CURRENT TIMESTAMP(1);"));
  for (const auto *sql : {"VALUES CURRENT TIMESTAMP(13);", "VALUES CURRENT TIMESTAMP(-1);",
       "VALUES CURRENT TIMESTAMP(1.0);", "VALUES CURRENT TIMESTAMP(?);",
       "VALUES CURRENT TIMESTAMP(1,2);", "VALUES CURRENT DATE();",
       "VALUES CURRENT SCHEMA(1);", "VALUES CURRENT FOO;",
       "VALUES SYSDATE(3);", "VALUES CURRENT TEMPORAL SYSTEM_TIME(3);"}) {
    CHECK(!compile(d, sql)->ok());
  }
  // Full IBM Db2 11.5 special registers + SYSDATE + DATE/TIME/YEAR/MONTH/DAY(CURRENT TIMESTAMP)
  MemoryCatalog dummyCat;
  TableDefinition dummyTab;
  dummyTab.schema = "SYSIBM";
  dummyTab.name = "SYSDUMMY1";
  dummyTab.columns.push_back({"IBMREQD", ValueType::String});
  dummyCat.tables.push_back(std::move(dummyTab));
  const std::string fullDb2Sql =
      "SELECT "
      "CURRENT DATE AS CURRENT_DATE, "
      "CURRENT_DATE AS CURRENT_DATE_WITH_UNDERSCORE, "
      "CURRENT TIME AS CURRENT_TIME, "
      "CURRENT TIMESTAMP AS CURRENT_TIMESTAMP, "
      "CURRENT_TIMESTAMP AS CURRENT_TIMESTAMP_WITH_UNDERSCORE, "
      "CURRENT TIMESTAMP(0) AS TIMESTAMP_SECONDS, "
      "CURRENT TIMESTAMP(3) AS TIMESTAMP_MILLISECONDS, "
      "CURRENT TIMESTAMP(6) AS TIMESTAMP_MICROSECONDS, "
      "CURRENT TIMEZONE AS CURRENT_TIMEZONE, "
      "LOCALTIMESTAMP AS LOCAL_TIMESTAMP, "
      "SYSDATE AS SYSDATE, "
      "CURRENT USER AS CURRENT_USER, "
      "SESSION_USER AS SESSION_USER, "
      "SYSTEM_USER AS SYSTEM_USER, "
      "CURRENT SCHEMA AS CURRENT_SCHEMA, "
      "CURRENT SERVER AS CURRENT_SERVER, "
      "CURRENT CLIENT_APPLNAME AS CLIENT_APPLNAME, "
      "CURRENT CLIENT_USERID AS CLIENT_USERID, "
      "CURRENT CLIENT_WRKSTNNAME AS CLIENT_WRKSTNNAME, "
      "CURRENT CLIENT_ACCTNG AS CLIENT_ACCTNG, "
      "CURRENT ISOLATION AS CURRENT_ISOLATION, "
      "CURRENT DEGREE AS CURRENT_DEGREE, "
      "CURRENT PATH AS CURRENT_PATH, "
      "CURRENT PACKAGE PATH AS CURRENT_PACKAGE_PATH, "
      "CURRENT LOCK TIMEOUT AS CURRENT_LOCK_TIMEOUT, "
      "CURRENT QUERY OPTIMIZATION AS CURRENT_QUERY_OPTIMIZATION, "
      "CURRENT MEMBER AS CURRENT_MEMBER, "
      "CURRENT DBPARTITIONNUM AS CURRENT_DBPARTITIONNUM, "
      "CURRENT REFRESH AGE AS CURRENT_REFRESH_AGE, "
      "CURRENT TEMPORAL SYSTEM_TIME AS TEMPORAL_SYSTEM_TIME, "
      "CURRENT TEMPORAL BUSINESS_TIME AS TEMPORAL_BUSINESS_TIME, "
      "DATE(CURRENT TIMESTAMP) AS EXTRACTED_DATE, "
      "TIME(CURRENT TIMESTAMP) AS EXTRACTED_TIME, "
      "YEAR(CURRENT TIMESTAMP) AS CURRENT_YEAR, "
      "MONTH(CURRENT TIMESTAMP) AS CURRENT_MONTH, "
      "DAY(CURRENT TIMESTAMP) AS CURRENT_DAY "
      "FROM SYSIBM.SYSDUMMY1;";
  const auto fullCompiled = compile(d, fullDb2Sql, {}, &dummyCat);
  success(*fullCompiled);
  CHECK(fullCompiled->diagnostics.empty());
  const auto fullType = [&](std::size_t idx) -> const SqlType & {
    return fullCompiled->model.types.get(projection(*fullCompiled, idx).sqlType);
  };
  CHECK(fullType(8).family == TypeFamily::Decimal);     // CURRENT TIMEZONE
  CHECK(fullType(10).family == TypeFamily::Timestamp);  // SYSDATE
  CHECK(fullType(29).family == TypeFamily::Timestamp);  // CURRENT TEMPORAL SYSTEM_TIME
  CHECK(fullType(32).family == TypeFamily::Time);       // TIME(CURRENT TIMESTAMP)
  for (const auto *extraSql : {
      "SELECT CURRENT DEFAULT TRANSFORM GROUP, CURRENT EXPLAIN MODE, CURRENT EXPLAIN SNAPSHOT, "
      "CURRENT LOCALE LC_CTYPE, CURRENT MAINTAINED TABLE TYPES FOR OPTIMIZATION, "
      "CURRENT OPTIMIZATION PROFILE FROM SYSIBM.SYSDUMMY1;"}) {
    success(*compile(d, extraSql, {}, &dummyCat));
  }
}

void db2SetSchema() {
  constexpr auto d = Dialect::Db2;
  MemoryCatalog catalog;
  catalog.tables = {
      {"APP", "SALES", "ORDERS", {{"SALES_ID", ValueType::Integer}}},
      {"APP", "Audit", "ORDERS", {{"AUDIT_ID", ValueType::String}}}};
  catalog.routines = {{"APP", "SALES", "AMOUNT_OF", 1, 1, false, false, ValueType::Integer}};
  const auto parse = [&](std::string sql) {
    return compile(d, std::move(sql), {}, &catalog, {"APP", "SALES", d});
  };
  const std::string source = R"(set current sqlid = 'Audit';
select audit_id, sales.amount_of(1), amount_of(1) from orders;
commit work;
select audit_id from orders;
rollback;
set schema=sales;
select sales_id from orders;)";
  const auto result = parse(source);
  success(*result);
  const auto root = [&](std::size_t position) -> const ModelStatement & {
    return result->model.at(result->model.roots[position] - 1);
  };
  CHECK(root(0).kind == StatementKind::Db2SetSchema);
  CHECK(root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(root(0).ext().db2Schema->kind == Db2SchemaValueKind::String && root(0).ext().db2Schema->value == "Audit");
  CHECK(root(1).context.schema == "Audit" && root(1).expressions[root(1).projections[0].expression].binding);
  CHECK(root(1).expressions[root(1).projections[1].expression].routineResolved);
  CHECK(!root(1).expressions[root(1).projections[2].expression].routineResolved);
  CHECK(root(3).context.schema == "Audit" && root(3).expressions[root(3).projections[0].expression].binding);
  CHECK(root(4).context.schema == "Audit");
  CHECK(root(6).context.schema == "SALES");
  CHECK(dumpAST(*result).find("\"db2Schema\"") != std::string::npos);
  CHECK(dumpModel(*result).find("\"db2Schema\"") != std::string::npos);
  const auto nativeSql = generateSql(result->model, d);
  CHECK(nativeSql.ok() && nativeSql.sql.find("SET SCHEMA = 'Audit'") != std::string::npos);
  success(*parse(nativeSql.sql));
  const auto formatted = formatSql(d, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("SET CURRENT SQLID") != std::string::npos);
  CHECK(formatSql(d, formatted.sql).sql == formatted.sql);
  success(*parse(formatted.sql));
  CHECK(convertSql(d, d, source).ok());
  CHECK(!convertSql(d, Dialect::Oracle, source).ok());
  CHECK(has(*parse("SET SCHEMA 'Audit'; SELECT sales_id FROM orders;"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SET SCHEMA USER; SELECT missing FROM sales.orders;"), DiagnosticCode::UnknownColumn));
  const auto unknown = parse("SET SCHEMA :host_schema; SELECT missing FROM orders; "
      "WITH local(id) AS (VALUES 3) SELECT id FROM local;");
  success(*unknown);
  CHECK(unknown->model.at(unknown->model.roots[1] - 1).context.db2SchemaUnknown);
  const auto unknownSql = generateSql(unknown->model, d);
  CHECK(unknownSql.ok() && unknownSql.sql.find("SET SCHEMA = :host_schema") != std::string::npos);
  success(*parse("SET SCHEMA \"Audit\"; SELECT audit_id FROM orders;"));
  success(*parse("SET SCHEMA future_schema;"));
  for (const auto *sql : {"SET SCHEMA '';", "SET SCHEMA 1;", "SET CURRENT SQLID sales.orders;",
       "SET SCHEMA NULL;", "SET SCHEMA CURRENT DATE;", "SET SCHEMA;", "SET CURRENT_SCHEMA SALES;"})
    CHECK(!parse(sql)->ok());
  CHECK(!parse("SET SCHEMA '" + std::string(129, 'x') + "';")->ok());
}

void exasolLocalAliasModel() {
  constexpr auto dialect = Dialect::Exasol;
  const std::string sql =
      "SELECT LOCAL.base_amount * 2 AS net, CAST(3 AS DECIMAL(8,2)) AS base_amount, "
      "LOCAL.net AS final_amount WHERE LOCAL.net > 1 ORDER BY final_amount + 1;";
  const auto verify = [&](const std::string &text) {
    const auto compiled = compile(dialect, text);
    success(*compiled);
    const auto &query = compiled->model.front();
    const auto &first = query.expressions.at(query.projections.front().expression);
    const auto &alias = query.expressions.at(first.operands.front());
    CHECK(alias.dialectOrEmpty().exasolLocalAlias && alias.outputColumn == 1);
    CHECK(compiled->source.slice(*alias.dialectOrEmpty().exasolLocalAlias) == "base_amount");
    CHECK(!alias.binding);
    const auto &type = compiled->model.types.get(alias.sqlType);
    CHECK(type.family == TypeFamily::Decimal && type.precision == 8 && type.scale == 2);
    const auto &final = query.expressions.at(query.projections.back().expression);
    CHECK(final.outputColumn == 0);
    CHECK(dumpAST(*compiled).find("\"exasolLocalAlias\":") != std::string::npos);
  };
  verify(sql);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  const auto roundtrip = compile(dialect, formatted.sql);
  success(*roundtrip);
  CHECK(dumpModel(*roundtrip).find("\"exasolLocalAlias\":") != std::string::npos);
  std::string chain = "SELECT 1 AS a0";
  for (int i = 1; i <= 2048; ++i) {
    const auto prior = "LOCAL.a" + std::to_string(i - 1);
    chain += ", " + prior + " + " + prior + " AS a" + std::to_string(i);
  }
  success(*compile(dialect, chain));
}

void exasolHierarchyModel() {
  constexpr auto dialect = Dialect::Exasol;
  const std::string source =
      "select level, connect_by_iscycle, sys_connect_by_path(dummy,'/') as tree_path "
      "from sys.dual start with dummy is null connect by nocycle level < 3";
  const auto compiled = compile(dialect, source);
  success(*compiled);
  const auto &query = compiled->model.at(0);
  CHECK(query.hierarchy && query.hierarchy->startWith && query.hierarchy->connectBy && query.hierarchy->noCycle);
  CHECK(compiled->source.slice(query.hierarchy->connectByRange) == "connect by nocycle level < 3");
  CHECK(query.tables[0].definition && query.tables[0].definition->schema == "SYS");
  const auto &level = query.expressions.at(query.projections[0].expression);
  const auto &path = query.expressions.at(query.projections[2].expression);
  CHECK(level.kind == ExprKind::HierarchyValue && level.type == ValueType::Decimal);
  CHECK(path.type == ValueType::String);
  CHECK(dumpAST(*compiled).find("\"noCycle\":true") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"noCycle\":true") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("CONNECT BY NOCYCLE") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  CHECK(!generateSql(compiled->model, Dialect::Oracle).ok());
}

void exasolSkylineModel() {
  constexpr auto dialect = Dialect::Exasol;
  const std::string sql =
      "SELECT id FROM funds WHERE active "
      "preferring (low fee plus high score) prior to inverse(label = 'green') "
      "partition by segment ORDER BY id;";
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "", "FUNDS", {{"ID", ValueType::Integer}, {"FEE", ValueType::Decimal},
      {"SCORE", ValueType::Decimal}, {"LABEL", ValueType::String}, {"SEGMENT", ValueType::String},
      {"ACTIVE", ValueType::Boolean}}, true, true});
  const auto compiled = compile(dialect, sql, {}, &catalog);
  success(*compiled);
  const auto &root = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &skyline = *root.ext().exasolSkyline;
  using Kind = ExasolPreferenceKind;
  const auto &priority = skyline.terms.at(skyline.root - 1);
  CHECK(priority.kind == Kind::PriorTo && priority.left && priority.right);
  CHECK(skyline.terms.at(priority.left - 1).kind == Kind::Group);
  CHECK(skyline.terms.at(priority.right - 1).kind == Kind::Inverse);
  for (const auto &term : skyline.terms) {
    if (term.kind == Kind::Low || term.kind == Kind::High)
      CHECK(root.expressions.at(term.expression).binding.has_value());
  }
  CHECK(skyline.partitionBy.size() == 1 && root.expressions.at(skyline.partitionBy.front()).binding.has_value());
  CHECK(compiled->source.slice(skyline.origin) ==
        "preferring (low fee plus high score) prior to inverse(label = 'green') partition by segment");
  CHECK(dumpAST(*compiled).find("\"exasolSkyline\":") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"prior-to\"") != std::string::npos);
  const auto native = generateSql(compiled->model, dialect);
  if (!native.ok()) throw std::runtime_error(native.diagnostics.front().message);
  CHECK(native.sql.find("PREFERRING") != std::string::npos);
  success(*compile(dialect, native.sql, {}, &catalog));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("PREFERRING") != std::string::npos);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  success(*compile(dialect, formatted.sql, {}, &catalog));
  const auto outline = outlineSql(dialect, sql);
  CHECK(outline.roots.size() == 1 && outlineNode(outline.roots.front().children, "PREFERRING"));

  std::string longSeries = "SELECT id FROM funds PREFERRING HIGH score";
  for (int i = 0; i < 140; ++i) longSeries += " PLUS LOW fee";
  longSeries += ';';
  const auto longModel = compile(dialect, longSeries, {}, &catalog);
  success(*longModel);
  CHECK(generateSql(longModel->model, dialect).ok());
}

void derbyCursorClauses() {
  constexpr auto dialect = Dialect::Derby;
  const std::string sql = "SELECT id FROM accounts FOR UPDATE OF balance, note WITH RS;";
  const auto compiled = compile(dialect, sql);
  success(*compiled);
  const auto &cursor = *compiled->model.at(0).ext().derbyCursor;
  CHECK(cursor.mode == DerbyCursorMode::Update && cursor.isolation == Db2Isolation::ReadStability);
  CHECK(cursor.columns.size() == 2 && cursor.columns.front() == "BALANCE");
  CHECK(compiled->source.slice(cursor.origin) == "FOR UPDATE OF balance, note WITH RS");
  CHECK(dumpModel(*compiled).find("\"isolation\":\"RS\"") != std::string::npos);
  CHECK(dumpAST(*compiled).find("\"derbyCursor\"") != std::string::npos);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));

  const auto positioned = compile(dialect, "DELETE FROM accounts WHERE CURRENT OF \"active accounts\";");
  success(*positioned);
  const auto &reference = *positioned->model.at(0).ext().currentOf;
  CHECK(reference.name == "active accounts" && reference.kind == CursorReferenceKind::Named);
  CHECK(positioned->source.slice(reference.nameOrigin) == "\"active accounts\"");
}

void derbyMergeModel() {
  constexpr auto dialect = Dialect::Derby;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "DESTINATION", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
  catalog.tables.push_back({"app", "APP", "INCOMING", {{"ID", ValueType::Integer}, {"AMOUNT", ValueType::Integer}}});
  const NameResolutionContext names{"app", "APP", dialect};
  const std::string sql =
      "MERGE INTO destination AS d USING incoming AS s ON d.id = s.id "
      "WHEN MATCHED AND s.amount < 0 THEN DELETE "
      "WHEN MATCHED THEN UPDATE SET s.amount = s.amount "
      "WHEN NOT MATCHED THEN INSERT(id, amount) VALUES(s.id,s.amount);";
  const auto parsed = compile(dialect, sql, {}, &catalog, names);
  success(*parsed);
  const auto &merge = parsed->model.at(0);
  CHECK(merge.kind == StatementKind::Merge && merge.mergeClauses.size() == 3 && merge.targetTable);
  CHECK(merge.mergeClauses[0].action == MergeAction::Delete && merge.mergeClauses[0].condition);
  const auto &update = merge.mergeClauses[1].assignments.at(0);
  const auto &destination = merge.expressions.at(update.targets.at(0));
  CHECK(destination.name.front() == "S" && destination.binding->table == *merge.targetTable);
  CHECK(merge.expressions.at(update.value).binding->table != *merge.targetTable);
  CHECK(merge.mergeClauses[2].action == MergeAction::Insert && merge.mergeClauses[2].values.size() == 2);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());

  const auto function = compile(dialect,
      "MERGE INTO destination d USING TABLE(SYSCS_DIAG.SPACE_TABLE('APP','DESTINATION')) s "
      "ON d.id = s.NUMALLOCATEDPAGES WHEN MATCHED THEN DELETE", {}, &catalog, names);
  success(*function);
  const auto &query = function->model.at(0);
  const auto &source = query.tables.at(1);
  CHECK(source.derbyTableFunction && source.alias == "S" && source.definition && source.definition->arityKnown);
  const auto &call = query.expressions.at(source.derbyTableFunction);
  CHECK(call.kind == ExprKind::Call && call.routineKind == RoutineKind::TableFunction && call.operands.size() == 2);
  CHECK(source.definition->columns.at(2).name == "NUMALLOCATEDPAGES" &&
        source.definition->columns.at(2).sqlType->bits == 64);
  CHECK(dumpAST(*function).find("\"derbyTableFunction\"") != std::string::npos);
  CHECK(dumpModel(*function).find("\"derbyTableFunction\"") != std::string::npos);
  const auto formattedFunction = formatSql(dialect, function->source.text());
  CHECK(formattedFunction.ok() && formattedFunction.syntaxSupported);
  success(*compile(dialect, formattedFunction.sql, {}, &catalog, names));
}

void derbyTriggerScopes() {
  constexpr auto dialect = Dialect::Derby;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "APP", "ACCOUNTS", {{"BALANCE", ValueType::Integer}}, true, true});
  NameResolutionContext names;
  names.database = "app";
  names.schema = "APP";
  const std::string source =
      "CREATE TRIGGER audit AFTER UPDATE OF balance ON accounts "
      "REFERENCING NEW AS shared_row OLD ROW AS shared_row FOR EACH ROW MODE DB2SQL "
      "WHEN (shared_row.balance > 0) VALUES shared_row.balance;";
  const auto compiled = compile(dialect, source, {}, &catalog, names);
  success(*compiled);
  const auto &root = compiled->model.at(compiled->model.roots.front() - 1);
  const auto &trigger = *root.trigger;
  CHECK(trigger.derby->transitions.size() == 2 && trigger.derby->db2SqlMode);
  CHECK(compiled->source.slice(trigger.derby->transitions[1].origin) == "OLD ROW AS shared_row");
  CHECK(root.tables.size() == 1 && root.tables.front().rowVersion == DmlRowVersion::Old);
  CHECK(trigger.body.size() == 1);
  const auto &body = compiled->model.at(trigger.body.front() - 1);
  const auto field = std::find_if(body.expressions.begin(), body.expressions.end(), [](const auto &expression) {
    return expression.binding.has_value();
  });
  CHECK(field != body.expressions.end() && field->binding->scope == root.id);
  CHECK(dumpAST(*compiled).find("\"derby\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"rowVersion\":\"old\"") != std::string::npos);
  const auto nativeSql = generateSql(compiled->model, dialect);
  if (!nativeSql.ok()) throw std::runtime_error(nativeSql.diagnostics.front().message);
  CHECK(nativeSql.sql.find("MODE DB2SQL") != std::string::npos);
  success(*compile(dialect, nativeSql.sql, {}, &catalog, names));
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
}

void trinoRowFields() {
  constexpr auto dialect = Dialect::Trino;
  const std::string source = "WITH t(payload) AS (SELECT CAST(ROW(ROW(20, 'east')) AS "
      "ROW(item ROW(rating INTEGER, label VARCHAR)))) SELECT t.payload.item.rating, "
      "(CAST(ROW(ROW(10)) AS ROW(item ROW(rating BIGINT)))).item.rating, "
      "MAP(ARRAY['east'], ARRAY[ROW(1, TRUE)])['east'][2] FROM t;";
  for (const auto extension : {SqlExtension::None, SqlExtension::PrestoSql}) {
    LanguageOptions options;
    options.extension = extension;
    const auto compiled = compile(dialect, source, options);
    success(*compiled);
    const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
    const auto &qualified = query.expressions.at(query.projections[0].expression);
    CHECK(qualified.binding && qualified.dialectOrEmpty().trinoRowColumnParts == 2);
    CHECK(compiled->source.slice(qualified.dialectOrEmpty().trinoNameRanges->back()) == "rating");
    CHECK(compiled->model.types.get(qualified.sqlType).bits == 32);
    const auto &direct = query.expressions.at(query.projections[1].expression);
    CHECK(direct.kind == ExprKind::TrinoRowField && compiled->model.types.get(direct.sqlType).bits == 64);
    const auto &indexed = query.expressions.at(query.projections[2].expression);
    CHECK(compiled->model.types.get(indexed.sqlType).family == TypeFamily::Boolean);
    CHECK(dumpAST(*compiled).find("\"trino-row-field\"") != std::string::npos);
    CHECK(dumpModel(*compiled).find("\"trinoRowColumnParts\":2") != std::string::npos);
    FormatOptions format;
    format.language = options;
    const auto formatted = formatSql(dialect, source, {}, format);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    success(*compile(dialect, formatted.sql, options));
    const auto expanded = compile(dialect,
        "WITH records(payload) AS (SELECT CAST(ROW(1,TRUE) AS ROW(item_id BIGINT, ready BOOLEAN))) "
        "SELECT records.payload.* AS (renamed, ready_flag), records.* AS (original) FROM records ORDER BY 2, renamed", options);
    success(*expanded);
    const auto &rowQuery = expanded->model.at(expanded->model.roots.back() - 1);
    CHECK(rowQuery.hasCompositeExpansion && rowQuery.projections.size() == 2);
    const auto &expandedRow = *rowQuery.projections[0].compositeFields;
    CHECK(expandedRow.columns.size() == 2 && expandedRow.columns.front().name == "RENAMED");
    CHECK(expandedRow.columns[0].sqlType->bits == 64 && expandedRow.columns[1].type == ValueType::Boolean);
    const auto &expandedRelation = rowQuery.projections[1];
    CHECK(expandedRelation.trinoWildcardRelations.size() == 1 && expandedRelation.trinoWildcardColumns.size() == 1);
    CHECK(expandedRelation.compositeFields->columns.front().name == "ORIGINAL");
    const auto &ordinal = rowQuery.expressions.at(rowQuery.orderBy.front().expression);
    CHECK(ordinal.outputColumn == 0 && ordinal.extraOrEmpty().expandedOutputField == 2);
    CHECK(expanded->model.types.get(ordinal.sqlType).family == TypeFamily::Boolean);
    const auto &alias = rowQuery.expressions.at(rowQuery.orderBy.back().expression);
    CHECK(alias.outputColumn == 0 && alias.extraOrEmpty().expandedOutputField == 1);
    CHECK(dumpAST(*expanded).find("\"trinoWildcardAliases\"") != std::string::npos);
    CHECK(dumpModel(*expanded).find("\"trino-row-wildcard\"") != std::string::npos);
    CHECK(!generateSql(expanded->model, Dialect::PostgreSQL).ok());
    const auto formattedRow = formatSql(dialect,
        "select cast(row(1,true) as row(a bigint,b boolean)).* as (id,flag)", {}, format);
    CHECK(formattedRow.ok() && formattedRow.syntaxSupported);
    success(*compile(dialect, formattedRow.sql, options));
  }
  const std::string invalid = "SELECT CAST(ROW(1) AS ROW(present BIGINT)).missing;";
  const auto missing = compile(dialect, invalid);
  CHECK(!missing->ok() && has(*missing, DiagnosticCode::UnknownColumn));
  CHECK(missing->source.slice(missing->diagnostics.front().range) == "missing");
}
