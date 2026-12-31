// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/session_reconnect.hpp"

#include <QMap>
#include <QtTest>
#include <stdexcept>

using namespace quesail;

namespace {
struct DummyResult {
    QString error;
    QString value;
    bool cancelled = false;
};
} // namespace

class SessionReconnectTest : public QObject {
    Q_OBJECT

private slots:
    void disconnectErrorClassifier() {
        // Real openGauss idle-disconnect error reported by user
        QVERIFY(isSessionDisconnectError(QStringLiteral(
            "[*.*.0.1:61087/*.*.0.1:25432] socket is not closed; Sending Urgent packet failed, "
            "detail: Broken pipe. An I/O error occured while sending to the backend.detail:Broken pipe;")));
        // Cross-engine disconnect signals
        QVERIFY(isSessionDisconnectError(QStringLiteral("FATAL: terminating connection due to administrator command")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("server closed the connection unexpectedly")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("MySQL server has gone away")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("Communications link failure\nThe last packet successfully received from the server was 600,000 milliseconds ago.")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("ORA-03113: end-of-file on communication channel")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("ORA-03114: not connected to ORACLE")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("ORA-02396: exceeded maximum idle time, please connect again")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("ORA-17008: Closed Connection")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("Transport-level error has occurred when receiving results from the server")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("An existing connection was forcibly closed by the remote host")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("Redis 写入超时或连接已关闭：Broken pipe")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("Redis 读取超时或连接已关闭：Remote host closed")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("org.apache.thrift.transport.TTransportException")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("This connection has been closed.")));
        QVERIFY(isSessionDisconnectError(QStringLiteral("No operations allowed after connection closed.")));
        // Cluster read-only demotion also triggers reconnect
        QVERIFY(isSessionDisconnectError(QStringLiteral("ERROR: cannot execute INSERT in a read-only transaction")));

        // Hard errors / non-disconnect errors MUST return false (no retry storm)
        QVERIFY(!isSessionDisconnectError(QString()));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("ERROR: syntax error at or near \"FROM\"")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("Access denied for user 'root'@'10.0.0.1'")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("ERROR: permission denied for table orders")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("FATAL: password authentication failed for user \"app\"")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("duplicate key value violates unique constraint \"pk_orders\"")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("ERROR: relation \"no_such_table\" does not exist")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("ERROR: canceling statement due to statement timeout")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("Lock wait timeout exceeded; try restarting transaction")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("ERROR: deadlock detected")));
        QVERIFY(!isSessionDisconnectError(QStringLiteral("ERROR: division by zero")));
    }

    void preSendWriteDisconnectClassifier() {
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("Sending Urgent packet failed, detail: Broken pipe.")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("An I/O error occured while sending to the backend")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("This connection has been closed.")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("No operations allowed after connection closed.")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("MySQL server has gone away")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("Redis 写入失败：Broken pipe")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("ORA-17008: Closed Connection")));
        QVERIFY(isPreSendWriteDisconnectError(QStringLiteral("ORA-02396: exceeded maximum idle time")));

        // Mid-flight / ambiguous failures MUST NOT be retried for writes
        QVERIFY(!isPreSendWriteDisconnectError(QStringLiteral("unexpected EOF on client connection")));
        QVERIFY(!isPreSendWriteDisconnectError(QStringLiteral("connection reset by peer")));
        QVERIFY(!isPreSendWriteDisconnectError(QStringLiteral("Lost connection to MySQL server during query")));
        QVERIFY(!isPreSendWriteDisconnectError(QStringLiteral("ERROR: syntax error at or near \"INSERT\"")));
    }

    void readOnlyStatementAndCommandClassifiers() {
        const auto pg = sql::Dialect::PostgreSQL;
        QVERIFY(isReadOnlySqlStatement(QStringLiteral("SELECT * FROM orders"), pg));
        QVERIFY(isReadOnlySqlStatement(QStringLiteral("/* lead */ WITH c AS (SELECT 1 AS x) SELECT * FROM c"), pg));
        QVERIFY(isReadOnlySqlStatement(QStringLiteral("SHOW search_path"), pg));
        QVERIFY(isReadOnlySqlStatement(QStringLiteral("EXPLAIN SELECT * FROM orders"), pg));
        QVERIFY(isReadOnlySqlStatement(QStringLiteral("DESCRIBE orders"), sql::Dialect::MySQL));
        QVERIFY(isReadOnlySqlStatement(QStringLiteral("VALUES (1, 2)"), pg));

        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("SELECT * FROM orders"), pg, true));
        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("INSERT INTO orders VALUES (1)"), pg));
        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("UPDATE orders SET a = 1"), pg));
        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("WITH d AS (DELETE FROM orders RETURNING id) SELECT * FROM d"), pg));
        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("SELECT * FROM orders FOR UPDATE"), pg));
        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("EXPLAIN ANALYZE SELECT * FROM orders"), pg));
        QVERIFY(!isReadOnlySqlStatement(QStringLiteral("PRAGMA foreign_keys = ON"), sql::Dialect::SQLite));

        // Redis
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("GET foo")));
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("SCAN 0 MATCH user:* COUNT 100")));
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("HGETALL user:1")));
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("INFO server")));
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("PING")));
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("CONFIG GET maxmemory")));
        QVERIFY(isReadOnlyRedisCommand(QStringLiteral("CLUSTER NODES")));
        QVERIFY(!isReadOnlyRedisCommand(QStringLiteral("SET foo bar")));
        QVERIFY(!isReadOnlyRedisCommand(QStringLiteral("DEL foo")));
        QVERIFY(!isReadOnlyRedisCommand(QStringLiteral("FLUSHDB")));
        QVERIFY(!isReadOnlyRedisCommand(QStringLiteral("CONFIG SET maxmemory 0")));
        QVERIFY(!isReadOnlyRedisCommand(QStringLiteral("MULTI")));

        // MongoDB (Quesail uses JSON command documents)
        QVERIFY(isReadOnlyCommandScript(DatabaseKind::MongoDb, QStringLiteral(R"({"find":"orders","filter":{"status":"open"}})")));
        QVERIFY(isReadOnlyCommandScript(DatabaseKind::MongoDb, QStringLiteral(R"({"aggregate":"orders","pipeline":[{"$match":{"a":1}}]})")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::MongoDb, QStringLiteral(R"({"aggregate":"orders","pipeline":[{"$match":{"a":1}},{"$merge":"out"}]})")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::MongoDb, QStringLiteral(R"({"insert":"orders","documents":[{"a":1}]})")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::MongoDb, QStringLiteral(R"({"delete":"orders","deletes":[{"q":{},"limit":0}]})")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::MongoDb, QStringLiteral(R"({"find":"orders", broken})")));

        // Neo4j / Memgraph
        QVERIFY(isReadOnlyCommandScript(DatabaseKind::Neo4j, QStringLiteral("MATCH (n:User) RETURN n LIMIT 10")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::Neo4j, QStringLiteral("MATCH (n:User) DELETE n")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::Neo4j, QStringLiteral("MERGE (n:User {id: 1})")));

        // JSON command engines (ES / Etcd / DynamoDB / etc.)
        QVERIFY(isReadOnlyCommandScript(DatabaseKind::Elasticsearch, QStringLiteral(R"({"method":"GET","path":"/_cat/indices"})")));
        QVERIFY(isReadOnlyCommandScript(DatabaseKind::Elasticsearch, QStringLiteral(R"({"operation":"search","index":"orders"})")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::Elasticsearch, QStringLiteral(R"({"method":"DELETE","path":"/orders"})")));
        QVERIFY(!isReadOnlyCommandScript(DatabaseKind::Etcd, QStringLiteral(R"({"operation":"put","key":"/a","value":"1"})")));
    }

    void transparentRetrySafetyMatrix() {
        SessionRetryContext base;
        base.reusedSession = true;
        base.readOnlyOperation = true;
        base.errorMessage = QStringLiteral("Broken pipe");
        QVERIFY(canTransparentlyRetryAfterDisconnect(base));

        // Guardrails
        { auto c = base; c.reusedSession = false; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.alreadyRetried = true; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.cancelled = true; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.inActiveTransaction = true; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.atomicScript = true; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.protectedSessionContext = true; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.hadPartialOutput = true; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.executedStatements = 1; QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }

        // Hard error with unhealthy session must NOT retry
        { auto c = base; c.sessionHealthy = false; c.errorMessage = QStringLiteral("syntax error near FROM"); QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
        // Empty error with unhealthy session CAN retry read-only
        { auto c = base; c.sessionHealthy = false; c.errorMessage.clear(); QVERIFY(canTransparentlyRetryAfterDisconnect(c)); }
        // Write with pre-send broken pipe CAN retry once; mid-flight reset CANNOT
        { auto c = base; c.readOnlyOperation = false; c.errorMessage = QStringLiteral("Broken pipe"); QVERIFY(canTransparentlyRetryAfterDisconnect(c)); }
        { auto c = base; c.readOnlyOperation = false; c.errorMessage = QStringLiteral("connection reset by peer"); QVERIFY(!canTransparentlyRetryAfterDisconnect(c)); }
    }

    void jdbcKeepAlivePropertyMapping() {
        ConnectionProfile p;
        p.advanced.keepAlive = true;

        for (DatabaseKind kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                                  DatabaseKind::Kingbase, DatabaseKind::PostgreSQL,
                                  DatabaseKind::Redshift, DatabaseKind::OceanBaseOracle}) {
            QMap<QString, QString> props;
            applyJdbcKeepAliveProperties(kind, p, props, QStringLiteral("jdbc:postgresql://host/db"));
            QCOMPARE(props.value(QStringLiteral("tcpKeepAlive")), QStringLiteral("true"));
        }
        {
            QMap<QString, QString> props;
            applyJdbcKeepAliveProperties(DatabaseKind::Oracle, p, props, QStringLiteral("jdbc:oracle:thin:@//host:1521/orcl"));
            QCOMPARE(props.value(QStringLiteral("oracle.net.keepAlive")), QStringLiteral("true"));
        }
        // Respect explicit user URL parameter or property override
        {
            QMap<QString, QString> props;
            applyJdbcKeepAliveProperties(DatabaseKind::OpenGauss, p, props,
                                         QStringLiteral("jdbc:opengauss://host:5432/db?tcpKeepAlive=false"));
            QVERIFY(!props.contains(QStringLiteral("tcpKeepAlive")));
        }
        {
            QMap<QString, QString> props{{QStringLiteral("tcpKeepAlive"), QStringLiteral("false")}};
            applyJdbcKeepAliveProperties(DatabaseKind::PostgreSQL, p, props, QStringLiteral("jdbc:postgresql://host/db"));
            QCOMPARE(props.value(QStringLiteral("tcpKeepAlive")), QStringLiteral("false"));
        }
        // Disabled keepAlive is a no-op
        {
            p.advanced.keepAlive = false;
            QMap<QString, QString> props;
            applyJdbcKeepAliveProperties(DatabaseKind::OpenGauss, p, props, QStringLiteral("jdbc:opengauss://host/db"));
            QVERIFY(props.isEmpty());
        }
    }

    void readRetryTemplateBehavior() {
        // 1. Reused idle disconnect -> reset once -> succeeds on attempt 2
        int calls = 0, resets = 0;
        auto ok = executeReadWithDisconnectRetry(
            true, cancellation(),
            [&](bool fresh) -> std::pair<DummyResult, bool> {
                ++calls;
                if (!fresh) return {{QStringLiteral("Broken pipe"), {}, false}, false};
                return {{QString(), QStringLiteral("rows"), false}, true};
            },
            [&] { ++resets; });
        QCOMPARE(calls, 2);
        QCOMPARE(resets, 1);
        QVERIFY(ok.error.isEmpty());
        QCOMPARE(ok.value, QStringLiteral("rows"));

        // 2. Persistent disconnect stops strictly after 1 retry (2 calls total)
        calls = 0; resets = 0;
        auto persistent = executeReadWithDisconnectRetry(
            true, cancellation(),
            [&](bool) -> std::pair<DummyResult, bool> {
                ++calls;
                return {{QStringLiteral("server closed the connection unexpectedly"), {}, false}, false};
            },
            [&] { ++resets; });
        QCOMPARE(calls, 2);
        QCOMPARE(resets, 2);
        QVERIFY(!persistent.error.isEmpty());

        // 3. Hard error does NOT retry and does NOT reset healthy session
        calls = 0; resets = 0;
        auto hard = executeReadWithDisconnectRetry(
            true, cancellation(),
            [&](bool) -> std::pair<DummyResult, bool> {
                ++calls;
                return {{QStringLiteral("ERROR: syntax error at or near \"FROM\""), {}, false}, true};
            },
            [&] { ++resets; });
        QCOMPARE(calls, 1);
        QCOMPARE(resets, 0);
        QVERIFY(!hard.error.isEmpty());

        // 4. Non-reused brand-new session disconnect does NOT retry
        calls = 0; resets = 0;
        auto freshFail = executeReadWithDisconnectRetry(
            false, cancellation(),
            [&](bool) -> std::pair<DummyResult, bool> {
                ++calls;
                return {{QStringLiteral("Broken pipe"), {}, false}, false};
            },
            [&] { ++resets; });
        QCOMPARE(calls, 1);
        QCOMPARE(resets, 1);
        QVERIFY(!freshFail.error.isEmpty());

        // 5. Thrown disconnect exception on reused session resets and retries once
        calls = 0; resets = 0;
        auto recovered = executeReadWithDisconnectRetry(
            true, cancellation(),
            [&](bool fresh) -> std::pair<DummyResult, bool> {
                ++calls;
                if (!fresh) throw std::runtime_error("MySQL server has gone away");
                return {{QString(), QStringLiteral("ok"), false}, true};
            },
            [&] { ++resets; });
        QCOMPARE(calls, 2);
        QCOMPARE(resets, 1);
        QCOMPARE(recovered.value, QStringLiteral("ok"));
    }
};

QTEST_MAIN(SessionReconnectTest)
#include "session_reconnect_test.moc"
