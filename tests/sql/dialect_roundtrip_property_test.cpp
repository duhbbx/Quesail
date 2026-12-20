// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

using quesail::sql::compiler::CatalogSnapshot;
using quesail::sql::compiler::ColumnDefinition;
using quesail::sql::compiler::Compilation;
using quesail::sql::compiler::DiagnosticCode;
using quesail::sql::compiler::Dialect;
using quesail::sql::compiler::DialectProfile;
using quesail::sql::compiler::LanguageOptions;
using quesail::sql::compiler::MemoryCatalog;
using quesail::sql::compiler::NameResolutionContext;
using quesail::sql::compiler::SqlExtension;
using quesail::sql::compiler::TableDefinition;
using quesail::sql::compiler::ValueType;
using quesail::sql::compiler::analysisOnlyProfile;
using quesail::sql::compiler::compile;
using quesail::sql::compiler::dialectName;
using quesail::sql::compiler::dialectSpecFor;
using quesail::sql::compiler::dumpAST;
using quesail::sql::compiler::generateSql;
using quesail::sql::cst::formatSqlCstPreservingTrivia;
using quesail::sql::cst::formatSqlPreferred;
using quesail::sql::cst::parseSqlCst;
using quesail::sql::cst::parseSqlCstWithMainParser;

// NOTE: Dialect::Count is 51 (enumerators 0..50: MySQL through CouchbaseSql).
// Enumerator index 51 is the sentinel Dialect::Count itself (52 enumerators total
// if Count is included). All real dialects are enumerated without skips below.
static_assert(static_cast<std::size_t>(Dialect::Count) == 51,
              "Update dialectSpecs() table when Dialect enum entries change");

enum class EmissionMode {
  CoreGenerateSql,
  VerifiedNativeGenerateSql,
  AnalysisOnly,
};

enum class CatalogKind {
  None,
  ExasolFunds,
  DerbyAccounts,
  CouchbaseProducts,
};

struct DialectCaseSpec {
  Dialect dialect;
  EmissionMode emission;
  CatalogKind catalogKind;
  bool usesSpecializedSql;
  const char *astRoundTripSql;
  const char *commentedFormatSql;
  const char *expectedFormatLiteral;
};

struct Counters {
  std::size_t prop1Cases = 0;
  std::size_t prop1Failures = 0;
  std::size_t prop2Cases = 0;
  std::size_t prop2Failures = 0;
  std::size_t prop3Cases = 0;
  std::size_t prop3Failures = 0;
  std::size_t prop3GenerateSqlDialects = 0;
  std::size_t prop3AnalysisOnlyDialects = 0;
};

ColumnDefinition makeCol(const char *name, ValueType type) {
  ColumnDefinition col;
  col.name = name;
  col.type = type;
  return col;
}

TableDefinition makeTable(const char *db,
                          const char *schema,
                          const char *name,
                          std::vector<ColumnDefinition> columns) {
  TableDefinition tbl;
  tbl.database = db;
  tbl.schema = schema;
  tbl.name = name;
  tbl.columns = std::move(columns);
  tbl.complete = true;
  tbl.arityKnown = true;
  return tbl;
}

struct PreparedContext {
  MemoryCatalog catalog;
  NameResolutionContext names;
  const CatalogSnapshot *catalogPtr = nullptr;
};

PreparedContext prepareContext(const DialectCaseSpec &spec) {
  PreparedContext ctx;
  ctx.names.dialect = spec.dialect;
  switch (spec.catalogKind) {
  case CatalogKind::None:
    break;
  case CatalogKind::ExasolFunds:
    ctx.catalog.tables.push_back(makeTable(
        "",
        "",
        "FUNDS",
        {makeCol("ID", ValueType::Integer),
         makeCol("FEE", ValueType::Decimal),
         makeCol("SCORE", ValueType::Decimal),
         makeCol("LABEL", ValueType::String),
         makeCol("SEGMENT", ValueType::String),
         makeCol("ACTIVE", ValueType::Boolean)}));
    ctx.catalogPtr = &ctx.catalog;
    break;
  case CatalogKind::DerbyAccounts:
    ctx.catalog.tables.push_back(makeTable(
        "app",
        "APP",
        "ACCOUNTS",
        {makeCol("BALANCE", ValueType::Integer)}));
    ctx.names.database = "app";
    ctx.names.schema = "APP";
    ctx.catalogPtr = &ctx.catalog;
    break;
  case CatalogKind::CouchbaseProducts:
    ctx.catalog.tables.push_back(makeTable(
        "probe",
        "catalog",
        "products",
        {makeCol("Name", ValueType::String)}));
    ctx.catalogPtr = &ctx.catalog;
    break;
  }
  return ctx;
}

std::string snippetPreview(std::string_view sql, std::size_t maxLen = 120) {
  std::string out;
  out.reserve(std::min(sql.size(), maxLen) + 4);
  for (std::size_t i = 0; i < sql.size() && i < maxLen; ++i) {
    const char c = sql[i];
    if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else {
      out.push_back(c);
    }
  }
  if (sql.size() > maxLen) {
    out += "...";
  }
  return out;
}

std::string firstDiagMessage(const Compilation &c) {
  if (c.diagnostics.empty()) {
    return "(no diagnostics; syntaxValid=" + std::string(c.syntaxValid ? "true" : "false") + ")";
  }
  const auto &d = c.diagnostics.front();
  return "[" + std::to_string(static_cast<int>(d.code)) + " " +
         std::to_string(d.range.begin) + ":" + std::to_string(d.range.end) + "] " + d.message;
}

void logFailure(std::string_view property,
                Dialect dialect,
                std::string_view label,
                std::string_view sql,
                std::string_view expected,
                std::string_view actual) {
  std::cerr << "FAIL [" << property << "] dialect=" << dialectName(dialect)
            << " case=" << label
            << "\n  sql:      " << snippetPreview(sql, 240)
            << "\n  expected: " << expected
            << "\n  actual:   " << actual << "\n";
}

constexpr const char *kCoreSelectSql =
    "SELECT id, amount, 'ok' AS item_label FROM orders WHERE qty > 0 ORDER BY id;";
constexpr const char *kCoreCommentedSql =
    "-- lead comment\n"
    "select id, 'alpha' as item_label /* inline comment */ from orders where qty > 0 -- tail comment\n"
    ";";

const std::vector<DialectCaseSpec> &dialectSpecs() {
  static const std::vector<DialectCaseSpec> kSpecs = {
      // --- 12 Core dialects (generateSql supported with SqlExtension::None) ---
      {Dialect::MySQL, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::PostgreSQL, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::Oracle, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::SQLite, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::SQLServer, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::MariaDB, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::OceanBase, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::TiDB, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::H2, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::Db2, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::Firebird, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},
      {Dialect::Trino, EmissionMode::CoreGenerateSql, CatalogKind::None, false,
       kCoreSelectSql, kCoreCommentedSql, "'alpha'"},

      // --- Warehouse & Lakehouse (analysis-only) ---
      {Dialect::SparkSql, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT id, label FROM events DISTRIBUTE BY id SORT BY label DESC NULLS LAST LIMIT 10;",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from events distribute by id sort by label desc limit 10 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::GoogleSql, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT CAST(42 AS INT64), @minimum, [1, 2.5] FROM events;",
       "-- lead comment\n"
       "select 'alpha' as label, cast(42 as int64) /* inline comment */ from events -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Snowflake, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT TYPEOF(PARSE_JSON('{\"count\":1}')), TO_VARIANT(42);",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from orders where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Impala, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE events (id BIGINT) PARTITIONED BY (`Year_Id` SMALLINT) "
       "SORT BY (id) STORED AS PARQUET LOCATION 'file:///warehouse/events';",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from events -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Dremio, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE trips (id BIGINT, started TIMESTAMP) "
       "PARTITION BY (DAY(started), BUCKET(16, id)) LOCALSORT BY (id);",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from trips -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Databend, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE events (id UINT64, ts TIMESTAMP) ENGINE = FUSE CLUSTER BY (to_date(ts), id);",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from events -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Kylin, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT 1 AS amount OFFSET 2 ROWS FETCH FIRST 3 ROWS ONLY;",
       "-- lead comment\n"
       "select 1 as amount, 'alpha' as label /* inline comment */ offset 2 rows fetch first 3 rows only -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::SapHana, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT TO_NVARCHAR(42), DUMMY FROM SYS.DUMMY;",
       "-- lead comment\n"
       "select to_nvarchar(42), 'alpha' as note /* inline comment */ from SYS.DUMMY -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Phoenix, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT id, \"Sort Key\" FROM app.events WHERE id = ?;",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from app.events where id = 1 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Informix, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TEMP TABLE events (id SERIAL8) WITH NO LOG; "
       "SELECT SKIP 1 FIRST ? id FROM events;",
       "-- lead comment\n"
       "select skip 1 first 5 id, 'alpha' as note /* inline comment */ from events -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Vertica, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT item, total FROM events LIMIT 2 OVER (PARTITION BY kind ORDER BY total DESC NULLS LAST);",
       "-- lead comment\n"
       "select item, 'alpha' as note /* inline comment */ from events limit 2 over (partition by kind order by total desc) -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Teradata, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE SET TABLE events (id BIGINT PRIMARY KEY, shard BIGINT) UNIQUE PRIMARY INDEX pi_events(shard);",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from events sample 10 -- tail comment\n"
       ";",
       "'alpha'"},

      // --- Verified-native generateSql dialect #1: Exasol (requires exasolSkyline) ---
      {Dialect::Exasol, EmissionMode::VerifiedNativeGenerateSql, CatalogKind::ExasolFunds, true,
       "SELECT id FROM funds WHERE active "
       "PREFERRING (LOW fee PLUS HIGH score) PRIOR TO INVERSE(label = 'green') "
       "PARTITION BY segment ORDER BY id;",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from funds where label = 'green' order by id -- tail comment\n"
       ";",
       "'alpha'"},

      // --- Time-series & telemetry (analysis-only) ---
      {Dialect::QuestDb, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE ticks (code SYMBOL, ts TIMESTAMP_NS, v DOUBLE) TIMESTAMP(ts) PARTITION BY DAY; "
       "SELECT ts, AVG(v) FROM ticks SAMPLE BY 5m FILL(0) ALIGN TO CALENDAR;",
       "-- lead comment\n"
       "select ts, 'alpha' as note /* inline comment */ from ticks -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::InfluxDb3, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT selector_last(CAST(4 AS BIGINT), TIMESTAMP '2026-01-01 00:00:00')['value'], $measure;",
       "-- lead comment\n"
       "select 'alpha' as note /* inline comment */ from sensors where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::CnosDb, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE sensors (count_id BIGINT UNSIGNED CODEC(DELTA), TAGS(station)); "
       "SELECT time, station, count_id FROM sensors;",
       "-- lead comment\n"
       "select time, 'alpha' as note /* inline comment */ from sensors -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Tdengine, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE STABLE s (ts TIMESTAMP, v FLOAT) TAGS (site VARCHAR(16)); "
       "CREATE TABLE s1 USING s (site) TAGS ('east'); "
       "SELECT _wstart, AVG(v) FROM s1 PARTITION BY site INTERVAL(1h,10m) SLIDING(30m);",
       "-- lead comment\n"
       "select _wstart, 'alpha' as note /* inline comment */ from s1 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::IoTDbTable, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE sensors (site TAG, location ATTRIBUTE, reading INT32) WITH (TTL=3600); "
       "SELECT time, reading FROM sensors;",
       "-- lead comment\n"
       "select time, 'alpha' as note /* inline comment */ from sensors -- tail comment\n"
       ";",
       "'alpha'"},

      // --- Ignite, Office, InterSystems (analysis-only) ---
      {Dialect::Ignite2, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE example (id INT, city INT, label VARCHAR, PRIMARY KEY (id, city)) "
       "WITH \"BACKUPS=1,AFFINITY_KEY=city,CACHE_NAME=MixedCase\"; "
       "SELECT TOP 2 COUNT(*) FROM example WHERE city = ?;",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from example where city = 1 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Ignite3, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE data (id INT, tenant INT, PRIMARY KEY USING SORTED (id DESC, tenant ASC)) "
       "COLOCATE BY (tenant) ZONE \"Default\" STORAGE PROFILE 'default';",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from data where tenant = 1 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Access, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE [History] ([Id] COUNTER PRIMARY KEY, [Posted At] DATETIME, [Amount] CURRENCY); "
       "SELECT TOP 25 PERCENT [Amount] FROM [history] WHERE [Posted At] >= #2026-12-03# ORDER BY [Amount] DESC;",
       "-- lead comment\n"
       "select top 10 [Amount], 'alpha' as [Note] /* inline comment */ from [History] -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Iris, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE SQLUser.Employees (Name VARCHAR(64), City VARCHAR(64)); "
       "SELECT %NOLOCK DISTINCT BY (City) Name FROM SQLUser.Employees WHERE Name %STARTSWITH 'Al';",
       "-- lead comment\n"
       "select %nolock Name, 'alpha' as note /* inline comment */ from SQLUser.Employees -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Cache, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE items (id INT, label VARCHAR(40)); "
       "SELECT id, label FROM items WHERE label = 'ok';",
       "-- lead comment\n"
       "select id, 'alpha' as label /* inline comment */ from items -- tail comment\n"
       ";",
       "'alpha'"},

      // --- Verified-native generateSql dialects #2 & #3: HsqlDb & Derby ---
      {Dialect::HsqlDb, EmissionMode::VerifiedNativeGenerateSql, CatalogKind::None, true,
       "SELECT h.id FROM history_rows FOR SYSTEM_TIME AS OF CURRENT_TIMESTAMP - 2 DAY AS h",
       "-- lead comment\n"
       "select h.id, 'alpha' as note /* inline comment */ from history_rows for system_time as of current_timestamp - 2 day as h -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Derby, EmissionMode::VerifiedNativeGenerateSql, CatalogKind::DerbyAccounts, true,
       "CREATE TRIGGER audit AFTER UPDATE OF balance ON accounts "
       "REFERENCING NEW AS shared_row OLD ROW AS shared_row FOR EACH ROW MODE DB2SQL "
       "WHEN (shared_row.balance > 0) VALUES shared_row.balance;",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from accounts for update of balance with rs -- tail comment\n"
       ";",
       "'alpha'"},

      // --- IoTDB Tree, Flink, Cassandra (analysis-only) ---
      {Dialect::IoTDbTree, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE DATABASE root.Forge; "
       "CREATE ALIGNED TIMESERIES root.Forge.floor.device(Temperature(celsius) INT64 ENCODING=RLE, Active BOOLEAN); "
       "SELECT Temperature, celsius FROM root.Forge.floor.device WHERE time < 2026-12-05T12:00:00.123+08:00;",
       "-- lead comment\n"
       "select Temperature, 'alpha' as note /* inline comment */ from root.Forge.floor.device -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Flink, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE Events (Id BIGINT, EventTime TIMESTAMP_LTZ(3), "
       "Processing AS PROCTIME(), WATERMARK FOR EventTime AS EventTime - INTERVAL '5' SECOND, "
       "PRIMARY KEY(Id) NOT ENFORCED) WITH ('connector'='kafka', 'topic'='events'); "
       "SELECT Id FROM Events;",
       "-- lead comment\n"
       "select Id, 'alpha' as note /* inline comment */ from Events -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Cassandra, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE events(tenant text, bucket int, ts timestamp, note text STATIC, "
       "PRIMARY KEY ((tenant,bucket),ts)) WITH CLUSTERING ORDER BY(ts DESC) AND default_time_to_live=60; "
       "INSERT INTO events(tenant,bucket,ts,note) VALUES('new',1,'2026-12-05','note') USING TTL 12; "
       "SELECT tenant FROM events PER PARTITION LIMIT :row_count LIMIT 7 ALLOW FILTERING;",
       "-- lead comment\n"
       "select tenant /* inline comment */ from events where note = 'alpha' allow filtering -- tail comment\n"
       ";",
       "'alpha'"},

      // --- Specialized analytical / distributed / streaming / document dialects ---
      {Dialect::MonetDb, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE MERGE TABLE audit (id INT, event_date DATE) PARTITION BY RANGE ON(event_date);",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from orders where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Ydb, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "DECLARE $Id AS Uint64?; SELECT $Id;",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from orders where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Drill, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT e.full_name FROM cp.`employee.json` AS e LIMIT 1;",
       "-- lead comment\n"
       "select e.full_name, 'alpha' as note /* inline comment */ from cp.`employee.json` as e limit 1 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Druid, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "INSERT INTO events SELECT TIMESTAMP '2026-12-01 00:00:00' AS __time, 1 AS n "
       "PARTITIONED BY TIME_FLOOR(__time, 'P1D') CLUSTERED BY n;",
       "-- lead comment\n"
       "select __time, 'alpha' as note /* inline comment */ from events where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Pinot, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT 1 FROM t OPTION(timeoutMs = 100);",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from orders where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Cubrid, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE route (id INT, qty INT); "
       "SELECT id FROM route USING INDEX NONE ORDER BY id LIMIT 2, 4 FOR UPDATE;",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from route where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::SqlAnywhere, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE sales.stock (id INT, quantity INT); "
       "SELECT TOP 5 START AT 2 id FROM sales.stock ORDER BY id;",
       "-- lead comment\n"
       "select top 5 id, 'alpha' as note /* inline comment */ from orders where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::KsqlDb, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE STREAM orders (shop BIGINT KEY, amount INT) "
       "WITH (KAFKA_TOPIC='order-events', VALUE_FORMAT='JSON'); "
       "SELECT shop, COUNT(*) AS item_count FROM orders "
       "WINDOW w HOPPING (SIZE 4 MINUTES, ADVANCE BY 30 SECONDS, RETENTION 1 DAY, "
       "GRACE PERIOD 0 MILLISECONDS) GROUP BY shop EMIT FINAL LIMIT 20;",
       "-- lead comment\n"
       "select shop, 'alpha' as note /* inline comment */ from orders where amount > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::Netezza, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "SELECT order_id FROM orders FOR SYSTEM_TIME AS OF '2022-10-31 20:00:00';",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from orders where qty > 0 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::VoltDb, EmissionMode::AnalysisOnly, CatalogKind::None, true,
       "CREATE TABLE event_log (id TINYINT NOT NULL, data VARBINARY(16), created TIMESTAMP, total DECIMAL); "
       "SELECT data, total FROM event_log WHERE id = ? LIMIT 5;",
       "-- lead comment\n"
       "select id, 'alpha' as note /* inline comment */ from event_log where id = 1 limit 5 -- tail comment\n"
       ";",
       "'alpha'"},
      {Dialect::CouchbaseSql, EmissionMode::AnalysisOnly, CatalogKind::CouchbaseProducts, true,
       "SELECT p.Name, p.absent, part.sku "
       "FROM default:`probe`.`catalog`.products p USE KEYS [\"p1\"] "
       "LEFT OUTER FLATTEN p.parts AS part;",
       "-- lead comment\n"
       "select p.Name, 'alpha' as note /* inline comment */ from products p use keys [\"p1\"] -- tail comment\n"
       ";",
       "'alpha'"},
  };
  return kSpecs;
}

void verifyDialectTableCompleteness(const std::vector<DialectCaseSpec> &specs) {
  const std::size_t expectedCount = static_cast<std::size_t>(Dialect::Count);
  if (specs.size() != expectedCount) {
    throw std::runtime_error("Dialect spec table size mismatch: got " +
                             std::to_string(specs.size()) + ", expected " +
                             std::to_string(expectedCount));
  }
  std::set<int> seen;
  for (const auto &spec : specs) {
    const int value = static_cast<int>(spec.dialect);
    if (value < 0 || static_cast<std::size_t>(value) >= expectedCount) {
      throw std::runtime_error("Out-of-range Dialect enum value in spec table");
    }
    if (!seen.insert(value).second) {
      throw std::runtime_error(std::string("Duplicate dialect in spec table: ") +
                               dialectName(spec.dialect));
    }
    const DialectProfile profile{spec.dialect, SqlExtension::None};
    const bool isAnalysisOnly = analysisOnlyProfile(profile);
    if (spec.emission == EmissionMode::CoreGenerateSql && isAnalysisOnly) {
      throw std::runtime_error(std::string("Dialect marked CoreGenerateSql but is analysisOnlyProfile: ") +
                               dialectName(spec.dialect));
    }
    if (spec.emission != EmissionMode::CoreGenerateSql && !isAnalysisOnly) {
      throw std::runtime_error(std::string("Dialect supports core generateSql but was not marked CoreGenerateSql: ") +
                               dialectName(spec.dialect));
    }
  }
}

bool checkCstLosslessCase(Dialect dialect,
                          std::string_view label,
                          std::string_view sql,
                          bool alsoCrossCheckParseSqlCst,
                          Counters &counters) {
  ++counters.prop1Cases;
  try {
    const auto out = parseSqlCstWithMainParser(dialect, sql);
    if (!out.cst.green) {
      ++counters.prop1Failures;
      logFailure("P1-CST", dialect, label, sql, "non-null green root", "nullptr");
      return false;
    }
    const std::string reconstructed = out.cst.green->toText();
    if (reconstructed != sql) {
      ++counters.prop1Failures;
      logFailure("P1-CST", dialect, label, sql,
                 "byte-exact length=" + std::to_string(sql.size()),
                 "mismatch length=" + std::to_string(reconstructed.size()) +
                     " got=" + snippetPreview(reconstructed, 120));
      return false;
    }
    for (const auto &diag : out.cst.diagnostics) {
      if (diag.range.begin > diag.range.end || diag.range.end > sql.size()) {
        ++counters.prop1Failures;
        logFailure("P1-CST-Span", dialect, label, sql,
                   "0 <= begin <= end <= " + std::to_string(sql.size()),
                   std::to_string(diag.range.begin) + ":" + std::to_string(diag.range.end));
        return false;
      }
    }
    if (out.compilation) {
      for (const auto &diag : out.compilation->diagnostics) {
        if (diag.range.begin > diag.range.end || diag.range.end > sql.size()) {
          ++counters.prop1Failures;
          logFailure("P1-Compile-Span", dialect, label, sql,
                     "0 <= begin <= end <= " + std::to_string(sql.size()),
                     std::to_string(diag.range.begin) + ":" + std::to_string(diag.range.end));
          return false;
        }
      }
    }
    if (alsoCrossCheckParseSqlCst) {
      const auto direct = parseSqlCst(dialect, sql);
      if (!direct.green || direct.green->toText() != sql) {
        ++counters.prop1Failures;
        logFailure("P1-CST-Direct", dialect, label, sql,
                   "byte-exact match from parseSqlCst",
                   direct.green ? snippetPreview(direct.green->toText(), 120) : "nullptr");
        return false;
      }
    }
    return true;
  } catch (const std::exception &ex) {
    ++counters.prop1Failures;
    logFailure("P1-CST-Exception", dialect, label, sql, "no throw", ex.what());
    return false;
  }
}

void runProperty1(const std::vector<DialectCaseSpec> &specs, Counters &counters) {
  static const std::string kPrefixSource =
      "SELECT a.id, b.amount FROM orders AS a JOIN items AS b ON a.id = b.order_id "
      "WHERE a.qty > 0 AND b.note = 'ok' ORDER BY a.id;";
  static const std::array<std::pair<const char *, const char *>, 16> kBaseAndErrorCases = {{
      {"empty", ""},
      {"whitespace", "   \t\r\n  "},
      {"valid-select", "SELECT id, amount FROM orders WHERE qty > 0 ORDER BY id;"},
      {"valid-dml-insert", "INSERT INTO orders (id, qty) VALUES (1, 2);"},
      {"valid-dml-update", "UPDATE orders SET qty = 3 WHERE id = 1;"},
      {"valid-dml-delete", "DELETE FROM orders WHERE id = 1;"},
      {"valid-ddl-create", "CREATE TABLE orders (id INT, qty INT);"},
      {"unmatched-lparen", "SELECT (1 + 2 FROM orders;"},
      {"unmatched-rparen", "SELECT 1 + 2) FROM orders;"},
      {"unclosed-single-quote", "SELECT 'unterminated string FROM orders"},
      {"unclosed-double-quote", "SELECT \"unterminated ident FROM orders"},
      {"unclosed-block-comment", "SELECT 1 /* unclosed comment"},
      {"trailing-operator", "SELECT id + FROM orders WHERE id = "},
      {"dangling-comma", "SELECT id, , FROM orders,"},
      {"doubled-semicolon", "SELECT 1;; SELECT 2;;;"},
      {"utf8-idents-comments", "-- 中文注释\nSELECT /* 块注释 */ '你好世界' AS \"列_名称\" FROM orders;"},
  }};
  const std::string deepParens = std::string(32, '(') + "SELECT 1";
  const std::string mixedEol = "SELECT 1\r\n-- crlf note\r\nFROM t\r\nWHERE a = (\r\n";

  for (const auto &spec : specs) {
    // (a) Baseline valid & dialect-native snippets + (c) corrupted/error-state SQL
    for (std::size_t i = 0; i < kBaseAndErrorCases.size(); ++i) {
      const bool crossCheck = (i == 2 || i == 7 || i == 11);
      checkCstLosslessCase(spec.dialect, kBaseAndErrorCases[i].first,
                           kBaseAndErrorCases[i].second, crossCheck, counters);
    }
    checkCstLosslessCase(spec.dialect, "dialect-native", spec.astRoundTripSql, true, counters);
    checkCstLosslessCase(spec.dialect, "commented", spec.commentedFormatSql, false, counters);
    checkCstLosslessCase(spec.dialect, "deep-parens", deepParens, false, counters);
    checkCstLosslessCase(spec.dialect, "mixed-crlf-unclosed", mixedEol, false, counters);

    // (b) Deterministic prefix truncations across every byte boundary (stride 2 + final)
    for (std::size_t len = 1; len <= kPrefixSource.size(); len += 2) {
      const std::string_view prefix(kPrefixSource.data(), len);
      checkCstLosslessCase(spec.dialect, "prefix", prefix, false, counters);
    }
    if ((kPrefixSource.size() % 2) == 0) {
      checkCstLosslessCase(spec.dialect, "prefix-full", kPrefixSource, false, counters);
    }
  }
}

void runProperty2(const std::vector<DialectCaseSpec> &specs, Counters &counters) {
  for (const auto &spec : specs) {
    // 2a. Canonical CST lossless formatter preserving trivia
    ++counters.prop2Cases;
    try {
      const auto first = formatSqlCstPreservingTrivia(spec.dialect, spec.commentedFormatSql);
      if (!first.ok) {
        ++counters.prop2Failures;
        logFailure("P2-CstFmt-Pass1", spec.dialect, "commented-sql", spec.commentedFormatSql,
                   "ok=true", "ok=false error=" + first.error);
      } else {
        const bool hasComments =
            first.preservedComments >= 3 &&
            first.sql.find("-- lead comment") != std::string::npos &&
            first.sql.find("/* inline comment */") != std::string::npos &&
            first.sql.find("-- tail comment") != std::string::npos;
        const bool hasLiteral =
            first.sql.find(spec.expectedFormatLiteral) != std::string::npos;
        if (!hasComments) {
          ++counters.prop2Failures;
          logFailure("P2-CstFmt-Comments", spec.dialect, "commented-sql", spec.commentedFormatSql,
                     "preservedComments>=3 and all 3 comment markers present",
                     "preservedComments=" + std::to_string(first.preservedComments) +
                         " out=" + snippetPreview(first.sql, 240));
        } else if (!hasLiteral) {
          ++counters.prop2Failures;
          logFailure("P2-CstFmt-Literal", spec.dialect, "commented-sql", spec.commentedFormatSql,
                     std::string("contains ") + spec.expectedFormatLiteral,
                     snippetPreview(first.sql, 240));
        } else {
          const auto second = formatSqlCstPreservingTrivia(spec.dialect, first.sql);
          if (!second.ok) {
            ++counters.prop2Failures;
            logFailure("P2-CstFmt-Pass2", spec.dialect, "commented-sql", first.sql,
                       "ok=true", "ok=false error=" + second.error);
          } else if (first.sql != second.sql) {
            ++counters.prop2Failures;
            logFailure("P2-CstFmt-Idempotence", spec.dialect, "commented-sql",
                       spec.commentedFormatSql,
                       snippetPreview(first.sql, 240),
                       snippetPreview(second.sql, 240));
          }
        }
      }
    } catch (const std::exception &ex) {
      ++counters.prop2Failures;
      logFailure("P2-CstFmt-Exception", spec.dialect, "commented-sql", spec.commentedFormatSql,
                 "no throw", ex.what());
    }

    // 2b. Preferred formatter entrypoint idempotence
    ++counters.prop2Cases;
    try {
      const auto p1 = formatSqlPreferred(spec.dialect, spec.commentedFormatSql);
      if (!p1.ok()) {
        ++counters.prop2Failures;
        logFailure("P2-Preferred-Pass1", spec.dialect, "commented-sql", spec.commentedFormatSql,
                   "ok=true", p1.diagnostics.empty() ? "unknown error" : p1.diagnostics.front().message);
      } else {
        const auto p2 = formatSqlPreferred(spec.dialect, p1.sql);
        if (!p2.ok()) {
          ++counters.prop2Failures;
          logFailure("P2-Preferred-Pass2", spec.dialect, "commented-sql", p1.sql,
                     "ok=true", p2.diagnostics.empty() ? "unknown error" : p2.diagnostics.front().message);
        } else if (p1.sql != p2.sql) {
          ++counters.prop2Failures;
          logFailure("P2-Preferred-Idempotence", spec.dialect, "commented-sql",
                     spec.commentedFormatSql,
                     snippetPreview(p1.sql, 240),
                     snippetPreview(p2.sql, 240));
        }
      }
    } catch (const std::exception &ex) {
      ++counters.prop2Failures;
      logFailure("P2-Preferred-Exception", spec.dialect, "commented-sql", spec.commentedFormatSql,
                 "no throw", ex.what());
    }
  }
}

void runProperty3(const std::vector<DialectCaseSpec> &specs, Counters &counters) {
  for (const auto &spec : specs) {
    ++counters.prop3Cases;
    try {
      const auto ctx = prepareContext(spec);
      const auto compiled = compile(spec.dialect,
                                    spec.astRoundTripSql,
                                    LanguageOptions{},
                                    ctx.catalogPtr,
                                    ctx.names);
      if (!compiled || !compiled->ok()) {
        ++counters.prop3Failures;
        logFailure("P3-Compile", spec.dialect, "ast-roundtrip", spec.astRoundTripSql,
                   "compile->ok()",
                   compiled ? firstDiagMessage(*compiled) : "nullptr");
        continue;
      }

      if (spec.emission == EmissionMode::CoreGenerateSql ||
          spec.emission == EmissionMode::VerifiedNativeGenerateSql) {
        ++counters.prop3GenerateSqlDialects;
        const auto printed = generateSql(compiled->model, spec.dialect);
        if (!printed.ok() || printed.sql.empty()) {
          ++counters.prop3Failures;
          logFailure("P3-Print1", spec.dialect, "ast-roundtrip", spec.astRoundTripSql,
                     "generateSql->ok() with non-empty SQL",
                     printed.diagnostics.empty() ? "empty SQL" : printed.diagnostics.front().message);
          continue;
        }
        const auto recompiled = compile(spec.dialect,
                                        printed.sql,
                                        LanguageOptions{},
                                        ctx.catalogPtr,
                                        ctx.names);
        if (!recompiled || !recompiled->ok()) {
          ++counters.prop3Failures;
          logFailure("P3-Recompile", spec.dialect, "ast-roundtrip", printed.sql,
                     "recompile->ok()",
                     recompiled ? firstDiagMessage(*recompiled) : "nullptr");
          continue;
        }
        const auto reprinted = generateSql(recompiled->model, spec.dialect);
        if (!reprinted.ok()) {
          ++counters.prop3Failures;
          logFailure("P3-Print2", spec.dialect, "ast-roundtrip", printed.sql,
                     "generateSql(recompiled)->ok()",
                     reprinted.diagnostics.empty() ? "unknown error" : reprinted.diagnostics.front().message);
          continue;
        }
        if (reprinted.sql != printed.sql) {
          ++counters.prop3Failures;
          logFailure("P3-PrintStability", spec.dialect, "ast-roundtrip", spec.astRoundTripSql,
                     snippetPreview(printed.sql, 240),
                     snippetPreview(reprinted.sql, 240));
          continue;
        }
      } else {
        ++counters.prop3AnalysisOnlyDialects;
        const std::string astDump = dumpAST(*compiled);
        if (astDump.empty()) {
          ++counters.prop3Failures;
          logFailure("P3-DumpAST", spec.dialect, "analysis-only", spec.astRoundTripSql,
                     "non-empty dumpAST()", "empty string");
          continue;
        }
        // Verify atomic UnsupportedSyntax rejection with zero partial SQL output.
        const auto gen = generateSql(compiled->model, spec.dialect);
        if (gen.ok() || !gen.sql.empty() || gen.diagnostics.empty() ||
            gen.diagnostics.front().code != DiagnosticCode::UnsupportedSyntax) {
          ++counters.prop3Failures;
          logFailure("P3-AtomicUnsupported", spec.dialect, "analysis-only", spec.astRoundTripSql,
                     "UnsupportedSyntax with empty sql",
                     "ok=" + std::string(gen.ok() ? "true" : "false") +
                         " sqlLen=" + std::to_string(gen.sql.size()));
          continue;
        }
        // Verify source-preserving format -> recompile -> format stability round-trip.
        const auto fmt1 = formatSqlPreferred(spec.dialect, spec.astRoundTripSql);
        if (!fmt1.ok() || fmt1.sql.empty()) {
          ++counters.prop3Failures;
          logFailure("P3-AnalysisFmt1", spec.dialect, "analysis-only", spec.astRoundTripSql,
                     "formatSqlPreferred->ok()",
                     fmt1.diagnostics.empty() ? "empty sql" : fmt1.diagnostics.front().message);
          continue;
        }
        const auto recompiled = compile(spec.dialect,
                                        fmt1.sql,
                                        LanguageOptions{},
                                        ctx.catalogPtr,
                                        ctx.names);
        if (!recompiled || !recompiled->ok()) {
          ++counters.prop3Failures;
          logFailure("P3-AnalysisRecompile", spec.dialect, "analysis-only", fmt1.sql,
                     "compile(formatted)->ok()",
                     recompiled ? firstDiagMessage(*recompiled) : "nullptr");
          continue;
        }
        const auto fmt2 = formatSqlPreferred(spec.dialect, fmt1.sql);
        if (!fmt2.ok() || fmt2.sql != fmt1.sql) {
          ++counters.prop3Failures;
          logFailure("P3-AnalysisFmtStability", spec.dialect, "analysis-only", spec.astRoundTripSql,
                     snippetPreview(fmt1.sql, 240),
                     snippetPreview(fmt2.sql, 240));
          continue;
        }
      }
    } catch (const std::exception &ex) {
      ++counters.prop3Failures;
      logFailure("P3-Exception", spec.dialect, "ast-roundtrip", spec.astRoundTripSql,
                 "no throw", ex.what());
    }
  }
}

void printSummary(const std::vector<DialectCaseSpec> &specs, const Counters &counters) {
  std::size_t specializedCount = 0;
  for (const auto &spec : specs) {
    if (spec.usesSpecializedSql) {
      ++specializedCount;
    }
  }
  std::cout << "Dialect Round-Trip Property Summary (" << specs.size() << "/"
            << static_cast<std::size_t>(Dialect::Count) << " dialects, "
            << specializedCount << " specialized templates; "
            << "canonical spec check sample=" << dialectSpecFor(Dialect::PostgreSQL).canonicalName << ")\n"
            << "  Property 1 (CST byte-lossless):        "
            << (counters.prop1Cases - counters.prop1Failures) << "/" << counters.prop1Cases
            << " passed (" << counters.prop1Failures << " failed)\n"
            << "  Property 2 (CST format idempotence):   "
            << (counters.prop2Cases - counters.prop2Failures) << "/" << counters.prop2Cases
            << " passed (" << counters.prop2Failures << " failed)\n"
            << "  Property 3 (AST print/fmt round-trip): "
            << (counters.prop3Cases - counters.prop3Failures) << "/" << counters.prop3Cases
            << " passed (" << counters.prop3Failures << " failed; "
            << counters.prop3GenerateSqlDialects << " generateSql dialects, "
            << counters.prop3AnalysisOnlyDialects << " analysis-only dialects)\n";
}

} // namespace

int main() {
  try {
    const auto &specs = dialectSpecs();
    verifyDialectTableCompleteness(specs);

    Counters counters;
    runProperty1(specs, counters);
    runProperty2(specs, counters);
    runProperty3(specs, counters);
    printSummary(specs, counters);

    const std::size_t totalFailures =
        counters.prop1Failures + counters.prop2Failures + counters.prop3Failures;
    if (totalFailures != 0) {
      std::cerr << "FAIL: quesail-sql-dialect-roundtrip (" << totalFailures
                << " failure(s) across " << specs.size() << " dialects)\n";
      return 1;
    }
    std::cout << "PASS: quesail-sql-dialect-roundtrip (all " << specs.size()
              << " dialects, Properties 1-3)\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "FAIL: unhandled exception: " << ex.what() << "\n";
    return 1;
  }
}
