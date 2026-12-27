// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/cassandra_catalog.hpp"
#include "../src/core/cassandra_connection_options.hpp"
#include "../src/core/cassandra_monitor.hpp"
#include "../src/core/cassandra_tracing.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/cql_table_design.hpp"
#include "quesail/cql_values.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/query_service.hpp"
#include "quesail/server_dashboard.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/lint.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <iostream>
#include <stdexcept>

namespace {

void expect(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << std::endl;
        std::exit(1);
    }
}

class MockCassandraDb final : public quesail::Database {
public:
    bool missingExtendedTables = false;
    bool missingVirtualTables = false;
    bool schemaMismatch = false;
    bool usePeersV1Fallback = false;

    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("5.0.9"); }

    quesail::QueryResult execute(const QString &sql, quesail::QueryLimits limits,
                                 const quesail::Cancellation &cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    quesail::QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                                      quesail::QueryLimits, const quesail::Cancellation &) override {
        quesail::QueryResult r;
        const QString lower = sql.toLower();
        if (lower.contains(QStringLiteral("system_schema.types"))) {
            if (missingExtendedTables) { r.error = QStringLiteral("unconfigured table types"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"type_name":"address","field_names":["city","zip"],"field_types":["text","text"]})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system_schema.functions"))) {
            if (missingExtendedTables) { r.error = QStringLiteral("unconfigured table functions"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"function_name":"add_one","argument_names":["x"],"argument_types":["int"],"return_type":"int","language":"java","called_on_null_input":false,"body":"return x + 1;"})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system_schema.aggregates"))) {
            if (missingExtendedTables) { r.error = QStringLiteral("unconfigured table aggregates"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"aggregate_name":"sum_int","argument_types":["int"],"state_func":"add_state","state_type":"int","final_func":"finish","initcond":"0","return_type":"int"})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system_schema.triggers"))) {
            if (missingExtendedTables) { r.error = QStringLiteral("unconfigured table triggers"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"trigger_name":"audit_trg","options":{"class":"org.example.AuditTrigger"}})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system.local"))) {
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"cluster_name":"QuesailLocal","data_center":"dc1","rack":"rack1","release_version":"5.0.9","schema_version":"11111111-1111-1111-1111-111111111111","rpc_address":"127.0.0.1"})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system.peers_v2"))) {
            if (usePeersV1Fallback) { r.error = QStringLiteral("unconfigured table peers_v2"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({schemaMismatch
                ? QStringLiteral(R"({"peer":"10.0.0.2","data_center":"dc2","rack":"rack1","release_version":"5.0.9","schema_version":"22222222-2222-2222-2222-222222222222","native_address":"10.0.0.2"})")
                : QStringLiteral(R"({"peer":"10.0.0.2","data_center":"dc1","rack":"rack2","release_version":"5.0.9","schema_version":"11111111-1111-1111-1111-111111111111","native_address":"10.0.0.2"})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system.peers"))) {
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"peer":"10.0.0.3","data_center":"dc1","rack":"rack3","release_version":"4.1.4","schema_version":"11111111-1111-1111-1111-111111111111","rpc_address":"10.0.0.3"})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system_views."))) {
            if (missingVirtualTables) { r.error = QStringLiteral("keyspace system_views does not exist"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            if (lower.contains(QStringLiteral("clients"))) {
                r.rows.append({QStringLiteral(R"({"address":"127.0.0.1","port":51234,"username":"cassandra","driver_name":"gocql","driver_version":"1.7.0","connection_stage":"READY","request_count":12,"ssl_enabled":false})")});
            } else if (lower.contains(QStringLiteral("sstable_tasks"))) {
                r.rows.append({QStringLiteral(R"({"keyspace_name":"quesail_demo","table_name":"users","kind":"Compaction","progress":50,"total":100,"task_id":"t-1","unit":"bytes"})")});
            } else if (lower.contains(QStringLiteral("thread_pools"))) {
                r.rows.append({QStringLiteral(R"({"active_tasks":2,"pending_tasks":4,"blocked_tasks":0})")});
            } else if (lower.contains(QStringLiteral("coordinator_read_latency"))) {
                r.rows.append({QStringLiteral(R"({"p99th_ms":3.5})")});
            } else if (lower.contains(QStringLiteral("tombstones_per_read"))) {
                r.rows.append({QStringLiteral(R"({"count":10,"p99th":250,"max":400})")});
            } else if (lower.contains(QStringLiteral("settings"))) {
                r.rows.append({QStringLiteral(R"({"name":"concurrent_reads","value":"32"})")});
            }
            return r;
        }
        return r;
    }
};

void testVersionDetection() {
    using K = quesail::DatabaseKind;
    using V = quesail::DatabaseVersion;
    expect(quesail::detectVersion(K::Cassandra, QStringLiteral("5.0.9")) == V::Cassandra5, "5.0.9 -> Cassandra5");
    expect(quesail::detectVersion(K::Cassandra, QStringLiteral("4.1.4")) == V::Cassandra4, "4.1.4 -> Cassandra4");
    expect(quesail::versionKey(V::Cassandra5) == QLatin1String("cassandra5"), "Cassandra5 key");
    expect(quesail::versionBelongsTo(V::Cassandra5, K::Cassandra), "Cassandra5 belongs to Cassandra");
}

void testExtendedCatalogAndDdl() {
    MockCassandraDb db;
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::Cassandra;
    profile.name = QStringLiteral("local");
    const auto cancel = quesail::cancellation();

    quesail::CatalogNode schema;
    schema.kind = QStringLiteral("schema");
    schema.schema = QStringLiteral("quesail_demo");
    QVector<quesail::CatalogNode> folders;
    quesail::appendCassandraSchemaFolders(schema, folders);
    expect(folders.size() == 3, "3 extended schema folders (types/functions/aggregates)");

    auto parent = schema;
    parent.kind = QStringLiteral("types");
    const auto types = quesail::loadCassandraExtendedCatalog(db, profile, parent, cancel);
    expect(types.error.isEmpty() && types.nodes.size() == 1 && types.nodes[0].name == QLatin1String("address"), "UDT loaded");
    const auto typeDet = quesail::readCassandraObjectDetails(db, profile, types.nodes[0], cancel);
    expect(typeDet.sql.contains(QLatin1String("CREATE TYPE IF NOT EXISTS")), "UDT DDL synthesized");

    parent.kind = QStringLiteral("functions");
    const auto funcs = quesail::loadCassandraExtendedCatalog(db, profile, parent, cancel);
    expect(funcs.nodes.size() == 1, "UDF loaded");
    expect(quesail::readCassandraObjectDetails(db, profile, funcs.nodes[0], cancel).sql.contains(QLatin1String("CREATE OR REPLACE FUNCTION")), "UDF DDL");

    parent.kind = QStringLiteral("aggregates");
    const auto aggs = quesail::loadCassandraExtendedCatalog(db, profile, parent, cancel);
    expect(aggs.nodes.size() == 1, "UDA loaded");
    expect(quesail::readCassandraObjectDetails(db, profile, aggs.nodes[0], cancel).sql.contains(QLatin1String("CREATE OR REPLACE AGGREGATE")), "UDA DDL");

    parent.kind = QStringLiteral("triggers");
    parent.object = QStringLiteral("users");
    const auto trgs = quesail::loadCassandraExtendedCatalog(db, profile, parent, cancel);
    expect(trgs.nodes.size() == 1, "trigger loaded");
    expect(quesail::readCassandraObjectDetails(db, profile, trgs.nodes[0], cancel).sql.contains(QLatin1String("CREATE TRIGGER")), "trigger DDL");

    // ScyllaDB graceful fallback on missing system_schema tables
    db.missingExtendedTables = true;
    const auto empty = quesail::loadCassandraExtendedCatalog(db, profile, parent, cancel);
    expect(empty.error.isEmpty() && empty.nodes.isEmpty(), "missing schema table degrades gracefully");
}

void testVectorAnnSaiAndTableDesign() {
    using namespace quesail::sql::compiler;
    const auto ddl = compile(Dialect::Cassandra, "CREATE TABLE items (id uuid PRIMARY KEY, emb vector<float, 3>);");
    expect(ddl->ok(), "CQL vector<float, 3> CREATE TABLE compiles");

    const auto ann = compile(Dialect::Cassandra, "SELECT id FROM items ORDER BY emb ANN OF [0.1, -0.2, 0.3] LIMIT 5;");
    expect(ann->ok(), "CQL ORDER BY ANN OF compiles");

    const auto sai = compile(Dialect::Cassandra, "CREATE INDEX idx_emb ON items (emb) USING 'sai' WITH OPTIONS = { 'similarity_function': 'COSINE' };");
    expect(sai->ok(), "CQL SAI similarity_function compiles");

    const auto badSai = compile(Dialect::Cassandra, "CREATE INDEX idx_emb ON items (emb) USING 'sai' WITH OPTIONS = { 'similarity_function': 'INVALID' };");
    expect(!badSai->ok(), "invalid SAI similarity_function rejected");

    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::Cassandra;
    quesail::CatalogNode scope;
    scope.kind = QStringLiteral("schema");
    scope.schema = QStringLiteral("demo");
    quesail::CqlTableRequest treq;
    treq.action = quesail::CqlTableAction::Create;
    treq.name = QStringLiteral("docs");
    treq.columns.append({QStringLiteral("id"), QStringLiteral("uuid"), quesail::CqlColumnRole::PartitionKey});
    treq.columns.append({QStringLiteral("emb"), QStringLiteral("vector<float, 3>"), quesail::CqlColumnRole::Regular});
    const QString createSql = quesail::cqlTableSql(p, scope, treq);
    expect(createSql.contains(QLatin1String("vector<float, 3>")), "cqlTableSql emits vector<float, 3>");

    bool pkRejected = false;
    try {
        treq.columns[1].role = quesail::CqlColumnRole::PartitionKey;
        (void)quesail::cqlTableSql(p, scope, treq);
    } catch (const std::exception &) {
        pkRejected = true;
    }
    expect(pkRejected, "vector disallowed in primary key");

    quesail::CatalogNode tableNode;
    tableNode.kind = QStringLiteral("table");
    tableNode.schema = QStringLiteral("demo");
    tableNode.object = QStringLiteral("docs");
    quesail::CqlIndexRequest ireq;
    ireq.name = QStringLiteral("idx_docs_emb");
    ireq.column = QStringLiteral("emb");
    ireq.kind = quesail::CqlIndexKind::StorageAttached;
    ireq.saiSimilarityFunction = QStringLiteral("cosine");
    ireq.saiCaseSensitive = false;
    const QString idxSql = quesail::cqlIndexSql(p, tableNode, ireq);
    expect(idxSql.contains(QLatin1String("USING 'sai'")) &&
               idxSql.contains(QLatin1String("'similarity_function': 'COSINE'")) &&
               idxSql.contains(QLatin1String("'case_sensitive': 'false'")),
           "SAI WITH OPTIONS emitted");
}

void testConnectionOptions() {
    expect(quesail::cassandraConsistencyLevels().size() == 11, "11 consistency levels");
    expect(quesail::isValidCassandraConsistency(QStringLiteral("SERIAL")), "SERIAL valid");
    expect(quesail::isValidCassandraConsistency(QStringLiteral("LOCAL_SERIAL")), "LOCAL_SERIAL valid");
    expect(quesail::isValidCassandraConsistency(QStringLiteral("EACH_QUORUM")), "EACH_QUORUM valid");
    expect(!quesail::isValidCassandraConsistency(QStringLiteral("BOGUS")), "BOGUS rejected");

    const QStringList hosts = quesail::parseCassandraContactPoints(
        QStringLiteral("10.0.0.1"), QStringLiteral("10.0.0.2, [::1]; 10.0.0.1\n10.0.0.3"));
    expect(hosts.size() == 4 && hosts[0] == QLatin1String("10.0.0.1") && hosts[2] == QLatin1String("::1"),
           "contact points parsed and deduplicated");

    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::Cassandra;
    p.host = QStringLiteral("10.0.0.1");
    p.port = 9042;
    p.tls = false;
    p.cassandraConsistency = QStringLiteral("LOCAL_QUORUM");
    p.cassandraContactPoints = QStringLiteral("10.0.0.2,10.0.0.3");
    p.cassandraLocalDc = QStringLiteral("dc1");
    quesail::validateCassandraConnectionProfile(p);

    QJsonObject json;
    quesail::writeCassandraConnectionOptions(p, json);
    quesail::ConnectionProfile copy;
    quesail::readCassandraConnectionOptions(copy, json);
    expect(copy.cassandraContactPoints == p.cassandraContactPoints && copy.cassandraLocalDc == p.cassandraLocalDc,
           "cassandra options JSON round-trip");
}

void testTracingPlan() {
    quesail::CqlTraceResult traced;
    traced.traceId = QStringLiteral("abc-123");
    traced.session = QJsonObject{
        {QStringLiteral("request"), QStringLiteral("Execute CQL3 query")},
        {QStringLiteral("coordinator"), QStringLiteral("10.0.0.1")},
        {QStringLiteral("duration"), 1250},
    };
    traced.events = QJsonArray{
        QJsonObject{{QStringLiteral("activity"), QStringLiteral("Read 150 live and 250 tombstone cells")},
                    {QStringLiteral("source"), QStringLiteral("10.0.0.2")},
                    {QStringLiteral("source_elapsed"), 800},
                    {QStringLiteral("thread"), QStringLiteral("ReadStage-1")}},
        QJsonObject{{QStringLiteral("activity"), QStringLiteral("Parsing query")},
                    {QStringLiteral("source"), QStringLiteral("10.0.0.1")},
                    {QStringLiteral("source_elapsed"), 100},
                    {QStringLiteral("thread"), QStringLiteral("Native-Transport-1")}},
    };
    const auto encoded = quesail::encodeCassandraTracePlanResult(traced);
    const auto plan = quesail::decodeEstimatedPlan(quesail::DatabaseKind::Cassandra, encoded);
    expect(plan.complete && plan.format == QLatin1String("cassandra-trace"), "trace plan decoded");
    expect(plan.nodes.size() == 3 && plan.roots.size() == 1, "root + 2 ordered events");
    expect(plan.nodes[1].properties.value(QStringLiteral("delta_us")) == QLatin1String("100"), "first event delta");
    expect(plan.nodes[2].properties.value(QStringLiteral("delta_us")) == QLatin1String("700"), "second event delta");
    expect(plan.warning.contains(QLatin1String("250")) && plan.warning.contains(QLatin1String("2")),
           "tombstone and multi-host warnings emitted");
}

void testCqlLintAdvisories() {
    using namespace quesail::sql::compiler;
    using namespace quesail::sql::optimizer;
    const auto hasRule = [](const std::vector<Diagnostic> &diags, const char *rule) {
        for (const auto &d : diags)
            if (d.ruleId == rule && d.severity == DiagnosticSeverity::Warning)
                return true;
        return false;
    };

    const std::string sql1 = "SELECT\n  id\nFROM users\nALLOW FILTERING;";
    const auto c1 = compile(Dialect::Cassandra, sql1);
    expect(c1->ok(), "ALLOW FILTERING still compiles ok()");
    const auto l1 = lintSql(Dialect::Cassandra, sql1, *c1);
    expect(hasRule(l1, "lint.cql_allow_filtering"), "allow filtering advisory");
    expect(hasRule(l1, "lint.cql_select_without_where"), "missing WHERE advisory");
    for (const auto &d : l1) {
        if (d.ruleId == "lint.cql_select_without_where") {
            expect(sql1.substr(d.range.begin, d.range.end - d.range.begin) == "SELECT",
                   "cql_select_without_where range must cover only SELECT");
        }
    }

    const std::string batchSql = "BEGIN BATCH\n  INSERT INTO a (id) VALUES (1);\n  INSERT INTO b (id) VALUES (2);\nAPPLY BATCH;";
    const auto cBatch = compile(Dialect::Cassandra, batchSql);
    if (cBatch && cBatch->syntaxValid) {
        const auto lBatch = lintSql(Dialect::Cassandra, batchSql, *cBatch);
        for (const auto &d : lBatch) {
            if (d.ruleId == "lint.cql_logged_batch") {
                expect(batchSql.substr(d.range.begin, d.range.end - d.range.begin) == "BEGIN BATCH",
                       "cql_logged_batch range must cover only BEGIN BATCH");
            }
        }
    }

    const std::string sysSql = "SELECT keyspace_name FROM system_schema.keyspaces;";
    const auto cSys = compile(Dialect::Cassandra, sysSql);
    expect(!hasRule(lintSql(Dialect::Cassandra, sysSql, *cSys), "lint.cql_select_without_where"),
           "system* keyspace exempt from missing WHERE advisory");

    const std::string inSql = "SELECT id FROM users WHERE id IN (1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21);";
    const auto cIn = compile(Dialect::Cassandra, inSql);
    expect(hasRule(lintSql(Dialect::Cassandra, inSql, *cIn), "lint.cql_large_in_list"), "large IN advisory");
}

void testMonitorAndDashboard() {
    using K = quesail::DatabaseKind;
    expect(quesail::supportsDbMonitor(K::Cassandra), "supportsDbMonitor Cassandra");
    expect(quesail::supportsDbMonitor(K::ScyllaDb), "supportsDbMonitor ScyllaDb");
    expect(quesail::supportsServerDashboard(K::Cassandra), "supportsServerDashboard Cassandra");
    expect(!quesail::supportsSessionTermination(K::Cassandra), "no session termination for CQL");

    MockCassandraDb db;
    db.schemaMismatch = true;
    quesail::ConnectionProfile p;
    p.driver = K::Cassandra;
    const auto cancel = quesail::cancellation();

    quesail::DbMonitorSnapshot mon;
    quesail::collectCassandraMonitorSnapshot(db, p, cancel, mon);
    expect(mon.metrics.activeConnections == 1 && mon.metrics.activeQueries == 1, "monitor clients and compaction tasks");
    expect(mon.slowQueries.size() == 1, "tombstone entry captured");
    expect(mon.warnings.join('\n').contains(QStringLiteral("Schema 版本")), "schema mismatch warning");

    const auto dash = quesail::collectCassandraDashboardSnapshot(db, p, {}, 1700000000000, QStringLiteral("5.0.9"), 12.5, cancel);
    expect(dash.kpiCards.size() == 6 && dash.charts.size() == 2, "6 KPI cards and 2 charts");
    expect(dash.kpiCards[0].value == QLatin1String("2"), "2 nodes (local + peer)");

    // Graceful fallback when peers_v2 and system_views are missing
    db.usePeersV1Fallback = true;
    db.missingVirtualTables = true;
    const auto fallbackDash = quesail::collectCassandraDashboardSnapshot(db, p, {}, 1700000000000, QStringLiteral("3.11"), 8.0, cancel);
    expect(fallbackDash.kpiCards[0].value == QLatin1String("2"), "peers v1 fallback still sees 2 nodes");
    expect(fallbackDash.warnings.join('\n').contains(QLatin1String("system_views")), "virtual table fallback warning");
}

void testConnectionProbe() {
    using K = quesail::DatabaseKind;
    expect(quesail::connectionTestProbe(K::Cassandra) == QStringLiteral("SELECT release_version FROM system.local"),
           "Cassandra connection test probe must use system.local");
    expect(quesail::connectionTestProbe(K::ScyllaDb) == QStringLiteral("SELECT release_version FROM system.local"),
           "ScyllaDB connection test probe must use system.local");
    expect(quesail::connectionTestProbe(K::Firebird) == QStringLiteral("SELECT 1 FROM RDB$DATABASE"),
           "Firebird connection test probe must use RDB$DATABASE");
    expect(quesail::connectionTestProbe(K::PostgreSQL) == QStringLiteral("SELECT 1"),
           "PostgreSQL connection test probe must default to SELECT 1");
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testVersionDetection();
    testExtendedCatalogAndDdl();
    testVectorAnnSaiAndTableDesign();
    testConnectionOptions();
    testTracingPlan();
    testCqlLintAdvisories();
    testMonitorAndDashboard();
    testConnectionProbe();
    std::cout << "cassandra-deep tests passed" << std::endl;
    return 0;
}
