#include "compiler_test_common.hpp"

void postgresPaginationExpressions() {
  const auto pg=Dialect::PostgreSQL;
  for (const auto *sql:{
      "SELECT 17 LIMIT 1+1 OFFSET NULL;",
      "SELECT 17 OFFSET (1-1) ROWS FETCH FIRST ABS(-1) ROW ONLY;",
      "SELECT 17 ORDER BY 1 OFFSET 1-1 FETCH FIRST (1+1) ROWS WITH TIES;"}) {
    const auto parsed=compile(pg,sql);
    success(*parsed);
    for (const bool compact:{false,true}) {
      GenerationOptions options;
      options.compactExpressions=compact;
      const auto generated=generateSql(parsed->model,pg,options);
      CHECK(generated.ok());
      success(*compile(pg,generated.sql));
    }
    const auto formatted=formatSql(pg,sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(pg,formatted.sql).sql==formatted.sql);
  }
  const auto arithmetic=compile(pg,"SELECT 17 LIMIT 1+1 OFFSET NULL;");
  success(*arithmetic);
  const auto &q=arithmetic->model.front();
  CHECK(q.expressions.at(q.limit).kind==ExprKind::Binary);
  CHECK(q.expressions.at(q.limit).value=="+");
  CHECK(q.expressions.at(q.offset).kind==ExprKind::Null);
  const auto prepared=compile(pg,"SELECT 17 LIMIT $1 OFFSET $2;");
  success(*prepared);
  const auto &parameters=prepared->model.front();
  CHECK(prepared->model.types.get(parameters.expressions.at(parameters.limit).sqlType).bits==64);
  CHECK(prepared->model.types.get(parameters.expressions.at(parameters.offset).sqlType).bits==64);
  MemoryCatalog catalog;
  catalog.tables={{"audit","public","audit_items",{{"item_id",ValueType::Integer}},true,true}};
  const auto local=compile(pg,"SELECT item_id FROM audit_items LIMIT item_id;",{},&catalog,{"audit","public",pg});
  CHECK(local->syntaxValid && has(*local,DiagnosticCode::InvalidQueryShape));
  const auto correlated=compile(pg,"SELECT (SELECT 17 LIMIT audit_items.item_id) FROM audit_items;",
      {},&catalog,{"audit","public",pg});
  success(*correlated);
  const auto inner=projection(*correlated).query;
  const auto &child=correlated->model.queries.at(inner-1);
  CHECK(child.expressions.at(child.limit).binding->scope!=child.id);
}

void sqlitePaginationExpressions() {
  const auto sqlite=Dialect::SQLite;
  for (const auto *sql:{"SELECT 17 LIMIT -1 OFFSET -1;","SELECT 17 LIMIT 1-1,1+1;",
                        "SELECT 17 LIMIT ABS(-1);","SELECT 17 LIMIT 1.0;"}) {
    const auto parsed=compile(sqlite,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,sqlite);
    CHECK(generated.ok());
    success(*compile(sqlite,generated.sql));
    const auto formatted=formatSql(sqlite,sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(sqlite,formatted.sql).sql==formatted.sql);
  }
  const auto comma=compile(sqlite,"SELECT 17 LIMIT 0,1+1;");
  success(*comma);
  const auto &q=comma->model.front();
  CHECK(q.limitSyntax==LimitSyntax::CommaLimit);
  CHECK(q.expressions.at(q.offset).value=="0");
  CHECK(q.expressions.at(q.limit).kind==ExprKind::Binary);
  MemoryCatalog catalog;
  catalog.tables={{"owned","main","audit_items",{{"item_id",ValueType::Integer},{"TRUE",ValueType::Integer}},true,true}};
  const auto boolean=compile(sqlite,"SELECT item_id FROM audit_items LIMIT TRUE;",{},&catalog,{"owned","main",sqlite});
  success(*boolean);
  CHECK(boolean->model.front().expressions.at(boolean->model.front().limit).kind==ExprKind::Boolean);
  const auto outer=compile(sqlite,"SELECT (SELECT 17 LIMIT audit_items.item_id) FROM audit_items;",
      {},&catalog,{"owned","main",sqlite});
  CHECK(outer->syntaxValid && has(*outer,DiagnosticCode::UnknownColumn));
}

void postgresRelationColumnAliases() {
  constexpr auto pg = Dialect::PostgreSQL;
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "", "orders", {{"id", ValueType::Integer}, {"label", ValueType::String},
                                              {"amount", ValueType::Decimal}}});
  auto &original = catalog.tables.front();
  original.primaryKeyKnown = true;
  original.primaryKey = {"id"};
  original.strictUniqueKeys = {{"label", "id"}};
  const std::string sql = "SELECT a.label, a.id, a.amount, b.id FROM orders AS a(label, id) "
                          "JOIN orders AS b ON a.label = b.id";
  const auto parsed = compile(pg, sql, {}, &catalog);
  success(*parsed);
  const auto &a = parsed->model.front().tables.front();
  CHECK(a.columnAliases == std::vector<std::string>({"label", "id"}));
  CHECK(a.definition && a.definition->columns.size() == 3);
  CHECK(a.definition->primaryKey == std::vector<std::string>{"label"});
  CHECK(a.definition->strictUniqueKeys.at(0) == std::vector<std::string>({"id", "label"}));
  CHECK(a.definition->columns.at(0).type == ValueType::Integer);
  CHECK(a.definition->columns.at(1).type == ValueType::String);
  CHECK(original.columns.front().name == "id" && original.primaryKey.front() == "id");
  for (std::size_t i = 0; i < 4; ++i) {
    const auto &reference = projection(*parsed, i).binding;
    CHECK(reference && reference->table == i / 3 && reference->column == i % 3);
  }
  const auto generated = generateSql(parsed->model, pg);
  CHECK(generated.ok());
  const auto roundTrip = compile(pg, generated.sql, {}, &catalog);
  success(*roundTrip);
  CHECK(roundTrip->model.front().tables.front().columnAliases == a.columnAliases);
  CHECK(!generateSql(parsed->model, Dialect::MySQL).ok());
  CHECK(!compile(Dialect::MySQL, sql)->ok());
  const auto formatted = formatSql(pg, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(pg, formatted.sql, {}, &catalog));
  CHECK(formatSql(pg, formatted.sql).sql == formatted.sql);
  const auto offline = compile(pg, "SELECT x.key_id, x.other FROM events x(key_id)");
  success(*offline);
  const auto &shape = offline->model.front().tables.front().definition;
  CHECK(shape && !shape->complete && !shape->arityKnown && shape->columns.front().name == "key_id");
  LanguageOptions options;
  options.limits.columnsPerQuery = 1;
  CHECK(has(*compile(pg, "SELECT * FROM orders AS x(a,b)", options), DiagnosticCode::ResourceLimit));
}

void postgresAnonymousDerivedTables() {
  const auto pg=Dialect::PostgreSQL;
  const auto parsed=compile(pg,"SELECT item_id FROM (SELECT 17 AS item_id);");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(q.tables.front().alias.empty() && q.tables.front().name.empty());
  CHECK(q.tables.front().query && projection(*parsed).binding);
  CHECK(projection(*parsed).binding->table==0 && projection(*parsed).binding->column==0);
  const auto generated=generateSql(parsed->model,pg);
  CHECK(generated.ok());
  success(*compile(pg,generated.sql));
  CHECK(!generateSql(parsed->model,Dialect::MySQL).ok());
  const auto values=compile(pg,"SELECT column1 FROM (VALUES(17),(23));");
  success(*values);
  CHECK(projection(*values).binding.has_value());
  CHECK(values->model.front().tables.front().definition->columns.front().name=="column1");
  const auto lateral=compile(pg,
      "SELECT next_id FROM (SELECT 17 AS item_id) items CROSS JOIN LATERAL (SELECT items.item_id+1 AS next_id);");
  success(*lateral);
  CHECK(lateral->model.front().tables[1].alias.empty());
  CHECK(projection(*lateral).binding && projection(*lateral).binding->table==1);
  const auto formatted=formatSql(pg,generated.sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(pg,formatted.sql).sql==formatted.sql);
}

void tiDbRecovery() {
  constexpr auto dialect = Dialect::TiDB;
  using Action = TiDbRecoveryAction;
  const NameResolutionContext names{"app", "", dialect};
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "current_orders", {{"id", ValueType::Integer}}});
  const auto test = [&](const char *sql, Action action) {
    const auto parsed = compile(dialect, sql, {}, &catalog, names);
    success(*parsed);
    const auto &statement = parsed->model.front();
    CHECK(statement.kind == StatementKind::TiDbRecovery && statement.tiDbRecovery->action == action);
    CHECK(statement.transactionEffect == TransactionEffect::ImplicitCommit);
    const auto generated = generateSql(parsed->model, dialect);
    CHECK(generated.ok() && !generateSql(parsed->model, Dialect::MySQL).ok());
    const auto regenerated = compile(dialect, generated.sql, {}, &catalog, names);
    success(*regenerated);
    CHECK(regenerated->model.front().tiDbRecovery->historicalName == statement.tiDbRecovery->historicalName);
    CHECK(regenerated->model.front().tiDbRecovery->job == statement.tiDbRecovery->job);
    CHECK(regenerated->model.front().tiDbRecovery->newName == statement.tiDbRecovery->newName);
    const auto formatted = formatSql(dialect, sql);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
    CHECK(formatted.sql.find(action == Action::RecoverTable || action == Action::RecoverJob
          ? "RECOVER" : "FLASHBACK") == 0);
    CHECK(dumpAST(*parsed).find("\"tiDbRecovery\"") != std::string::npos);
    CHECK(dumpModel(*parsed).find("\"tiDbRecovery\"") != std::string::npos);
  };
  test("recover table archive.orders 7;", Action::RecoverTable);
  test("recover table by job 9223372036854775807;", Action::RecoverJob);
  test("flashback table current_orders to recover;", Action::FlashbackTable);
  test("flashback schema original to renamed;", Action::FlashbackDatabase);

  ScriptContext context(dialect, &catalog, names);
  const auto dropped = compile(dialect, "DROP TABLE current_orders;", {}, &context, names);
  success(*dropped);
  CHECK(!context.observe(dropped->model, dropped->model.roots.front()));
  CHECK(!context.findTable(names, {"current_orders"}));
  auto restored = compile(dialect, "RECOVER TABLE current_orders;", {}, &context, names);
  success(*restored);
  CHECK(!context.observe(restored->model, restored->model.roots.front()));
  CHECK(context.findTable(names, {"current_orders"}));
  CHECK(!context.findTable(names, {"current_orders"})->complete);
  success(*compile(dialect, "SELECT unknown_historical_column FROM current_orders;", {}, &context, names));
  const auto occupied = compile(dialect, "FLASHBACK TABLE old_name TO current_orders;", {}, &context, names);
  CHECK(has(*occupied, DiagnosticCode::InvalidQueryShape));
  CHECK(occupied->source.slice(occupied->diagnostics.front().range) == "current_orders");
}

void tidbNativeGrammarEdges() {
  const auto dynamic=compile(Dialect::TiDB,"SELECT NOW(1+1),NOW('3'),NOW(NULL),NOW(000006),NOW(-0);");
  success(*dynamic);
  CHECK(projection(*dynamic).kind==ExprKind::Call);
  CHECK(!dynamic->model.types.get(projection(*dynamic).sqlType).precision);
  CHECK(dynamic->model.types.get(projection(*dynamic,2).sqlType).precision==0);
  CHECK(dynamic->model.types.get(projection(*dynamic,2).sqlType).nullability==Nullability::NotNull);
  CHECK(dynamic->model.types.get(projection(*dynamic,3).sqlType).precision==6);
  const auto negative=compile(Dialect::TiDB,"SELECT NOW(-1);");
  CHECK(negative->syntaxValid && has(*negative,DiagnosticCode::InvalidQueryShape));
  const auto modifiers=compile(Dialect::TiDB,"SELECT SUM(DISTINCT ALL 17),AVG(DISTINCTROW ALL 23),STD(DISTINCTROW ALL 17);");
  success(*modifiers);
  for (std::size_t i=0;i<3;++i)CHECK(projection(*modifiers,i).distinct);
  const auto modifierSql=generateSql(modifiers->model,Dialect::TiDB);
  CHECK(modifierSql.ok());
  success(*compile(Dialect::TiDB,modifierSql.sql));
  LanguageOptions noBackslash;
  noBackslash.mysqlNoBackslashEscapes=true;
  success(*compile(Dialect::TiDB,"SELECT 'item' LIKE 'i%' ESCAPE '';",noBackslash));
  const auto unicode=compile(Dialect::TiDB,"SELECT 'item' LIKE 'i%' ESCAPE '§';");
  CHECK(unicode->syntaxValid && has(*unicode,DiagnosticCode::InvalidQueryShape));
  for (const auto *sql:{"ALTER TABLE audit_items ALTER COLUMN id SET DEFAULT (17+23);",
                        "ALTER TABLE audit_items ALTER COLUMN created_at SET DEFAULT (NOW());"}) {
    const auto parsed=compile(Dialect::TiDB,sql);
    success(*parsed);
    CHECK(parsed->model.front().ddl->actions.front().defaultParenthesized);
    const auto generated=generateSql(parsed->model,Dialect::TiDB);
    CHECK(generated.ok() && generated.sql.find(" SET DEFAULT (")!=std::string::npos);
    success(*compile(Dialect::TiDB,generated.sql));
    auto corrupt=parsed->model;
    corrupt.queries.front().ddl->actions.front().defaultParenthesized=false;
    const auto rejected=generateSql(corrupt,Dialect::TiDB);
    CHECK(!rejected.ok() && rejected.sql.empty());
  }
}

void mysqlNativeFunctionSpacing() {
  for (auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB}) {
    LanguageOptions mode;
    mode.mysqlIgnoreSpace=true;
    for (const auto *sql:{"SELECT SUM (ALL 17);","SELECT CURDATE ();","SELECT CAST (17 AS SIGNED);"}) {
      const auto ordinary=compile(dialect,sql);
      CHECK(!ordinary->syntaxValid && has(*ordinary,DiagnosticCode::UnsupportedSyntax));
      const auto enabled=compile(dialect,sql,mode);
      success(*enabled);
      const auto generated=generateSql(enabled->model,dialect);
      CHECK(generated.ok());
      success(*compile(dialect,generated.sql));
    }
    const auto comment=compile(dialect,"SELECT SUM/**/(ALL 17);",mode);
    if (dialect==Dialect::MariaDB) success(*comment);
    else CHECK(!comment->syntaxValid && has(*comment,DiagnosticCode::UnsupportedSyntax));
    const auto generic=compile(dialect,"SELECT audit_tools.sum (17);");
    success(*generic);
    CHECK(projection(*generic).name.size()==2 && callKind(projection(*generic),dialect)==RoutineKind::Unknown);
    const auto invalid=compile(dialect,"SELECT CURDATE (1);",mode);
    CHECK(!invalid->syntaxValid && has(*invalid,DiagnosticCode::ExpectedToken));
  }
}

void explicitFunctionAll() {
  for (auto dialect:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::Oracle,
                    Dialect::SQLite,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto from=dialect==Dialect::Oracle?" FROM dual":"";
    const auto parsed=compile(dialect,std::string("SELECT SUM(ALL 17)")+from+";");
    const auto normal=compile(dialect,std::string("SELECT SUM(17)")+from+";");
    success(*parsed);success(*normal);
    CHECK(projection(*parsed).kind==ExprKind::Call && !projection(*parsed).distinct && projection(*parsed).operands.size()==1);
    const auto generated=generateSql(parsed->model,dialect);
    CHECK(generated.ok() && generated.sql==generateSql(normal->model,dialect).sql);
    success(*compile(dialect,generated.sql));
  }
  for (auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto parsed=compile(dialect,"SELECT BIT_AND(17),JSON_ARRAYAGG(17),JSON_OBJECTAGG('item',17),STD(17);");
    success(*parsed);
    for (std::size_t i=0;i<4;++i)CHECK(callKind(projection(*parsed,i),dialect)==RoutineKind::Aggregate);
  }
  const auto maria=compile(Dialect::MariaDB,"SELECT JSON_ARRAYAGG(DISTINCT 17);");
  success(*maria);
  CHECK(generateSql(maria->model,Dialect::MariaDB).ok());
  const auto incompatible=generateSql(maria->model,Dialect::MySQL);
  CHECK(!incompatible.ok() && incompatible.sql.empty());
  const auto tidb=compile(Dialect::TiDB,"SELECT STD(DISTINCT 17);");
  success(*tidb);
  CHECK(!generateSql(tidb->model,Dialect::MariaDB).ok());
}

void oracleAnonymousInlineViews() {
  const auto parsed=compile(Dialect::Oracle,
      "SELECT item_id,event_id FROM (SELECT 17 AS item_id FROM dual) "
      "CROSS JOIN (SELECT 23 AS event_id FROM dual);");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(q.tables.size()==2 && q.tables[0].alias.empty() && q.tables[1].alias.empty());
  CHECK(q.projections.size()==2);
  CHECK(projection(*parsed).binding && projection(*parsed,1).binding);
  const auto generated=generateSql(parsed->model,Dialect::Oracle);
  CHECK(generated.ok());
  success(*compile(Dialect::Oracle,generated.sql));
  CHECK(!generateSql(parsed->model,Dialect::MySQL).ok());
  const auto ambiguous=compile(Dialect::Oracle,
      "SELECT item_id FROM (SELECT 17 AS item_id FROM dual),(SELECT 23 AS item_id FROM dual);");
  CHECK(ambiguous->syntaxValid && has(*ambiguous,DiagnosticCode::AmbiguousColumn));
}

void sqlitePredicatePrecedence() {
  const auto parsed=compile(Dialect::SQLite,"SELECT 2=0 LIKE '0',2=0 IN (0),2 BETWEEN 0=0 AND 3,2 BETWEEN 0 AND 3=1;");
  success(*parsed);
  const auto &q=parsed->model.front();
  CHECK(projection(*parsed).value=="LIKE");
  CHECK(q.expressions.at(projection(*parsed).operands[0]).value=="=");
  CHECK(projection(*parsed,1).kind==ExprKind::In);
  CHECK(q.expressions.at(projection(*parsed,1).operands[0]).value=="=");
  CHECK(projection(*parsed,2).kind==ExprKind::Between);
  CHECK(q.expressions.at(projection(*parsed,2).operands[1]).value=="=");
  CHECK(projection(*parsed,3).kind==ExprKind::Binary && projection(*parsed,3).value=="=");
  CHECK(q.expressions.at(projection(*parsed,3).operands[0]).kind==ExprKind::Between);
  const auto generated=generateSql(parsed->model,Dialect::SQLite);
  CHECK(generated.ok());
  success(*compile(Dialect::SQLite,generated.sql));
}

void mysqlRegexpGrammar() {
  for (auto d : {Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto parsed=compile(d,"SELECT 'item' RLIKE '^i',NULL NOT REGEXP '^i' FROM audit_items WHERE NOT label REGEXP '^i' AND item_id=17;");
    success(*parsed);
    const auto &q=parsed->model.front();
    CHECK(projection(*parsed).kind==ExprKind::Binary && projection(*parsed).value=="REGEXP");
    CHECK(projection(*parsed,1).value=="NOT REGEXP");
    CHECK(parsed->model.types.get(projection(*parsed,1).sqlType).nullability==Nullability::Nullable);
    const auto &condition=q.expressions.at(q.where);
    CHECK(condition.value=="AND");
    const auto &negation=q.expressions.at(condition.operands.front());
    CHECK(negation.kind==ExprKind::Unary && negation.value=="NOT");
    CHECK(q.expressions.at(negation.operands.front()).value=="REGEXP");
    const auto generated=generateSql(parsed->model,d);
    CHECK(generated.ok());
    success(*compile(d,generated.sql));
    CHECK(!generateSql(parsed->model,Dialect::PostgreSQL).ok());
    // Regex syntax and collation rules differ even within the MySQL family.
    CHECK(!generateSql(parsed->model,d==Dialect::MySQL?Dialect::MariaDB:Dialect::MySQL).ok());
  }
  const auto maria=compile(Dialect::MariaDB,"SELECT 2=0 REGEXP '^0$',2=0 LIKE '0',2=0 IN (0),2=0 IS NULL;");
  success(*maria);
  const auto &query=maria->model.front();
  for (std::size_t i=0;i<3;++i) {
    const auto &comparison=projection(*maria,i);
    CHECK(comparison.kind==ExprKind::Binary && comparison.value=="=");
    const auto &predicate=query.expressions.at(comparison.operands[1]);
    CHECK(predicate.kind==(i==2?ExprKind::In:ExprKind::Binary));
  }
  CHECK(projection(*maria,3).kind==ExprKind::IsNull);
  CHECK(query.expressions.at(projection(*maria,3).operands[0]).value=="=");
  const auto roundTrip=generateSql(maria->model,Dialect::MariaDB);
  CHECK(roundTrip.ok());
  success(*compile(Dialect::MariaDB,roundTrip.sql));
  const auto mysql=compile(Dialect::MySQL,"SELECT 2=0 LIKE '0';");
  success(*mysql);
  CHECK(projection(*mysql).value=="=");
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto boundaries=compile(dialect,
        "SELECT 0=0 BETWEEN 0 AND 1, 0 BETWEEN 0 AND 1=1, "
        "0 BETWEEN 0 AND 1 BETWEEN 0 AND 0, 0=0 IS TRUE;");
    success(*boundaries);
    const auto &expressions=boundaries->model.front().expressions;
    CHECK(projection(*boundaries,0).value=="=");
    CHECK(expressions.at(projection(*boundaries,0).operands[1]).kind==ExprKind::Between);
    CHECK(projection(*boundaries,1).value=="=");
    CHECK(expressions.at(projection(*boundaries,1).operands[0]).kind==ExprKind::Between);
    CHECK(projection(*boundaries,2).kind==ExprKind::Between);
    CHECK(expressions.at(projection(*boundaries,2).operands[2]).kind==ExprKind::Between);
    CHECK(projection(*boundaries,3).kind==ExprKind::TruthTest);
    CHECK(expressions.at(projection(*boundaries,3).operands[0]).value=="=");
  }
}

void postgresNonAssociativeExpressions() {
  for (const auto sql:{"SELECT TRUE BETWEEN 17=17 AND TRUE;",
                       "SELECT TRUE BETWEEN 17 IS DISTINCT FROM 23 AND TRUE;"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    success(*parsed);
    const auto &between=projection(*parsed);
    CHECK(between.kind==ExprKind::Between);
    const auto &low=parsed->model.front().expressions.at(between.operands[1]);
    CHECK(low.kind==ExprKind::Binary && (low.value=="=" || low.value=="IS DISTINCT FROM"));
    const auto generated=generateSql(parsed->model,Dialect::PostgreSQL);
    CHECK(generated.ok());
    success(*compile(Dialect::PostgreSQL,generated.sql));
  }
  for (const auto sql:{"SELECT 17=23=29;","SELECT TRUE IS DISTINCT FROM FALSE ISNULL;",
                       "SELECT 17 BETWEEN 0 AND 23 IN(TRUE);",
                       "SELECT TRUE BETWEEN 17 IN(17) AND TRUE;"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    CHECK(!parsed->syntaxValid && has(*parsed,DiagnosticCode::ExpectedToken));
  }
  for (const auto sql:{"SELECT TRUE IS TRUE IS TRUE;","SELECT NULL ISNULL ISNULL;",
                       "SELECT 17 IN(17) IN(TRUE);","SELECT 17=ANY(ARRAY[17])=TRUE;"})
    success(*compile(Dialect::PostgreSQL,sql));
  // Fixed-token IN chains are legal; recursive comparisons are not.
  CHECK(compile(Dialect::MySQL,"SELECT 17=23=29;")->syntaxValid);
}

void sqlServerProjectionAliases() {
  MemoryCatalog catalog;
  catalog.tables={{"owned","dbo","audit_items",{{"item_id",ValueType::Integer},{"TRUE",ValueType::Integer},{"FALSE",ValueType::Integer}},true,true}};
  NameResolutionContext context{"owned","dbo",Dialect::SQLServer};
  const auto named=compile(Dialect::SQLServer,"SELECT flag=item_id,TRUE,FALSE FROM audit_items;",{},&catalog,context);
  success(*named);
  CHECK(named->model.front().projections[0].alias=="flag");
  for (std::size_t i=0;i<3;++i) {
    CHECK(projection(*named,i).kind==ExprKind::Name);
    CHECK(projection(*named,i).binding.has_value());
  }
  for (const auto sql:{"SELECT flag=17,other=23;","SELECT 'field label'=17;",
                       "SELECT [field label]=17;","SELECT TRUE=17,FALSE=23;",
                       "SELECT 17 AS 'field label';","SELECT 17 'field label';"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    CHECK(!parsed->model.front().projections.front().alias.empty());
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
    const auto formatted=formatSql(Dialect::SQLServer,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLServer,formatted.sql));
  }
  const auto assignment = compile(Dialect::SQLServer, "DECLARE @flag INT; SELECT @flag=17;");
  CHECK(assignment->ok() && assignment->model.at(assignment->model.roots.back() - 1).sqlServerAssignsFromSelect());
  CHECK(!compile(Dialect::SQLServer,"SELECT flag=17 AS other;")->syntaxValid);
  CHECK(!compile(Dialect::SQLServer,"UPDATE audit_items SET item_id=17 OUTPUT flag=inserted.item_id;")->ok());
}

void postgresqlOptionalDdlNames() {
  for (const auto *sql:{"CREATE TABLE audit_empty();",
                        "CREATE TEMP TABLE audit_empty();",
                        "CREATE UNLOGGED TABLE audit_empty();",
                        "CREATE INDEX ON audit_items(item_id);",
                        "CREATE UNIQUE INDEX ON audit_items(item_id DESC) WHERE item_id>17;",
                        "CREATE INDEX ON audit_items USING \"btree\"(item_id);",
                        "CREATE INDEX ON owned.audit_items USING btree(item_id);"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    success(*parsed);
    CHECK(parsed->model.front().ddl.has_value());
    const auto generated=generateSql(parsed->model,Dialect::PostgreSQL);
    CHECK(generated.ok());
    success(*compile(Dialect::PostgreSQL,generated.sql));
    for (const auto target:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase,
                            Dialect::SQLite,Dialect::SQLServer,Dialect::Oracle}) {
      const auto rejected=generateSql(parsed->model,target);
      CHECK(!rejected.ok());
      CHECK(rejected.sql.empty());
    }
  }
  const auto empty=compile(Dialect::PostgreSQL,"CREATE TABLE audit_empty();");
  CHECK(empty->model.front().ddl->definitions.empty());
  const auto unnamed=compile(Dialect::PostgreSQL,"CREATE INDEX ON audit_items(item_id);");
  CHECK(unnamed->model.front().ddl->name.empty());
  for (const auto *sql:{"CREATE INDEX ON audit_items((17));",
                        "CREATE INDEX ON audit_items((item_id+17));",
                        "CREATE INDEX ON audit_items(ABS(item_id));",
                        "CREATE INDEX ON audit_items(CAST(item_id AS INT));",
                        "CREATE INDEX ON audit_items((item_id::INT));",
                        "CREATE INDEX ON audit_items((audit_items.item_id));"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::PostgreSQL);
    CHECK(generated.ok());
    success(*compile(Dialect::PostgreSQL,generated.sql));
  }
  auto invalid=unnamed->model;
  invalid.queries.front().ddl->ifNotExists=true;
  const auto rejected=generateSql(invalid,Dialect::PostgreSQL);
  CHECK(!rejected.ok());
  CHECK(rejected.sql.empty());
  invalid=unnamed->model;
  invalid.queries.front().ddl->indexMethod={"pg_catalog","btree"};
  const auto invalidMethod=generateSql(invalid,Dialect::PostgreSQL);
  CHECK(!invalidMethod.ok() && invalidMethod.sql.empty());
  for (const auto *sql:{"CREATE TABLE audit_empty;","CREATE TABLE audit_empty(,);",
                        "CREATE TABLE audit_empty() AS SELECT 17;",
                        "CREATE TABLE audit_items(item_id INT) AS SELECT 17;",
                        "CREATE INDEX IF NOT EXISTS ON audit_items(item_id);",
                        "CREATE INDEX owned.audit_idx ON audit_items(item_id);",
                        "CREATE INDEX ON audit_items USING pg_catalog.btree(item_id);",
                        "CREATE INDEX ON audit_items(17);",
                        "CREATE INDEX ON audit_items(NULL);",
                        "CREATE INDEX ON audit_items(TRUE);",
                        "CREATE INDEX ON audit_items(item_id+17);",
                        "CREATE INDEX ON audit_items((item_id)+17);",
                        "CREATE INDEX ON audit_items(ABS(item_id)+17);",
                        "CREATE INDEX ON audit_items(item_id::INT);",
                        "CREATE INDEX ON audit_items(ROW(item_id));",
                        "CREATE INDEX ON audit_items(audit_items.item_id);",
                        "CREATE INDEX ON audit_items(SUM(item_id) FILTER(WHERE item_id>0));"})
    CHECK(!compile(Dialect::PostgreSQL,sql)->syntaxValid);
  const auto concurrent = compile(Dialect::PostgreSQL, "CREATE INDEX CONCURRENTLY ON audit_items(item_id);");
  CHECK(concurrent->ok() && concurrent->model.at(0).transactionEffect == TransactionEffect::ForbiddenInTransaction);
  {
    MemoryCatalog indexCatalog;
    indexCatalog.tables.push_back({"app", "public", "audit_items",
        {{"item_id", ValueType::Integer}, {"name", ValueType::String}}, true, true});
    const NameResolutionContext context{"app", "public", Dialect::PostgreSQL};
    CHECK(has(*compile(Dialect::PostgreSQL,
        "CREATE INDEX ON missing (id);", {}, &indexCatalog, context), DiagnosticCode::UnknownTable));
    CHECK(has(*compile(Dialect::PostgreSQL,
        "CREATE INDEX ON audit_items(name) INCLUDE (missing);", {}, &indexCatalog, context), DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(Dialect::PostgreSQL,
        "CREATE INDEX ON audit_items(item_id COLLATE \"C\");", {}, &indexCatalog, context), DiagnosticCode::InvalidQueryShape));
  }
  for (const auto *sql:{"CREATE INDEX ON audit_items(CURRENT_DATE);",
                        "CREATE INDEX ON audit_items(random());",
                        "CREATE INDEX ON audit_items((item_id+random()));",
                        "CREATE INDEX ON audit_items(item_id) WHERE CURRENT_DATE>DATE '2020-01-01';"}) {
    const auto parsed=compile(Dialect::PostgreSQL,sql);
    CHECK(parsed->syntaxValid);
    CHECK(!parsed->ok());
    CHECK(has(*parsed,DiagnosticCode::InvalidQueryShape));
  }
  success(*compile(Dialect::PostgreSQL,"CREATE TABLE audit_items(created_at TIMESTAMP DEFAULT NOW());"));
}

void sqlServerKeywordContexts() {
  MemoryCatalog catalog;
  catalog.tables={{"owned","dbo","audit_items",{{"fillfactor",ValueType::Integer},{"LOCALTIME",ValueType::Integer},
      {"LOCALTIMESTAMP",ValueType::Integer},{"USER",ValueType::Integer},{"label",ValueType::String}},true,true}};
  const auto named=compile(Dialect::SQLServer,"SELECT [fillfactor],LOCALTIME,LOCALTIMESTAMP,[USER],USER FROM audit_items;",{},&catalog,{"owned","dbo",Dialect::SQLServer});
  success(*named);
  for (std::size_t i=0;i<4;++i) CHECK(projection(*named,i).kind==ExprKind::Name && projection(*named,i).binding);
  CHECK(projection(*named,4).kind==ExprKind::Call && projection(*named,4).type==ValueType::String);
  for (const auto sql:{"SELECT USER,CURRENT_USER,SESSION_USER,SYSTEM_USER;",
                       "SELECT COALESCE(NULL,17),NULLIF(17,23),LEFT('item',1),RIGHT('item',1);",
                       "SELECT 17 FROM audit_items WHERE CONTAINS(label,'item');",
                       "SELECT DISK,DUMP,LOAD,PRECISION,SECURITYAUDIT FROM audit_items;",
                       "CREATE TABLE audit_items(amount DOUBLE PRECISION);"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
    const auto formatted=formatSql(Dialect::SQLServer,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLServer,formatted.sql));
  }
  for (const auto sql:{"CREATE SCHEMA audit;SELECT 17;",
                       "SELECT 17;CREATE VIEW audit_v AS SELECT 17 AS item_id;",
                       "CREATE TABLE audit_items(FILLFACTOR INT);"})
    CHECK(!compile(Dialect::SQLServer,sql)->syntaxValid);
  CHECK(has(*compile(Dialect::SQLServer,"SELECT IDENTITYCOL FROM audit_items;"),DiagnosticCode::UnsupportedSyntax));
  auto fabricated=compile(Dialect::PostgreSQL,"CREATE VIEW audit_v AS SELECT 17 AS item_id;SELECT item_id FROM audit_v;")->model;
  fabricated.sourceDialect=Dialect::SQLServer;
  const auto rejected=generateSql(fabricated,Dialect::SQLServer);
  CHECK(!rejected.ok() && rejected.sql.empty());
}

void tidbDdlProductionBoundaries() {
  for (const auto sql:{"CREATE TABLE audit_items (item_id INT3,label SET('item','other'));",
                       "CREATE TABLE audit_items (item_id INT1,amount FIXED(17,2),label VARCHARACTER(23));",
                       "CREATE TABLE audit_items (item_id INT,CONSTRAINT PRIMARY KEY(item_id));",
                       "CREATE TABLE audit_items (item_id INT CONSTRAINT CHECK(item_id>0));",
                       "CREATE TABLE audit_items (`ssl` INT,`require` INT);"}) {
    const auto parsed=compile(Dialect::TiDB,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::TiDB);
    CHECK(generated.ok());
    success(*compile(Dialect::TiDB,generated.sql));
    const auto formatted=formatSql(Dialect::TiDB,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::TiDB,formatted.sql));
  }
  const auto generatedAuto=compile(Dialect::TiDB,"CREATE TABLE audit_items (item_id INT,next_id INT AS(item_id+1) PRIMARY KEY AUTO_INCREMENT);");
  CHECK(generatedAuto->syntaxValid && has(*generatedAuto,DiagnosticCode::InvalidQueryShape));
  const auto decimal=compile(Dialect::TiDB,"CREATE TABLE audit_items (amount FIXED(17,2));");
  success(*decimal);
  const auto type=resolveDeclaredType(decimal->model.front().ddl->definitions.front().type,Dialect::TiDB).type;
  CHECK(type.family==TypeFamily::Decimal && type.precision==17 && type.scale==2);
}

void sqliteGlobPredicates() {
  for (const auto sql:{"SELECT 'item_17' GLOB 'item_*';","SELECT 'item_17' NOT GLOB 'item_*';",
                       "SELECT NOT 'item_17' GLOB 'item_*';",
                       "SELECT 'item_17' GLOB 'item_'||'*'=1;"}) {
    const auto parsed=compile(Dialect::SQLite,sql);
    success(*parsed);
    CHECK(projection(*parsed).type==ValueType::Boolean);
    const auto generated=generateSql(parsed->model,Dialect::SQLite);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLite,generated.sql));
    CHECK(!generateSql(parsed->model,Dialect::PostgreSQL).ok());
    const auto formatted=formatSql(Dialect::SQLite,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLite,formatted.sql));
    CHECK(formatSql(Dialect::SQLite,formatted.sql).sql==formatted.sql);
  }
  const auto missing=compile(Dialect::SQLite,"SELECT NULL GLOB '*';");
  success(*missing);
  CHECK(missing->model.types.get(projection(*missing).sqlType).nullability==Nullability::Nullable);
  const auto negated=compile(Dialect::SQLite,"SELECT 'item_17' NOT GLOB 'item_*';");
  CHECK(projection(*negated).value=="NOT GLOB" && projection(*negated).operands.size()==2);
}

void sqlServerPaginationExpressions() {
  for (const auto sql:{"SELECT TOP(1+1) 17;","SELECT TOP 1 +1;","SELECT TOP((SELECT 1)) 17;",
                       "SELECT TOP(ABS(-1)) 17;","SELECT TOP(@take+1) 17;","SELECT TOP(9%2) 17;",
                       "SELECT 17 ORDER BY 1 OFFSET @skip+1 ROWS FETCH NEXT @take+1 ROWS ONLY;",
                       "UPDATE TOP(1+1) audit_items SET item_id=17;",
                       "DELETE TOP(@take+1) FROM audit_items;"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::SQLServer);
    CHECK(generated.ok());
    success(*compile(Dialect::SQLServer,generated.sql));
    const auto formatted=formatSql(Dialect::SQLServer,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::SQLServer,formatted.sql));
    CHECK(formatSql(Dialect::SQLServer,formatted.sql).sql==formatted.sql);
  }
  const auto bare=compile(Dialect::SQLServer,"SELECT TOP 1 +1;");
  CHECK(bare->model.front().expressions.at(bare->model.front().limit).kind==ExprKind::Number);
  CHECK(projection(*bare).kind==ExprKind::Unary);
  for (const auto sql:{"SELECT TOP(-1) 17;","SELECT TOP 1.5 17;",
                       "SELECT 17 ORDER BY 1 OFFSET -1 ROWS;",
                       "SELECT 17 ORDER BY 1 OFFSET 0 ROWS FETCH NEXT 0 ROWS ONLY;"}) {
    const auto parsed=compile(Dialect::SQLServer,sql);
    CHECK(parsed->syntaxValid && has(*parsed,DiagnosticCode::InvalidQueryShape));
  }
  CHECK(has(*compile(Dialect::SQLServer,"SELECT TOP(NULL) 17;"),DiagnosticCode::InvalidQueryShape));
}

void oraclePaginationLiterals() {
  for (const auto sql:{"SELECT 17 FROM dual OFFSET -1 ROWS;",
                       "SELECT 17 FROM dual OFFSET NULL ROWS FETCH NEXT 1.5 ROWS ONLY;",
                       "SELECT 17 FROM dual FETCH FIRST NULL ROWS ONLY;",
                       "SELECT 17 FROM dual FETCH NEXT (1+1) ROWS ONLY;",
                       "SELECT 17 FROM dual FETCH FIRST ROWS WITH TIES;"}) {
    const auto parsed=compile(Dialect::Oracle,sql);
    success(*parsed);
    const auto generated=generateSql(parsed->model,Dialect::Oracle);
    CHECK(generated.ok());
    success(*compile(Dialect::Oracle,generated.sql));
    const auto formatted=formatSql(Dialect::Oracle,sql);
    CHECK(formatted.ok());
    success(*compile(Dialect::Oracle,formatted.sql));
  }
  const auto negative=compile(Dialect::Oracle,"SELECT 17 FROM dual FETCH FIRST -1 ROWS ONLY;");
  success(*negative);
  CHECK(negative->model.front().expressions.at(negative->model.front().limit).kind==ExprKind::Unary);
  success(*compile(Dialect::Oracle,"SELECT 17 FROM dual FETCH NEXT ABS(1) ROWS ONLY;"));
  success(*compile(Dialect::Oracle,"SELECT 17 FROM dual FETCH FIRST 17 PERCENT ROWS ONLY;"));
}

void mysqlWindowArgumentProductions() {
  const std::vector<std::pair<Dialect,std::string>> valid={
    {Dialect::MySQL,"SELECT NTILE(2) OVER(ORDER BY ABS(17)),NTH_VALUE(17,(1+1)) OVER(ORDER BY ABS(17)),LAG(17,1,0) OVER(ORDER BY ABS(17));"},
    {Dialect::MariaDB,"SELECT NTILE(1+1) OVER(ORDER BY ABS(17)),NTH_VALUE(17,1+1) OVER(ORDER BY ABS(17)),LAG(17,1+1) OVER(ORDER BY ABS(17));"},
    {Dialect::TiDB,"SELECT NTILE((1+1)) OVER(ORDER BY ABS(17)),NTH_VALUE(17,(1+1)) OVER(ORDER BY ABS(17)),LAG(17,1,0) OVER(ORDER BY ABS(17));"},
    {Dialect::OceanBase,"SELECT NTILE(1+1) OVER(ORDER BY ABS(17)),NTH_VALUE(17,(1+1)) OVER(ORDER BY ABS(17)),LAG(17,1+1,0) OVER(ORDER BY ABS(17));"}};
  for (const auto &[dialect,sql]:valid) {
    const auto parsed=compile(dialect,sql);
    success(*parsed);
    const auto formatted=formatSql(dialect,sql);
    CHECK(formatted.ok());
    success(*compile(dialect,formatted.sql));
    CHECK(formatSql(dialect,formatted.sql).sql==formatted.sql);
  }
  for (const auto sql:{"SELECT NTILE(NULL) OVER();","SELECT NTILE((1)) OVER();",
                       "SELECT LAG(17,-1) OVER();","SELECT LEAD(17,1.5) OVER();"})
    CHECK(!compile(Dialect::MySQL,sql)->syntaxValid);
  CHECK(!compile(Dialect::TiDB,"SELECT NTILE(1+1) OVER();")->syntaxValid);
  CHECK(!compile(Dialect::TiDB,"SELECT LAG(17,@step) OVER();")->syntaxValid);
  CHECK(!compile(Dialect::MariaDB,"SELECT LAG(17,1,0) OVER();")->syntaxValid);
  NameResolutionContext context;
  context.dialect=Dialect::MySQL;
  context.localPolicy=LocalNamePolicy::PreferColumns;
  context.locals.push_back({{"bucket_count"},17,ValueType::Integer});
  const std::string query="SELECT NTILE(bucket_count) OVER(ORDER BY item_id) FROM (SELECT 2 AS bucket_count,17 AS item_id) AS audit_items;";
  const auto bound=compile(Dialect::MySQL,query,{},nullptr,context);
  success(*bound);
  const auto &model=bound->model.front();
  const auto &window=projection(*bound);
  CHECK(window.kind==ExprKind::Window);
  const auto &call=model.expressions.at(window.operands.front());
  const auto &argument=model.expressions.at(call.operands.front());
  CHECK(argument.localSymbol==17 && !argument.binding);
  const auto undeclared=compile(Dialect::MySQL,query);
  CHECK(undeclared->syntaxValid && has(*undeclared,DiagnosticCode::UnknownColumn));
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB}) {
    const auto zero=compile(dialect,"SELECT NTILE(0) OVER(ORDER BY ABS(17));");
    CHECK(zero->syntaxValid && has(*zero,DiagnosticCode::InvalidQueryShape));
  }
  const auto nullable=compile(Dialect::TiDB,"SELECT NTILE(NULL) OVER(ORDER BY ABS(17));");
  success(*nullable);
  CHECK(nullable->model.types.get(projection(*nullable).sqlType).nullability==Nullability::Nullable);
}

void mysqlDeleteProductions() {
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto wildcard=compile(dialect,"DELETE FROM item.* USING audit_other other JOIN audit_items item ON item.item_id=other.item_id;");
    success(*wildcard);
    CHECK(wildcard->model.front().deleteTargets==std::vector<std::vector<std::string>>{{"item"}});
    CHECK(wildcard->statements.front().targetInTables);
    CHECK(wildcard->model.front().targetTable==std::optional<std::size_t>(1));
    const auto hiddenTarget=compile(dialect,"DELETE FROM audit_items USING audit_items AS item;");
    CHECK(hiddenTarget->syntaxValid && has(*hiddenTarget,DiagnosticCode::UnknownTable));
    const auto generated=generateSql(wildcard->model,dialect);
    CHECK(generated.ok());
    success(*compile(dialect,generated.sql));
    for (const auto sql:{"DELETE FROM audit_items AS item USING audit_items item;",
                        "DELETE FROM audit_items item,audit_other USING audit_items,audit_other;",
                        "DELETE FROM audit_items.* WHERE item_id=17;",
                        "DELETE FROM (SELECT 17 AS item_id) item;"}) {
      const auto bad=compile(dialect,sql);
      CHECK(!bad->syntaxValid && has(*bad,DiagnosticCode::ExpectedToken));
    }
  }
  for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB}) {
    const auto flags=compile(dialect,"DELETE IGNORE QUICK LOW_PRIORITY QUICK IGNORE FROM audit_items WHERE item_id=17;");
    success(*flags);
    CHECK(flags->model.front().modifiers==std::vector<std::string>({"LOW_PRIORITY","QUICK","IGNORE"}));
    const auto generated=generateSql(flags->model,dialect);
    CHECK(generated.ok());
    success(*compile(dialect,generated.sql));
    CHECK(generated.sql.find("DELETE LOW_PRIORITY QUICK IGNORE ")==0);
  }
  const auto ocean=compile(Dialect::OceanBase,"DELETE IGNORE QUICK LOW_PRIORITY QUICK FROM audit_items;");
  success(*ocean);
  const auto oceanSql=generateSql(ocean->model,Dialect::OceanBase);
  CHECK(oceanSql.ok() && oceanSql.sql.find("DELETE IGNORE LOW_PRIORITY QUICK ")==0);
  success(*compile(Dialect::OceanBase,oceanSql.sql));
  for (const auto source:{Dialect::MySQL,Dialect::TiDB,Dialect::OceanBase}) {
    const auto alias=compile(source,"DELETE FROM audit_items AS item WHERE item.item_id=17;");
    success(*alias);
  }
  const auto maria=compile(Dialect::MariaDB,"DELETE FROM audit_items AS item WHERE item.item_id=17;");
  CHECK(!maria->syntaxValid && has(*maria,DiagnosticCode::ExpectedToken));
  CHECK(!compile(Dialect::TiDB,"DELETE QUICK LOW_PRIORITY FROM audit_items;")->syntaxValid);
  const auto missingQuick=compile(Dialect::TiDB,"DELETE QUICK QUICK FROM audit_items;");
  CHECK(missingQuick->syntaxValid && has(*missingQuick,DiagnosticCode::UnknownTable));
  const auto quickTarget=compile(Dialect::TiDB,"DELETE QUICK QUICK FROM audit_items AS QUICK;");
  success(*quickTarget);
  CHECK(quickTarget->model.front().modifiers==std::vector<std::string>{"QUICK"});
  CHECK(quickTarget->model.front().deleteTargets.size()==1);
}

void mysqlTemporalGrammar() {
  for (auto d : {Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto parsed=compile(d,"SELECT CURDATE(),UTC_DATE,CURTIME(3),UTC_TIME,UTC_TIMESTAMP(6),NOW();");
    success(*parsed);
    const auto &types=parsed->model.types;
    CHECK(types.get(projection(*parsed,0).sqlType).family==TypeFamily::Date);
    CHECK(types.get(projection(*parsed,1).sqlType).nullability==Nullability::NotNull);
    const auto &time=types.get(projection(*parsed,2).sqlType);
    CHECK(time.family==TypeFamily::Time && time.precision==3 && time.timeZone==TimeZoneKind::Without);
    CHECK(types.get(projection(*parsed,3).sqlType).precision==0);
    const auto &timestamp=types.get(projection(*parsed,4).sqlType);
    CHECK(timestamp.family==TypeFamily::Timestamp && timestamp.precision==6 && timestamp.flavor=="datetime");
    const auto generated=generateSql(parsed->model,d);
    CHECK(generated.ok());
    const auto reparsed=compile(d,generated.sql);
    success(*reparsed);
    CHECK(reparsed->model.types.get(projection(*reparsed,4).sqlType)==timestamp);
    const auto columns=compile(d,"SELECT t.curtime,`curtime` FROM audit_clock t;");
    success(*columns);
    CHECK(projection(*columns).kind==ExprKind::Name && projection(*columns,1).kind==ExprKind::Name);
    const auto bare=compile(d,"SELECT curdate,curtime,now FROM audit_clock;");
    success(*bare);
    CHECK(projection(*bare).kind==ExprKind::Name && projection(*bare,1).kind==ExprKind::Name && projection(*bare,2).kind==ExprKind::Name);
    const auto badLiteral=compile(d,"SELECT UTC_TIMESTAMP('3');");
    CHECK(!badLiteral->syntaxValid && has(*badLiteral,DiagnosticCode::ExpectedToken));
    const auto badRange=compile(d,"SELECT UTC_TIMESTAMP(7);");
    CHECK(badRange->syntaxValid && has(*badRange,DiagnosticCode::InvalidQueryShape));
  }
}

void upstreamGrammarBoundaries() {
  for (auto d : {Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto xorQuery=compile(d,"SELECT 1 XOR 0 AND 1,1 OR 0 XOR 1,NULL XOR 1;");
    success(*xorQuery);
    const auto &xq=xorQuery->model.front();
    CHECK(projection(*xorQuery).value=="XOR");
    CHECK(xq.expressions.at(projection(*xorQuery).operands[1]).value=="AND");
    CHECK(projection(*xorQuery,1).value=="OR");
    CHECK(xq.expressions.at(projection(*xorQuery,1).operands[1]).value=="XOR");
    CHECK(xorQuery->model.types.get(projection(*xorQuery,2).sqlType).nullability==Nullability::Nullable);
    const auto xorSql=generateSql(xorQuery->model,d);
    CHECK(xorSql.ok());
    success(*compile(d,xorSql.sql));
    CHECK(!generateSql(xorQuery->model,Dialect::PostgreSQL).ok());
    for (const auto *query : {"COMMIT AND CHAIN RELEASE;", "ROLLBACK AND CHAIN RELEASE;",
                              "INSERT INTO t(id) SET id=17;", "SELECT + NOT EXISTS(SELECT 17);"}) {
      const auto rejected=compile(d,query);
      CHECK(!rejected->syntaxValid && has(*rejected,DiagnosticCode::ExpectedToken));
    }
    const auto mismatch=compile(d,"INSERT INTO t(id) VALUES();");
    CHECK(mismatch->syntaxValid && has(*mismatch,DiagnosticCode::InvalidQueryShape));
    const auto transaction=compile(d,"COMMIT AND CHAIN NO RELEASE;");
    success(*transaction);
    auto corrupt=transaction->model;
    corrupt.queries.front().transaction->release=TransactionEndOption::Yes;
    const auto rejected=generateSql(corrupt,d);
    CHECK(!rejected.ok() && rejected.sql.empty());
  }
  const auto natural=compile(Dialect::TiDB,"SELECT * FROM t NATURAL JOIN u;");
  success(*natural);
  const auto naturalSql=generateSql(natural->model,Dialect::TiDB);
  CHECK(naturalSql.ok() && naturalSql.sql.find("NATURAL INNER")==std::string::npos);
  success(*compile(Dialect::TiDB,naturalSql.sql));
  const auto empty=compile(Dialect::PostgreSQL,"SELECT FROM (SELECT 17 AS id) AS q;");
  success(*empty);
  CHECK(empty->model.front().projections.empty());
  const auto emptySql=generateSql(empty->model,Dialect::PostgreSQL);
  CHECK(emptySql.ok());
  success(*compile(Dialect::PostgreSQL,emptySql.sql));
  CHECK(!generateSql(empty->model,Dialect::MySQL).ok());
  const auto tsql=compile(Dialect::SQLServer,"SELECT id FROM t WHERE NOT label LIKE 'item%' AND id=17;");
  success(*tsql);
  const auto &q=tsql->model.front();
  const auto &condition=q.expressions.at(q.where);
  CHECK(condition.kind==ExprKind::Binary && condition.value=="AND");
  const auto &negation=q.expressions.at(condition.operands.front());
  CHECK(negation.kind==ExprKind::Unary && negation.value=="NOT");
  CHECK(q.expressions.at(negation.operands.front()).value=="LIKE");
  const auto generated=generateSql(tsql->model,Dialect::SQLServer);
  CHECK(generated.ok());
  success(*compile(Dialect::SQLServer,generated.sql));
}

void explicitLikeEscape() {
  for (auto dialect : {Dialect::MySQL,Dialect::PostgreSQL,Dialect::SQLServer,Dialect::Oracle,
                        Dialect::SQLite,Dialect::MariaDB,Dialect::TiDB,Dialect::OceanBase}) {
    const auto from = dialect==Dialect::Oracle ? " FROM dual" : "";
    const auto parsed=compile(dialect,std::string("SELECT 1")+from+
        " WHERE 'a_b' NOT LIKE 'a!_b' ESCAPE '!';");
    success(*parsed);
    const auto &query=parsed->model.front();
    const auto &pattern=query.expressions.at(query.where);
    CHECK(pattern.kind==ExprKind::LikeEscape && pattern.operands.size()==3);
    CHECK(pattern.value=="NOT LIKE" && pattern.type==ValueType::Boolean);
    CHECK(query.expressions.at(pattern.operands[2]).value=="!");
    CHECK(parsed->source.slice(query.expressions.at(pattern.operands[2]).origin)=="'!'");
    const auto generated=generateSql(parsed->model,dialect);
    CHECK(generated.ok() && generated.sql.find(" ESCAPE ")!=std::string::npos);
    success(*compile(dialect,generated.sql));
    auto malformed=parsed->model;
    malformed.queries.front().expressions.at(query.where).operands.pop_back();
    const auto rejected=generateSql(malformed,dialect);
    CHECK(!rejected.ok() && rejected.sql.empty());
  }
  const auto pg=compile(Dialect::PostgreSQL,"SELECT 'A_B' NOT ILIKE 'a!_b' ESCAPE '!';");
  success(*pg);
  CHECK(projection(*pg).kind==ExprKind::LikeEscape && projection(*pg).value=="NOT ILIKE");
  CHECK(!generateSql(pg->model,Dialect::SQLite).ok());
  LanguageOptions noBackslash;
  noBackslash.mysqlNoBackslashEscapes=true;
  const auto empty=compile(Dialect::MySQL,"SELECT 'a_b' LIKE 'a_b' ESCAPE '';",noBackslash);
  CHECK(empty->syntaxValid && !empty->ok() && has(*empty,DiagnosticCode::InvalidQueryShape));
  const auto sqlite=compile(Dialect::SQLite,"SELECT 'a_b' LIKE 'a§_b' ESCAPE '§';");
  success(*sqlite);
  CHECK(dumpAST(*sqlite).find("likeEscape")!=std::string::npos);
  const auto nullEscape=compile(Dialect::SQLite,"SELECT 'a_b' LIKE 'a_b' ESCAPE NULL;");
  success(*nullEscape);
  CHECK(nullEscape->model.types.get(projection(*nullEscape).sqlType).nullability==Nullability::Nullable);
  const auto mysqlNull=compile(Dialect::MySQL,"SELECT 'a_b' LIKE 'a_b' ESCAPE NULL;");
  success(*mysqlNull);
  CHECK(mysqlNull->model.types.get(projection(*mysqlNull).sqlType).nullability==Nullability::NotNull);
  CHECK(!generateSql(mysqlNull->model,Dialect::SQLite).ok());
  const auto oracleEmpty=compile(Dialect::Oracle,"SELECT 1 FROM dual WHERE 'a_b' LIKE 'a_b' ESCAPE '';");
  success(*oracleEmpty);
  const auto &oracleQuery=oracleEmpty->model.front();
  CHECK(oracleEmpty->model.types.get(oracleQuery.expressions.at(oracleQuery.where).sqlType).nullability==Nullability::Nullable);
  CHECK(!generateSql(oracleEmpty->model,Dialect::PostgreSQL).ok());
}

void sameNameJoinResolution() {
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::SQLite, Dialect::MySQL, Dialect::MariaDB,
                             Dialect::TiDB, Dialect::OceanBase}) {
    const bool db = isMySqlDialect(dialect);
    const std::string here = db ? "app" : "public";
    MemoryCatalog catalog;
    catalog.tables = {{"app", "public", "users", {{"id", ValueType::Integer}, {"name", ValueType::String}}},
                      {db ? "archive" : "app", db ? "public" : "archive", "users",
                       {{"id", ValueType::Integer}, {"external_key", ValueType::String}}}};
    const auto analyze = [&](std::string sql) {
      return compile(dialect, std::move(sql), {}, &catalog, {"app", "public", dialect});
    };
    for (const auto &left : {std::string("users"), here + ".users"}) {
      const auto join = " FROM " + left + " JOIN archive.users ON " + here + ".users.id=archive.users.id";
      const auto q = analyze("SELECT archive.users.id, " + here + ".users.id, name, external_key" + join);
      success(*q);
      for (std::size_t i = 0; i < 4; ++i) {
        const auto &expr = projection(*q, i);
        CHECK(expr.binding && expr.binding->table == (i == 0 || i == 3 ? 1u : 0u));
      }
      CHECK(has(*analyze("SELECT id" + join), DiagnosticCode::AmbiguousColumn));
      CHECK(has(*analyze("SELECT users.id" + join), DiagnosticCode::AmbiguousColumn));
      CHECK(has(*analyze("SELECT archive.users.name" + join), DiagnosticCode::UnknownColumn));
      if (dialect == Dialect::PostgreSQL) {
        CHECK(has(*analyze("SELECT users.name" + join), DiagnosticCode::AmbiguousColumn));
        CHECK(has(*analyze("SELECT users.*" + join), DiagnosticCode::AmbiguousColumn));
        CHECK(has(*analyze("SELECT users" + join), DiagnosticCode::AmbiguousColumn));
      } else {
        success(*analyze("SELECT users.name, users.external_key" + join));
      }
    }
    if (dialect == Dialect::SQLite) {
      const auto merged = analyze("SELECT users.id FROM users FULL JOIN archive.users USING(id)");
      success(*merged);
      CHECK(projection(*merged).extraOrEmpty().coalescedBindings.size() == 2);
      const auto right = analyze("SELECT users.id FROM users NATURAL RIGHT JOIN archive.users");
      success(*right);
      CHECK(projection(*right).binding && projection(*right).binding->table == 1);
    } else {
      CHECK(has(*analyze("SELECT 1 FROM users JOIN " + here + ".users ON 1=1"), DiagnosticCode::DuplicateAlias));
      CHECK(has(*analyze("SELECT 1 FROM users a JOIN archive.users a ON 1=1"), DiagnosticCode::DuplicateAlias));
    }
    CHECK(has(*analyze("SELECT archive.users.id FROM users a JOIN archive.users b ON 1=1"),
              DiagnosticCode::UnknownColumn));
  }
}

void sqliteMixedCaseResolution() {
  constexpr auto dialect = Dialect::SQLite;
  MemoryCatalog catalog;
  catalog.tables = {{"work", "main", "Users", {{"DisplayName", ValueType::String}}, true, true},
                    {"work", "main", "Orders", {{"Amount", ValueType::Decimal}}, true, true},
                    {"main", "main", "Users", {{"unrelated", ValueType::Integer}}, true, true}};
  const auto analyze = [&](std::string sql) {
    return compile(dialect, std::move(sql), {}, &catalog, {"work", "main", dialect});
  };
  const auto projected = analyze("SELECT u.displayNAME FROM MAIN.users AS U");
  success(*projected);
  CHECK(projection(*projected).binding);
  CHECK(projected->model.front().tables.front().definition->name == "Users");
  CHECK(has(*analyze("SELECT unrelated FROM main.Users"), DiagnosticCode::UnknownColumn));
  const auto correlated = analyze("SELECT * FROM users a WHERE EXISTS (SELECT a.DisplayName FROM Orders A)");
  success(*correlated);
  const auto &child = correlated->model.queries.back();
  const auto &field = child.expressions.at(child.projections.at(0).expression);
  CHECK(field.binding && field.binding->scope == correlated->model.front().id);
  CHECK(has(*analyze("SELECT * FROM users a WHERE EXISTS (SELECT a.absent FROM Orders A)"),
            DiagnosticCode::UnknownColumn));
  success(*analyze("CREATE TABLE MixedCase (UserKey INTEGER); SELECT userkey FROM mixedcase;"));
  success(*analyze("WITH SourceRows AS (SELECT displayname FROM USERS) SELECT DISPLAYNAME FROM sourcerows"));
  CHECK(has(*analyze("SELECT name FROM absent"), DiagnosticCode::UnknownTable));
}

void sqliteEmptyInAndNullTests() {
  const auto d = Dialect::SQLite;
  for (const auto *query : {"SELECT NULL IN ();", "SELECT NULL NOT IN ();"}) {
    const auto parsed = compile(d, query);
    success(*parsed);
    const auto &predicate = projection(*parsed);
    CHECK(predicate.kind == ExprKind::In && predicate.operands.size() == 1);
    CHECK(parsed->model.types.get(predicate.sqlType).nullability == Nullability::NotNull);
    const auto generated = generateSql(parsed->model, d);
    CHECK(generated.ok());
    success(*compile(d, generated.sql));
    for (auto other : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle,
                       Dialect::SQLServer, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
      CHECK(!compile(other, other == Dialect::Oracle ?
          std::string(query).substr(0, std::string(query).size() - 1) + " FROM dual;" : query)->syntaxValid);
      const auto foreign = generateSql(parsed->model, other);
      CHECK(!foreign.ok() && foreign.sql.empty());
    }
  }
  for (const auto *query : {"SELECT NULL ISNULL;", "SELECT 1 NOTNULL;", "SELECT 1 NOT NULL;"}) {
    const auto parsed = compile(d, query);
    success(*parsed);
    CHECK(projection(*parsed).kind == ExprKind::IsNull);
    const auto generated = generateSql(parsed->model, d);
    CHECK(generated.ok());
    success(*compile(d, generated.sql));
  }
  const auto precedence = compile(d, "SELECT 3 + NULL ISNULL, NULL ISNULL AND 1 NOTNULL;");
  success(*precedence);
  CHECK(projection(*precedence).kind == ExprKind::IsNull);
  CHECK(precedence->model.front().expressions.at(projection(*precedence).operands[0]).value == "+");
  CHECK(projection(*precedence, 1).value == "AND");
  const auto derived = compile(d, "SELECT item_id FROM (SELECT 17 AS item_id);");
  success(*derived);
  CHECK(derived->model.front().tables.front().alias.empty());
  CHECK(projection(*derived).binding.has_value());
  const auto generated = generateSql(derived->model, d);
  CHECK(generated.ok());
  success(*compile(d, generated.sql));
  const auto foreign = generateSql(derived->model, Dialect::MySQL);
  CHECK(!foreign.ok() && foreign.sql.empty());
}

void postgresOperatorTokens() {
  constexpr auto pg = Dialect::PostgreSQL;
  const auto builtin = compile(pg, "SELECT 2*-3,2<=-3,2+/* gap */3,2+-- gap\n3,2% -3;");
  success(*builtin);
  const auto custom = compile(pg, "SELECT 2%-3;");
  CHECK(!custom->ok());
  CHECK(std::any_of(custom->tokens.begin(), custom->tokens.end(), [](const auto &token) {
    return token.kind == TokenKind::Symbol && token.value == "%-" &&
           token.range.begin == 8 && token.range.end == 10;
  }));
  CHECK(!compile(pg, "SELECT 2!=-3;")->ok());
  CHECK(!compile(pg, "SELECT 2+-*3;")->ok());
  success(*compile(Dialect::SQLite, "SELECT 2%-3;"));
}

void distributedDdl() {
  const auto tidb = Dialect::TiDB, ob = Dialect::OceanBase;
  const auto ti = compile(tidb, "CREATE TABLE a(id BIGINT /*T![auto_rand] AUTO_RANDOM(7,60) */, "
                           "PRIMARY KEY(id) /*T![clustered_index] CLUSTERED */) /*T! PRE_SPLIT_REGIONS=4 */;");
  success(*ti);
  CHECK(ti->statements.front().ddl->definitions.front().autoRandom->shardBits == 7);
  CHECK(ti->model.front().ddl->definitions.front().autoRandom->rangeBits == 60);
  CHECK(ti->model.front().ddl->constraints.front().clustering == PrimaryKeyClustering::Clustered);
  CHECK(std::get<std::uint64_t>(ti->model.front().ddl->distribution.front().value) == 4);
  CHECK(ti->source.slice(ti->model.front().ddl->definitions.front().autoRandom->origin) == "AUTO_RANDOM(7,60)");
  const auto nativeTi = generateSql(ti->model, tidb);
  CHECK(nativeTi.ok() && nativeTi.sql.find("AUTO_RANDOM(7, 60)") != std::string::npos);
  success(*compile(tidb, nativeTi.sql));
  CHECK(!generateSql(ti->model, Dialect::MySQL).ok());
  const auto views = compile(ob, "CREATE TABLEGROUP g SHARDING='NONE'; ALTER TABLE t SET TABLEGROUP=''; "
                                 "CREATE INDEX i ON t(id) GLOBAL; SHOW CREATE TABLEGROUP g;");
  success(*views);
  CHECK(views->model.at(0).ddl->object == ObjectKind::TableGroup);
  CHECK(std::holds_alternative<std::monostate>(views->model.at(1).ddl->distribution.front().value));
  CHECK(views->model.at(2).ddl->indexScope == IndexScope::Global);
  const auto nativeOb = generateSql(views->model, ob);
  CHECK(nativeOb.ok());
  success(*compile(ob, nativeOb.sql));
  CHECK(!generateSql(views->model, Dialect::MySQL).ok());
  const auto inspection = compile(tidb, "ADMIN SHOW DDL JOBS 3 WHERE JOB_ID > 1;");
  success(*inspection);
  CHECK(inspection->model.front().inspection->jobCount == 3);
  CHECK(generateSql(inspection->model, tidb).ok());
  CHECK(projection(*compile(tidb, "SELECT TIDB_VERSION();")).type == ValueType::String);
}

void dialects() {
  postgresOperatorTokens();
  distributedDdl();
  for (auto d :
       {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLite,
        Dialect::SQLServer, Dialect::MariaDB, Dialect::OceanBase, Dialect::TiDB}) {
    CHECK(parseDialect(dialectName(d)) == d);
    auto c = compile(
        d,
        "SELECT t.id, 1 + 2 * 3 AS score FROM items t WHERE t.id BETWEEN 1 AND "
        "5 ORDER BY score DESC;");
    success(*c);
    CHECK(c->model.roots.size() == 1);
    CHECK(c->model[0].scope.tables.size() == 1);
    CHECK(!c->model[0].catalogChecked);
    auto ddl = compile(d, "CREATE TABLE t (id int)");
    success(*ddl);
    CHECK(ddl->model[0].kind == StatementKind::Create);
    CHECK(ddl->model[0].ddl.has_value());
  }
  success(*compile(Dialect::PostgreSQL,"SELECT value,t.select FROM t;"));
  success(*compile(Dialect::MySQL,"SELECT t.from,t.order FROM t;"));
  CHECK(!compile(Dialect::PostgreSQL,"SELECT t. FROM t;")->ok());
  CHECK(!compile(Dialect::Oracle,"SELECT t.FROM FROM t;")->ok());
  CHECK(!parseDialect("other"));
  {
    const auto pg = Dialect::PostgreSQL, my = Dialect::MySQL, ms = Dialect::SQLServer;
    const auto partial = compile(pg, "SELECT d.renamed,d.keep FROM (SELECT 1 AS old,2 AS keep) AS d(renamed);");
    success(*partial);
    CHECK(partial->model.front().tables.front().columnAliases == std::vector<std::string>{"renamed"});
    CHECK(projection(*partial,0).binding && projection(*partial,0).binding->column == 0);
    CHECK(projection(*partial,1).binding && projection(*partial,1).binding->column == 1);
    CHECK(has(*compile(pg, "SELECT d.old FROM (SELECT 1 AS old,2 AS keep) AS d(renamed);"), DiagnosticCode::UnknownColumn));
    CHECK(has(*compile(pg, "SELECT d.x FROM (SELECT 1) AS d(x,y);"), DiagnosticCode::InvalidQueryShape));
    success(*compile(pg, "SELECT 1 FROM (SELECT 1,2) AS d(x,x);"));
    CHECK(has(*compile(pg, "SELECT d.x FROM (SELECT 1,2) AS d(x,x);"), DiagnosticCode::AmbiguousColumn));
    for (const auto d : {my, ms}) {
      const auto all = compile(d, "SELECT d.x,d.y FROM (SELECT 1 AS a,2 AS b) AS d(x,y);");
      success(*all);
      CHECK(projection(*all,1).binding && projection(*all,1).binding->column == 1);
      const auto generated = generateSql(all->model, d);
      CHECK(generated.ok());
      success(*compile(d, generated.sql));
      CHECK(has(*compile(d, "SELECT x FROM (SELECT 1 AS a,2 AS b) AS d(x);"), DiagnosticCode::InvalidQueryShape));
      CHECK(has(*compile(d, "SELECT 1 FROM (SELECT 1,2) AS d(x,x);"), DiagnosticCode::DuplicateAlias));
    }
    // Unknown '*' arity cannot assign a typed later expression to the first alias.
    const auto offline = compile(my, "SELECT d.x FROM (SELECT *, 1 AS later FROM unavailable) AS d(x,y);");
    success(*offline);
    CHECK(projection(*offline).binding && projection(*offline).type == ValueType::Unknown);

    const auto constructor = compile(ms,
        "SELECT d.id,d.n FROM (VALUES (1,4),(2,NULL)) AS d(id,n);");
    success(*constructor);
    const auto id = constructor->model.front().tables.front().query;
    CHECK(constructor->model.queries.at(id - 1).sqlServerValueConstructor);
    CHECK(projection(*constructor,1).binding && projection(*constructor,1).binding->column == 1);
    CHECK(!compile(ms, "VALUES (1),(2);")->ok());
    CHECK(!compile(ms, "SELECT d.x FROM (VALUES (1)) AS d;")->ok());
    CHECK(!compile(ms, "SELECT d.x FROM (VALUES (1,2),(3)) AS d(x,y);")->ok());
    const auto lateral = compile(ms,
        "SELECT r.n FROM (SELECT 1 AS id) l CROSS APPLY (VALUES (l.id),(l.id+1)) r(n);");
    success(*lateral);
    const auto &nested = lateral->model.queries.at(lateral->model.front().tables.at(1).query - 1);
    CHECK(nested.scope.parent == lateral->model.front().id);
    CHECK(nested.expressions.at(nested.rows.at(0).at(0)).binding);
    const auto generated = generateSql(lateral->model, ms);
    CHECK(generated.ok());
    success(*compile(ms, generated.sql));
  }
  for (const auto dialect : {Dialect::MySQL, Dialect::PostgreSQL}) {
    for (const auto *query : {
             "TABLE items ORDER BY id LIMIT 5;",
             "TABLE items UNION ALL TABLE archived_items;",
             "SELECT id FROM items WHERE id IN (TABLE archived_items);",
             "INSERT INTO items TABLE archived_items;"}) {
      const auto compiled = compile(dialect, query);
      success(*compiled);
      CHECK(std::any_of(compiled->model.begin(), compiled->model.end(),
                        [](const auto &q) { return q.tableQuery == TableQuerySyntax::Table; }));
      const auto generated = generateSql(compiled->model, dialect);
      CHECK(generated.ok());
      success(*compile(dialect, generated.sql));
    }
    const auto bad = compile(dialect, "TABLE items WHERE id=1;");
    CHECK(!bad->syntaxValid && has(*bad, DiagnosticCode::ExpectedToken));
  }
  auto only = compile(Dialect::PostgreSQL, "TABLE ONLY (public.items) ORDER BY id;");
  success(*only);
  CHECK(only->model.front().tableQuery == TableQuerySyntax::Only);
  const auto explicitDescendants = compile(Dialect::PostgreSQL, "TABLE public.items *;");
  success(*explicitDescendants);
  CHECK(explicitDescendants->model.front().tableQuery == TableQuerySyntax::IncludeDescendants);
  CHECK(has(*compile(Dialect::SQLite, "TABLE items;"), DiagnosticCode::UnsupportedSyntax));
  for (const auto dialect : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::SQLite}) {
    const bool mysql = dialect == Dialect::MySQL;
    const auto sql = mysql ? "VALUES ROW(1,'a'), ROW(2,'b');" : "VALUES (1,'a'), (2,'b');";
    const auto values = compile(dialect, sql);
    success(*values);
    CHECK(values->model.front().valuesQuery && values->model.front().rows.size() == 2);
    CHECK(values->model.front().projections.front().alias == (mysql ? "column_0" : "column1"));
    CHECK(values->model.types.get(projection(*values).sqlType).family == TypeFamily::Integer);
    const auto emitted = generateSql(values->model, dialect);
    CHECK(emitted.ok());
    success(*compile(dialect, emitted.sql));
  }
  const auto unequal = compile(Dialect::PostgreSQL, "VALUES (1), (2,3);");
  CHECK(unequal->syntaxValid && has(*unequal, DiagnosticCode::InvalidQueryShape));
  CHECK(!compile(Dialect::SQLite, "VALUES (1),(2) ORDER BY 1;")->syntaxValid);
  CHECK(!compile(Dialect::SQLite, "SELECT 1 UNION ALL VALUES (2) LIMIT 1;")->syntaxValid);
  auto derivedValues = compile(Dialect::PostgreSQL, "SELECT v.column1 FROM (VALUES(1), (2)) v;");
  success(*derivedValues);
  CHECK(projection(*derivedValues).binding.has_value());
  CHECK(derivedValues->model.types.get(projection(*derivedValues).sqlType).family == TypeFamily::Integer);
  success(*compile(Dialect::PostgreSQL, "WITH RECURSIVE s(n) AS (VALUES (1) UNION ALL "
                                      "SELECT n+1 FROM s WHERE n<3) SELECT n FROM s;"));
  const auto forward = compile(Dialect::PostgreSQL,
      "WITH RECURSIVE a(v) AS (SELECT (SELECT k FROM b) AS v), b(k) AS (SELECT 7) SELECT v FROM a;");
  success(*forward);
  const auto &orderedCtes=forward->model.front().ctes;
  CHECK(orderedCtes.size()==2 && orderedCtes[0].name=="a" && orderedCtes[0].query>orderedCtes[1].query);
  CHECK(projection(*forward).binding);
  CHECK(has(*compile(Dialect::PostgreSQL,
      "WITH RECURSIVE a AS (SELECT * FROM b),b AS (SELECT * FROM a) SELECT * FROM a;"),
      DiagnosticCode::UnsupportedSyntax));
  success(*compile(Dialect::PostgreSQL,
      "WITH RECURSIVE a(v) AS (WITH b(v) AS (SELECT 4) SELECT v FROM b), "
      "b(v) AS (SELECT v FROM a) SELECT v FROM b;"));
  const auto partial = compile(Dialect::PostgreSQL,
      "WITH s(a) AS (SELECT 1 AS old,2 AS kept) SELECT s.a,s.kept FROM s;");
  success(*partial);
  const auto &partialCte = partial->model.front().ctes.front();
  CHECK(partialCte.columns == std::vector<std::string>{"a"} && partialCte.definition &&
        partialCte.definition->arityKnown && partialCte.definition->columns.size() == 2);
  CHECK(projection(*partial, 1).binding && projection(*partial, 1).binding->column == 1);
  const auto unknown = compile(Dialect::PostgreSQL,
      "WITH s(a) AS (SELECT * FROM offline_table) SELECT s.a,s.unknown_remainder FROM s;");
  success(*unknown);
  const auto &unknownCte = unknown->model.front().ctes.front();
  CHECK(!unknownCte.definition->arityKnown && unknownCte.definition->columns.front().name == "a");
  CHECK(!projection(*unknown).binding && !projection(*unknown, 1).binding);
  CHECK(has(*compile(Dialect::PostgreSQL, "WITH s(a,b) AS (SELECT 1) SELECT a FROM s;"),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(Dialect::MySQL, "WITH s(a) AS (SELECT 1,2 AS kept) SELECT a FROM s;"),
            DiagnosticCode::InvalidQueryShape));
  const auto keywordAlias = compile(Dialect::PostgreSQL,
      "SELECT sub.select FROM (SELECT 1 AS select) sub;");
  success(*keywordAlias);
  CHECK(projection(*keywordAlias).binding);
  for (const auto &[dialect, sql] : std::vector<std::pair<Dialect, const char *>>{
      {Dialect::PostgreSQL, "SELECT value FROM t ORDER BY value OFFSET 1 ROW FETCH NEXT 2 ROWS WITH TIES;"},
      {Dialect::PostgreSQL, "SELECT value FROM t ORDER BY value FETCH FIRST ROW WITH TIES OFFSET 1;"},
      {Dialect::Oracle, "SELECT n FROM t ORDER BY n FETCH FIRST 2 ROWS WITH TIES;"},
      {Dialect::Oracle, "SELECT n FROM t FETCH FIRST 2 ROWS WITH TIES;"},
      {Dialect::SQLServer, "SELECT TOP (2) WITH TIES n FROM t ORDER BY n;"}}) {
    const auto limited = compile(dialect, sql);
    success(*limited);
    CHECK(limited->model.front().limitWithTies);
    const auto generated = generateSql(limited->model, dialect);
    CHECK(generated.ok());
    const auto roundTrip = compile(dialect, generated.sql);
    success(*roundTrip);
    CHECK(roundTrip->model.front().limitWithTies);
  }
  success(*compile(Dialect::PostgreSQL, "SELECT 1 FETCH FIRST ROW ONLY;"));
  CHECK(!compile(Dialect::PostgreSQL, "SELECT 1 FETCH FIRST ROW WITH TIES;")->ok());
  CHECK(!compile(Dialect::PostgreSQL, "SELECT 1 OFFSET 1 LIMIT ALL FETCH FIRST ROW ONLY;")->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT TOP (2) WITH TIES n FROM t;")->ok());
  CHECK(!compile(Dialect::SQLServer, "SELECT n FROM t ORDER BY n OFFSET 1 ROW FETCH NEXT 2 ROWS WITH TIES;")->ok());
  MemoryCatalog applyCatalog;
  TableDefinition items;
  items.name = "items";
  items.columns = {{"id", ValueType::Integer}};
  applyCatalog.tables.push_back(items);
  for (auto keyword : {"CROSS APPLY", "OUTER APPLY"}) {
    const auto sql = "SELECT a.id, r.n FROM items a " + std::string(keyword) +
                     " (SELECT a.id AS n) r;";
    const auto apply = compile(Dialect::SQLServer, sql, {}, &applyCatalog);
    success(*apply);
    const auto &root = apply->model.front();
    CHECK(root.relations.back().lateral);
    const auto &right = apply->model.at(root.tables.at(1).query - 1);
    CHECK(right.scope.parent == root.id && right.scope.parentTables == std::vector<std::size_t>{0});
    const auto &binding = right.expressions[right.projections.front().expression].binding;
    CHECK(binding && binding->scope == root.id && binding->table == 0);
    if (std::string(keyword) == "OUTER APPLY")
      CHECK(apply->model.types.get(projection(*apply, 1).sqlType).nullability == Nullability::Nullable);
    const auto emitted = generateSql(apply->model, Dialect::SQLServer);
    CHECK(emitted.ok() && emitted.sql.find(keyword) != std::string::npos);
    success(*compile(Dialect::SQLServer, emitted.sql, {}, &applyCatalog));
  }
  const auto outOfScope = compile(Dialect::SQLServer,
      "SELECT r.n FROM items a CROSS APPLY (SELECT b.id AS n) r JOIN items b ON a.id=b.id;",
      {}, &applyCatalog);
  CHECK(outOfScope->syntaxValid && has(*outOfScope, DiagnosticCode::UnknownColumn));
  CHECK(!compile(Dialect::SQLServer,
                 "SELECT r.n FROM items a CROSS APPLY (SELECT 1 AS n) r ON 1=1;")->syntaxValid);
  const auto lateral = compile(Dialect::PostgreSQL,
      "SELECT r.n FROM items a LEFT JOIN LATERAL (SELECT a.id AS n) r ON TRUE;", {}, &applyCatalog);
  success(*lateral);
  CHECK(lateral->statements.front().relations.back().condition != 0);
  CHECK(lateral->model.front().relations.back().lateral && lateral->model.front().relations.back().condition == 0);
  CHECK(has(*compile(Dialect::PostgreSQL,
      "SELECT r.n FROM items a LEFT JOIN LATERAL (SELECT a.id AS n) r ON r.n>0;", {}, &applyCatalog),
      DiagnosticCode::UnsupportedSyntax));
  success(*compile(Dialect::Oracle,
      "SELECT r.n FROM items a CROSS APPLY (SELECT a.id AS n FROM dual) r;"));
}

void precedence() {
  auto c = compile(Dialect::PostgreSQL,
                   "SELECT 1+2*3, -2+4, NOT a=1 AND b=2 OR c=3 FROM t");
  success(*c);
  const auto &m = c->model[0];
  CHECK(projection(*c).value == "+");
  CHECK(m.expressions[projection(*c).operands[1]].value == "*");
  CHECK(projection(*c, 2).value == "OR");
  const auto &andExpr = m.expressions[projection(*c, 2).operands[0]];
  CHECK(andExpr.value == "AND");
  CHECK(m.expressions[andExpr.operands[0]].value == "NOT");
  auto scientific = compile(Dialect::MySQL, "SELECT 1e-3 + .5");
  success(*scientific);
  CHECK(scientific->model[0].expressions[1].value == "1e-3");
  CHECK(scientific->model[0].expressions[1].type == ValueType::Decimal);
}

void sqlServerRankedFullTextRows() {
  constexpr auto dialect = Dialect::SQLServer;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "dbo", "docs",
      {{"id", ValueType::Integer}, {"title", ValueType::String}, {"body", ValueType::String}}});
  const NameResolutionContext names{"app","dbo",dialect};
  LanguageOptions options;
  options.describeQueryOutput = true;
  const auto sql = "SELECT d.id, r.[KEY], r.RANK FROM dbo.docs AS d "
                   "JOIN CONTAINSTABLE(app..docs, (title,body), N'metal', 5, LANGUAGE 0x409) r "
                   "ON d.id=r.[KEY] ORDER BY r.RANK DESC";
  const auto c = compile(dialect, sql, options, &catalog, names);
  success(*c);
  const auto &search = *c->model.front().tables.at(1).sqlServerFunction;
  CHECK(search.kind == SqlServerRowFunction::ContainsTable && search.arguments.size() == 3 && search.fullText);
  CHECK((search.fullText->relation == std::vector<std::string>{"app", "", "docs"}));
  CHECK(search.fullText->columns.size() == 2 && search.fullText->language && search.fullText->limit);
  CHECK(c->queryOutput && c->queryOutput->columns.at(2).type == ValueType::Integer);
  const auto &row = c->model.front();
  CHECK(c->model.types.get(row.expressions.at(row.projections.at(2).expression).sqlType).bits == 32);
  CHECK(c->model.types.get(row.expressions.at(row.projections.at(1).expression).sqlType).family == TypeFamily::Unknown);
  CHECK(dumpAST(*c).find("\"fullTextRowSource\"") != std::string::npos);
  CHECK(dumpModel(*c).find("\"rankLimit\":true") != std::string::npos);
  const auto emitted = generateSql(c->model, dialect);
  CHECK(emitted.ok());
  success(*compile(dialect, emitted.sql, options, &catalog, names));
  CHECK(!generateSql(c->model, Dialect::PostgreSQL).ok());
  CHECK(has(*compile(dialect,
      "SELECT * FROM FREETEXTTABLE(dbo.docs, title, N'x', LANGUAGE 0x123456789) r", options, &catalog, names),
      DiagnosticCode::InvalidQueryShape));
}

void tiDbHistoricalTransactions() {
  constexpr auto ti = Dialect::TiDB;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "", "items", {{"current_amount", ValueType::Integer}}});
  const NameResolutionContext names{"app", "", ti};
  const std::string timestamp = "AS OF TIMESTAMP '2026-10-18 14:15:16'";
  const auto script = "SET SESSION TRANSACTION READ ONLY " + timestamp +
      "; SELECT 1; SELECT old_amount FROM items; SELECT current_amount FROM items;";
  const auto checked = compile(ti, script, {}, &catalog, names);
  success(*checked);
  const auto &roots = checked->model.roots;
  const auto root = [&](std::size_t i) -> const auto & { return checked->model.at(roots[i] - 1); };
  CHECK(root(0).transaction->action == TransactionAction::SetSnapshot);
  CHECK(root(0).transaction->tiDbExplicitSession && root(0).transaction->tiDbSnapshot);
  CHECK(root(1).context.tiDbReadContext == TiDbReadContext::NextSnapshot);
  CHECK(root(2).context.tiDbReadContext == TiDbReadContext::NextSnapshot);
  CHECK(!root(2).tables.front().definition);
  CHECK(root(3).context.tiDbReadContext == TiDbReadContext::Current);
  CHECK(root(3).tables.front().definition);
  CHECK(dumpModel(*checked).find("\"explicitSession\":true") != std::string::npos);
  const auto regenerated = generateSql(checked->model, ti);
  CHECK(regenerated.ok());
  CHECK(regenerated.sql.find("SET SESSION TRANSACTION READ ONLY AS OF TIMESTAMP") != std::string::npos);
  success(*compile(ti, regenerated.sql, {}, &catalog, names));
  CHECK(!generateSql(checked->model, Dialect::MySQL).ok());

  ScriptContext state(ti, &catalog, names);
  const auto compiled = compile(ti, "START TRANSACTION READ ONLY " + timestamp, {}, &state, names);
  success(*compiled);
  CHECK(!state.observe(compiled->model, compiled->model.roots.front()));
  success(*compile(ti, "SELECT old_amount FROM items", {}, &state, names));
  CHECK(has(*compile(ti, "UPDATE items SET current_amount=0", {}, &state, names),
            DiagnosticCode::InvalidQueryShape));
  CHECK(has(*compile(ti, "SELECT current_amount FROM items " + timestamp, {}, &state, names),
            DiagnosticCode::InvalidQueryShape));
  const auto rollback = compile(ti, "ROLLBACK", {}, &state, names);
  success(*rollback);
  CHECK(!state.observe(rollback->model, rollback->model.roots.front()));
  CHECK(has(*compile(ti, "SELECT old_amount FROM items", {}, &state, names), DiagnosticCode::UnknownColumn));
}

void tiDbExplainQueries() {
  constexpr auto ti = Dialect::TiDB;
  const std::string raw = "DESCRIBE ANALYZE FORMAT = TIDB_JSON SELECT id FROM items;";
  const auto checked = compile(ti, raw);
  success(*checked);
  const auto &plan = checked->model.front();
  CHECK(plan.tiDbExplain && plan.tiDbExplain->analyze);
  CHECK(plan.tiDbExplain->format == TiDbExplainFormat::TiDbJson);
  CHECK(checked->model.at(plan.source - 1).kind == StatementKind::Select);
  CHECK(dumpAST(*checked).find("\"format\":\"tidb_json\"") != std::string::npos);
  CHECK(dumpModel(*checked).find("\"analyze\":true") != std::string::npos);
  const auto generated = generateSql(checked->model, ti);
  CHECK(generated.ok() && generated.sql.find("EXPLAIN ANALYZE FORMAT = 'tidb_json'") != std::string::npos);
  success(*compile(ti, generated.sql));
  CHECK(!generateSql(checked->model, Dialect::MySQL).ok());
  const auto connection = compile(ti, "EXPLAIN FORMAT=BRIEF FOR CONNECTION 18446744073709551615;");
  success(*connection);
  CHECK(connection->model.front().tiDbExplain->connection == UINT64_MAX);
  CHECK(!connection->model.front().source);
  CHECK(generateSql(connection->model, ti).ok());
  CHECK(!compile(ti, "EXPLAIN ANALYZE FOR CONNECTION 7")->syntaxValid);
  CHECK(!compile(ti, "EXPLAIN FORMAT=JSON SELECT 1")->ok());
  CHECK(!compile(ti, "EXPLAIN items 'id'")->ok());
  CHECK(formatSql(ti, "EXPLAIN ANALYZE UPDATE items SET v=5 WHERE id=7;").ok());
}

void tiDbIndexAdvisorCommands() {
  constexpr auto ti = Dialect::TiDB;
  LanguageOptions language;
  language.tiDbVersion = parseEngineVersion("8.5.3");
  const std::string sql = "recommend index run for 'SELECT a FROM items WHERE name = ''a;b''' "
                          "WITH max_num_index=2, max_index_columns=3, timeout='1m20.5s';";
  const auto compiled = compile(ti, sql, language);
  success(*compiled);
  const auto &query = compiled->model.front();
  CHECK(query.kind == StatementKind::TiDbIndexAdvisor && query.tiDbIndexAdvisor);
  const auto &advisor = *query.tiDbIndexAdvisor;
  CHECK(advisor.action == TiDbAdvisorAction::Run && advisor.options.size() == 3);
  CHECK(query.expressions.at(advisor.queryText).value == "SELECT a FROM items WHERE name = 'a;b'");
  CHECK(std::get<std::uint64_t>(advisor.options.front().value) == 2);
  CHECK(std::get<std::string>(advisor.options.back().value) == "1m20.5s");
  CHECK(dumpAST(*compiled).find("\"indexAdvisor\":{\"action\":\"RUN\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"name\":\"timeout\"") != std::string::npos);
  const auto generated = generateSql(compiled->model, ti);
  CHECK(generated.ok());
  success(*compile(ti, generated.sql, language));
  CHECK(!generateSql(compiled->model, Dialect::MySQL).ok());
  FormatOptions formatting;
  formatting.language = language;
  const auto fmt = formatSql(ti, sql, {}, formatting);
  CHECK(fmt.ok() && fmt.syntaxSupported);
  success(*compile(ti, fmt.sql, language));
  CHECK(formatSql(ti, fmt.sql, {}, formatting).sql == fmt.sql);
  auto old = language;
  old.tiDbVersion = parseEngineVersion("8.4.0");
  CHECK(has(*compile(ti, sql, old), DiagnosticCode::UnsupportedVersion));
  ConversionOptions conversion;
  conversion.language = language;
  CHECK(convertSql(ti, ti, sql, conversion).ok());
  CHECK(!convertSql(ti, Dialect::MySQL, sql, conversion).ok());
  conversion.targetLanguage = old;
  CHECK(!convertSql(ti, ti, sql, conversion).ok());

  for (const auto *command : {"RECOMMEND INDEX SHOW", "RECOMMEND INDEX RUN",
                             "RECOMMEND INDEX RUN WITH max_num_query=10",
                             "RECOMMEND INDEX SET timeout='+.5s', max_num_index=3, max_num_query=50"})
    success(*compile(ti, command, language));
  for (const auto *command : {"RECOMMEND INDEX SHOW OPTION", "RECOMMEND INDEX SET",
      "RECOMMEND INDEX APPLY 1", "RECOMMEND INDEX IGNORE 1", "RECOMMEND INDEX RUN FOR SELECT 1",
      "RECOMMEND INDEX SET MAX_NUM_INDEX=2", "RECOMMEND INDEX SET max_num_index=0",
      "RECOMMEND INDEX SET max_num_index='2'", "RECOMMEND INDEX SET timeout='soon'",
      "RECOMMEND INDEX SET timeout='-1s'", "RECOMMEND INDEX SET timeout='3000000h'",
      "RECOMMEND INDEX SET max_num_query=9223372036854775808",
      "RECOMMEND INDEX RUN WITH timeout=2", "RECOMMEND INDEX RUN WITH max_num_index=1+1"})
    CHECK(!compile(ti, command, language)->ok());

  language.checkEmbeddedSql = true;
  const auto innerError = checkSqlScript(ti, "RECOMMEND INDEX RUN FOR 'SELECT FROM items';", language);
  CHECK(innerError.ok() && !innerError.runtimeDiagnostics.empty());
}

void oracleGroupingAliases() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  auto old = current;
  old.oracleMajor = 19;
  old.oracleReleaseUpdate = 28;
  MemoryCatalog catalog;
  const NameResolutionContext names{"APP", "PUBLIC", ora};
  catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
  const std::string sql = "SELECT x + 1 AS bucket, COUNT(*) AS found FROM sales "
                          "GROUP BY bucket HAVING COALESCE(found, 0) > 1 ORDER BY bucket;";
  const auto compileWith = [&](std::string query, const LanguageOptions &language) {
    return compile(ora, std::move(query), language, &catalog, names);
  };
  const auto parsed = compileWith(sql, current);
  success(*parsed);
  const auto &query = parsed->model.front();
  CHECK(query.expressions.at(query.groupBy.front()).outputColumn == 0);
  CHECK(std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &entry) {
    return entry.name == std::vector<std::string>{"FOUND"} && entry.outputColumn == 1;
  }));
  CHECK(has(*compileWith(sql, old), DiagnosticCode::UnknownColumn));

  FormatOptions formatting;
  formatting.language = current;
  const auto formatted = formatSql(ora, sql, {}, formatting);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compileWith(formatted.sql, current));
  CHECK(formatSql(ora, formatted.sql, {}, formatting).sql == formatted.sql);
  ConversionOptions convert;
  convert.catalog = &catalog;
  convert.names = names;
  convert.language = current;
  convert.targetLanguage = old;
  const auto legacy = convertSql(ora, ora, sql, convert);
  CHECK(legacy.ok());
  CHECK(std::count_if(legacy.changes.begin(), legacy.changes.end(), [](const auto &entry) {
    return entry.kind == ConversionChangeKind::GroupingAlias;
  }) == 2);
  success(*compileWith(legacy.sql, old));
  convert.targetLanguage.reset();
  CHECK(convertSql(ora, Dialect::PostgreSQL, sql, convert).ok());

  for (const auto *valid : {
      "SELECT x+1 AS k, y+2 AS r, COUNT(*) AS n FROM sales GROUP BY GROUPING SETS ((k), (r)) HAVING n>0",
      "SELECT x+1 AS \"mixedCase\", COUNT(*) AS \"Found\" FROM sales GROUP BY \"mixedCase\" HAVING \"Found\">1",
      "SELECT x+1 AS k, COUNT(*) AS n FROM sales HAVING n>1 GROUP BY k ORDER BY k",
      "SELECT x AS k, COUNT(*) AS x FROM sales GROUP BY k HAVING x=2"})
    success(*compileWith(valid, current));
  for (const auto *invalid : {
      "SELECT y+1 AS x, COUNT(*) FROM sales GROUP BY x",
      "SELECT x+1 AS k, COUNT(*) FROM sales GROUP BY k+0",
      "SELECT x AS k, y AS k, COUNT(*) FROM sales GROUP BY k",
      "SELECT x, COUNT(*) AS n FROM sales GROUP BY n",
      "SELECT x, COUNT(*) FROM sales HAVING COUNT(*)>1 GROUP BY x HAVING COUNT(*)<10",
      "SELECT y, COUNT(*) AS x FROM sales GROUP BY y HAVING x>1",
      "SELECT x AS \"mixedCase\", COUNT(*) FROM sales GROUP BY mixedCase"})
    CHECK(!compileWith(invalid, current)->ok());
}

void oracleGroupingPositions() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  MemoryCatalog catalog;
  NameResolutionContext names{"APP", "PUBLIC", ora};
  catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
  const std::string select = "SELECT x, COUNT(*) AS n FROM sales GROUP BY ";
  CHECK(!compile(ora, select + "1", current, &catalog, names)->ok());
  const auto script = compile(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE;" + select +
      "1.9; ALTER SESSION SET GROUP_BY_POSITION_ENABLED=FALSE;"
      "SELECT COUNT(*) FROM sales GROUP BY 1;", current, &catalog, names);
  success(*script);
  const auto &on = script->model.at(script->model.roots.at(1) - 1);
  const auto &off = script->model.at(script->model.roots.at(3) - 1);
  CHECK(on.context.oracleGroupByPositionEnabled && on.expressions.at(on.groupBy.front()).outputColumn == 0);
  CHECK(!off.context.oracleGroupByPositionEnabled && !off.expressions.at(off.groupBy.front()).outputColumn);
  CHECK(checkSqlScript(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE;" + select + "1;",
                       current, &catalog, names).ok());
  auto old = current;
  old.oracleReleaseUpdate = 9;
  CHECK(has(*compile(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED=TRUE;", old), DiagnosticCode::UnsupportedVersion));
  CHECK(!compile(ora, "ALTER SESSION SET GROUP_BY_POSITION_ENABLED='TRUE';", current)->ok());

  names.oracleGroupByPositionEnabled = true;
  for (const auto *position : {"1", "+1", "1.9", "1E0", "(1)", "ROLLUP(1)"}) {
    const auto statement = compile(ora, select + position, current, &catalog, names);
    success(*statement);
    const auto &query = statement->model.front();
    CHECK(query.expressions.at(query.groupBy.front()).outputColumn == 0);
  }
  for (const auto *position : {"0", "0.9", "-1", "3", "2", "1+0", "184467440737095516160"})
    CHECK(!compile(ora, select + position, current, &catalog, names)->ok());
  CHECK(has(*compile(ora, select + "1.9999999999999999999999999999999999999999999999",
                     current, &catalog, names), DiagnosticCode::UnsupportedSyntax));

  ConversionOptions options;
  options.names = names;
  options.catalog = &catalog;
  options.language = current;
  options.targetLanguage = old;
  const auto legacy = convertSql(ora, ora, select + "1.7", options);
  CHECK(legacy.ok());
  const auto reparsed = compile(ora, legacy.sql, old, &catalog, names);
  success(*reparsed);
  const auto &reparsedKey = reparsed->model.front().expressions.at(reparsed->model.front().groupBy.front());
  CHECK(reparsedKey.kind == ExprKind::Name && reparsedKey.name.back() == "X" && !reparsedKey.outputColumn);
  options.targetLanguage.reset();
  CHECK(convertSql(ora, Dialect::PostgreSQL, select + "1.7", options).ok());
  CHECK(convertSql(ora, Dialect::PostgreSQL, "SELECT sales.*, COUNT(*) FROM sales GROUP BY 1,2", options).ok());
  CHECK(!compile(ora, "SELECT sales.*, COUNT(*) FROM sales GROUP BY 1", current, &catalog, names)->ok());
  options.names.oracleGroupByPositionEnabled = false;
  const auto constant = convertSql(ora, Dialect::PostgreSQL, "SELECT COUNT(*) FROM sales GROUP BY 1", options);
  CHECK(constant.ok() && constant.sql.find("1 + 0") != std::string::npos);
  CHECK(!convertSql(ora, Dialect::SQLServer, "SELECT COUNT(*) FROM sales GROUP BY 1", options).ok());
}

void oracleGroupingAll() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  auto old = current;
  old.oracleReleaseUpdate = 9;
  MemoryCatalog catalog;
  const NameResolutionContext names{"APP", "PUBLIC", ora};
  catalog.tables.push_back({"APP", "PUBLIC", "SALES", {{"X", ValueType::Integer}, {"Y", ValueType::Integer}}});
  const auto compileWith = [&](std::string query, const LanguageOptions &language) {
    return compile(ora, std::move(query), language, &catalog, names);
  };
  const std::string raw = "SELECT x, y+1 AS shifted, COUNT(*) AS n FROM sales GROUP BY ALL HAVING n>0";
  const auto parsed = compileWith(raw, current);
  success(*parsed);
  const auto &query = parsed->model.front();
  CHECK(query.groupByAll && query.oracleGroupingKeysResolved && query.groupBy.size() == 2);
  CHECK(query.groupBy.front() == query.projections.front().expression);
  CHECK(has(*compileWith(raw, old), DiagnosticCode::UnsupportedVersion));
  CHECK(!compileWith("SELECT x, COUNT(*) FROM sales GROUP BY ALL,x", current)->ok());
  CHECK(!compileWith("SELECT x+SUM(y) FROM sales GROUP BY ALL", current)->ok());
  success(*compileWith("SELECT x, x+SUM(y) FROM sales GROUP BY ALL", current));

  for (const auto &[projection, keyCount] : std::vector<std::pair<std::string, std::size_t>>{
      {"COUNT(*)", 0}, {"42, COUNT(*)", 0}, {"+42, COUNT(*)", 0}, {"-42, COUNT(*)", 1},
      {"CAST(NULL AS NUMBER), COUNT(*)", 1}, {"1+2, COUNT(*)", 1}, {"NULL, COUNT(*)", 0},
      {"x, GROUPING(x), COUNT(*)", 1}, {"x, ROW_NUMBER() OVER(ORDER BY x), COUNT(*)", 1}}) {
    const auto statement = compileWith("SELECT " + projection + " FROM sales GROUP BY ALL", current);
    success(*statement);
    CHECK(statement->model.front().oracleGroupingKeysResolved &&
          statement->model.front().groupBy.size() == keyCount);
  }

  const auto native = generateSql(parsed->model, ora);
  CHECK(native.ok() && native.sql.find("GROUP BY ALL") != std::string::npos);
  success(*compileWith(native.sql, current));
  FormatOptions format;
  format.language = current;
  const auto formatted = formatSql(ora, raw, {}, format);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(ora, formatted.sql, {}, format).sql == formatted.sql);
  ConversionOptions options;
  options.language = current;
  options.targetLanguage = old;
  options.catalog = &catalog;
  options.names = names;
  const auto legacy = convertSql(ora, ora, raw, options);
  CHECK(legacy.ok() && legacy.sql.find("GROUP BY ALL") == std::string::npos);
  success(*compileWith(legacy.sql, old));
  CHECK(std::any_of(legacy.changes.begin(), legacy.changes.end(), [](const auto &entry) {
    return entry.kind == ConversionChangeKind::GroupingAll;
  }));
  options.targetLanguage.reset();
  CHECK(convertSql(ora, Dialect::PostgreSQL, raw, options).ok());
  const std::string wildcard = "SELECT sales.*, COUNT(*) FROM sales GROUP BY ALL";
  const auto expanded = compileWith(wildcard, current);
  success(*expanded);
  CHECK(expanded->model.front().projections.size() == 3);
  CHECK(expanded->model.front().oracleGroupingKeysResolved && expanded->model.front().groupBy.size() == 2);
  CHECK(convertSql(ora, Dialect::PostgreSQL, wildcard, options).ok());
  catalog.tables[0].complete = false;
  const auto unresolved = compileWith(wildcard, current);
  success(*unresolved);
  CHECK(!unresolved->model.front().oracleGroupingKeysResolved && generateSql(unresolved->model, ora).ok());
  CHECK(!convertSql(ora, Dialect::PostgreSQL, wildcard, options).ok());
}

void oracleGroupedWildcards() {
  constexpr auto ora = Dialect::Oracle;
  LanguageOptions current;
  current.oracleMajor = 23;
  current.oracleReleaseUpdate = 26;
  MemoryCatalog catalog;
  const NameResolutionContext names{"APP", "PUBLIC", ora};
  const auto integer = std::make_shared<const SqlType>(*catalogTypeFromText(ora, "NUMBER(9)"));
  catalog.tables.push_back({"APP", "PUBLIC", "SALES",
      {{"KEY", ValueType::Integer, integer}, {"mixed Label", ValueType::Integer, integer},
       {"INVISIBLE", ValueType::Integer, integer, false, true}}});
  catalog.tables.push_back({"APP", "PUBLIC", "RETURNS", {{"KEY", ValueType::Integer, integer}}});
  const auto compileWith = [&](std::string sql) { return compile(ora, std::move(sql), current, &catalog, names); };
  const auto query = compileWith("SELECT s.*, r.*, COUNT(*) AS n FROM sales s JOIN returns r ON r.key=s.key GROUP BY ALL");
  success(*query);
  const auto &root = query->model.front();
  CHECK(root.projections.size() == 4 && root.groupBy.size() == 3);
  CHECK(root.expressions.at(root.projections[0].expression).name == (std::vector<std::string>{"S", "KEY"}));
  CHECK(root.expressions.at(root.projections[1].expression).name == (std::vector<std::string>{"S", "mixed Label"}));
  CHECK(root.expressions.at(root.projections[2].expression).name == (std::vector<std::string>{"R", "KEY"}));
  const auto native = generateSql(query->model, ora);
  CHECK(native.ok() && native.sql.find("INVISIBLE") == std::string::npos);
  success(*compileWith(native.sql));
  const auto suspended = compileWith("SELECT * FROM sales JOIN returns USING (key) GROUP BY ALL");
  success(*suspended);
  CHECK(!suspended->model.front().oracleGroupingKeysResolved);
  CHECK(!compileWith("SELECT *, COUNT(*) FROM sales GROUP BY ALL")->ok());
  const auto unqualified = compileWith("SELECT * FROM sales GROUP BY ALL");
  success(*unqualified);
  CHECK(unqualified->model.front().groupBy.size() == 2);
}

void sqlServerOrderedStringAgg() {
  constexpr auto dialect = Dialect::SQLServer;
  LanguageOptions language;
  language.sqlServerMajor = 14;
  language.sqlServerCompatibilityLevel = 110;
  const std::string input =
      "select string_agg(cast(t.name as nvarchar(max)), N' | ') within group "
      "(order by t.rank_id desc, t.name asc) as names from dbo.employees t;";
  const auto parsed = compile(dialect, input, language);
  success(*parsed);
  const auto &expr = projection(*parsed);
  CHECK(expr.extraOrEmpty().aggregateInputOrder && expr.argumentCount() == 2 && expr.operands.size() == 4);
  CHECK(expr.extraOrEmpty().aggregateInputOrder->placement == AggregateOrderPlacement::WithinGroup &&
        expr.extraOrEmpty().aggregateInputOrder->ordering.front().descending && expr.extraOrEmpty().aggregateInputOrder->ordering.back().explicitAscending);
  const auto &type = parsed->model.types.get(expr.sqlType);
  CHECK(type.family == TypeFamily::VarCharacter && type.nationalCharacter == true &&
        type.lengthUnit == LengthUnit::Utf16CodeUnits && type.flavor == "max" && type.nullability == Nullability::Nullable);
  CHECK(dumpAST(*parsed).find("\"withinGroupOrder\":{\"arguments\":2") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"withinGroupOrder\":{\"arguments\":2") != std::string::npos);
  const auto emitted = generateSql(parsed->model, dialect);
  CHECK(emitted.ok() && emitted.sql.find("N' | '") != std::string::npos &&
        emitted.sql.find(") WITHIN GROUP (ORDER BY ") != std::string::npos);
  success(*compile(dialect, emitted.sql, language));
  const auto format = formatSql(dialect, input);
  CHECK(format.ok() && format.syntaxSupported &&
        formatSql(dialect, format.sql).sql == format.sql);
  success(*compile(dialect, format.sql, language));
  ConversionOptions conversion;
  conversion.language = language;
  CHECK(convertSql(dialect, dialect, input, conversion).ok());
  CHECK(!convertSql(dialect, Dialect::PostgreSQL, input, conversion).ok());
  const auto legacy = compile(Dialect::PostgreSQL, "SELECT string_agg(name, ' ' ORDER BY id) FROM t;");
  success(*legacy);
  CHECK(dumpModel(*legacy).find("\"postgresAggregateOrder\":") != std::string::npos);
  const auto pg = generateSql(legacy->model, Dialect::PostgreSQL);
  CHECK(pg.ok() && pg.sql.find("ORDER BY") != std::string::npos && pg.sql.find("WITHIN GROUP") == std::string::npos);

  for (const auto &item : std::vector<std::pair<const char *, int>>{
      {"SELECT STRING_AGG(CAST('x' AS varchar(12)), ',')", 8000},
      {"SELECT STRING_AGG(CAST('x' AS nchar(12)), N',')", 4000},
      {"SELECT STRING_AGG(CAST(7 AS int), ',')", 4000},
      {"SELECT STRING_AGG(N'a', N',')", 4000},
      {"SELECT STRING_AGG('a', ',')", 8000},
      {"SELECT STRING_AGG(N'a', CHAR(13))", 4000}}) {
    const auto bounded = compile(dialect, item.first, language);
    success(*bounded);
    const auto &result = bounded->model.types.get(projection(*bounded).sqlType);
    CHECK(result.length == item.second && result.nationalCharacter == (item.second == 4000));
  }

  auto old = language;
  old.sqlServerMajor = 13;
  CHECK(has(*compile(dialect, "SELECT STRING_AGG('a', ',')", old), DiagnosticCode::UnsupportedVersion));
  old = language;
  old.sqlServerCompatibilityLevel = 100;
  success(*compile(dialect, "SELECT STRING_AGG('a', ',')", old));
  CHECK(has(*compile(dialect, input, old), DiagnosticCode::UnsupportedVersion));
  for (const auto *invalid : {
      "SELECT STRING_AGG(DISTINCT n, ',') FROM t",
      "SELECT STRING_AGG(ALL n, ',') FROM t",
      "SELECT STRING_AGG(n, ',', '|') FROM t",
      "SELECT STRING_AGG(n, CAST(1 AS int)) FROM t",
      "SELECT STRING_AGG(n, CAST('x' AS varchar(max))) FROM t",
      "SELECT STRING_AGG(n, t.delimiter) FROM t",
      "SELECT STRING_AGG(CAST(n AS varchar(10)), N'|') FROM t",
      "SELECT STRING_AGG(n, ',') OVER (PARTITION BY k) FROM t",
      "SELECT STRING_AGG(n, ',') WITHIN GROUP (ORDER BY 1) FROM t",
      "SELECT STRING_AGG(n, ',') WITHIN GROUP (ORDER BY k NULLS FIRST) FROM t"})
    CHECK(!compile(dialect, invalid, language)->ok());
}
