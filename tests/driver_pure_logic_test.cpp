// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/drivers/dynamo_sigv4.hpp"
#include "../src/drivers/http_json.hpp"
#include "../src/drivers/rabbitmq_stomp.hpp"
#include "../src/drivers/sqlite_ssh_protocol.hpp"
#include "../src/drivers/sqlserver_results.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include <QJsonObject>
#include <QString>
#include <QtTest>
#include <cmath>
#include <limits>
#include <stdexcept>

class DriverPureLogicTest final : public QObject {
    Q_OBJECT
private slots:
    void jdbcUrlParserAndValidation() {
        using namespace quesail;
        const auto zk = parseJdbcConnectionUrl(
            QStringLiteral("jdbc:kyuubi://zk-1:2181,zk-2:2181/iceberg;serviceDiscoveryMode=zooKeeper;user=alice;password=secret"),
            DatabaseKind::Unknown);
        QVERIFY(zk.valid);
        QVERIFY(zk.multiHost);
        QVERIFY(zk.hadEmbeddedSecret);
        QCOMPARE(zk.user, QStringLiteral("alice"));
        QCOMPARE(zk.password, QStringLiteral("secret"));
        QVERIFY(!zk.sanitizedUrl.contains(QStringLiteral("secret")));

        const auto og = parseJdbcConnectionUrl(
            QStringLiteral("jdbc:opengauss://10.0.0.1:25432,10.0.0.2:25433/appdb?ssl=true&connectTimeout=15"));
        QVERIFY(og.valid);
        QVERIFY(og.multiHost);
        QCOMPARE(og.database, QStringLiteral("appdb"));
        QVERIFY(og.tls.has_value() && *og.tls);
        QVERIFY(supportsDirectJdbcUrlMode(DatabaseKind::OpenGauss));

        QCOMPARE(formatPostgresClusterEndpoints(QStringLiteral("10.0.0.1, 10.0.0.2:25433, [::1]:5432"), 25432),
                 QStringLiteral("10.0.0.1:25432,10.0.0.2:25433,[::1]:5432"));
        bool threw = false;
        try {
            (void)formatPostgresClusterEndpoints(QStringLiteral("bad:99999"), 5432);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        QVERIFY(threw);

        const QString rewritten = rewritePostgresJdbcUrlDatabase(
            QStringLiteral("jdbc:opengauss://h1:25432,h2:25433/olddb?targetServerType=master"),
            QStringLiteral("newdb"));
        QCOMPARE(rewritten, QStringLiteral("jdbc:opengauss://h1:25432,h2:25433/newdb?targetServerType=master"));

        QVERIFY(validateDirectJdbcUrl(QStringLiteral("jdbc:postgresql://db.internal:5432/app")).isEmpty());
        QVERIFY(!validateDirectJdbcUrl(QStringLiteral("http://not-jdbc")).isEmpty());
        QVERIFY(!validateDirectJdbcUrl(QStringLiteral("jdbc:postgresql://h/db\nX")).isEmpty());
    }

    void httpAndSigV4Helpers() {
        using namespace quesail::native;
        HttpResponse resp;
        resp.headers = {{"Content-Type", "application/json"}, {"X-Custom", "v1"}};
        QCOMPARE(resp.header("content-type"), QByteArray("application/json"));
        QCOMPARE(resp.header("missing"), QByteArray());

        QCOMPARE(HttpJsonTransport::effectiveHttpPeerVerifyMode(quesail::SslVerification::Encryption),
                 QSslSocket::VerifyNone);
        QCOMPARE(HttpJsonTransport::effectiveHttpPeerVerifyMode(quesail::SslVerification::CertificateAuthority),
                 QSslSocket::VerifyPeer);
        QCOMPARE(HttpJsonTransport::basicAuth(QStringLiteral("u"), QStringLiteral("p")),
                 QByteArray("Basic dTpw"));
        const QString redir = HttpJsonTransport::formatHttpRedirectError(302, QByteArray("https://example.com/login"));
        QVERIFY(redir.contains(QStringLiteral("302")));

        quesail::ConnectionProfile p;
        p.host = QStringLiteral("dynamodb.us-west-2.amazonaws.com");
        p.port = 443;
        p.tls = true;
        p.database = QStringLiteral("us-west-2");
        p.user = QStringLiteral("AKIAEXAMPLE");
        p.password = QStringLiteral("secret-key");
        const auto headers = dynamoListTablesHeaders(p, QByteArray("{}"));
        bool hasAuth = false, hasTarget = false;
        for (const auto &kv : headers) {
            if (kv.first == "Authorization" && kv.second.startsWith("AWS4-HMAC-SHA256 ")) hasAuth = true;
            if (kv.first == "X-Amz-Target" && kv.second == "DynamoDB_20120810.ListTables") hasTarget = true;
        }
        QVERIFY(hasAuth && hasTarget);
    }

    void sqliteSshProtocolRoundTripAndErrors() {
        using namespace quesail::sqlite_worker;
        QVERIFY(decode(encode(QVariant())).isNull());
        QCOMPARE(decode(encode(QVariant(42))).toLongLong(), 42LL);
        QCOMPARE(decode(encode(QVariant(QByteArray("abc\0def", 7)))).toByteArray(), QByteArray("abc\0def", 7));
        QCOMPARE(decode(encode(QVariant(3.25))).toDouble(), 3.25);
        QCOMPARE(decode(encode(QVariant(QStringLiteral("你好")))).toString(), QStringLiteral("你好"));
        QVERIFY(std::isinf(decode(QJsonObject{{"real", "inf"}}).toDouble()));
        QVERIFY(decode(QJsonObject{{"real", "-inf"}}).toDouble() < 0);

        const QByteArray encodedLine = line(QJsonObject{{"ok", true}});
        QVERIFY(encodedLine.endsWith('\n'));
        QVERIFY(parse(encodedLine).value(QStringLiteral("ok")).toBool());

        for (const auto &bad : {QJsonValue(QJsonObject{{"bytes", "%%%invalid%%%"}}),
                                QJsonValue(QJsonObject{{"integer", "not-num"}}),
                                QJsonValue(QJsonObject{{"a", 1}, {"b", 2}})}) {
            bool threw = false;
            try { (void)decode(bad); } catch (const std::runtime_error &) { threw = true; }
            QVERIFY(threw);
        }
    }

    void rabbitmqStompAndSqlServerResults() {
        using namespace quesail::native;
        QCOMPARE(escapeStompHeader(QByteArray("a:b\nc\r\\")), QByteArray("a\\cb\\nc\\r\\\\"));
        QVERIFY(!rabbitMqStreamDestination(QStringLiteral("orders")).isEmpty());

        const char rawFrame[] = "MESSAGE\ndestination:/queue/orders\ncontent-length:5\n\nhello\0TRAILING";
        QByteArray buf(rawFrame, int(sizeof(rawFrame) - 1));
        const auto frame = takeStompFrame(buf);
        QVERIFY(frame.has_value());
        QCOMPARE(frame->command, QByteArray("MESSAGE"));
        QCOMPARE(frame->headers.value("destination"), QByteArray("/queue/orders"));
        QCOMPARE(frame->body, QByteArray("hello"));
        QCOMPARE(buf, QByteArray("TRAILING"));

        QByteArray partial("MESSAGE\ndestination:/queue/x\n\npartial");
        QVERIFY(!takeStompFrame(partial).has_value());

        quesail::QueryLimits limits;
        limits.maxRows = 10;
        limits.maxBytes = 512;
        SqlServerResults collector(limits);
        collector.affected(3);
        collector.affected(std::numeric_limits<qint64>::max());
        QVERIFY(collector.nextLimits().has_value());

        quesail::QueryResult r1;
        r1.cachedBytes = 100;
        collector.append(r1);
        quesail::QueryResult r2;
        r2.cachedBytes = 400;
        r2.truncated = true;
        collector.append(r2);
        QVERIFY(!collector.nextLimits().has_value()); // remaining < 128 bytes
        const auto finalRes = collector.take();
        QCOMPARE(finalRes.moreResults.size(), 1);
        QVERIFY(finalRes.truncated);
    }
};

QTEST_MAIN(DriverPureLogicTest)
#include "driver_pure_logic_test.moc"
