// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/api_gateway_workbench_pane.hpp"
#include "../apps/desktop/components.hpp"
#include "quesail/api_gateway_client.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QLabel>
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
        wire += QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(resp.statusCode) + ' ' + statusText + QByteArrayLiteral("\r\n");
        wire += QByteArrayLiteral("Content-Type: ") + resp.contentType + QByteArrayLiteral("\r\n");
        wire += QByteArrayLiteral("Content-Length: ") + QByteArray::number(int(resp.body.size())) + QByteArrayLiteral("\r\n");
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

ConnectionProfile makeProfile(DatabaseKind driver, int port, const QString &user = {},
                              const QString &password = {}) {
    ConnectionProfile p;
    p.driver = driver;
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

QByteArray apisixRoutesFixture() {
    return QByteArrayLiteral(
        "{\"total\":2,\"list\":["
        "{\"key\":\"/apisix/routes/101\",\"value\":{\"id\":\"101\",\"name\":\"orders-api\","
        "\"uris\":[\"/api/orders\",\"/api/v1/orders\"],\"methods\":[\"GET\",\"POST\"],"
        "\"hosts\":[\"shop.example.com\"],\"service_id\":\"svc-1\",\"upstream_id\":\"up-1\",\"status\":1}},"
        "{\"key\":\"/apisix/routes/102\",\"value\":{\"uri\":\"/health\",\"methods\":[\"GET\"],\"status\":0}}"
        "]}");
}

QByteArray apisixServicesFixture() {
    return QByteArrayLiteral(
        "{\"total\":1,\"list\":["
        "{\"key\":\"/apisix/services/svc-1\",\"value\":{\"id\":\"svc-1\",\"name\":\"order-svc\","
        "\"hosts\":[\"shop.example.com\"],\"upstream_id\":\"up-1\","
        "\"upstream\":{\"scheme\":\"https\",\"nodes\":{\"10.0.0.1:8443\":2}}}}"
        "]}");
}

QByteArray apisixUpstreamsFixture() {
    return QByteArrayLiteral(
        "{\"total\":2,\"list\":["
        "{\"key\":\"/apisix/upstreams/up-1\",\"value\":{\"id\":\"up-1\",\"name\":\"order-pool\","
        "\"type\":\"roundrobin\",\"scheme\":\"http\",\"nodes\":{\"127.0.0.1:8080\":1,\"127.0.0.1:8081\":3}}},"
        "{\"key\":\"/apisix/upstreams/up-2\",\"value\":{\"id\":\"up-2\",\"name\":\"pay-pool\","
        "\"type\":\"chash\",\"scheme\":\"https\",\"nodes\":[{\"host\":\"10.0.0.9\",\"port\":9443,\"weight\":5}]}}"
        "]}");
}

QByteArray apisixPluginsFixture() {
    return QByteArrayLiteral("[\"limit-req\",\"key-auth\",\"prometheus\"]");
}

QByteArray apisixConsumersFixture() {
    return QByteArrayLiteral(
        "{\"total\":1,\"list\":["
        "{\"key\":\"/apisix/consumers/alice\",\"value\":{\"username\":\"alice\",\"desc\":\"VIP client\","
        "\"labels\":{\"tier\":\"gold\",\"env\":\"prod\"},\"plugins\":{\"key-auth\":{\"key\":\"masked\"}}}}"
        "]}");
}

QByteArray kongStatusFixture() {
    return QByteArrayLiteral(
        "{\"version\":\"3.6.1\",\"database\":{\"reachable\":true},"
        "\"server\":{\"connections_active\":12,\"total_requests\":4500}}");
}

QByteArray kongRoutesFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"id\":\"r-1\",\"name\":\"users-route\",\"paths\":[\"/users\"],\"methods\":[\"GET\"],"
        "\"hosts\":[\"api.example.com\"],\"service\":{\"id\":\"s-1\"}}"
        "],\"next\":null}");
}

QByteArray kongServicesFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"id\":\"s-1\",\"name\":\"users-svc\",\"host\":\"users.internal\","
        "\"protocol\":\"http\",\"port\":8000,\"enabled\":true}"
        "],\"next\":null}");
}

QByteArray kongUpstreamsFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"id\":\"u-1\",\"name\":\"users-upstream\",\"algorithm\":\"least-connections\","
        "\"slots\":10000,\"host_header\":\"users.internal\"}"
        "],\"next\":null}");
}

QByteArray kongPluginsFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"id\":\"p-1\",\"name\":\"rate-limiting\",\"enabled\":true,\"route\":{\"id\":\"r-1\"}},"
        "{\"id\":\"p-2\",\"name\":\"cors\",\"enabled\":false}"
        "],\"next\":null}");
}

QByteArray kongConsumersFixture() {
    return QByteArrayLiteral(
        "{\"data\":["
        "{\"id\":\"c-1\",\"username\":\"bob\",\"custom_id\":\"cust-9\",\"tags\":[\"mobile\",\"beta\"]}"
        "],\"next\":null}");
}

} // namespace

class ApiGatewayWorkbenchTest : public QObject {
    Q_OBJECT

private slots:
    void testBuildBaseUrl();
    void testApisixParsers();
    void testKongParsers();
    void testPrettyJsonFormatter();
    void testApisixMockServer();
    void testKongMockServerAuthModes();
    void testPaneSmokeAndFilter();
};

void ApiGatewayWorkbenchTest::testBuildBaseUrl() {
    ConnectionProfile apisix = makeProfile(DatabaseKind::Apisix, 0);
    QCOMPARE(buildApiGatewayBaseUrl(apisix), QStringLiteral("http://127.0.0.1:9180"));

    ConnectionProfile kong = makeProfile(DatabaseKind::Kong, 0);
    kong.tls = true;
    QCOMPARE(buildApiGatewayBaseUrl(kong), QStringLiteral("https://127.0.0.1:8001"));

    ConnectionProfile explicitUrl;
    explicitUrl.driver = DatabaseKind::Apisix;
    explicitUrl.host = QStringLiteral("https://gw.example.com:9443/admin///");
    QCOMPARE(buildApiGatewayBaseUrl(explicitUrl), QStringLiteral("https://gw.example.com:9443/admin"));

    ConnectionProfile ipv6;
    ipv6.driver = DatabaseKind::Kong;
    ipv6.host = QStringLiteral("::1");
    ipv6.port = 8001;
    ipv6.tls = false;
    QCOMPARE(buildApiGatewayBaseUrl(ipv6), QStringLiteral("http://[::1]:8001"));

    ConnectionProfile emptyHost;
    emptyHost.driver = DatabaseKind::Apisix;
    emptyHost.host.clear();
    QVERIFY(buildApiGatewayBaseUrl(emptyHost).isEmpty());
}

void ApiGatewayWorkbenchTest::testApisixParsers() {
    QString err;
    bool trunc = false;

    const auto routes = parseApisixRoutesJson(apisixRoutesFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QVERIFY(!trunc);
    QCOMPARE(int(routes.size()), 2);
    QCOMPARE(routes.at(0).id, QStringLiteral("101"));
    QCOMPARE(routes.at(0).name, QStringLiteral("orders-api"));
    QCOMPARE(routes.at(0).uri, QStringLiteral("/api/orders, /api/v1/orders"));
    QCOMPARE(routes.at(0).methods, QStringLiteral("GET, POST"));
    QCOMPARE(routes.at(0).serviceId, QStringLiteral("svc-1"));
    QCOMPARE(routes.at(0).status, QStringLiteral("enabled"));
    QCOMPARE(routes.at(1).id, QStringLiteral("102"));
    QCOMPARE(routes.at(1).status, QStringLiteral("disabled"));

    const auto services = parseApisixServicesJson(apisixServicesFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(services.size()), 1);
    QCOMPARE(services.at(0).protocol, QStringLiteral("https"));
    QCOMPARE(services.at(0).upstreamId, QStringLiteral("up-1"));

    const auto upstreams = parseApisixUpstreamsJson(apisixUpstreamsFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(upstreams.size()), 2);
    QVERIFY(upstreams.at(0).nodes.contains(QStringLiteral("127.0.0.1:8080 (w=1)")));
    QVERIFY(upstreams.at(1).nodes.contains(QStringLiteral("10.0.0.9:9443 (w=5)")));

    const auto plugins = parseApisixPluginsJson(apisixPluginsFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(plugins.size()), 3);
    QCOMPARE(plugins.at(0).name, QStringLiteral("limit-req"));
    QCOMPARE(plugins.at(0).status, QStringLiteral("available"));

    const auto consumers = parseApisixConsumersJson(apisixConsumersFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(consumers.size()), 1);
    QCOMPARE(consumers.at(0).username, QStringLiteral("alice"));
    QCOMPARE(consumers.at(0).customId, QStringLiteral("VIP client"));
    QCOMPARE(consumers.at(0).pluginsSummary, QStringLiteral("key-auth"));

    // v2 shape check
    const QByteArray v2 = QByteArrayLiteral(
        "{\"node\":{\"nodes\":[{\"key\":\"/apisix/routes/9\",\"value\":{\"id\":\"9\",\"uri\":\"/v2\"}}]}}");
    const auto v2Routes = parseApisixRoutesJson(v2, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(v2Routes.size()), 1);
    QCOMPARE(v2Routes.at(0).uri, QStringLiteral("/v2"));

    // error_msg & malformed JSON
    const auto errRoutes = parseApisixRoutesJson(QByteArrayLiteral("{\"error_msg\":\"invalid api key\"}"), &err);
    QVERIFY(errRoutes.isEmpty());
    QVERIFY(err.contains(QStringLiteral("invalid api key")));

    err.clear();
    const auto badRoutes = parseApisixRoutesJson(QByteArrayLiteral("{broken"), &err);
    QVERIFY(badRoutes.isEmpty());
    QVERIFY(!err.isEmpty());
}

void ApiGatewayWorkbenchTest::testKongParsers() {
    QString err;
    const auto status = parseKongStatusJson(kongStatusFixture());
    QVERIFY(status.ok);
    QCOMPARE(status.version, QStringLiteral("3.6.1"));
    QVERIFY(!status.summary.isEmpty());

    const auto routes = parseKongRoutesJson(kongRoutesFixture(), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(routes.size()), 1);
    QCOMPARE(routes.at(0).id, QStringLiteral("r-1"));
    QCOMPARE(routes.at(0).serviceId, QStringLiteral("s-1"));
    QCOMPARE(routes.at(0).uri, QStringLiteral("/users"));

    const auto services = parseKongServicesJson(kongServicesFixture(), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(services.size()), 1);
    QCOMPARE(services.at(0).host, QStringLiteral("users.internal"));
    QCOMPARE(services.at(0).port, QStringLiteral("8000"));

    const auto upstreams = parseKongUpstreamsJson(kongUpstreamsFixture(), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(upstreams.size()), 1);
    QCOMPARE(upstreams.at(0).type, QStringLiteral("least-connections"));
    QCOMPARE(upstreams.at(0).nodes, QStringLiteral("slots=10000"));

    const auto plugins = parseKongPluginsJson(kongPluginsFixture(), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(plugins.size()), 2);
    QCOMPARE(plugins.at(0).scope, QStringLiteral("route"));
    QCOMPARE(plugins.at(0).status, QStringLiteral("enabled"));
    QCOMPARE(plugins.at(1).scope, QStringLiteral("global"));
    QCOMPARE(plugins.at(1).status, QStringLiteral("disabled"));

    const auto consumers = parseKongConsumersJson(kongConsumersFixture(), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(consumers.size()), 1);
    QCOMPARE(consumers.at(0).username, QStringLiteral("bob"));
    QCOMPARE(consumers.at(0).customId, QStringLiteral("cust-9"));
    QCOMPARE(consumers.at(0).tags, QStringLiteral("mobile, beta"));

    const auto missingData = parseKongRoutesJson(QByteArrayLiteral("{\"unexpected\":true}"), &err);
    QVERIFY(missingData.isEmpty());
    QVERIFY(!err.isEmpty());
}

void ApiGatewayWorkbenchTest::testPrettyJsonFormatter() {
    const QString pretty = formatApiGatewayPrettyJson(QStringLiteral("{\"a\":1,\"b\":[2,3]}"));
    QVERIFY(pretty.contains(QLatin1Char('\n')));
    QVERIFY(pretty.contains(QStringLiteral("\"a\": 1")));
    QCOMPARE(formatApiGatewayPrettyJson(QStringLiteral("not-json")), QStringLiteral("not-json"));
}

void ApiGatewayWorkbenchTest::testApisixMockServer() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse r;
        if (req.headers.value(QByteArrayLiteral("x-api-key")) != QByteArrayLiteral("test-apisix-key")) {
            r.statusCode = 401;
            r.body = QByteArrayLiteral("{\"error_msg\":\"wrong apikey\"}");
            return r;
        }
        if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/apisix/admin/routes")) {
            r.body = apisixRoutesFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/apisix/admin/services")) {
            r.body = apisixServicesFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/apisix/admin/upstreams")) {
            r.body = apisixUpstreamsFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/apisix/admin/plugins/list")) {
            r.body = apisixPluginsFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/apisix/admin/consumers")) {
            r.body = apisixConsumersFixture();
        } else if (req.method == QByteArrayLiteral("DELETE") &&
                   req.target == QByteArrayLiteral("/apisix/admin/routes/101")) {
            r.statusCode = 200;
            r.body = QByteArrayLiteral("{\"deleted\":\"101\"}");
        } else {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{\"error_msg\":\"not found\"}");
        }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const ConnectionProfile profile =
        makeProfile(DatabaseKind::Apisix, server.port(), {}, QStringLiteral("test-apisix-key"));

    const auto testRes = testApiGatewayConnection(profile);
    QVERIFY2(testRes.ok, qPrintable(testRes.error));

    QString err;
    const auto snap = fetchApiGatewaySnapshot(profile, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(snap.routes.size()), 2);
    QCOMPARE(int(snap.services.size()), 1);
    QCOMPARE(int(snap.upstreams.size()), 2);
    QCOMPARE(int(snap.plugins.size()), 3);
    QCOMPARE(int(snap.consumers.size()), 1);

    const auto delRes = deleteApiGatewayRoute(profile, QStringLiteral("101"));
    QVERIFY2(delRes.ok, qPrintable(delRes.error));

    ConnectionProfile roProfile = profile;
    roProfile.readOnly = true;
    const auto roDel = deleteApiGatewayRoute(roProfile, QStringLiteral("101"));
    QVERIFY(!roDel.ok);

    ConnectionProfile badProfile = makeProfile(DatabaseKind::Apisix, server.port(), {}, QStringLiteral("bad"));
    const auto badTest = testApiGatewayConnection(badProfile);
    QVERIFY(!badTest.ok);
    QCOMPARE(badTest.statusCode, 401);
}

void ApiGatewayWorkbenchTest::testKongMockServerAuthModes() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse r;
        const bool tokenOk =
            req.headers.value(QByteArrayLiteral("kong-admin-token")) == QByteArrayLiteral("kong-secret") &&
            req.headers.value(QByteArrayLiteral("apikey")) == QByteArrayLiteral("kong-secret");
        const QByteArray expectedBasic =
            QByteArrayLiteral("Basic ") + QByteArrayLiteral("admin:kong-pass").toBase64();
        const bool basicOk = req.headers.value(QByteArrayLiteral("authorization")) == expectedBasic;
        if (!tokenOk && !basicOk) {
            r.statusCode = 401;
            r.body = QByteArrayLiteral("{\"message\":\"Unauthorized\"}");
            return r;
        }
        if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/status")) {
            r.body = kongStatusFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/routes")) {
            r.body = kongRoutesFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/services")) {
            r.body = kongServicesFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/upstreams")) {
            r.body = kongUpstreamsFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/plugins")) {
            r.body = kongPluginsFixture();
        } else if (req.method == QByteArrayLiteral("GET") && req.target == QByteArrayLiteral("/consumers")) {
            r.body = kongConsumersFixture();
        } else if (req.method == QByteArrayLiteral("DELETE") && req.target == QByteArrayLiteral("/routes/r-1")) {
            r.statusCode = 204;
            r.body.clear();
        } else {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{\"message\":\"Not found\"}");
        }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    // Token mode with explicit "apikey" username
    const ConnectionProfile apiKeyProfile =
        makeProfile(DatabaseKind::Kong, server.port(), QStringLiteral("apikey"), QStringLiteral("kong-secret"));
    const auto tokenStatus = testApiGatewayConnection(apiKeyProfile);
    QVERIFY2(tokenStatus.ok, qPrintable(tokenStatus.error));
    QCOMPARE(tokenStatus.version, QStringLiteral("3.6.1"));

    // Basic auth mode
    const ConnectionProfile basicProfile =
        makeProfile(DatabaseKind::Kong, server.port(), QStringLiteral("admin"), QStringLiteral("kong-pass"));
    QString err;
    const auto snap = fetchApiGatewaySnapshot(basicProfile, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(snap.routes.size()), 1);
    QCOMPARE(int(snap.services.size()), 1);
    QCOMPARE(int(snap.upstreams.size()), 1);
    QCOMPARE(int(snap.plugins.size()), 2);
    QCOMPARE(int(snap.consumers.size()), 1);

    const auto delRes = deleteApiGatewayRoute(basicProfile, QStringLiteral("r-1"));
    QVERIFY2(delRes.ok, qPrintable(delRes.error));
    QCOMPARE(delRes.statusCode, 204);
}

void ApiGatewayWorkbenchTest::testPaneSmokeAndFilter() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse r;
        if (req.target == QByteArrayLiteral("/apisix/admin/routes")) r.body = apisixRoutesFixture();
        else if (req.target == QByteArrayLiteral("/apisix/admin/services")) r.body = apisixServicesFixture();
        else if (req.target == QByteArrayLiteral("/apisix/admin/upstreams")) r.body = apisixUpstreamsFixture();
        else if (req.target == QByteArrayLiteral("/apisix/admin/plugins/list")) r.body = apisixPluginsFixture();
        else if (req.target == QByteArrayLiteral("/apisix/admin/consumers")) r.body = apisixConsumersFixture();
        else { r.statusCode = 404; r.body = QByteArrayLiteral("{}"); }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const ConnectionProfile profile =
        makeProfile(DatabaseKind::Apisix, server.port(), {}, QStringLiteral("demo-key"));

    ApiGatewayWorkbenchPane pane(profile);
    pane.resize(960, 640);
    pane.show();

    QVERIFY(pane.findChild<QTabWidget *>(QStringLiteral("gwResourceTabs")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("gwRoutesTable")) != nullptr);
    QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("gwFilterInput")) != nullptr);
    QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("gwDetailEdit")) != nullptr);

    pane.refreshAll();
    QVERIFY(waitUntil([&pane]() { return pane.routesTable()->rowCount() == 2; }));
    QCOMPARE(pane.servicesTable()->rowCount(), 1);
    QCOMPARE(pane.upstreamsTable()->rowCount(), 2);
    QCOMPARE(pane.pluginsTable()->rowCount(), 3);
    QCOMPARE(pane.consumersTable()->rowCount(), 1);
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("orders-api")));
    QVERIFY(pane.deleteRouteButton()->isEnabled());

    // Filter narrows routes table
    pane.filterInput()->setText(QStringLiteral("health"));
    QCOMPARE(pane.routesTable()->rowCount(), 1);
    QCOMPARE(pane.routesTable()->item(0, 0)->text(), QStringLiteral("102"));

    // Clear filter and switch tabs
    pane.filterInput()->clear();
    QCOMPARE(pane.routesTable()->rowCount(), 2);
    pane.resourceTabs()->setCurrentIndex(3); // Plugins
    QVERIFY(!pane.deleteRouteButton()->isEnabled());
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("limit-req")));

    // Cycle built-in themes cleanly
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
    quesail::setCurrentThemeId(QStringLiteral("light"));
}

QTEST_MAIN(ApiGatewayWorkbenchTest)
#include "api_gateway_workbench_test.moc"
