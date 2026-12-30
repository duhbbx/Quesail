// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/drivers/http_services_observability.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_types.hpp"
#include "quesail/http_services.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/native_wire_profiles.hpp"

#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>
#include <atomic>
#include <future>
#include <thread>

using namespace quesail;

namespace {
struct ThreadJoinGuard {
    std::atomic<bool> &done;
    std::thread &thread;
    ~ThreadJoinGuard() {
        done.store(true);
        if (thread.joinable())
            thread.join();
    }
};
} // namespace

class Wave2EnginesObservabilityTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlEnginesRegisteredAndMapped() {
        const auto all = allDatabaseKinds();
        for (DatabaseKind k : {DatabaseKind::Athena, DatabaseKind::Synapse, DatabaseKind::FabricWarehouse,
                               DatabaseKind::Druid, DatabaseKind::Pinot, DatabaseKind::SapAse,
                               DatabaseKind::SapIq, DatabaseKind::TimesTen, DatabaseKind::Netezza,
                               DatabaseKind::MonetDb, DatabaseKind::Firebolt, DatabaseKind::MaxCompute,
                               DatabaseKind::DolphinDb}) {
            QVERIFY(all.contains(k));
            QVERIFY(isManualJdbc(k));
            const auto *prof = manualJdbcProfile(k);
            QVERIFY(prof != nullptr);
            QVERIFY(!databaseKindKey(k).isEmpty());
            QVERIFY(!databaseKindName(k).isEmpty());
            QCOMPARE(databaseKindFromKey(databaseKindKey(k)), k);
        }
        QVERIFY(all.contains(DatabaseKind::CrateDb));
        QVERIFY(nativeWireProfile(DatabaseKind::CrateDb) != nullptr);
        QCOMPARE(scriptDialect(DatabaseKind::CrateDb), sql::Dialect::PostgreSQL);
        QVERIFY(all.contains(DatabaseKind::ByteHouse));
        QCOMPARE(scriptDialect(DatabaseKind::ByteHouse), sql::Dialect::ClickHouse);
        QCOMPARE(scriptDialect(DatabaseKind::Athena), sql::Dialect::Trino);
        QCOMPARE(scriptDialect(DatabaseKind::Synapse), sql::Dialect::SQLServer);
        QCOMPARE(scriptDialect(DatabaseKind::MaxCompute), sql::Dialect::SparkSql);
    }

    void observabilityAndLakehouseParsers() {
        const QueryLimits lim{100, 1024 * 1024, 4096};

        const auto prom = parsePrometheusQueryResponse(
            R"({"status":"success","data":{"resultType":"vector","result":[{"metric":{"__name__":"up","job":"api"},"value":[1700000000,"1"]}]}})",
            lim);
        QVERIFY(prom.error.isEmpty());
        QCOMPARE(int(prom.rows.size()), 1);
        QCOMPARE(prom.rows.at(0).at(2).toString(), QStringLiteral("1"));

        const auto loki = parseLokiQueryResponse(
            R"({"status":"success","data":{"result":[{"stream":{"app":"web"},"values":[["1700000000000000000","GET /ok 200"]]}]}})",
            lim);
        QVERIFY(loki.error.isEmpty());
        QCOMPARE(int(loki.rows.size()), 1);
        QVERIFY(loki.rows.at(0).at(2).toString().contains(QStringLiteral("200")));

        const auto vl = parseVictoriaLogsNdjson(
            "{\"_time\":\"2026-01-01T00:00:00Z\",\"_msg\":\"hello\"}\n{\"_time\":\"2026-01-01T00:00:01Z\",\"_msg\":\"world\",\"level\":\"info\"}\n",
            lim);
        QVERIFY(vl.error.isEmpty());
        QCOMPARE(int(vl.rows.size()), 2);
        QVERIFY(vl.columns.contains(QStringLiteral("level")));

        const auto ksql = parseKsqlResponse(
            R"([{"streams":[{"name":"ORDERS","topic":"orders","keyFormat":"KAFKA","valueFormat":"JSON"}]}])",
            lim);
        QVERIFY(ksql.error.isEmpty());
        QCOMPARE(int(ksql.rows.size()), 1);
        QCOMPARE(ksql.rows.at(0).at(0).toString(), QStringLiteral("ORDERS"));

        const auto ice = parseIcebergTableMetadata(
            R"({"metadata":{"current-schema-id":0,"schemas":[{"schema-id":0,"fields":[{"id":1,"name":"id","type":"long","required":true},{"id":2,"name":"amount","type":"double","required":false}]}]}})");
        QCOMPARE(int(ice.rows.size()), 2);
        QCOMPARE(ice.rows.at(0).at(1).toString(), QStringLiteral("id"));
    }

    void prometheusAndIcebergMockHttp() {
        std::atomic<bool> done{false};
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        std::thread srv([&] {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            portPromise.set_value(int(server.serverPort()));
            while (!done.load()) {
                if (!server.waitForNewConnection(100)) continue;
                QTcpSocket *s = server.nextPendingConnection();
                if (!s) continue;
                if (!s->waitForReadyRead(1000)) {
                    s->close();
                    delete s;
                    continue;
                }
                const QByteArray req = s->readAll();
                QByteArray body = R"({"status":"success","data":{"version":"2.53.0"}})";
                if (req.contains("/api/v1/query?"))
                    body = R"({"status":"success","data":{"resultType":"scalar","result":[1700000000,"42"]}})";
                else if (req.contains("/api/v1/label/__name__/values"))
                    body = R"({"status":"success","data":["up","node_cpu_seconds_total"]})";
                s->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                         QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                s->waitForBytesWritten(1000);
                s->close();
                delete s;
            }
        });
        ThreadJoinGuard joinGuard{done, srv};
        const int port = portFuture.get();
        QVERIFY(port > 0);

        ConnectionProfile p;
        p.driver = DatabaseKind::Prometheus;
        p.host = QStringLiteral("127.0.0.1");
        p.port = port;
        p.tls = false;
        auto db = connectHttpService(p);
        QVERIFY(db != nullptr);
        QVERIFY(db->serverVersion().contains(QStringLiteral("2.53.0")));
        const auto qr = db->execute(QStringLiteral("up"), {}, {});
        QVERIFY(qr.error.isEmpty());
        QCOMPARE(qr.rows.at(0).at(2).toString(), QStringLiteral("42"));
        QVERIFY(db->tables().contains(QStringLiteral("up")));

        done.store(true);
        srv.join();
    }
};

QTEST_MAIN(Wave2EnginesObservabilityTest)
#include "wave2_engines_observability_test.moc"
