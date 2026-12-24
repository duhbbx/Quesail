// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/cassandra_connection_options.hpp"
#include "quesail/cassandra_dba.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/sql_file_task.hpp"

#include <QCoreApplication>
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

void expectThrows(const std::function<void()> &fn, const char *msg) {
    bool threw = false;
    try {
        fn();
    } catch (const std::exception &) {
        threw = true;
    }
    expect(threw, msg);
}

class MockDbaDb final : public quesail::Database {
public:
    bool missingViews = false;
    bool schemaDrift = false;
    bool peersV1Fallback = false;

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
        if (lower.contains(QStringLiteral("system.local"))) {
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"cluster_name":"QuesailLocal","data_center":"dc1","rack":"rack1","release_version":"5.0.9","schema_version":"1111","rpc_address":"127.0.0.1","tokens":["-100","100"]})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system.peers_v2"))) {
            if (peersV1Fallback) { r.error = QStringLiteral("unconfigured table peers_v2"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({schemaDrift
                ? QStringLiteral(R"({"peer":"10.0.0.2","native_address":"10.0.0.2","data_center":"dc2","rack":"rack1","release_version":"5.0.9","schema_version":"2222","tokens":["200"]})")
                : QStringLiteral(R"({"peer":"10.0.0.2","native_address":"10.0.0.2","data_center":"dc1","rack":"rack2","release_version":"5.0.9","schema_version":"1111","tokens":["200"]})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system.peers"))) {
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"peer":"10.0.0.3","rpc_address":"10.0.0.3","data_center":"dc1","rack":"rack3","release_version":"4.1.4","schema_version":"1111","tokens":["300"]})")});
            return r;
        }
        if (lower.contains(QStringLiteral("system_views."))) {
            if (missingViews) { r.error = QStringLiteral("keyspace system_views does not exist"); return r; }
            r.columns = QStringList{QStringLiteral("json")};
            if (lower.contains(QStringLiteral("disk_usage"))) {
                r.rows.append({QStringLiteral(R"({"keyspace_name":"demo","table_name":"small","mebibytes":1.5})")});
                r.rows.append({QStringLiteral(R"({"keyspace_name":"demo","table_name":"big","mebibytes":42.0})")});
            } else if (lower.contains(QStringLiteral("sstable_tasks"))) {
                r.rows.append({QStringLiteral(R"({"task_id":"t1","keyspace_name":"demo","table_name":"big","kind":"Compaction","progress":5,"total":10,"unit":"bytes"})")});
            } else if (lower.contains(QStringLiteral("thread_pools"))) {
                r.rows.append({QStringLiteral(R"({"name":"ReadStage","active_tasks":1,"pending_tasks":2,"blocked_tasks":0,"completed_tasks":99})")});
            } else if (lower.contains(QStringLiteral("clients"))) {
                r.rows.append({QStringLiteral(R"({"address":"127.0.0.1"})")});
            } else if (lower.contains(QStringLiteral("coordinator_read_latency"))) {
                r.rows.append({QStringLiteral(R"({"p99th_ms":2.5})")});
            } else if (lower.contains(QStringLiteral("coordinator_write_latency"))) {
                r.rows.append({QStringLiteral(R"({"p99th_ms":1.2})")});
            } else if (lower.contains(QStringLiteral("tombstones_per_read"))) {
                r.rows.append({QStringLiteral(R"({"count":7,"max":120})")});
            }
            return r;
        }
        if (lower.startsWith(QStringLiteral("list roles"))) {
            r.columns = QStringList{QStringLiteral("role"), QStringLiteral("super"), QStringLiteral("login")};
            r.rows.append({QStringLiteral("cassandra"), true, true});
            return r;
        }
        if (lower.startsWith(QStringLiteral("list all permissions"))) {
            r.columns = QStringList{QStringLiteral("role"), QStringLiteral("username"), QStringLiteral("resource"), QStringLiteral("permission")};
            r.rows.append({QStringLiteral("app_reader"), QStringLiteral("app_reader"), QStringLiteral("<keyspace demo>"), QStringLiteral("SELECT")});
            return r;
        }
        if (lower.contains(QStringLiteral("system_schema.types"))) {
            r.columns = QStringList{QStringLiteral("json")};
            r.rows.append({QStringLiteral(R"({"type_name":"address","field_names":["city","zip"],"field_types":["text","text"]})")});
            return r;
        }
        if (lower.contains(QStringLiteral("ttl(")) && lower.contains(QStringLiteral("writetime("))) {
            r.columns = QStringList{QStringLiteral("ttl(name)"), QStringLiteral("writetime(name)")};
            r.rows.append({86399, qint64(1700000000000000)});
            return r;
        }
        return r;
    }
};

void testSqlBuilders() {
    const QString roleSql = quesail::buildCassandraCreateRoleSql(QStringLiteral("app_reader"), true, false);
    expect(roleSql.contains(QLatin1String("CREATE ROLE")) && roleSql.contains(QLatin1String("<PASSWORD>")),
           "create role uses password placeholder");
    expect(!roleSql.contains(QLatin1String("secret")), "no plaintext password");
    expect(quesail::buildCassandraDropRoleSql(QStringLiteral("app_reader")).contains(QLatin1String("DROP ROLE IF EXISTS")),
           "drop role SQL");

    const QString grantSql = quesail::buildCassandraGrantRevokeSql(
        true, QStringLiteral("SELECT"), QStringLiteral("table"),
        QStringLiteral("demo"), QStringLiteral("users"), QStringLiteral("app_reader"));
    expect(grantSql.contains(QLatin1String("GRANT SELECT ON TABLE")), "grant table SQL");
    const QString revokeSql = quesail::buildCassandraGrantRevokeSql(
        false, QStringLiteral("MODIFY"), QStringLiteral("keyspace"),
        QStringLiteral("demo"), {}, QStringLiteral("app_reader"));
    expect(revokeSql.contains(QLatin1String("REVOKE MODIFY ON KEYSPACE")), "revoke keyspace SQL");
    expectThrows([&] {
        (void)quesail::buildCassandraGrantRevokeSql(true, QStringLiteral("BOGUS"), QStringLiteral("keyspace"),
                                                    QStringLiteral("demo"), {}, QStringLiteral("r"));
    }, "invalid permission rejected");

    const QString createType = quesail::buildCassandraCreateTypeSql(
        QStringLiteral("demo"), QStringLiteral("address"),
        {{QStringLiteral("city"), QStringLiteral("text")}, {QStringLiteral("zip"), QStringLiteral("text")}});
    expect(createType.contains(QLatin1String("CREATE TYPE IF NOT EXISTS")) && createType.contains(QLatin1String("\"city\" text")),
           "create UDT SQL");
    expectThrows([&] {
        (void)quesail::buildCassandraCreateTypeSql(QStringLiteral("demo"), QStringLiteral("bad"),
                                                   {{QStringLiteral("a"), QStringLiteral("text; DROP TABLE x")}});
    }, "injection in UDT type rejected");
    expect(quesail::buildCassandraAlterTypeAddFieldSql(QStringLiteral("demo"), QStringLiteral("address"),
                                                      QStringLiteral("country"), QStringLiteral("text"))
               .contains(QLatin1String("ALTER TYPE")), "alter type add SQL");
    expect(quesail::buildCassandraAlterTypeRenameFieldSql(QStringLiteral("demo"), QStringLiteral("address"),
                                                         QStringLiteral("zip"), QStringLiteral("postal_code"))
               .contains(QLatin1String("RENAME")), "alter type rename SQL");
    expect(quesail::buildCassandraDropTypeSql(QStringLiteral("demo"), QStringLiteral("address"))
               .contains(QLatin1String("DROP TYPE IF EXISTS")), "drop type SQL");
    expect(quesail::buildCassandraDropObjectSql(QStringLiteral("trigger"), QStringLiteral("demo"),
                                                QStringLiteral("trg1"), QStringLiteral("users"))
               .contains(QLatin1String("DROP TRIGGER IF EXISTS")), "drop trigger SQL");

    const QString metaSql = quesail::buildCassandraCellMetadataSql(
        QStringLiteral("demo"), QStringLiteral("users"),
        QStringList{QStringLiteral("id")}, {QStringLiteral("11111111-1111-1111-1111-111111111111")},
        QStringList{QStringLiteral("name")});
    expect(metaSql.contains(QLatin1String("TTL(\"name\")")) && metaSql.contains(QLatin1String("WRITETIME(\"name\")")),
           "TTL & WRITETIME SQL");
}

void testExportOrderingAndSqlFiles() {
    expect(quesail::supportsSqlFileTasks(quesail::DatabaseKind::Cassandra), "Cassandra supports .cql file tasks");
    expect(quesail::supportsSqlFileTasks(quesail::DatabaseKind::ScyllaDb), "ScyllaDB supports .cql file tasks");

    QVector<QPair<QString, QString>> entries{
        {QStringLiteral("trigger"), QStringLiteral("CREATE TRIGGER ...")},
        {QStringLiteral("index"), QStringLiteral("CREATE INDEX ...")},
        {QStringLiteral("materialized_view"), QStringLiteral("CREATE MATERIALIZED VIEW ...")},
        {QStringLiteral("table"), QStringLiteral("CREATE TABLE ...")},
        {QStringLiteral("aggregate"), QStringLiteral("CREATE AGGREGATE ...")},
        {QStringLiteral("function"), QStringLiteral("CREATE FUNCTION ...")},
        {QStringLiteral("type"), QStringLiteral("CREATE TYPE ...")},
        {QStringLiteral("keyspace"), QStringLiteral("CREATE KEYSPACE ...")},
    };
    const auto ordered = quesail::orderCqlExportEntries(entries);
    expect(ordered[0].first == QLatin1String("keyspace") &&
               ordered[1].first == QLatin1String("type") &&
               ordered[2].first == QLatin1String("table") &&
               ordered[3].first == QLatin1String("index") &&
               ordered[4].first == QLatin1String("materialized_view") &&
               ordered[5].first == QLatin1String("function") &&
               ordered[6].first == QLatin1String("aggregate") &&
               ordered[7].first == QLatin1String("trigger"),
           "export entries ordered by dependency");
}

void testMtlsAndBundleOptions() {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::Cassandra;
    p.cassandraSecureBundle = QStringLiteral("/path/to/secure-connect-demo.zip");
    p.tls = true;
    p.ssl.certificateFile = QStringLiteral("/tmp/client.crt");
    p.ssl.keyFile = QStringLiteral("/tmp/client.key");
    p.ssl.serverName = QStringLiteral("astra.example.com");
    quesail::validateCassandraConnectionProfile(p);

    QJsonObject json;
    quesail::writeCassandraConnectionOptions(p, json);
    quesail::ConnectionProfile back;
    quesail::readCassandraConnectionOptions(back, json);
    expect(back.cassandraSecureBundle == p.cassandraSecureBundle, "secureBundle round-trip");

    expectThrows([&] {
        quesail::ConnectionProfile bad = p;
        bad.ssl.keyFile.clear();
        quesail::validateCassandraConnectionProfile(bad);
    }, "unpaired mTLS cert/key rejected");

    expectThrows([&] {
        quesail::ConnectionProfile bad = p;
        bad.cassandraSecureBundle = QStringLiteral("/tmp/not-a-zip.tar.gz");
        quesail::validateCassandraConnectionProfile(bad);
    }, "non-zip secure bundle rejected");
}

void testLiveCollectors() {
    MockDbaDb db;
    db.schemaDrift = true;
    const auto cancel = quesail::cancellation();

    const auto topo = quesail::readCassandraTopology(db, cancel);
    expect(topo.clusterName == QLatin1String("QuesailLocal") && topo.nodes.size() == 2, "2 nodes in topology");
    expect(!topo.schemaConsistent && topo.distinctSchemaVersions == 2, "schema drift detected");

    const auto diag = quesail::readCassandraDiagnostics(db, cancel);
    expect(diag.diskUsage.size() == 2 && diag.diskUsage[0].table == QLatin1String("big"), "disk usage sorted desc");
    expect(diag.sstableTasks.size() == 1 && diag.threadPools.size() == 1, "tasks and pools populated");
    expect(diag.clientCount == 1 && diag.tombstoneMax == 120, "clients and tombstones");

    QVector<quesail::CassandraRoleEntry> roles;
    QVector<quesail::CassandraPermissionEntry> perms;
    QStringList warnings;
    quesail::readCassandraRolesAndPermissions(db, cancel, roles, perms, warnings);
    expect(roles.size() == 1 && perms.size() == 1, "roles and permissions parsed");

    const auto udts = quesail::readCassandraUdts(db, QStringLiteral("demo"), cancel, warnings);
    expect(udts.size() == 1 && udts[0].fields.size() == 2, "UDTs parsed");

    QString err;
    const auto meta = quesail::readCassandraRowCellMeta(
        db, QStringLiteral("demo"), QStringLiteral("users"),
        QStringList{QStringLiteral("id")}, {QStringLiteral("11111111-1111-1111-1111-111111111111")},
        QStringList{QStringLiteral("name")}, cancel, err);
    expect(err.isEmpty() && meta.size() == 1 && meta[0].ttlSeconds == QLatin1String("86399") &&
               meta[0].writeTimeUtc.contains(QLatin1String("UTC")), "cell TTL/WRITETIME parsed");

    // Graceful fallback when peers_v2 and system_views are absent
    db.peersV1Fallback = true;
    db.missingViews = true;
    const auto fbTopo = quesail::readCassandraTopology(db, cancel);
    expect(fbTopo.nodes.size() == 2, "peers v1 fallback");
    const auto fbDiag = quesail::readCassandraDiagnostics(db, cancel);
    expect(!fbDiag.warnings.isEmpty() && fbDiag.diskUsage.isEmpty(), "system_views missing degrades gracefully");
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testSqlBuilders();
    testExportOrderingAndSqlFiles();
    testMtlsAndBundleOptions();
    testLiveCollectors();
    std::cout << "cassandra-dba tests passed" << std::endl;
    return 0;
}
