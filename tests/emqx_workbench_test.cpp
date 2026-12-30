// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/emqx_workbench_pane.hpp"
#include "quesail/emqx_client.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QLineEdit>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtTest>

#include <atomic>
#include <functional>
#include <future>
#include <memory>

using namespace quesail;
using namespace quesail::ui;

namespace {

struct RecordedRequest {
    QByteArray method;
    QByteArray target;
    QMap<QByteArray, QByteArray> headers; // lowercased keys
};

struct MockResponse {
    int statusCode = 200;
    QByteArray contentType = QByteArrayLiteral("application/json");
    QByteArray body;
};

class LoopbackHttpServer {
public:
    using Handler = std::function<MockResponse(const RecordedRequest &)>;

    explicit LoopbackHttpServer(Handler handler) : handler_(std::move(handler)) {}
    ~LoopbackHttpServer() { stop(); }

    bool start() {
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        thread_.reset(QThread::create([this, &portPromise]() {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            portPromise.set_value(int(server.serverPort()));

            while (!stopFlag_.load()) {
                if (!server.waitForNewConnection(30)) {
                    continue;
                }
                while (QTcpSocket *sock = server.nextPendingConnection()) {
                    handleConnection(sock);
                }
            }
            server.close();
        }));
        thread_->start();
        port_ = portFuture.get();
        return port_ > 0;
    }

    void stop() {
        stopFlag_.store(true);
        if (!thread_ || !thread_->isRunning()) {
            return;
        }
        thread_->wait(3000);
    }

    int port() const { return port_; }

    QVector<RecordedRequest> recorded() const {
        QMutexLocker locker(&mutex_);
        return requests_;
    }

    void clearRecorded() {
        QMutexLocker locker(&mutex_);
        requests_.clear();
    }

private:
    void handleConnection(QTcpSocket *sock) {
        const auto cleanup = qScopeGuard([sock]() {
            sock->disconnectFromHost();
            sock->close();
            delete sock;
        });

        QByteArray buffer;
        QElapsedTimer timer;
        timer.start();
        int headerEnd = -1;
        int contentLength = 0;

        while (timer.elapsed() < 3000) {
            if (sock->bytesAvailable() == 0 && !sock->waitForReadyRead(50)) {
                if (sock->state() != QAbstractSocket::ConnectedState) {
                    break;
                }
                continue;
            }
            buffer.append(sock->readAll());
            if (headerEnd < 0) {
                headerEnd = buffer.indexOf(QByteArrayLiteral("\r\n\r\n"));
                if (headerEnd >= 0) {
                    const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
                    for (int i = 1; i < int(lines.size()); ++i) {
                        const QByteArray line = lines.at(i).trimmed();
                        const int colon = line.indexOf(':');
                        if (colon > 0 &&
                            line.left(colon).trimmed().toLower() == QByteArrayLiteral("content-length")) {
                            contentLength = line.mid(colon + 1).trimmed().toInt();
                        }
                    }
                }
            }
            if (headerEnd >= 0 && int(buffer.size()) >= headerEnd + 4 + contentLength) {
                break;
            }
        }

        MockResponse resp;
        if (headerEnd >= 0) {
            RecordedRequest rec;
            const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
            if (!lines.isEmpty()) {
                const QList<QByteArray> parts = lines.at(0).trimmed().split(' ');
                if (parts.size() >= 2) {
                    rec.method = parts.at(0).trimmed();
                    rec.target = parts.at(1).trimmed();
                }
            }
            for (int i = 1; i < int(lines.size()); ++i) {
                const QByteArray line = lines.at(i).trimmed();
                const int colon = line.indexOf(':');
                if (colon > 0) {
                    rec.headers.insert(line.left(colon).trimmed().toLower(),
                                       line.mid(colon + 1).trimmed());
                }
            }
            {
                QMutexLocker locker(&mutex_);
                requests_.append(rec);
            }
            resp = handler_(rec);
        } else {
            resp.statusCode = 400;
            resp.body = QByteArrayLiteral("{\"message\":\"bad request\"}");
        }

        const QByteArray statusText = resp.statusCode == 204 ? QByteArrayLiteral("No Content")
                                      : resp.statusCode == 200 ? QByteArrayLiteral("OK")
                                      : resp.statusCode == 401 ? QByteArrayLiteral("Unauthorized")
                                      : resp.statusCode == 404 ? QByteArrayLiteral("Not Found")
                                                               : QByteArrayLiteral("Error");
        QByteArray wire;
        wire += QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(resp.statusCode) + ' ' + statusText +
                QByteArrayLiteral("\r\n");
        wire += QByteArrayLiteral("Content-Type: ") + resp.contentType + QByteArrayLiteral("\r\n");
        wire += QByteArrayLiteral("Content-Length: ") + QByteArray::number(int(resp.body.size())) +
                QByteArrayLiteral("\r\n");
        wire += QByteArrayLiteral("Connection: close\r\n\r\n");
        wire += resp.body;
        sock->write(wire);
        sock->waitForBytesWritten(2000);
    }

    Handler handler_;
    std::atomic<bool> stopFlag_{false};
    std::unique_ptr<QThread> thread_;
    int port_ = 0;
    mutable QMutex mutex_;
    QVector<RecordedRequest> requests_;
};

ConnectionProfile makeProfile(int port, const QString &user = {}, const QString &password = {}) {
    ConnectionProfile p;
    p.driver = DatabaseKind::Emqx;
    p.host = QStringLiteral("127.0.0.1");
    p.port = port;
    p.tls = false;
    p.user = user;
    p.password = password;
    return p;
}

template <typename Predicate>
bool waitUntil(Predicate pred, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (pred()) {
            return true;
        }
        QTest::qWait(20);
    }
    return pred();
}

QByteArray emqxStatusTextFixture() {
    return QByteArrayLiteral("Node emqx@127.0.0.1 is started\nemqx 5.8.0 is running");
}

QByteArray emqxNodesFixture() {
    return QByteArrayLiteral(
        "[{\"node\":\"emqx@127.0.0.1\",\"version\":\"5.8.0\",\"node_status\":\"running\","
        "\"role\":\"core\",\"connections\":42,\"uptime\":90061}]");
}

QByteArray emqxClientsFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"clientid\":\"sensor-01\",\"username\":\"iot_user\",\"ip_address\":\"10.0.0.12\","
        "\"connected\":true,\"keepalive\":60,\"proto_ver\":5,\"clean_start\":true,\"node\":\"emqx@127.0.0.1\"},"
        "{\"clientid\":\"edge/dev:02\",\"username\":\"edge_user\",\"ip_address\":\"10.0.0.19\","
        "\"connected\":false,\"keepalive\":30,\"proto_ver\":4,\"clean_start\":false,\"node\":\"emqx@127.0.0.1\"}"
        "],\"meta\":{\"page\":1,\"limit\":100,\"count\":2}}");
}

QByteArray emqxSubscriptionsFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"clientid\":\"sensor-01\",\"topic\":\"sensors/temp/#\",\"qos\":1,\"node\":\"emqx@127.0.0.1\"}"
        "],\"meta\":{\"page\":1,\"limit\":100,\"count\":1}}");
}

QByteArray emqxRulesFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"id\":\"rule_temp\",\"enable\":true,\"sql\":\"SELECT * FROM \\\"sensors/temp/#\\\"\",\"description\":\"Forward temp data\"}"
        "]}");
}

QByteArray emqxConnectorsFixture() {
    return QByteArrayLiteral(
        "[{\"name\":\"kafka-prod\",\"type\":\"kafka_producer\",\"enable\":true,"
        "\"status\":\"connected\",\"description\":\"Main Kafka sink\"}]");
}

} // namespace

class EmqxWorkbenchTest : public QObject {
    Q_OBJECT

private slots:
    void testBuildBaseUrl();
    void testParsersAndRedaction();
    void testMockServerAuthFallbackKickAndRedaction();
    void testPaneSmokeFilterAndThemes();
    void testIconResourceExists();
};

void EmqxWorkbenchTest::testBuildBaseUrl() {
    ConnectionProfile def = makeProfile(0);
    QCOMPARE(buildEmqxBaseUrl(def), QStringLiteral("http://127.0.0.1:18083"));

    ConnectionProfile tls = makeProfile(0);
    tls.tls = true;
    QCOMPARE(buildEmqxBaseUrl(tls), QStringLiteral("https://127.0.0.1:18083"));

    ConnectionProfile explicitUrl;
    explicitUrl.driver = DatabaseKind::Emqx;
    explicitUrl.host = QStringLiteral("https://emqx.example.com:18443/mgmt///");
    QCOMPARE(buildEmqxBaseUrl(explicitUrl), QStringLiteral("https://emqx.example.com:18443/mgmt"));

    ConnectionProfile ipv6;
    ipv6.driver = DatabaseKind::Emqx;
    ipv6.host = QStringLiteral("::1");
    ipv6.port = 18083;
    ipv6.tls = false;
    QCOMPARE(buildEmqxBaseUrl(ipv6), QStringLiteral("http://[::1]:18083"));

    ConnectionProfile emptyHost;
    emptyHost.driver = DatabaseKind::Emqx;
    emptyHost.host.clear();
    QVERIFY(buildEmqxBaseUrl(emptyHost).isEmpty());
}

void EmqxWorkbenchTest::testParsersAndRedaction() {
    const auto statusText = parseEmqxStatusResponse(emqxStatusTextFixture());
    QVERIFY(statusText.ok);
    QCOMPARE(statusText.version, QStringLiteral("5.8.0"));

    const auto statusJson = parseEmqxStatusResponse(
        QByteArrayLiteral("{\"version\":\"5.7.2\",\"node\":\"emqx@node1\",\"node_status\":\"running\"}"));
    QVERIFY(statusJson.ok);
    QCOMPARE(statusJson.version, QStringLiteral("5.7.2"));
    QVERIFY(statusJson.summary.contains(QStringLiteral("emqx@node1")));

    QString err;
    bool trunc = false;

    const auto clients = parseEmqxClientsJson(emqxClientsFixture(), &err, &trunc);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(!trunc);
    QCOMPARE(int(clients.size()), 2);
    QCOMPARE(clients.at(0).clientId, QStringLiteral("sensor-01"));
    QCOMPARE(clients.at(0).username, QStringLiteral("iot_user"));
    QCOMPARE(clients.at(0).ipAddress, QStringLiteral("10.0.0.12"));
    QVERIFY(clients.at(0).connected);
    QCOMPARE(clients.at(0).keepalive, 60);
    QCOMPARE(clients.at(0).protoVer, 5);
    QVERIFY(clients.at(0).cleanStart);
    QCOMPARE(clients.at(0).node, QStringLiteral("emqx@127.0.0.1"));
    QVERIFY(!clients.at(1).connected);

    const auto subs = parseEmqxSubscriptionsJson(emqxSubscriptionsFixture(), &err, &trunc);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(subs.size()), 1);
    QCOMPARE(subs.at(0).topic, QStringLiteral("sensors/temp/#"));
    QCOMPARE(subs.at(0).qos, 1);

    const auto rules = parseEmqxRulesJson(emqxRulesFixture(), &err, &trunc);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(rules.size()), 1);
    QCOMPARE(rules.at(0).id, QStringLiteral("rule_temp"));
    QVERIFY(rules.at(0).enable);
    QCOMPARE(rules.at(0).description, QStringLiteral("Forward temp data"));

    const auto connectors = parseEmqxBridgesJson(emqxConnectorsFixture(), true, &err, &trunc);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(connectors.size()), 1);
    QCOMPARE(connectors.at(0).name, QStringLiteral("kafka-prod"));
    QCOMPARE(connectors.at(0).resourceType, QStringLiteral("connector"));

    const auto nodes = parseEmqxNodesJson(emqxNodesFixture(), &err, &trunc);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(nodes.size()), 1);
    QCOMPARE(nodes.at(0).node, QStringLiteral("emqx@127.0.0.1"));
    QCOMPARE(nodes.at(0).connections, qint64(42));
    QVERIFY(!nodes.at(0).uptime.isEmpty());

    const QString pretty = formatEmqxPrettyJson(QStringLiteral("{\"a\":1,\"b\":2}"));
    QVERIFY(pretty.contains(QLatin1Char('\n')));
    QCOMPARE(formatEmqxPrettyJson(QStringLiteral("plain text")), QStringLiteral("plain text"));

    const QString b64 = QString::fromLatin1(QByteArrayLiteral("api_key:s3cr3t/pw").toBase64());
    const QString leaked = QStringLiteral("err raw=s3cr3t/pw combo=api_key:s3cr3t/pw b64=") + b64 +
                           QStringLiteral(" enc=s3cr3t%2Fpw");
    const QString redacted = redactEmqxSecret(leaked, QStringLiteral("api_key"), QStringLiteral("s3cr3t/pw"));
    QVERIFY(!redacted.contains(QStringLiteral("s3cr3t/pw")));
    QVERIFY(!redacted.contains(b64));
    QVERIFY(!redacted.contains(QStringLiteral("s3cr3t%2Fpw")));
}

void EmqxWorkbenchTest::testMockServerAuthFallbackKickAndRedaction() {
    const QByteArray expectedBasic =
        QByteArrayLiteral("Basic ") + QByteArrayLiteral("myKey:mySecret+1").toBase64();
    const QByteArray expectedBearer = QByteArrayLiteral("Bearer my-bearer-token");

    LoopbackHttpServer server([&expectedBasic, &expectedBearer](const RecordedRequest &req) {
        MockResponse r;
        const QByteArray auth = req.headers.value(QByteArrayLiteral("authorization"));
        if (auth != expectedBasic && auth != expectedBearer) {
            const QByteArray b64Echo =
                auth.startsWith(QByteArrayLiteral("Basic ")) ? auth.mid(6) : QByteArray{};
            r.statusCode = 401;
            r.body = QByteArrayLiteral("{\"message\":\"bad credentials mySecret+1 ") +
                     b64Echo + QByteArrayLiteral("\"}");
            return r;
        }
        if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/api/v5/status")) {
            r.contentType = QByteArrayLiteral("text/plain");
            r.body = emqxStatusTextFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/api/v5/nodes")) {
            r.body = emqxNodesFixture();
        } else if (req.method == QByteArrayLiteral("GET") &&
                   req.target == QByteArrayLiteral("/api/v5/clients?limit=100")) {
            r.body = emqxClientsFixture();
        } else if (req.method == QByteArrayLiteral("GET") &&
                   req.target == QByteArrayLiteral("/api/v5/subscriptions?limit=100")) {
            r.body = emqxSubscriptionsFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/api/v5/rules")) {
            r.body = emqxRulesFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/api/v5/bridges")) {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{\"message\":\"not found\"}");
        } else if (req.method == QByteArrayLiteral("GET") &&
                   req.target == QByteArrayLiteral("/api/v5/connectors")) {
            r.body = emqxConnectorsFixture();
        } else if (req.method == QByteArrayLiteral("DELETE") &&
                   req.target == QByteArrayLiteral("/api/v5/clients/edge%2Fdev%3A02")) {
            r.statusCode = 204;
            r.body.clear();
        } else {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{\"message\":\"unknown path\"}");
        }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    // Basic Auth mode
    const ConnectionProfile basicProfile =
        makeProfile(server.port(), QStringLiteral("myKey"), QStringLiteral("mySecret+1"));
    const auto testRes = testEmqxConnection(basicProfile);
    QVERIFY2(testRes.ok, qPrintable(testRes.error));
    QCOMPARE(testRes.version, QStringLiteral("5.8.0"));
    QCOMPARE(testRes.nodeCount, 1);

    QString err;
    const auto snap = fetchEmqxSnapshot(basicProfile, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(snap.usedConnectorsFallback);
    QCOMPARE(int(snap.clients.size()), 2);
    QCOMPARE(int(snap.subscriptions.size()), 1);
    QCOMPARE(int(snap.rules.size()), 1);
    QCOMPARE(int(snap.bridges.size()), 1);
    QCOMPARE(int(snap.nodes.size()), 1);
    QCOMPARE(snap.bridges.at(0).resourceType, QStringLiteral("connector"));

    // Kick client with percent-encoded ID
    const auto kickRes = kickEmqxClient(basicProfile, QStringLiteral("edge/dev:02"));
    QVERIFY2(kickRes.ok, qPrintable(kickRes.error));
    QCOMPARE(kickRes.statusCode, 204);

    // Read-only guard
    ConnectionProfile roProfile = basicProfile;
    roProfile.readOnly = true;
    const auto roKick = kickEmqxClient(roProfile, QStringLiteral("sensor-01"));
    QVERIFY(!roKick.ok);

    // Bearer Auth mode (empty user)
    const ConnectionProfile bearerProfile =
        makeProfile(server.port(), {}, QStringLiteral("my-bearer-token"));
    const auto bearerTest = testEmqxConnection(bearerProfile);
    QVERIFY2(bearerTest.ok, qPrintable(bearerTest.error));

    // Secret redaction on 401 error
    const ConnectionProfile badSecretProfile =
        makeProfile(server.port(), QStringLiteral("wrongUser"), QStringLiteral("mySecret+1"));
    const auto failRes = testEmqxConnection(badSecretProfile);
    QVERIFY(!failRes.ok);
    QCOMPARE(failRes.statusCode, 401);
    QVERIFY(!failRes.error.contains(QStringLiteral("mySecret+1")));
    QVERIFY(!failRes.error.contains(QString::fromLatin1(QByteArrayLiteral("wrongUser:mySecret+1").toBase64())));
}

void EmqxWorkbenchTest::testPaneSmokeFilterAndThemes() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse r;
        if (req.target == QByteArrayLiteral("/api/v5/clients?limit=100")) r.body = emqxClientsFixture();
        else if (req.target == QByteArrayLiteral("/api/v5/subscriptions?limit=100")) r.body = emqxSubscriptionsFixture();
        else if (req.target == QByteArrayLiteral("/api/v5/rules")) r.body = emqxRulesFixture();
        else if (req.target == QByteArrayLiteral("/api/v5/bridges")) {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{}");
        } else if (req.target == QByteArrayLiteral("/api/v5/connectors")) r.body = emqxConnectorsFixture();
        else if (req.target == QByteArrayLiteral("/api/v5/nodes")) r.body = emqxNodesFixture();
        else { r.statusCode = 404; r.body = QByteArrayLiteral("{}"); }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const ConnectionProfile profile =
        makeProfile(server.port(), QStringLiteral("key"), QStringLiteral("secret"));
    EmqxWorkbenchPane pane(profile);
    pane.resize(960, 640);
    pane.show();

    QVERIFY(pane.findChild<QTabWidget *>(QStringLiteral("emqxTabs")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("emqxClientsTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("emqxSubsTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("emqxRulesTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("emqxBridgesTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("emqxNodesTable")) != nullptr);
    QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("emqxDetailEdit")) != nullptr);
    QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("emqxFilterInput")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("emqxKickBtn")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("emqxRefreshBtn")) != nullptr);

    pane.refreshAll();
    QVERIFY(waitUntil([&pane]() { return pane.clientsTable()->rowCount() == 2; }));
    QCOMPARE(pane.subsTable()->rowCount(), 1);
    QCOMPARE(pane.rulesTable()->rowCount(), 1);
    QCOMPARE(pane.bridgesTable()->rowCount(), 1);
    QCOMPARE(pane.nodesTable()->rowCount(), 1);
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("sensor-01")));
    QVERIFY(pane.kickButton()->isEnabled());

    pane.filterInput()->setText(QStringLiteral("edge"));
    QCOMPARE(pane.clientsTable()->rowCount(), 1);
    QCOMPARE(pane.clientsTable()->item(0, 0)->text(), QStringLiteral("edge/dev:02"));

    pane.filterInput()->clear();
    QCOMPARE(pane.clientsTable()->rowCount(), 2);

    pane.tabs()->setCurrentIndex(2); // Rules
    QVERIFY(!pane.kickButton()->isEnabled());
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("rule_temp")));

    // Read-only pane disables kick button even on clients tab
    ConnectionProfile roProfile = profile;
    roProfile.readOnly = true;
    EmqxWorkbenchPane roPane(roProfile);
    roPane.refreshAll();
    QVERIFY(waitUntil([&roPane]() { return roPane.clientsTable()->rowCount() == 2; }));
    QVERIFY(!roPane.kickButton()->isEnabled());

    const QString prevTheme = quesail::currentThemeId();
    const QStringList themes = {
        QStringLiteral("light"),
        QStringLiteral("dark"),
        QStringLiteral("light-yellow"),
        QStringLiteral("light-green")
    };
    for (int i = 0; i < int(themes.size()); ++i) {
        quesail::setCurrentThemeId(themes.at(i));
        QCoreApplication::processEvents();
    }
    quesail::setCurrentThemeId(prevTheme);
}

void EmqxWorkbenchTest::testIconResourceExists() {
    QVERIFY(QFile::exists(QStringLiteral(":/database-icons/emqx.png")));
}

QTEST_MAIN(EmqxWorkbenchTest)
#include "emqx_workbench_test.moc"
