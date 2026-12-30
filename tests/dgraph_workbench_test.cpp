// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/dgraph_workbench_pane.hpp"
#include "quesail/dgraph_client.hpp"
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
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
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
                if (int(parts.size()) >= 2) {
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
            rec.body = buffer.mid(headerEnd + 4, contentLength);
            {
                QMutexLocker locker(&mutex_);
                requests_.append(rec);
            }
            resp = handler_(rec);
        } else {
            resp.statusCode = 400;
            resp.body = QByteArrayLiteral("{\"message\":\"bad request\"}");
        }

        const QByteArray statusText = resp.statusCode == 200 ? QByteArrayLiteral("OK")
                                      : resp.statusCode == 401 ? QByteArrayLiteral("Unauthorized")
                                      : resp.statusCode == 404 ? QByteArrayLiteral("Not Found")
                                                               : QByteArrayLiteral("Error");
        QByteArray wire;
        wire += QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(resp.statusCode) + ' ' +
                statusText + QByteArrayLiteral("\r\n");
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

ConnectionProfile makeProfile(int port, const QString &token = {}) {
    ConnectionProfile p;
    p.driver = DatabaseKind::Dgraph;
    p.host = QStringLiteral("127.0.0.1");
    p.port = port;
    p.tls = false;
    p.password = token;
    return p;
}

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        if (predicate()) {
            return true;
        }
        QTest::qWait(15);
    }
    return predicate();
}

QByteArray healthFixture() {
    return QByteArrayLiteral(
        "[{\"instance\":\"alpha\",\"address\":\"alpha1:7080\",\"status\":\"healthy\","
        "\"version\":\"v24.0.2\",\"uptime\":1234,\"group\":\"1\"}]");
}

QByteArray stateFixture() {
    return QByteArrayLiteral(
        "{\"zeros\":{\"1\":{\"id\":\"1\",\"groupId\":\"0\",\"addr\":\"zero1:5080\",\"leader\":true,\"healthy\":true}},"
        "\"groups\":{\"1\":{\"members\":{\"1\":{\"id\":\"1\",\"groupId\":\"1\",\"addr\":\"alpha1:7080\",\"leader\":true}},"
        "\"tablets\":{\"name\":{\"groupId\":\"1\",\"predicate\":\"name\",\"onDiskBytes\":2048,\"uncompressedBytes\":4096}}}}}");
}

QByteArray schemaFixture() {
    return QByteArrayLiteral(
        "{\"data\":{\"schema\":["
        "{\"predicate\":\"name\",\"type\":\"string\",\"index\":true,\"tokenizer\":[\"term\",\"fulltext\"],\"upsert\":true},"
        "{\"predicate\":\"age\",\"type\":\"int\",\"index\":true,\"tokenizer\":[\"int\"],\"count\":true},"
        "{\"predicate\":\"friends\",\"type\":\"uid\",\"list\":true,\"reverse\":true}"
        "]}}");
}

QByteArray queryFixture() {
    return QByteArrayLiteral(
        "{\"data\":{\"people\":["
        "{\"uid\":\"0x1\",\"name\":\"Alice\",\"age\":30,\"tags\":[\"dev\",\"graph\"]},"
        "{\"uid\":\"0x2\",\"name\":\"Bob\",\"age\":28,\"meta\":{\"team\":\"core\"}}"
        "]}}");
}

} // namespace

class DgraphWorkbenchTest : public QObject {
    Q_OBJECT

private slots:
    void testBuildBaseUrl();
    void testRedactSecrets();
    void testParseHealthJson();
    void testParseStateJson();
    void testParseSchemaJson();
    void testParseQueryJson();
    void testLoopbackEndpointsAndAuth();
    void testPaneSmokeAndThemeCycle();
    void testDgraphIconResource();
};

void DgraphWorkbenchTest::testBuildBaseUrl() {
    ConnectionProfile p;
    p.driver = DatabaseKind::Dgraph;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 0;
    p.tls = false;
    QCOMPARE(buildDgraphBaseUrl(p), QStringLiteral("http://127.0.0.1:8080"));

    p.host = QStringLiteral("https://dgraph.example.com:8443/prefix///");
    QCOMPARE(buildDgraphBaseUrl(p), QStringLiteral("https://dgraph.example.com:8443/prefix"));

    p.host = QStringLiteral("::1");
    p.port = 9080;
    p.tls = true;
    QCOMPARE(buildDgraphBaseUrl(p), QStringLiteral("https://[::1]:9080"));

    p.host = QStringLiteral("  ");
    QCOMPARE(buildDgraphBaseUrl(p), QString());
}

void DgraphWorkbenchTest::testRedactSecrets() {
    ConnectionProfile p;
    p.driver = DatabaseKind::Dgraph;
    p.password = QStringLiteral("tok/secret=42");

    const QString raw = QStringLiteral("auth failed for tok/secret=42 (enc=tok%2Fsecret%3D42)");
    const QString redacted = redactDgraphSecrets(raw, p);
    QVERIFY(!redacted.contains(p.password));
    QVERIFY(!redacted.contains(QStringLiteral("tok%2Fsecret%3D42")));
    QVERIFY(redacted.contains(QStringLiteral("[REDACTED]")));
}

void DgraphWorkbenchTest::testParseHealthJson() {
    const DgraphHealthResult res = parseDgraphHealthJson(healthFixture());
    QVERIFY2(res.ok, qPrintable(res.error));
    QCOMPARE(res.status, QStringLiteral("healthy"));
    QCOMPARE(res.version, QStringLiteral("v24.0.2"));
    QCOMPARE(res.instance, QStringLiteral("alpha"));
    QCOMPARE(res.uptimeSeconds, qint64(1234));
    QCOMPARE(res.groups, QStringList{QStringLiteral("1")});

    const DgraphHealthResult objRes = parseDgraphHealthJson(
        QByteArrayLiteral("{\"status\":\"ok\",\"version\":\"v24.0.0\",\"group\":\"2\"}"));
    QVERIFY(objRes.ok);
    QCOMPARE(objRes.status, QStringLiteral("ok"));
    QCOMPARE(objRes.groups, QStringList{QStringLiteral("2")});

    const DgraphHealthResult bad = parseDgraphHealthJson(QByteArrayLiteral("not-json"));
    QVERIFY(!bad.ok);
    QVERIFY(!bad.error.isEmpty());
}

void DgraphWorkbenchTest::testParseStateJson() {
    const DgraphStateResult state = parseDgraphStateJson(stateFixture());
    QVERIFY2(state.ok, qPrintable(state.error));
    QCOMPARE(state.zeroCount, 1);
    QCOMPARE(state.alphaCount, 1);
    QCOMPARE(state.groupCount, 1);
    QCOMPARE(state.tabletCount, 1);
    QCOMPARE(int(state.entries.size()), 3);
    QCOMPARE(state.entries.at(0).role, QStringLiteral("zero"));
    QVERIFY(state.entries.at(0).detail.contains(QStringLiteral("leader")));
    QCOMPARE(state.entries.at(2).role, QStringLiteral("tablet"));
    QCOMPARE(state.entries.at(2).id, QStringLiteral("name"));
}

void DgraphWorkbenchTest::testParseSchemaJson() {
    QString err;
    bool truncated = false;
    const QVector<DgraphSchemaPredicate> preds = parseDgraphSchemaJson(schemaFixture(), &err, &truncated);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(!truncated);
    QCOMPARE(int(preds.size()), 3);
    // Sorted by predicate name: age, friends, name
    QCOMPARE(preds.at(0).predicate, QStringLiteral("age"));
    QCOMPARE(preds.at(0).type, QStringLiteral("int"));
    QVERIFY(preds.at(0).index);
    QVERIFY(preds.at(0).count);
    QCOMPARE(preds.at(1).predicate, QStringLiteral("friends"));
    QVERIFY(preds.at(1).list);
    QVERIFY(preds.at(1).reverse);
    QCOMPARE(preds.at(2).predicate, QStringLiteral("name"));
    QVERIFY(preds.at(2).upsert);
    QCOMPARE(preds.at(2).tokenizer, (QStringList{QStringLiteral("term"), QStringLiteral("fulltext")}));

    QString apiErr;
    const QVector<DgraphSchemaPredicate> errPreds = parseDgraphSchemaJson(
        QByteArrayLiteral("{\"errors\":[{\"message\":\"schema denied\"}]}"), &apiErr);
    QVERIFY(errPreds.isEmpty());
    QVERIFY(apiErr.contains(QStringLiteral("schema denied")));
}

void DgraphWorkbenchTest::testParseQueryJson() {
    const DgraphQueryResult qr = parseDgraphQueryJson(queryFixture());
    QVERIFY2(qr.ok, qPrintable(qr.error));
    QCOMPARE(qr.columns, (QStringList{QStringLiteral("uid"), QStringLiteral("age"),
                                      QStringLiteral("meta"), QStringLiteral("name"),
                                      QStringLiteral("tags")}));
    QCOMPARE(int(qr.rows.size()), 2);
    QCOMPARE(qr.rows.at(0).at(0), QStringLiteral("0x1"));
    QCOMPARE(qr.rows.at(0).at(1), QStringLiteral("30"));
    QCOMPARE(qr.rows.at(0).at(3), QStringLiteral("Alice"));
    QVERIFY(qr.rows.at(0).at(4).contains(QStringLiteral("dev")));
    QVERIFY(qr.rows.at(1).at(2).contains(QStringLiteral("core")));
    QVERIFY(qr.rawJson.contains(QStringLiteral("\n")));

    const DgraphQueryResult errRes = parseDgraphQueryJson(
        QByteArrayLiteral("{\"errors\":[{\"message\":\"syntax error\"}]}"));
    QVERIFY(!errRes.ok);
    QVERIFY(errRes.error.contains(QStringLiteral("syntax error")));
}

void DgraphWorkbenchTest::testLoopbackEndpointsAndAuth() {
    const QString secret = QStringLiteral("dgraph-secret-token-99");
    LoopbackHttpServer server([secret](const RecordedRequest &req) {
        MockResponse resp;
        if (req.headers.value(QByteArrayLiteral("x-dgraph-authtoken")) != secret.toUtf8() ||
            req.headers.value(QByteArrayLiteral("authorization")) !=
                (QByteArrayLiteral("Bearer ") + secret.toUtf8())) {
            resp.statusCode = 401;
            resp.body = QByteArrayLiteral("{\"errors\":[{\"message\":\"invalid token ") +
                        req.headers.value(QByteArrayLiteral("x-dgraph-authtoken")) +
                        QByteArrayLiteral("\"}]}");
            return resp;
        }
        if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/health")) {
            resp.body = healthFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/state")) {
            resp.body = stateFixture();
        } else if (req.method == QByteArrayLiteral("POST") && req.target == QByteArrayLiteral("/query")) {
            if (req.body.trimmed() == QByteArrayLiteral("schema {}")) {
                resp.body = schemaFixture();
            } else {
                resp.body = queryFixture();
            }
        } else {
            resp.statusCode = 404;
            resp.body = QByteArrayLiteral("{\"message\":\"not found\"}");
        }
        return resp;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const ConnectionProfile profile = makeProfile(server.port(), secret);
    const DgraphHealthResult health = testDgraphConnection(profile);
    QVERIFY2(health.ok, qPrintable(health.error));
    QCOMPARE(health.version, QStringLiteral("v24.0.2"));

    const DgraphStateResult state = fetchDgraphState(profile);
    QVERIFY2(state.ok, qPrintable(state.error));
    QCOMPARE(int(state.entries.size()), 3);

    QString schemaErr;
    const QVector<DgraphSchemaPredicate> preds = fetchDgraphSchema(profile, &schemaErr);
    QVERIFY2(schemaErr.isEmpty(), qPrintable(schemaErr));
    QCOMPARE(int(preds.size()), 3);

    const DgraphQueryResult qr = executeDgraphQuery(profile, QStringLiteral("{ people(func: has(name)) { uid name } }"));
    QVERIFY2(qr.ok, qPrintable(qr.error));
    QCOMPARE(int(qr.rows.size()), 2);

    const QVector<RecordedRequest> reqs = server.recorded();
    bool sawDqlContentType = false;
    for (int i = 0; i < int(reqs.size()); ++i) {
        if (reqs.at(i).target == QByteArrayLiteral("/query") &&
            reqs.at(i).headers.value(QByteArrayLiteral("content-type")) ==
                QByteArrayLiteral("application/dql")) {
            sawDqlContentType = true;
        }
    }
    QVERIFY(sawDqlContentType);

    // Wrong token should fail and redact the secret echoed by the server.
    const QString wrongSecret = QStringLiteral("wrong-dgraph-secret-77");
    const ConnectionProfile badProfile = makeProfile(server.port(), wrongSecret);
    const DgraphHealthResult failHealth = testDgraphConnection(badProfile);
    QVERIFY(!failHealth.ok);
    QCOMPARE(failHealth.statusCode, 401);
    QVERIFY(!failHealth.error.contains(wrongSecret));
    QVERIFY(failHealth.error.contains(QStringLiteral("[REDACTED]")));
}

void DgraphWorkbenchTest::testPaneSmokeAndThemeCycle() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse resp;
        if (req.target == QByteArrayLiteral("/state")) {
            resp.body = stateFixture();
        } else if (req.target == QByteArrayLiteral("/query")) {
            if (req.body.trimmed() == QByteArrayLiteral("schema {}")) {
                resp.body = schemaFixture();
            } else {
                resp.body = queryFixture();
            }
        } else {
            resp.statusCode = 404;
            resp.body = QByteArrayLiteral("{}");
        }
        return resp;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const ConnectionProfile profile = makeProfile(server.port(), QStringLiteral("demo-token"));
    DgraphWorkbenchPane pane(profile);
    pane.resize(960, 640);
    pane.show();

    QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("dgraphDqlEdit")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("dgraphResultTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("dgraphSchemaTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("dgraphClusterTable")) != nullptr);
    QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("dgraphJsonEdit")) != nullptr);
    QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("dgraphSchemaFilterInput")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("dgraphExecuteBtn")) != nullptr);

    pane.refreshAll();
    QVERIFY(waitUntil([&pane]() {
        return pane.schemaTable()->rowCount() == 3 && pane.clusterTable()->rowCount() == 3;
    }));

    pane.schemaFilterInput()->setText(QStringLiteral("fulltext"));
    QCOMPARE(pane.schemaTable()->rowCount(), 1);
    QCOMPARE(pane.schemaTable()->item(0, 0)->text(), QStringLiteral("name"));
    pane.schemaFilterInput()->clear();
    QCOMPARE(pane.schemaTable()->rowCount(), 3);

    pane.executeButton()->click();
    QVERIFY(waitUntil([&pane]() { return pane.resultTable()->rowCount() == 2; }));
    QVERIFY(pane.jsonEdit()->toPlainText().contains(QStringLiteral("Alice")));

    const QString prevTheme = quesail::currentThemeId();
    const QStringList themes = QStringList{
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

void DgraphWorkbenchTest::testDgraphIconResource() {
    QVERIFY(QFile::exists(QStringLiteral(":/database-icons/dgraph.png")));
}

QTEST_MAIN(DgraphWorkbenchTest)
#include "dgraph_workbench_test.moc"
