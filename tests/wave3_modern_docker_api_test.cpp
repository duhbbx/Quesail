// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/api_client_tools.hpp"
#include "../src/core/docker_tools.hpp"
#include "../src/drivers/http_services_modern.hpp"
#include "quesail/database_types.hpp"

#include <QLocalServer>
#include <QLocalSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>
#include <thread>

using namespace quesail;

class Wave3ModernDockerApiTest final : public QObject {
    Q_OBJECT

private slots:
    void modernKindsAndParsers() {
        const auto all = allDatabaseKinds();
        for (DatabaseKind k : {DatabaseKind::SurrealDb, DatabaseKind::Pinecone, DatabaseKind::Typesense,
                               DatabaseKind::ArangoDb, DatabaseKind::HugeGraph, DatabaseKind::HashiCorpVault,
                               DatabaseKind::Docker, DatabaseKind::HttpApi, DatabaseKind::WebSocket, DatabaseKind::Grpc}) {
            QVERIFY(all.contains(k));
            QVERIFY(!databaseKindKey(k).isEmpty());
            QCOMPARE(databaseKindFromKey(databaseKindKey(k)), k);
        }
        QVERIFY(isInfraService(DatabaseKind::Docker));
        QVERIFY(isNonDatabaseConnection(DatabaseKind::Docker));
        QVERIFY(isNonDatabaseConnection(DatabaseKind::HttpApi));
        QVERIFY(isNonDatabaseConnection(DatabaseKind::WebSocket));
        QVERIFY(isNonDatabaseConnection(DatabaseKind::Grpc));
        QVERIFY(isGraphDatabase(DatabaseKind::HugeGraph));

        const QueryLimits lim{100, 1024 * 1024, 4096};
        const auto sr = parseSurrealSqlResponse(R"([{"status":"OK","result":[{"id":"u:1","name":"Ada"}]}])", lim);
        QVERIFY(sr.error.isEmpty());
        QCOMPARE(int(sr.rows.size()), 1);

        const auto pc = parsePineconeQueryResponse(R"({"matches":[{"id":"v1","score":0.98,"metadata":{"tag":"doc"}}]})", lim);
        QCOMPARE(int(pc.rows.size()), 1);
        QCOMPARE(pc.rows.at(0).at(0).toString(), QStringLiteral("v1"));

        const auto ts = parseTypesenseSearchResponse(R"({"hits":[{"document":{"id":"1","title":"hi"}}]})", lim);
        QCOMPARE(int(ts.rows.size()), 1);

        bool hasMore = false;
        QString cursorId;
        const auto ar = parseArangoCursorResponse(R"({"result":[{"k":"v"}],"hasMore":true,"id":"cur-9"})", lim, &hasMore, &cursorId);
        QCOMPARE(int(ar.rows.size()), 1);
        QVERIFY(hasMore);
        QCOMPARE(cursorId, QStringLiteral("cur-9"));

        const auto hg = parseHugeGraphGremlinResponse(R"({"result":{"data":[{"id":"1:a"}]}})", lim);
        QCOMPARE(int(hg.rows.size()), 1);

        const auto vt = parseVaultKvDataResponse(R"({"data":{"data":{"DB_HOST":"10.0.0.1"}}})");
        QCOMPARE(int(vt.rows.size()), 1);
        QCOMPARE(vt.rows.at(0).at(0).toString(), QStringLiteral("DB_HOST"));
    }

    void dockerDemuxAndUnixSocketMock() {
        QByteArray mux;
        const QByteArray msg = "hello docker\n";
        mux.append(char(1)); mux.append(3, char(0));
        mux.append(char(0)); mux.append(char(0)); mux.append(char(0)); mux.append(char(msg.size()));
        mux.append(msg);
        const auto lines = demuxDockerLogFrames(mux);
        QCOMPARE(int(lines.size()), 1);
        QCOMPARE(lines.at(0).streamType, 1);
        QCOMPARE(lines.at(0).text, QStringLiteral("hello docker"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath(QStringLiteral("mock-docker.sock"));
        QLocalServer server;
        QVERIFY(server.listen(sockPath));
        std::atomic<bool> done{false};
        std::thread srv([&] {
            while (!done.load()) {
                if (!server.waitForNewConnection(100)) continue;
                QLocalSocket *s = server.nextPendingConnection();
                if (!s->waitForReadyRead(1000)) { s->close(); continue; }
                const QByteArray req = s->readAll();
                QByteArray body = "OK";
                if (req.contains("/version")) body = R"({"Version":"27.1.0","ApiVersion":"1.46"})";
                else if (req.contains("/containers/json"))
                    body = R"([{"Id":"abcdef1234567890","Names":["/web"],"Image":"nginx","State":"running","Status":"Up 2 hours","Labels":{"com.docker.compose.project":"app"}}])";
                s->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) +
                         "\r\nConnection: close\r\n\r\n" + body);
                s->waitForBytesWritten(1000);
                s->close();
            }
        });
        const auto ep = parseDockerEndpoint(sockPath, 0, false);
        QVERIFY(ep.useUnixSocket);
        QString ver, err;
        QVERIFY2(pingDockerEngine(ep, &ver, &err), qPrintable(err));
        QVERIFY(ver.contains(QStringLiteral("27.1.0")));
        const auto containers = listDockerContainers(ep, true, &err);
        QCOMPARE(int(containers.size()), 1);
        QCOMPARE(containers.at(0).name, QStringLiteral("web"));
        QCOMPARE(containers.at(0).composeProject, QStringLiteral("app"));
        done.store(true);
        srv.join();
    }

    void apiHttpGraphQlAndWebSocketHelpers() {
        const QByteArray gql = buildGraphQlRequestBody(QStringLiteral("query { ping }"), QStringLiteral("{\"a\":1}"), QStringLiteral("Ping"));
        QVERIFY(gql.contains("\"operationName\":\"Ping\""));
        QVERIFY(prettyPrintJsonIfValid("{\"a\":1}").contains('\n'));

        const QByteArray accept = computeWebSocketAcceptKey("dGhlIHNhbXBsZSBub25jZQ==");
        QCOMPARE(accept, QByteArray("s3pPLMBiTxaQ9kYGzzhZRbK+xOo="));

        const QByteArray frame = encodeWebSocketClientFrame("ping", 0x1, QByteArray("\x01\x02\x03\x04", 4));
        quint8 op = 0; QByteArray decoded; int consumed = 0;
        QVERIFY(decodeWebSocketServerFrame(frame, &op, &decoded, &consumed));
        QCOMPARE(int(op), 1);
        QCOMPARE(decoded, QByteArray("ping"));
        QCOMPARE(consumed, int(frame.size()));

        // Loopback WebSocket 101 handshake probe.
        QTcpServer wsServer;
        QVERIFY(wsServer.listen(QHostAddress::LocalHost, 0));
        const int port = wsServer.serverPort();
        std::atomic<bool> done{false};
        std::thread srv([&] {
            if (!wsServer.waitForNewConnection(3000)) return;
            QTcpSocket *s = wsServer.nextPendingConnection();
            s->waitForReadyRead(1000);
            s->readAll();
            s->write("HTTP/1.1 101 Switching Protocols\r\n"
                     "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n");
            s->waitForBytesWritten(1000);
            s->close();
            done.store(true);
        });
        QString st, err;
        QVERIFY2(probeWebSocketEndpoint(QStringLiteral("ws://127.0.0.1:%1/ws").arg(port), &st, &err, 3000), qPrintable(err));
        srv.join();
    }
};

QTEST_MAIN(Wave3ModernDockerApiTest)
#include "wave3_modern_docker_api_test.moc"
