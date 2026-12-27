#include "compiler_test_common.hpp"

void db2IsolationSettings() {
  constexpr auto d = Dialect::Db2;
  const std::string sql =
      "set current isolation to read committed; "
      "select id from sales.orders; "
      "insert into sales.orders(id) values (1) with rs; "
      "insert into sales.orders(id) select id from archive.orders with rr; "
      "update sales.orders set id = 4 where id = 1 with ur; "
      "delete from sales.orders where id = 4 with cs; "
      "rollback work; "
      "select id from sales.orders with rr; "
      "set isolation reset; "
      "select id from sales.orders;";
  const auto compiled = compile(d, sql);
  success(*compiled);
  const auto root = [&](std::size_t i) -> const ModelStatement & {
    return compiled->model.at(compiled->model.roots[i] - 1);
  };
  CHECK(root(0).kind == StatementKind::Db2SetIsolation);
  CHECK(root(0).ext().db2SetIsolation->level == Db2Isolation::CursorStability);
  CHECK(root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(root(1).context.db2SessionIsolation == Db2Isolation::CursorStability);
  CHECK(root(2).ext().db2WriteIsolation->level == Db2Isolation::ReadStability);
  CHECK(root(3).ext().db2WriteIsolation->level == Db2Isolation::RepeatableRead);
  CHECK(!compiled->model.at(root(3).source - 1).ext().db2Read);
  CHECK(root(4).ext().db2WriteIsolation->level == Db2Isolation::UncommittedRead);
  CHECK(root(5).ext().db2WriteIsolation->level == Db2Isolation::CursorStability);
  CHECK(root(7).ext().db2Read->isolation == Db2Isolation::RepeatableRead);
  CHECK(root(7).context.db2SessionIsolation == Db2Isolation::CursorStability);
  CHECK(root(8).ext().db2SetIsolation && !root(8).ext().db2SetIsolation->level);
  CHECK(!root(9).context.db2SessionIsolation);
  const auto generated = generateSql(compiled->model, d);
  CHECK(generated.ok() && generated.sql.find("SET CURRENT ISOLATION = CS") != std::string::npos &&
        generated.sql.find("SET CURRENT ISOLATION = RESET") != std::string::npos);
  success(*compile(d, generated.sql));
  const auto formatted = formatSql(d, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatSql(d, formatted.sql).sql == formatted.sql);
  success(*compile(d, formatted.sql));
  CHECK(convertSql(d, d, sql).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, sql).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, "UPDATE sales.orders SET id=9 WITH RR;").ok());
  for (const auto *source : {"SET ISOLATION DIRTY READ;", "SET ISOLATION = READ UNCOMMITTED;",
       "SET CURRENT ISOLATION TO CURSOR STABILITY;", "SET CURRENT ISOLATION REPEATABLE READ;",
       "SET CURRENT ISOLATION SERIALIZABLE;", "SET CURRENT ISOLATION RS;",
       "INSERT INTO SALES.ORDERS (ID) SELECT ID FROM ARCHIVE.ORDERS ORDER BY ID FETCH FIRST ROW ONLY WITH RR;"})
    success(*compile(d, source));
  for (const auto *source : {"SET CURRENT ISOLATION NULL;", "SET CURRENT ISOLATION 'RR';",
       "SET ISOLATION = READ STABILITY;", "SET ISOLATION SNAPSHOT;", "SET ISOLATION RR RESET;",
       "UPDATE sales.orders SET id=9 WITH RESET;", "DELETE FROM orders WITH RS USE AND KEEP UPDATE LOCKS;",
       "SELECT id FROM (SELECT id FROM orders WITH RR) d;"})
    CHECK(!compile(d, source)->syntaxValid);
}

void teradataCtasModel() {
  constexpr auto dialect = Dialect::Teradata;
  const std::string source =
      "create table sales (id int, amount decimal(12,3)); "
      "create multiset volatile table staging (sale_id, total) as (select id, amount from sales) "
      "with no data and statistics primary index (sale_id) on commit preserve rows; "
      "create table sales_copy as sales with data and no statistics; "
      "select total from staging";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  const auto &staging = parsed->model.at(parsed->model.roots.at(1) - 1);
  CHECK(staging.ddl && staging.ddl->teradataCtas && staging.ddl->temporary && !staging.ddl->globalTemporary);
  CHECK(staging.ddl->teradataMultiset == true && staging.ddl->withNoData);
  CHECK(!staging.ddl->teradataCtas->tableSource &&
        staging.ddl->teradataCtas->statistics == TeradataCtasStatistics::EmptyHistograms);
  CHECK(staging.ddl->onCommit == "PRESERVE ROWS" && staging.ddl->mppLayout->distributionColumns.front() == "sale_id");
  CHECK(parsed->source.slice(staging.ddl->teradataCtas->statisticsOrigin) == "and statistics");
  const auto &copy = parsed->model.at(parsed->model.roots.at(2) - 1);
  CHECK(copy.ddl->teradataCtas->tableSource && copy.ddl->teradataCtas->statistics == TeradataCtasStatistics::Omit);
  CHECK(copy.source && parsed->model.at(copy.source - 1).tables.front().definition);
  const auto &read = parsed->model.at(parsed->model.roots.at(3) - 1);
  CHECK(read.tables.front().definition && read.tables.front().definition->columns.back().name == "total");
  const auto &copiedType = read.tables.front().definition->columns.back().sqlType;
  CHECK(copiedType && copiedType->scale == 3);
  CHECK(dumpAST(*parsed).find("\"statistics\":\"empty-histograms\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.syntaxSupported && formatted.sql.find("AND STATISTICS") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());
}

void teradataSampleModel() {
  constexpr auto dialect = Dialect::Teradata;
  MemoryCatalog catalog;
  catalog.tables.push_back({"", "sales", "customers",
      {{"id", ValueType::Integer}, {"region", ValueType::String}, {"amount", ValueType::Integer}}});
  const std::string source = "SELECT id, SAMPLEID AS segment FROM sales.customers "
      "SAMPLE WITH REPLACEMENT RANDOMIZED ALLOCATION WHEN region='TX' THEN 2,3 "
      "WHEN amount > 5 THEN .25,.75 ELSE 1 END ORDER BY segment;";
  const auto parsed = compile(dialect, source, {}, &catalog, {"", "sales", dialect});
  success(*parsed);
  const auto &query = parsed->model.at(0);
  const auto &sample = *query.ext().teradataSample;
  CHECK(sample.stratified && sample.withReplacement && sample.randomizedAllocation && sample.groups.size() == 3);
  CHECK(sample.groups[0].kind == TeradataSampleAmountKind::Count && sample.groups[0].amounts.size() == 2);
  CHECK(sample.groups[1].kind == TeradataSampleAmountKind::Fraction && sample.groups[1].amounts.front().spelling == ".25");
  CHECK(!sample.groups[2].predicate && sample.groups[2].amounts.front().spelling == "1");
  CHECK(parsed->source.slice(sample.groups[1].amounts.back().origin) == ".75");
  const auto &predicate = query.expressions.at(sample.groups[1].predicate);
  CHECK(query.expressions.at(predicate.operands.front()).binding);
  CHECK(parsed->model.types.get(projection(*parsed, 1).sqlType).family == TypeFamily::Integer);
  CHECK(dumpAST(*parsed).find("\"teradataSample\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"randomizedAllocation\":true") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("SAMPLE") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, {"", "sales", dialect}));
  CHECK(formatSql(dialect, formatted.sql).sql == formatted.sql);
}

void hsqlDbSystemTimeModel() {
  constexpr auto dialect = Dialect::HsqlDb;
  const std::string source = "CREATE TABLE history_rows (id INT, started TIMESTAMP(9) GENERATED ALWAYS AS ROW START,"
      " finished TIMESTAMP(0) GENERATED ALWAYS AS ROW END, PERIOD FOR SYSTEM_TIME(started, finished))"
      " WITH SYSTEM VERSIONING; SELECT h.started FROM history_rows "
      "FOR SYSTEM_TIME FROM DATE '2021-01-01' TO CAST(? AS TIMESTAMP) AS h;";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  const auto &ddl = *parsed->model.at(0).ddl;
  CHECK(ddl.hsqlDbTemporal && ddl.hsqlDbTemporal->versioned && ddl.hsqlDbTemporal->period->start == "STARTED");
  CHECK(ddl.definitions[1].hsqlDbBoundary->role == HsqlDbRowBoundary::Start);
  const auto &read = parsed->model.at(1);
  CHECK(read.tables.size() == 1 && read.tables.front().alias == "H");
  const auto &history = *read.tables.front().hsqlDbHistory;
  CHECK(history.mode == HsqlDbHistoricalReadMode::FromTo);
  CHECK(parsed->source.slice(history.origin) == "FOR SYSTEM_TIME FROM DATE '2021-01-01' TO CAST(? AS TIMESTAMP)");
  const auto &bound = read.expressions.at(history.upper);
  CHECK(bound.kind == ExprKind::Cast);
  CHECK(parsed->model.types.get(read.expressions.at(bound.operands.front()).sqlType).family == TypeFamily::Timestamp);
  const auto &result = read.expressions.at(read.projections.front().expression);
  const auto &type = parsed->model.types.get(result.sqlType);
  CHECK(type.family == TypeFamily::Timestamp && type.timeZone == TimeZoneKind::With && type.precision == 6);
  CHECK(dumpAST(*parsed).find("\"hsqlDbTemporal\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"hsqlDbHistory\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  const auto standalone = compile(dialect,
      "SELECT h.id FROM history_rows FOR SYSTEM_TIME AS OF CURRENT_TIMESTAMP - 2 DAY AS h");
  success(*standalone);
  const auto generated = generateSql(standalone->model, dialect);
  CHECK(generated.ok() && generated.sql.find("FOR SYSTEM_TIME AS OF") != std::string::npos);
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(standalone->model, Dialect::PostgreSQL).ok());
}

void hsqlDbPeriodPredicates() {
  constexpr auto dialect = Dialect::HsqlDb;
  const std::string source = "CREATE TABLE bookings(id INTEGER, starts DATE NOT NULL, ends DATE); "
      "SELECT period(b.starts, b.ends) immediately precedes period(b.ends, b.ends + INTERVAL '1' DAY), "
      "(b.starts, INTERVAL '1' DAY) overlaps (b.starts, b.ends), "
      "period(b.starts, b.ends) contains b.starts FROM bookings AS b;";
  const auto compiled = compile(dialect, source);
  success(*compiled);
  const auto &query = compiled->model.at(compiled->model.roots.back() - 1);
  const auto &before = query.expressions.at(query.projections[0].expression);
  CHECK(before.kind == ExprKind::HsqlDbPeriodPredicate && before.value == "IMMEDIATELY PRECEDES");
  CHECK(before.operands.size() == 4);
  CHECK(query.expressions.at(before.operands.front()).binding.has_value());
  CHECK(compiled->model.types.get(before.sqlType).family == TypeFamily::Boolean);
  CHECK(compiled->model.types.get(before.sqlType).nullability == Nullability::Nullable);
  CHECK(query.expressions.at(query.projections[1].expression).kind == ExprKind::HsqlDbRowOverlaps);
  CHECK(query.expressions.at(query.projections[2].expression).operands.size() == 3);
  CHECK(dumpAST(*compiled).find("\"hsqldb-period-predicate\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"hsqldb-row-overlaps\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("IMMEDIATELY PRECEDES") != std::string::npos);
  success(*compile(dialect, formatted.sql));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
}

void informixDatabaseSessions() {
  constexpr auto dialect = Dialect::Informix;
  const NameResolutionContext names{"app", "public", dialect};
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "ledger", {{"app_id", ValueType::Integer}}});
  catalog.tables.push_back({"archive", "public", "ledger", {{"historic_id", ValueType::Integer}}});
  const auto parsed = compile(dialect,
      "DATABASE archive EXCLUSIVE; SELECT historic_id FROM ledger; "
      "CLOSE DATABASE; DATABASE '//edge/archive'; SELECT remote_id FROM ledger;",
      {}, &catalog, names);
  success(*parsed);
  CHECK(parsed->model.roots.size() == 5);
  const auto root = [&](std::size_t i) -> const ModelStatement & {
    return parsed->model.at(parsed->model.roots.at(i) - 1);
  };
  CHECK(root(0).ext().informixDatabaseSession && root(0).ext().informixDatabaseSession->exclusive);
  CHECK(root(1).context.database == "archive" && root(1).context.informixDatabaseScope == InformixDatabaseScope::Local);
  CHECK(root(1).tables.front().definition->database == "archive");
  CHECK(root(2).ext().informixDatabaseSession && root(2).ext().informixDatabaseSession->close);
  CHECK(root(3).ext().informixDatabaseSession && root(3).ext().informixDatabaseSession->path);
  CHECK(root(4).context.informixDatabaseScope == InformixDatabaseScope::Remote);
  CHECK(!root(4).tables.front().definition && !root(4).catalogChecked);
  CHECK(dumpAST(*parsed).find("\"exclusive\":true") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"action\":\"close\"") != std::string::npos);
  const auto formatted = formatSql(dialect, "database archive@edge exclusive; close database;");
  CHECK(formatted.syntaxSupported && formatted.sql.find("DATABASE archive@edge EXCLUSIVE") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));
}

void informixQualifiedRelations() {
  constexpr auto dialect = Dialect::Informix;
  MemoryCatalog catalog;
  catalog.tables.push_back({"app", "public", "ledger", {{"id", ValueType::Integer}, {"local_balance", ValueType::Integer}}});
  catalog.tables.push_back({"archive", "finance", "ledger", {{"id", ValueType::Integer}, {"archived_balance", ValueType::Integer}}});
  const NameResolutionContext names{"app", "public", dialect};
  const std::string source =
      "select past.archived_balance, remote.remote_balance from archive:finance.ledger past "
      "join app@edge:public.ledger remote on past.id=remote.id";
  const auto parsed = compile(dialect, source, {}, &catalog, names);
  success(*parsed);
  const auto &query = parsed->model.at(0);
  CHECK(query.tables.size() == 2 && !query.catalogChecked);
  const auto &past = query.tables[0];
  CHECK(past.informixLocation && past.informixLocation->database == "archive" && !past.informixLocation->server);
  CHECK(past.definition && past.definition->database == "archive" && past.definition->schema == "finance");
  const auto &remote = query.tables[1];
  CHECK(remote.informixLocation && remote.informixLocation->server == "edge" && !remote.definition);
  CHECK(parsed->source.slice(remote.informixLocation->origin) == "app@edge:public.ledger");
  CHECK(dumpAST(*parsed).find("\"informixLocation\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"server\":\"edge\"") != std::string::npos);
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported && formatted.sql.find("app@edge:public.ledger") != std::string::npos);
  success(*compile(dialect, formatted.sql, {}, &catalog, names));

  const auto qualified = compile(dialect,
      "SELECT archive:finance.ledger.archived_balance, app:public.ledger.* "
      "FROM archive:finance.ledger JOIN ledger ON archive:finance.ledger.id=app:public.ledger.id",
      {}, &catalog, names);
  success(*qualified);
  const auto &qualifiedQuery = qualified->model.at(0);
  const auto &column = qualifiedQuery.expressions.at(qualifiedQuery.projections.front().expression);
  CHECK(column.dialectOrEmpty().informixLocation && column.dialectOrEmpty().informixLocation->database == "archive");
  CHECK(column.binding && column.binding->table == 0 && column.binding->column == 1);
  CHECK(qualified->source.slice(column.origin) == "archive:finance.ledger.archived_balance");
  const auto &star = qualifiedQuery.expressions.at(qualifiedQuery.projections.back().expression);
  CHECK(star.kind == ExprKind::Star && star.dialectOrEmpty().informixLocation && star.dialectOrEmpty().informixLocation->database == "app");

  LanguageOptions gbase;
  gbase.extension = SqlExtension::GBase8s;
  const auto bare = compile(dialect,
      "SELECT ledger.local_balance FROM archive:finance.ledger "
      "JOIN app:public.ledger ON archive:finance.ledger.id=app:public.ledger.id", gbase, &catalog, names);
  success(*bare);
  const auto &bareQuery = bare->model.at(0);
  const auto &bareColumn = bareQuery.expressions.at(bareQuery.projections.front().expression);
  CHECK(bareColumn.binding && bareColumn.binding->table == 1);
  const auto misplaced = compile(dialect, "SELECT ledger.archived_balance FROM archive:finance.ledger",
                                 gbase, &catalog, names);
  CHECK(!misplaced->ok() && has(*misplaced, DiagnosticCode::UnknownColumn));
  const auto duplicate = compile(dialect, "SELECT * FROM ledger CROSS JOIN app:public.ledger",
                                 gbase, &catalog, names);
  CHECK(!duplicate->ok() && has(*duplicate, DiagnosticCode::DuplicateAlias));

  const auto update = compile(dialect, "UPDATE archive:finance.ledger SET archived_balance=? WHERE id=?", {}, &catalog, names);
  success(*update);
  CHECK(update->model.at(0).targetReference->informixLocation->database == "archive");
  const auto wrongColumn = compile(dialect, "UPDATE archive:finance.ledger SET local_balance=10", {}, &catalog, names);
  CHECK(!wrongColumn->ok() && has(*wrongColumn, DiagnosticCode::UnknownColumn));
}

void verticaProjectionModel() {
  constexpr auto dialect = Dialect::Vertica;
  const std::string source = "CREATE TABLE public.base_trade (id INT, city VARCHAR(20), bid INT); "
      "CREATE PROJECTION public.trade_design (GROUPED(city ENCODING RLE, id ACCESSRANK 2), bid) "
      "AS SELECT b.city, b.id AS key_id, b.bid FROM public.base_trade AS b ORDER BY key_id "
      "SEGMENTED BY HASH(key_id) ALL NODES OFFSET 0 KSAFE 1 ON PARTITION RANGE BETWEEN 1 AND 100; "
      "SELECT city FROM public.trade_design;";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  const auto &ddl = parsed->model.at(parsed->model.roots[1] - 1);
  const auto &design = *ddl.ddl->verticaProjection;
  CHECK(ddl.ddl->object == ObjectKind::Projection && design.columns.size() == 3);
  CHECK(design.columns[0].encoding == "RLE" && design.columns[0].storageGroup == 1);
  CHECK(design.columns[1].accessRank == 2 && design.columns[1].storageGroup == 1);
  CHECK(design.segmentation == VerticaSegmentation::Hash && design.offset == 0 && design.ksafe == 1);
  const auto &query = parsed->model.at(ddl.source - 1);
  const auto &hash = query.expressions.at(query.ext().verticaProjectionSegmentation);
  CHECK(hash.name.size() == 1 && hash.operands.size() == 1);
  const auto &argument = query.expressions.at(hash.operands.front());
  CHECK(argument.outputColumn == 1 && argument.name.front() == "key_id");
  CHECK(ddl.expressions.at(design.lower).kind == ExprKind::Number);
  const auto &read = parsed->model.at(parsed->model.roots.back() - 1);
  CHECK(read.tables.front().definition->kind == ObjectKind::Projection);
  CHECK(read.tables.front().definition->columns.front().name == "city");
  const auto formatted = formatSql(dialect, source);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  CHECK(dumpAST(*parsed).find("\"verticaProjection\"") != std::string::npos);
  CHECK(dumpModel(*parsed).find("\"verticaProjectionSegmentation\"") != std::string::npos);
}

void db2BusinessTimeModel() {
  constexpr auto dialect = Dialect::Db2;
  const std::string sql = "CREATE TABLE policies (id INT, premium INT, first_day DATE NOT NULL, "
      "last_day DATE NOT NULL, PERIOD BUSINESS_TIME(first_day,last_day)); "
      "UPDATE policies FOR PORTION OF BUSINESS_TIME FROM ? TO ? SET premium=240 WHERE id=1;";
  const auto compiled = compile(dialect, sql);
  success(*compiled);
  const auto &ddl = *compiled->model.at(0).ddl;
  CHECK(ddl.db2BusinessPeriod && ddl.db2BusinessPeriod->start == "FIRST_DAY");
  const auto &write = compiled->model.at(1);
  CHECK(write.ext().db2BusinessPortion && write.target->definition->db2BusinessPeriodKnown);
  const auto &portion = *write.ext().db2BusinessPortion;
  CHECK(compiled->source.slice(portion.origin) == "FOR PORTION OF BUSINESS_TIME FROM ? TO ?");
  CHECK(write.expressions.at(portion.from).kind == ExprKind::Parameter);
  CHECK(compiled->model.types.get(write.expressions.at(portion.from).sqlType).family == TypeFamily::Date);
  CHECK(dumpAST(*compiled).find("\"db2BusinessPeriod\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"db2BusinessPortion\"") != std::string::npos);
  const auto formatted = formatSql(dialect, sql);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  success(*compile(dialect, formatted.sql));
  const auto generated = generateSql(compiled->model, dialect);
  CHECK(generated.ok());
  success(*compile(dialect, generated.sql));
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
}

void db2Frontend() {
  const auto d = Dialect::Db2;
  CHECK(parseDialectProfile("Db2")->dialect == d);
  CHECK(std::string_view(dialectName(d)) == "db2");
  MemoryCatalog catalog;
  catalog.tables.push_back({"APP", "SALES", "ORDERS",
                            {{"ID", ValueType::Integer}, {"Mixed", ValueType::String}},
                            true, true});
  const auto parse = [&](std::string sql) {
    return compile(d, std::move(sql), {}, &catalog, {"APP", "SALES", d});
  };
  const std::string lockText = "lock table sales.orders in exclusive mode;";
  const auto locked = parse(lockText);
  success(*locked);
  const auto &lock = locked->model.front();
  CHECK(lock.kind == StatementKind::LockTable && lock.tableLock->mode == TableLockMode::Exclusive);
  CHECK(lock.tableLock->targets.size() == 1 &&
        (lock.tableLock->targets.front().name == std::vector<std::string>{"SALES", "ORDERS"}));
  CHECK(lock.transactionEffect == TransactionEffect::PreservesTransaction);
  const auto regeneratedLock = generateSql(locked->model, d);
  CHECK(regeneratedLock.ok() && regeneratedLock.sql == "LOCK TABLE \"SALES\".\"ORDERS\" IN EXCLUSIVE MODE;");
  success(*parse(regeneratedLock.sql));
  CHECK(formatSql(d, lockText).syntaxSupported);
  CHECK(convertSql(d, d, lockText).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, lockText).ok());
  const auto session = parse("SET CURRENT LOCK TIMEOUT = WAIT 60; "
      "LOCK TABLE sales.orders IN SHARE MODE; ROLLBACK; VALUES CURRENT LOCK TIMEOUT; "
      "SET LOCK TIMEOUT NOT WAIT; VALUES CURRENT LOCK TIMEOUT; "
      "SET LOCK TIMEOUT NULL; VALUES CURRENT LOCK TIMEOUT; "
      "SET LOCK TIMEOUT = :timeout; VALUES CURRENT LOCK TIMEOUT;");
  success(*session);
  const auto root = [&](std::size_t index) -> const ModelStatement & {
    return session->model.at(session->model.roots.at(index) - 1);
  };
  CHECK(root(0).ext().db2SetLockTimeout->seconds == 60 &&
        root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit);
  CHECK(root(1).context.db2LockTimeoutSeconds == 60);
  CHECK(root(3).context.db2LockTimeoutSeconds == 60);
  CHECK(root(5).context.db2LockTimeoutSeconds == 0);
  CHECK(!root(7).context.db2LockTimeoutSeconds && !root(9).context.db2LockTimeoutSeconds &&
        root(8).ext().db2SetLockTimeout->hostVariable == ":timeout");
  const auto &reg = root(3).expressions.at(root(3).rows.front().front());
  CHECK(reg.kind == ExprKind::Db2SpecialRegister && reg.value == "CURRENT LOCK TIMEOUT");
  CHECK(session->model.types.get(reg.sqlType).bits == 32);
  const auto sessionSql = generateSql(session->model, d);
  CHECK(sessionSql.ok() && sessionSql.sql.find("LOCK TIMEOUT = WAIT 60") != std::string::npos);
  success(*parse(sessionSql.sql));
  CHECK(!convertSql(d, Dialect::PostgreSQL, "SET LOCK TIMEOUT WAIT 30;").ok());
  const std::string explainText = "explain all with snapshot with reopt once set queryno = 12 "
      "set querytag = 'owner''s plan' for update sales.orders set id = 2 where id = 1 with rs;";
  const auto explained = parse(explainText);
  success(*explained);
  const auto &plan = explained->model.front();
  CHECK(plan.kind == StatementKind::Explain && plan.ext().db2Explain->plan == Db2ExplainPlan::All);
  CHECK(plan.ext().db2Explain->snapshot == Db2ExplainSnapshot::Include && plan.ext().db2Explain->reoptOnce &&
        plan.ext().db2Explain->queryNumber == 12 && plan.ext().db2Explain->queryTag == "owner's plan");
  CHECK(explained->model.at(plan.source - 1).kind == StatementKind::Update);
  CHECK(dumpAST(*explained).find("\"queryNumber\":12") != std::string::npos);
  CHECK(dumpModel(*explained).find("\"reoptOnce\":true") != std::string::npos);
  const auto planSql = generateSql(explained->model, d);
  CHECK(planSql.ok() && planSql.sql.find("'owner''s plan'") != std::string::npos);
  success(*parse(planSql.sql));
  const auto prettyExplain = formatSql(d, explainText);
  CHECK(prettyExplain.ok() && prettyExplain.syntaxSupported &&
        prettyExplain.sql.find("WITH SNAPSHOT WITH REOPT ONCE SET QUERYNO") != std::string::npos);
  success(*parse(prettyExplain.sql));
  CHECK(formatSql(d, prettyExplain.sql).sql == prettyExplain.sql);
  CHECK(convertSql(d, d, explainText).ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, explainText).ok());
  const std::string input = R"(select id, "Mixed" from orders order by id
offset 3 rows fetch next 4 rows only for fetch only optimize for 1 row
with rs use and keep share locks;)";
  const auto compiled = parse(input);
  success(*compiled);
  const auto &q = compiled->model.front();
  CHECK(q.tables.front().name.front() == "ORDERS");
  CHECK(projection(*compiled).binding);
  CHECK(projection(*compiled, 1).name.front() == "Mixed");
  CHECK(q.limit && q.offset && q.ext().db2Read && q.ext().db2Read->readOnly);
  CHECK(q.ext().db2Read->optimizeForRows == 1);
  CHECK(q.ext().db2Read->isolation == Db2Isolation::ReadStability);
  CHECK(q.ext().db2Read->keepLocks == Db2KeepLocks::Share);
  CHECK(dumpAST(*compiled).find("\"isolation\":\"RS\"") != std::string::npos);
  CHECK(dumpModel(*compiled).find("\"keepLocks\":\"SHARE\"") != std::string::npos);

  const auto generated = generateSql(compiled->model, d);
  CHECK(generated.ok());
  CHECK(generated.sql.find("FOR READ ONLY OPTIMIZE FOR 1 ROW WITH RS USE AND KEEP SHARE LOCKS") != std::string::npos);
  success(*parse(generated.sql));
  const auto native = convertSql(d, d, input);
  CHECK(native.ok() && native.sql.find("WITH RS USE AND KEEP SHARE LOCKS") != std::string::npos);
  const auto foreign = convertSql(d, Dialect::PostgreSQL, input);
  CHECK(!foreign.ok() && foreign.sql.empty());
  CHECK(!generateSql(compiled->model, Dialect::PostgreSQL).ok());
  const auto formatted = formatSql(d, input);
  CHECK(formatted.ok() && formatted.syntaxSupported);
  CHECK(formatted.sql.find("WITH RS USE AND KEEP SHARE LOCKS") != std::string::npos);
  CHECK(formatSql(d, formatted.sql).sql == formatted.sql);
  success(*parse(formatted.sql));

  for (auto sql : {
      "SELECT id FROM orders WITH UR;",
      "SELECT id FROM orders WITH CS;",
      "SELECT id FROM orders LIMIT 1, 4 WITH UR;",
      "SELECT id FROM orders LIMIT 4 OFFSET 1;",
      "SELECT id FROM orders WITH RR USE AND KEEP UPDATE LOCKS;",
      "SELECT id FROM orders UNION ALL SELECT id FROM orders FETCH FIRST ROW ONLY WITH RR;",
      "SELECT d.id FROM (VALUES 1, 2, 3) AS d(id);",
      "WITH d(id) AS (VALUES (1), (2)) SELECT id FROM d;",
      "INSERT INTO orders(id) VALUES (1), (2);",
      "UPDATE orders SET id=3 WHERE id=2;",
      "DELETE FROM orders WHERE id=3;"}) {
    const auto query = parse(sql);
    success(*query);
    const auto output = generateSql(query->model, d);
    CHECK(output.ok());
    success(*parse(output.sql));
  }
  const auto compound = parse("SELECT id FROM orders UNION ALL SELECT id FROM orders WITH RR;");
  success(*compound);
  const auto compoundSql = generateSql(compound->model, d);
  CHECK(compoundSql.ok() && compoundSql.sql.find("WITH RR") != std::string::npos);
  CHECK(!generateSql(compound->model, Dialect::PostgreSQL).ok());
  const auto typedValues = parse("VALUES 1, 2, 3;");
  success(*typedValues);
  CHECK(typedValues->model.front().rows.size() == 3);
  CHECK(has(*parse("SELECT missing FROM orders WITH UR"), DiagnosticCode::UnknownColumn));
  CHECK(has(*parse("SELECT id FROM missing WITH UR"), DiagnosticCode::UnknownTable));
  CHECK(has(*parse("SELECT mixed FROM orders WITH UR"), DiagnosticCode::UnknownColumn));

  for (auto sql : {"SELECT 1;", "SELECT id FROM orders LIMIT ALL;",
       "SELECT id FROM orders FETCH FIRST 2 ROWS WITH TIES;",
       "SELECT id FROM orders OPTIMIZE FOR 0 ROWS;",
       "SELECT id FROM orders OPTIMIZE FOR 2147483648 ROWS;",
       "SELECT id FROM orders WITH CS USE AND KEEP UPDATE LOCKS;",
       "SELECT id FROM orders WITH READ COMMITTED;",
       "SELECT id FROM (SELECT id FROM orders FOR READ ONLY) d;",
       "INSERT INTO orders(id) SELECT id FROM orders OPTIMIZE FOR 2 ROWS;",
       "SELECT id FROM orders WITH UR OPTIMIZE FOR 1 ROW;"})
    CHECK(!parse(sql)->syntaxValid);

  const auto simple = convertSql(d, Dialect::PostgreSQL, "SELECT id FROM orders FETCH FIRST 3 ROWS ONLY;");
  CHECK(simple.ok() && simple.sql.find("LIMIT 3") != std::string::npos);
  const auto toDb2 = convertSql(Dialect::PostgreSQL, d, "SELECT id FROM orders LIMIT 3;");
  CHECK(toDb2.ok() && toDb2.sql.find("FETCH FIRST 3 ROWS ONLY") != std::string::npos);
  success(*compile(d, toDb2.sql));
  CHECK(!convertSql(Dialect::PostgreSQL, d, "SELECT 1;").ok());
  CHECK(!convertSql(d, Dialect::PostgreSQL, "SELECT id FROM orders ORDER BY id;").ok());
  const auto explicitNulls = convertSql(d, Dialect::PostgreSQL,
      "SELECT id FROM orders ORDER BY id NULLS LAST;");
  CHECK(explicitNulls.ok() && explicitNulls.sql.find("NULLS LAST") != std::string::npos);
  const auto defaultNulls = convertSql(Dialect::PostgreSQL, d, "SELECT id FROM orders ORDER BY id;");
  CHECK(defaultNulls.ok() && defaultNulls.sql.find("NULLS LAST") != std::string::npos);
  const auto concat = compile(d, "VALUES 1 + 2 CONCAT '3';");
  success(*concat);
  const auto &value = concat->model.front().rows.front().front();
  const auto &plus = concat->model.front().expressions.at(value);
  CHECK(plus.value == "+" && concat->model.front().expressions.at(plus.operands.back()).value == "CONCAT");
  CHECK(!convertSql(d, Dialect::PostgreSQL, "VALUES 1 CONCAT '3';").ok());
}

void configuredSectionBreaks() {
  for (const auto *preset : {"Readable", "Compact", "Expanded"}) {
    for (const auto *newline : {"\n", "\r\n", "\r"}) {
      for (unsigned limit = 0; limit <= 3; ++limit) {
        auto style = formatPreset(preset);
        style.blankLinesBetweenStatements = 1;
        style.maxEmptyLines = style.routineMaxEmptyLines = limit;
        const std::string eol = std::string(newline) == "\r\n" ? "\r\n" : "\n";
        const auto gap = std::string(newline) + newline + newline + newline + newline;
        const auto checkGap = [&](const std::string &source, unsigned empty) {
          const auto formatted = formatSql(Dialect::MySQL, source, style);
          CHECK(formatted.ok());
          const auto start = formatted.sql.find(eol, formatted.sql.find(';'));
          CHECK(start != std::string::npos);
          auto pos = start;
          while (formatted.sql.compare(pos, eol.size(), eol) == 0)
            pos += eol.size();
          CHECK(pos - start == eol.size() * (1 + empty));
          CHECK(formatSql(Dialect::MySQL, formatted.sql, style).sql == formatted.sql);
        };
        for (const auto &source : {"SELECT 1;" + gap + "-- section\nSELECT 2;",
                                   "SELECT 1;" + gap + "SELECT 2;"})
          checkGap(source, std::max(1u, limit));
        if (std::string(newline) != "\r")
          checkGap("SELECT 1; -- keep" + gap + "SELECT 2;", std::max(1u, limit));
        checkGap("CREATE PROCEDURE demo() BEGIN SELECT 1;" + gap + "-- section\nSELECT 2; END;", limit);
        const auto ddl = formatSql(Dialect::MySQL, "CREATE TABLE t(a varchar(" + gap + "256" + gap + "));", style);
        CHECK(ddl.ok() && ddl.sql.find("varchar(256)") != std::string::npos);
      }
    }
  }
}

void unfinishedSelectBoundaries() {
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle, Dialect::SQLServer}) {
    for (const auto *preset : {"Readable", "Expanded", "Compact"}) {
      const auto style = formatPreset(preset);
      for (const auto *gap : {"\n", "\r\n", "\r"}) {
        for (const auto *first : {"SELECT 1", "SELECT a /* keep */", "SELECT id FROM users"}) {
          const auto draft = std::string(first) + gap + "SELECT 2";
          const auto result = formatSql(dialect, draft, style);
          CHECK(result.ok());
          CHECK(result.sql.find("\nSELECT") != std::string::npos);
          CHECK(result.sql.find(';') == std::string::npos);
          CHECK(formatSql(dialect, result.sql, style).sql == result.sql);
        }
      }
      for (const auto *valid : {"SELECT id FROM sales UNION ALL\nSELECT id FROM users", "INSERT INTO t(a)\nSELECT id FROM users",
                                "SELECT 'select 1' AS x FROM (SELECT id AS n FROM sales) q"}) {
        const auto formatted = formatSql(dialect, valid, style);
        CHECK(formatted.ok() && formatted.syntaxSupported);
        CHECK(formatSql(dialect, formatted.sql, style).sql == formatted.sql);
      }
    }
  }
}

void clientTemplateLayout() {
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::Oracle, Dialect::SQLServer}) {
    for (const auto *preset : {"Readable", "Compact", "Expanded"}) {
      const auto style = formatPreset(preset);
      for (const auto *projection : {"id", "*", "t.*"}) {
        const auto single = formatSql(dialect, std::string("select ") + projection +
            " from tab t where id=1;", style);
        CHECK(single.ok() && single.syntaxSupported && single.sql.find("FROM tab") != std::string::npos);
        CHECK(single.sql.find(projection) != std::string::npos);
        CHECK(formatSql(dialect, single.sql, style).sql == single.sql);
      }
      const std::string source = "select '${literal}' as msg, ${Name} from ${schema}.${table} "
                                 "where id=${Param.id} /* ${ignored} */ and n=2;";
      const auto formatted = formatSql(dialect, source, style);
      CHECK(formatted.ok() && !formatted.syntaxSupported);
      CHECK(formatSql(dialect, formatted.sql, style).sql == formatted.sql);
      int atoms = 0;
      for (const auto &map : formatted.mapping) {
        const auto raw = source.substr(map.before.begin, map.before.end - map.before.begin);
        if (raw.find("${") == std::string::npos)
          continue;
        ++atoms;
        CHECK(formatted.sql.substr(map.after.begin, map.after.end - map.after.begin) == raw);
      }
      CHECK(atoms == 6);
      const std::string hash = "select id from t where id=#{row.Id, jdbcType=INTEGER} and n=1;";
      const auto preserved = formatSql(dialect, hash, style);
      CHECK(preserved.ok());
      CHECK(preserved.sql.find("#{row.Id, jdbcType=INTEGER}") != std::string::npos);
      CHECK(formatSql(dialect, preserved.sql, style).sql == preserved.sql);
      if (dialect == Dialect::MySQL)
        CHECK(preserved.sql.find("#{row.Id, jdbcType=INTEGER} and n=1;") != std::string::npos);
    }
  }
  for (const auto *bad : {"select ${name", "select ${}", "select ${id; delete from t}", "select #{a, key=}"})
    CHECK(!formatSql(Dialect::PostgreSQL, bad).ok());
}

void projectionCommentLineBoundaries() {
  for (const auto dialect : {Dialect::MySQL, Dialect::PostgreSQL, Dialect::Oracle, Dialect::SQLServer}) {
    for (const std::string eol : {"\r", "\n", "\r\n"}) {
      if (dialect == Dialect::MySQL && eol == "\r") continue;
      for (auto preset : {"Readable", "Expanded", "Compact"}) {
        auto style = formatPreset(preset);
        style.lineEnding = LineEnding::LF;
        const auto sql = "select id," + eol + "-- next field" + eol + "amount, -- paid" +
                         eol + "/* separate */" + eol + "qty -- units" + eol + "from sales;";
        const auto out = formatSql(dialect, sql, style);
        CHECK(out.ok() && out.syntaxSupported);
        CHECK(out.sql.find('\r') == std::string::npos);
        const auto lineAt = [&](const std::string &marker) {
          const auto at = out.sql.find(marker);
          CHECK(at != std::string::npos);
          return std::count(out.sql.begin(), out.sql.begin() + at, '\n');
        };
        CHECK(lineAt("id,") < lineAt("-- next field"));
        CHECK(lineAt("-- next field") < lineAt("amount,"));
        CHECK(lineAt("amount,") == lineAt("-- paid"));
        CHECK(lineAt("-- paid") < lineAt("/* separate */"));
        CHECK(lineAt("/* separate */") < lineAt("qty"));
        CHECK(lineAt("qty") == lineAt("-- units"));
        CHECK(formatSql(dialect, out.sql, style).sql == out.sql);
        success(*compile(dialect, out.sql));
      }
    }
  }
}

void projectionAliasAndCommentLayout() {
  const auto expanded = formatPreset("Expanded");
  CHECK(expanded.alignAliases && expanded.alignTrailingComments);
  const auto style = parseFormatStyle("BasedOnStyle: Expanded\nAlignTrailingComments: false");
  CHECK(style.alignAliases && !style.alignTrailingComments);
  const auto commentsOnly = parseFormatStyle("BasedOnStyle: Expanded\nAlignAliases: false");
  CHECK(!commentsOnly.alignAliases && commentsOnly.alignTrailingComments);
  const auto column = [](const std::string &text, std::string_view token) {
    const auto pos = text.find(token);
    CHECK(pos != std::string::npos);
    return pos - (text.rfind('\n', pos) + 1);
  };
  for (const auto dialect : {Dialect::PostgreSQL, Dialect::Oracle, Dialect::MySQL, Dialect::SQLServer}) {
    for (const std::string sep : {" ", " AS "}) {
      const std::string query = "select sum(fee)" + sep + "total_fee, -- first\n"
          " sum(actual_fee)" + sep + "paid, -- second\n count(*)" + sep + "entries -- last\n from billing";
      const auto out = formatSql(dialect, query, expanded);
      CHECK(out.ok() && out.syntaxSupported);
      CHECK(column(out.sql, "total_fee") == column(out.sql, "paid"));
      CHECK(column(out.sql, "entries") == column(out.sql, "paid"));
      CHECK(column(out.sql, "-- first") == column(out.sql, "-- second"));
      CHECK(column(out.sql, "-- second") == column(out.sql, "-- last"));
      CHECK(formatSql(dialect, out.sql, expanded).sql == out.sql);
      const auto compact = formatSql(dialect, query, style);
      CHECK(compact.ok() && compact.sql.find("paid, -- second") != std::string::npos);
      const auto trailing = formatSql(dialect, query, commentsOnly);
      CHECK(trailing.ok() && trailing.sql.find("sum(fee)" + sep + "total_fee") != std::string::npos);
      CHECK(column(trailing.sql, "-- first") == column(trailing.sql, "-- second"));
      CHECK(column(trailing.sql, "-- second") == column(trailing.sql, "-- last"));
    }
  }
  FormatOptions ch;
  ch.language.extension = SqlExtension::ClickHouse;
  for (auto casing : {KeywordCase::Upper, KeywordCase::Lower, KeywordCase::Preserve}) {
    auto config = expanded;
    config.keywordCase = casing;
    const auto out = formatSql(Dialect::MySQL, "select * from MATERIAL m limit 100;", config, ch);
    CHECK(out.ok() && out.syntaxSupported && out.sql.find("MATERIAL m") != std::string::npos);
    CHECK(formatSql(Dialect::MySQL, out.sql, config, ch).sql == out.sql);
  }
}

void formattingConfiguration() {
  auto semis = parseFormatStyle("BreakBeforeSemicolon: true\n");
  CHECK(semis.breakBeforeSemicolon);
  CHECK(parseFormatStyle(dumpFormatStyle(semis)).breakBeforeSemicolon);
  for (auto dialect : {Dialect::PostgreSQL, Dialect::Oracle, Dialect::MySQL, Dialect::SQLServer}) {
    const auto formatted = formatSql(dialect, "select ';' as tag; -- keep\nselect 2\n;", semis);
    CHECK(formatted.ok());
    CHECK(formatted.sql.find("';'") != std::string::npos);
    CHECK(formatted.sql.find("\n; -- keep") != std::string::npos);
    CHECK(formatted.sql.substr(formatted.sql.size() - 2) == "\n;");
    CHECK(formatSql(dialect, formatted.sql, semis).sql == formatted.sql);
    CHECK(formatSql(dialect, "select 1;").sql == "SELECT 1;");
  }
  const auto routine = formatSql(Dialect::MySQL,
      "DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT ';'; END$$\nDELIMITER ;\nCALL p();", semis);
  CHECK(routine.ok());
  CHECK(routine.sql.find("SELECT ';'\n  ;") != std::string::npos);
  CHECK(routine.sql.find("END$$\n") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, routine.sql, semis).sql == routine.sql);
  const auto draft = formatSql(Dialect::MySQL, "select a,b from");
  CHECK(draft.ok() && !draft.syntaxSupported && draft.sql == "select a, b\nfrom");
  CHECK(!formatSql(Dialect::MySQL, "SELECT 'unterminated;").ok());
  FormatOptions editing;
  editing.allowIncompleteParentheses = true;
  for (const std::string source : {"select a,b from notes where id in (", "select 1; select coalesce(a, f(1,",
                                   "select (select x,y from t", "select fn(');', 2"}) {
    const auto partial = formatSql(Dialect::MySQL, source, {}, editing);
    CHECK(partial.ok() && !partial.syntaxSupported);
    CHECK(!partial.mapping.empty());
    CHECK(formatSql(Dialect::MySQL, partial.sql, {}, editing).sql == partial.sql);
  }
  for (const auto invalid : {"select 1)", "select (1; delete from t;", "select 'oops", "select (/*"})
    CHECK(!formatSql(Dialect::MySQL, invalid, {}, editing).ok());
  semis.lineEnding = LineEnding::CRLF;
  const auto crlf = formatSql(Dialect::MySQL, "select 1;", semis);
  CHECK(crlf.ok() && crlf.sql == "SELECT 1\r\n;");
  for(auto preset:{"Readable","Compact","Expanded"}){
    const auto style=formatPreset(preset);const auto text=dumpFormatStyle(style);
    CHECK(dumpFormatStyle(parseFormatStyle(text))==text);
  }
  auto style=parseFormatStyle("BasedOnStyle: Expanded\nIndentWidth: 3\nKeywordCase: Lower\nColumnLimit: 0\n");
  CHECK(style.indentWidth==3);CHECK(style.keywordCase==KeywordCase::Lower);CHECK(style.columnLimit==0);
  for(auto bad:{"IndentWidth: 0","ColumnLimit: 30","Unknown: true","UseTabs: yes","IndentWidth: 2\nIndentWidth: 4","SelectList: Wrong","BasedOnStyle: Other"}){
    bool threw=false;try{parseFormatStyle(bad);}catch(const std::exception&){threw=true;}CHECK(threw);
  }
}

void formattingOceanBaseDdlOptions() {
  using namespace std::string_literals;
  const auto dialect = Dialect::OceanBase;
  const auto options = "DEFAULT CHARSET = utf8mb4 ROW_FORMAT = DYNAMIC COMPRESSION = 'zstd_1.3.8' "
      "REPLICA_NUM = 1 BLOCK_SIZE = 16384 USE_BLOOM_FILTER = FALSE "
      "ENABLE_MACRO_BLOCK_BLOOM_FILTER = FALSE TABLET_SIZE = 134217728 PCTFREE = "s;
  const auto source = "CREATE TABLE `__mv_container` (`id` int(11) DEFAULT NULL) " + options + "10;\n" +
      "CREATE TABLE `绿码的` (`id` int(11) NOT NULL, PRIMARY KEY (`id`)) ORGANIZATION INDEX " + options + "0;";
  const auto parsed = compile(dialect, source);
  success(*parsed);
  CHECK(parsed->model.at(0).ddl->mysqlStorageOptions.size() == 8);
  CHECK(parsed->model.at(1).ddl->mysqlStorageOptions.size() == 9);
  CHECK(generateSql(parsed->model, dialect).ok());
  CHECK(!generateSql(parsed->model, Dialect::PostgreSQL).ok());

  auto style = parseFormatStyle("ColumnLimit: 52\nDdlOptions: Fit\nAssignmentAlignment: None");
  const auto fit = formatSql(dialect, source, style);
  CHECK(fit.ok() && fit.syntaxSupported);
  CHECK(fit.sql.find("\n  ORGANIZATION INDEX\n  DEFAULT CHARSET = utf8mb4\n  ROW_FORMAT = DYNAMIC") != std::string::npos);
  CHECK(fit.sql.find("TABLET_SIZE = 134217728\n  PCTFREE = 0;") != std::string::npos);
  CHECK(formatSql(dialect, fit.sql, style).sql == fit.sql);
  CHECK(compile(dialect, fit.sql)->ok());
  for (auto limit : {0u, 240u}) {
    style.columnLimit = limit;
    style.ddlOptions = ListLayout::Inline;
    CHECK(formatSql(dialect, source, style).sql.find(") ORGANIZATION INDEX DEFAULT CHARSET") != std::string::npos);
  }
  style.ddlOptions = ListLayout::Vertical;
  CHECK(formatSql(dialect, "CREATE SEQUENCE seq START WITH 1 INCREMENT BY 2;", style)
      .sql.find("\n  START WITH 1\n  INCREMENT BY 2;") != std::string::npos);

  const auto alignment = "UPDATE t SET a = 1, aaaaaaa = 2, bbb = 334;";
  style.assignmentAlignment = AssignmentAlignment::None;
  CHECK(formatSql(Dialect::MySQL, alignment, style).sql.find("  a = 1,\n  aaaaaaa = 2,\n  bbb = 334") != std::string::npos);
  style.assignmentAlignment = AssignmentAlignment::Equals;
  CHECK(formatSql(Dialect::MySQL, alignment, style).sql.find("  a       = 1,\n  aaaaaaa = 2,\n  bbb     = 334") != std::string::npos);
  style.assignmentAlignment = AssignmentAlignment::EqualsAndValues;
  const auto aligned = formatSql(Dialect::MySQL, alignment, style);
  CHECK(aligned.sql.find("  a       =   1,\n  aaaaaaa =   2,\n  bbb     = 334") != std::string::npos);
  CHECK(formatSql(Dialect::MySQL, aligned.sql, style).sql == aligned.sql);
  style.blankLinesBetweenStatements = 0;
  const auto setters = formatSql(Dialect::MySQL, "SET @a = 1; SET @aaaaaaa = 2; SET @bbb = 334;", style);
  CHECK(setters.ok() && setters.syntaxSupported);
  CHECK(setters.sql == "SET @a       =   1;\nSET @aaaaaaa =   2;\nSET @bbb     = 334;");
  CHECK(parseFormatStyle("AlignAssignments: false").assignmentAlignment == AssignmentAlignment::None);
  CHECK(parseFormatStyle("AssignmentAlignment: EqualsAndValues\nAlignAssignments: false").assignmentAlignment ==
      AssignmentAlignment::EqualsAndValues);
}

void formattingTypeModifiers() {
  const std::string alter =
      "ALTER TABLE `ai_video_saas`.`测试` CHANGE COLUMN `column_10` `column_te` datetime NULL, "
      "CHANGE COLUMN `column_12` `column_234` varchar (\n256\n) COLLATE `utf8mb4_unicode_ci` NULL, "
      "MODIFY COLUMN long_decimal_column_name decimal(18,4) NOT NULL;";
  for (const auto preset : {"Readable", "Compact", "Expanded"}) {
    auto style = formatPreset(preset);
    style.columnLimit = 40;
    style.functionArguments = ListLayout::Vertical;
    const auto formatted = formatSql(Dialect::MySQL, alter, style);
    CHECK(formatted.ok() && formatted.syntaxSupported);
    CHECK(formatted.sql.find("varchar(256) COLLATE") != std::string::npos);
    CHECK(formatted.sql.find("decimal(18, 4)") != std::string::npos);
    CHECK(formatted.sql.find("datetime NULL,\n") != std::string::npos);
    CHECK(checkSqlScript(Dialect::MySQL, formatted.sql).ok());
    CHECK(formatSql(Dialect::MySQL, formatted.sql, style).sql == formatted.sql);
  }

  const auto pg = formatSql(Dialect::PostgreSQL,
      "ALTER TABLE t ALTER COLUMN label TYPE varchar(256);");
  CHECK(pg.ok() && pg.syntaxSupported && pg.sql.find("varchar(256)") != std::string::npos);
  const auto sqlServer = formatSql(Dialect::SQLServer,
      "ALTER TABLE t ALTER COLUMN label varchar(MAX) NOT NULL;");
  CHECK(sqlServer.ok() && sqlServer.syntaxSupported && sqlServer.sql.find("varchar(MAX)") != std::string::npos);
  const auto oracle = formatSql(Dialect::Oracle,
      "ALTER TABLE t MODIFY (label varchar2(256 CHAR), amount number(18,-2));");
  CHECK(oracle.ok() && oracle.syntaxSupported && oracle.sql.find("varchar2(256 CHAR)") != std::string::npos);

  const auto create = formatSql(Dialect::MySQL,
      "CREATE TABLE t (label varchar(256), amount decimal(18,4));");
  CHECK(create.ok() && create.sql.find("varchar(256),\n") != std::string::npos);
  auto style = FormatStyle{};
  style.functionArguments = ListLayout::Vertical;
  const auto query = formatSql(Dialect::MySQL, "SELECT ROUND(amount, 2) FROM t;", style);
  CHECK(query.ok() && query.sql.find("ROUND(\n") != std::string::npos);
}

void postgresqlRoutineBodyAndParenthesisFormatting() {
  const std::string trigger =
      "CREATE OR REPLACE FUNCTION test.ddl_demo_touch_ticket()\n"
      "RETURNS trigger\nLANGUAGE plpgsql\nAS $function$\n"
      "BEGIN NEW.updated_at := clock_timestamp();\nRETURN NEW;\nEND;\n$function$";
  const auto formatted = formatSql(Dialect::PostgreSQL, trigger);
  CHECK(formatted.ok());
  CHECK(formatted.sql.find("test.ddl_demo_touch_ticket() RETURNS") != std::string::npos);
  CHECK(formatted.sql.find("\nBEGIN\n  NEW.updated_at") != std::string::npos);
  CHECK(formatted.sql.find("\nEND;\n$function$") != std::string::npos);
  CHECK(formatSql(Dialect::PostgreSQL, formatted.sql).sql == formatted.sql);

  // A selected PL/pgSQL body has no CREATE header; BEGIN/END must still own
  // their block indentation.
  const auto body = formatSql(Dialect::PostgreSQL,
      "BEGIN NEW.updated_at := clock_timestamp();\nRETURN NEW;\nEND;");
  CHECK(body.ok());
  CHECK(body.sql.rfind("BEGIN\n  NEW.updated_at", 0) == 0);
  CHECK(body.sql.find("\nEND;") != std::string::npos);
  CHECK(formatSql(Dialect::PostgreSQL, body.sql).sql == body.sql);
  const auto declared = formatSql(Dialect::PostgreSQL,
      "DECLARE v_count int; BEGIN v_count := 1; RETURN; END;");
  CHECK(declared.ok());
  CHECK(declared.sql.rfind("DECLARE\n  v_count int;\nBEGIN\n", 0) == 0);

  // Parenthesized expressions and derived tables are not function calls.
  const auto parents = formatSql(Dialect::PostgreSQL,
      "SELECT (1+2), a FROM (SELECT 1 AS a) s JOIN (SELECT 2 AS a) t "
      "ON (s.a=t.a) WHERE (a>0) AND (a<3) GROUP BY (a) HAVING (count(*)>0);");
  CHECK(parents.ok());
  for (const auto *prefix : {"SELECT (", "FROM (", "JOIN (", "ON (", "WHERE (",
                             "AND (", "GROUP BY (", "HAVING ("})
    CHECK(parents.sql.find(prefix) != std::string::npos);
  CHECK(formatSql(Dialect::PostgreSQL, parents.sql).sql == parents.sql);

  // Empty calls and empty parameter lists never expand into two lines.
  auto expanded = formatPreset("Expanded");
  expanded.functionArguments = ListLayout::Vertical;
  expanded.routineParameters = ListLayout::Vertical;
  const auto empty = formatSql(Dialect::PostgreSQL,
      "CREATE FUNCTION f() RETURNS int LANGUAGE sql AS $$SELECT now()::int;$$;", expanded);
  CHECK(empty.ok() && empty.syntaxSupported);
  CHECK(empty.sql.find("f()") != std::string::npos);
  CHECK(empty.sql.find("now()") != std::string::npos);
  CHECK(empty.sql.find("(\n)") == std::string::npos);

  // A routine body without a trailing semicolon still ends its statement.
  const auto separated = formatSql(Dialect::PostgreSQL,
      "CREATE OR REPLACE PROCEDURE p() LANGUAGE plpgsql AS $procedure$\n"
      "BEGIN\nREFRESH MATERIALIZED VIEW mv;\nEND;\n$procedure$\n\n"
      "CREATE MATERIALIZED VIEW mv USING heap TABLESPACE pg_default AS "
      "SELECT 1 AS x WITH DATA;");
  CHECK(separated.ok());
  CHECK(separated.sql.find("$procedure$\n\nCREATE MATERIALIZED VIEW") != std::string::npos);
  CHECK(formatSql(Dialect::PostgreSQL, separated.sql).sql == separated.sql);
}

void postgresqlRoutineUtilityAndMaterializedViewStorage() {
  LanguageOptions language;
  language.extension = SqlExtension::HighGo;
  const std::string procedure =
      "CREATE OR REPLACE PROCEDURE test.ddl_demo_refresh_totals()\n"
      "LANGUAGE plpgsql\nAS $procedure$\nBEGIN\n"
      "REFRESH MATERIALIZED VIEW test.ddl_demo_team_totals;\nEND;\n$procedure$";
  const auto routine = compileRoutine(Dialect::PostgreSQL, procedure, language);
  CHECK(routine.ok());
  bool refresh = false;
  for (const auto &node : routine.model.nodes)
    if (node.syntax.kind == ProceduralKind::Sql &&
        std::string_view(procedure).substr(node.syntax.expression.begin,
                                           node.syntax.expression.end - node.syntax.expression.begin)
                .find("REFRESH MATERIALIZED VIEW") != std::string_view::npos)
      refresh = true;
  CHECK(refresh);

  const std::string view =
      "CREATE MATERIALIZED VIEW test.ddl_demo_team_totals "
      "(team_id, ticket_count) USING heap WITH (fillfactor = 70) "
      "TABLESPACE pg_default AS SELECT team_id, count(*) AS ticket_count "
      "FROM test.ddl_demo_ticket GROUP BY team_id WITH DATA;";
  const auto highgo = compile(Dialect::PostgreSQL, view, language);
  success(*highgo);
  const auto &ddl = highgo->model.front().ddl;
  CHECK(ddl && ddl->object == ObjectKind::MaterializedView);
  CHECK(ddl->postgresAccessMethod == "heap");
  CHECK(ddl->tablespace == "pg_default");
  CHECK(ddl->postgresIndexStorage.size() == 1);
  CHECK(!ddl->withNoData);

  const auto native = compile(Dialect::PostgreSQL, view);
  success(*native);
  const auto generated = generateSql(native->model, Dialect::PostgreSQL);
  CHECK(generated.ok());
  CHECK(generated.sql.find("USING \"heap\"") != std::string::npos);
  CHECK(generated.sql.find("WITH (\"fillfactor\" = 70)") != std::string::npos);
  CHECK(generated.sql.find("TABLESPACE \"pg_default\"") != std::string::npos);
  CHECK(generated.sql.find(" WITH DATA") == std::string::npos);
  success(*compile(Dialect::PostgreSQL, generated.sql));
}
