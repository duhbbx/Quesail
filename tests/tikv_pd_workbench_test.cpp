// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/tikv_pd_workbench_pane.hpp"
#include "quesail/tikv_pd_client.hpp"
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
#include <QUrl>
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

        const QByteArray statusText = resp.statusCode == 200 ? QByteArrayLiteral("OK")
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

ConnectionProfile makeProfile(int port, const QString &user = {}, const QString &password = {}) {
    ConnectionProfile p;
    p.driver = DatabaseKind::TiKvPd;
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

QByteArray versionFixture() {
    return QByteArrayLiteral("{\"version\":\"v8.1.0\"}");
}

QByteArray healthFixture() {
    return QByteArrayLiteral(
        "[{\"name\":\"pd-1\",\"member_id\":1001,\"client_urls\":[\"http://127.0.0.1:2379\"],\"health\":true},"
        "{\"name\":\"pd-2\",\"member_id\":1002,\"client_urls\":[\"http://127.0.0.2:2379\"],\"health\":false}]");
}

QByteArray storesFixture() {
    return QByteArrayLiteral(
        "{\"count\":2,\"stores\":["
        "{\"store\":{\"id\":1,\"address\":\"127.0.0.1:20160\",\"version\":\"8.1.0\","
        "\"state_name\":\"Up\",\"labels\":[{\"key\":\"zone\",\"value\":\"az1\"},{\"key\":\"rack\",\"value\":\"r1\"}]},"
        "\"status\":{\"capacity\":\"100GiB\",\"available\":\"80GiB\",\"used_size\":\"20GiB\","
        "\"leader_count\":12,\"region_count\":36}},"
        "{\"store\":{\"id\":2,\"address\":\"127.0.0.2:20160\",\"version\":\"8.1.0\",\"state\":1},"
        "\"status\":{\"capacity\":\"100GiB\",\"available\":\"60GiB\",\"leader_count\":4,\"region_count\":15}}"
        "]}");
}

QByteArray regionsFixture() {
    return QByteArrayLiteral(
        "{\"count\":2,\"regions\":["
        "{\"id\":101,\"start_key\":\"\",\"end_key\":\"7480000000000000FF05\","
        "\"leader\":{\"id\":11,\"store_id\":1},"
        "\"peers\":[{\"id\":11,\"store_id\":1},{\"id\":12,\"store_id\":2,\"is_learner\":true}],"
        "\"approximate_size\":96,\"approximate_keys\":120000},"
        "{\"id\":102,\"start_key\":\"7480000000000000FF05\",\"end_key\":\"\","
        "\"leader\":{\"id\":21,\"store_id\":2},"
        "\"peers\":[{\"id\":21,\"store_id\":2}],"
        "\"approximate_size\":48,\"approximate_keys\":64000}"
        "]}");
}

QByteArray hotReadFixture() {
    return QByteArrayLiteral(
        "{\"as_leader\":{\"1\":{\"total_flow_bytes\":2048,\"total_flow_keys\":300,\"total_flow_query\":50,"
        "\"statistics\":[{\"region_id\":101,\"flow_bytes\":2048,\"flow_keys\":300,\"flow_query\":50,"
        "\"hot_degree\":4,\"is_leader\":true,\"last_update_time\":\"2026-12-30T08:00:00Z\"}]}},"
        "\"as_peer\":{\"2\":{\"statistics\":[{\"region_id\":102,\"byte_rate\":512,\"key_rate\":80,"
        "\"query_rate\":15,\"hot_degree\":2,\"last_update_time\":\"2026-12-30T08:01:00Z\"}]}}}");
}

QByteArray hotWriteFixture() {
    return QByteArrayLiteral(
        "{\"as_leader\":{\"2\":{\"statistics\":[{\"region_id\":102,\"flow_bytes\":4096,"
        "\"flow_keys\":600,\"flow_query\":90,\"hot_degree\":5,\"is_leader\":true,"
        "\"last_update_time\":\"2026-12-30T08:02:00Z\"}]}}}");
}

QByteArray rulesFixture() {
    return QByteArrayLiteral(
        "[{\"group_id\":\"pd\",\"id\":\"default\",\"role\":\"voter\",\"count\":3,"
        "\"start_key\":\"\",\"end_key\":\"\","
        "\"label_constraints\":[{\"key\":\"zone\",\"op\":\"in\",\"values\":[\"az1\",\"az2\"]}],"
        "\"location_labels\":[\"zone\",\"host\"]},"
        "{\"group_id\":\"tidb\",\"id\":\"learner-rule\",\"role\":\"learner\",\"count\":1,"
        "\"start_key\":\"7480\",\"end_key\":\"7490\"}]");
}

} // namespace

class TiKvPdWorkbenchTest : public QObject {
    Q_OBJECT

private slots:
    void testBuildBaseUrl();
    void testParsersAndRedaction();
    void testMockServerAuthAndRedaction();
    void testPaneSmokeFilterAndThemes();
    void testIconResourceExists();
};

void TiKvPdWorkbenchTest::testBuildBaseUrl() {
    ConnectionProfile defPort = makeProfile(0);
    QCOMPARE(buildTiKvPdBaseUrl(defPort), QStringLiteral("http://127.0.0.1:2379"));

    ConnectionProfile tlsPort = makeProfile(0);
    tlsPort.tls = true;
    QCOMPARE(buildTiKvPdBaseUrl(tlsPort), QStringLiteral("https://127.0.0.1:2379"));

    ConnectionProfile explicitUrl;
    explicitUrl.driver = DatabaseKind::TiKvPd;
    explicitUrl.host = QStringLiteral("https://pd.example.com:2380/proxy///");
    QCOMPARE(buildTiKvPdBaseUrl(explicitUrl), QStringLiteral("https://pd.example.com:2380/proxy"));

    ConnectionProfile ipv6;
    ipv6.driver = DatabaseKind::TiKvPd;
    ipv6.host = QStringLiteral("::1");
    ipv6.port = 2379;
    ipv6.tls = false;
    QCOMPARE(buildTiKvPdBaseUrl(ipv6), QStringLiteral("http://[::1]:2379"));

    ConnectionProfile emptyHost;
    emptyHost.driver = DatabaseKind::TiKvPd;
    emptyHost.host.clear();
    QVERIFY(buildTiKvPdBaseUrl(emptyHost).isEmpty());
}

void TiKvPdWorkbenchTest::testParsersAndRedaction() {
    QString err;
    bool trunc = false;

    QCOMPARE(parseTiKvPdVersionJson(versionFixture(), &err), QStringLiteral("v8.1.0"));
    QVERIFY(err.isEmpty());
    QCOMPARE(parseTiKvPdVersionJson(QByteArrayLiteral("\"8.1.1\""), &err), QStringLiteral("8.1.1"));
    QVERIFY(parseTiKvPdVersionJson(QByteArrayLiteral("{broken"), &err).isEmpty());
    QVERIFY(!err.isEmpty());

    err.clear();
    const auto health = parseTiKvPdHealthJson(healthFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QVERIFY(!trunc);
    QCOMPARE(int(health.size()), 2);
    QCOMPARE(health.at(0).name, QStringLiteral("pd-1"));
    QVERIFY(health.at(0).healthy);
    QCOMPARE(health.at(1).name, QStringLiteral("pd-2"));
    QVERIFY(!health.at(1).healthy);

    const auto stores = parseTiKvPdStoresJson(storesFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(stores.size()), 2);
    QCOMPARE(stores.at(0).id, QStringLiteral("1"));
    QCOMPARE(stores.at(0).state, QStringLiteral("Up"));
    QCOMPARE(stores.at(0).capacity, QStringLiteral("100GiB"));
    QCOMPARE(stores.at(0).regionCount, qint64(36));
    QCOMPARE(stores.at(0).leaderCount, qint64(12));
    QVERIFY(stores.at(0).labels.contains(QStringLiteral("zone=az1")));
    QCOMPARE(stores.at(1).state, QStringLiteral("Offline"));

    const auto regions = parseTiKvPdRegionsJson(regionsFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(regions.size()), 2);
    QCOMPARE(regions.at(0).id, QStringLiteral("101"));
    QCOMPARE(regions.at(0).leaderStoreId, QStringLiteral("1"));
    QCOMPARE(regions.at(0).approximateSizeMb, qint64(96));
    QCOMPARE(regions.at(0).approximateKeys, qint64(120000));
    QVERIFY(regions.at(0).peers.contains(QStringLiteral("s2(learner)")));

    const auto hotRead = parseTiKvPdHotspotJson(hotReadFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(hotRead.size()), 2);
    QCOMPARE(hotRead.at(0).storeId, QStringLiteral("1"));
    QCOMPARE(hotRead.at(0).regionId, QStringLiteral("101"));
    QCOMPARE(hotRead.at(0).role, QStringLiteral("leader"));
    QCOMPARE(hotRead.at(0).flowBytes, qint64(2048));
    QCOMPARE(hotRead.at(1).storeId, QStringLiteral("2"));
    QCOMPARE(hotRead.at(1).role, QStringLiteral("peer"));
    QCOMPARE(hotRead.at(1).flowBytes, qint64(512));

    const auto emptyHot = parseTiKvPdHotspotJson(QByteArrayLiteral("{}"), &err);
    QVERIFY(err.isEmpty());
    QVERIFY(emptyHot.isEmpty());

    const auto rules = parseTiKvPdRulesJson(rulesFixture(), &err, &trunc);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(rules.size()), 2);
    QCOMPARE(rules.at(0).groupId, QStringLiteral("pd"));
    QCOMPARE(rules.at(0).id, QStringLiteral("default"));
    QCOMPARE(rules.at(0).count, qint64(3));
    QVERIFY(rules.at(0).constraints.contains(QStringLiteral("zone in [az1|az2]")));

    const QString pretty = formatTiKvPdPrettyJson(QStringLiteral("{\"a\":1,\"b\":[2]}"));
    QVERIFY(pretty.contains(QLatin1Char('\n')));
    QCOMPARE(formatTiKvPdPrettyJson(QStringLiteral("raw-text")), QStringLiteral("raw-text"));

    ConnectionProfile sec = makeProfile(2379, QStringLiteral("ops"), QStringLiteral("s3cr3t!pass"));
    const QString leaked = QStringLiteral("fail s3cr3t!pass and %1 and %2")
                               .arg(QString::fromLatin1(QUrl::toPercentEncoding(sec.password)))
                               .arg(QString::fromLatin1(QStringLiteral("ops:s3cr3t!pass").toUtf8().toBase64()));
    const QString redacted = redactTiKvPdSecrets(leaked, sec);
    QVERIFY(!redacted.contains(QStringLiteral("s3cr3t!pass")));
    QVERIFY(redacted.contains(QStringLiteral("[REDACTED]")));
}

void TiKvPdWorkbenchTest::testMockServerAuthAndRedaction() {
    const QByteArray expectedBasic =
        QByteArrayLiteral("Basic ") + QByteArrayLiteral("admin:pd-basic-secret").toBase64();
    const QByteArray expectedBearer = QByteArrayLiteral("Bearer pd-token-secret");

    LoopbackHttpServer server([expectedBasic, expectedBearer](const RecordedRequest &req) {
        MockResponse r;
        const QByteArray auth = req.headers.value(QByteArrayLiteral("authorization"));
        if (auth != expectedBasic && auth != expectedBearer) {
            r.statusCode = 401;
            r.body = QByteArrayLiteral("{\"message\":\"denied for ") + auth + QByteArrayLiteral("\"}");
            return r;
        }
        if (req.target == QByteArrayLiteral("/pd/api/v1/version")) {
            r.body = versionFixture();
        } else if (req.target == QByteArrayLiteral("/pd/api/v1/health")) {
            r.body = healthFixture();
        } else if (req.target == QByteArrayLiteral("/pd/api/v1/stores")) {
            r.body = storesFixture();
        } else if (req.target == QByteArrayLiteral("/pd/api/v1/regions?limit=200")) {
            r.body = regionsFixture();
        } else if (req.target == QByteArrayLiteral("/pd/api/v1/hotspot/read")) {
            r.body = hotReadFixture();
        } else if (req.target == QByteArrayLiteral("/pd/api/v1/hotspot/write")) {
            r.body = hotWriteFixture();
        } else if (req.target == QByteArrayLiteral("/pd/api/v1/config/rules")) {
            r.body = rulesFixture();
        } else {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{\"error\":\"not found\"}");
        }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    // Basic auth
    const ConnectionProfile basicProfile =
        makeProfile(server.port(), QStringLiteral("admin"), QStringLiteral("pd-basic-secret"));
    const auto testRes = testTiKvPdConnection(basicProfile);
    QVERIFY2(testRes.ok, qPrintable(testRes.error));
    QCOMPARE(testRes.version, QStringLiteral("v8.1.0"));
    QCOMPARE(testRes.totalMembers, 2);
    QCOMPARE(testRes.healthyMembers, 1);

    QString err;
    const auto snap = fetchTiKvPdSnapshot(basicProfile, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(snap.version, QStringLiteral("v8.1.0"));
    QCOMPARE(int(snap.stores.size()), 2);
    QCOMPARE(int(snap.regions.size()), 2);
    QCOMPARE(int(snap.hotReads.size()), 2);
    QCOMPARE(int(snap.hotWrites.size()), 1);
    QCOMPARE(int(snap.rules.size()), 2);
    QCOMPARE(int(snap.healthMembers.size()), 2);

    // Bearer auth
    const ConnectionProfile bearerProfile =
        makeProfile(server.port(), QStringLiteral("bearer"), QStringLiteral("pd-token-secret"));
    const auto bearerTest = testTiKvPdConnection(bearerProfile);
    QVERIFY2(bearerTest.ok, qPrintable(bearerTest.error));

    // Secret redaction on 401 echo
    const ConnectionProfile badProfile =
        makeProfile(server.port(), QStringLiteral("admin"), QStringLiteral("ultra-wrong-secret"));
    const auto badTest = testTiKvPdConnection(badProfile);
    QVERIFY(!badTest.ok);
    QCOMPARE(badTest.statusCode, 401);
    QVERIFY(!badTest.error.contains(QStringLiteral("ultra-wrong-secret")));
    QVERIFY(!badTest.error.contains(
        QString::fromLatin1(QByteArrayLiteral("admin:ultra-wrong-secret").toBase64())));
}

void TiKvPdWorkbenchTest::testPaneSmokeFilterAndThemes() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse r;
        if (req.target == QByteArrayLiteral("/pd/api/v1/version")) r.body = versionFixture();
        else if (req.target == QByteArrayLiteral("/pd/api/v1/health")) r.body = healthFixture();
        else if (req.target == QByteArrayLiteral("/pd/api/v1/stores")) r.body = storesFixture();
        else if (req.target == QByteArrayLiteral("/pd/api/v1/regions?limit=200")) r.body = regionsFixture();
        else if (req.target == QByteArrayLiteral("/pd/api/v1/hotspot/read")) r.body = hotReadFixture();
        else if (req.target == QByteArrayLiteral("/pd/api/v1/hotspot/write")) r.body = hotWriteFixture();
        else if (req.target == QByteArrayLiteral("/pd/api/v1/config/rules")) r.body = rulesFixture();
        else { r.statusCode = 404; r.body = QByteArrayLiteral("{}"); }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const QString prevTheme = quesail::currentThemeId();
    const auto themeGuard = qScopeGuard([prevTheme]() { quesail::setCurrentThemeId(prevTheme); });

    const ConnectionProfile profile = makeProfile(server.port());
    TiKvPdWorkbenchPane pane(profile);
    pane.resize(960, 640);
    pane.show();

    QVERIFY(pane.findChild<QTabWidget *>(QStringLiteral("tikvTabs")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("tikvStoresTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("tikvRegionsTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("tikvHotReadTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("tikvHotWriteTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("tikvRulesTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("tikvHealthTable")) != nullptr);
    QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("tikvDetailEdit")) != nullptr);
    QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("tikvFilterInput")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("tikvRefreshBtn")) != nullptr);

    pane.refreshAll();
    QVERIFY(waitUntil([&pane]() { return pane.storesTable()->rowCount() == 2; }));
    QCOMPARE(pane.regionsTable()->rowCount(), 2);
    QCOMPARE(pane.hotReadTable()->rowCount(), 2);
    QCOMPARE(pane.hotWriteTable()->rowCount(), 1);
    QCOMPARE(pane.rulesTable()->rowCount(), 2);
    QCOMPARE(pane.healthTable()->rowCount(), 2);
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("20160")));

    // Filter narrows rows
    pane.filterInput()->setText(QStringLiteral("az1"));
    QCOMPARE(pane.storesTable()->rowCount(), 1);
    QCOMPARE(pane.storesTable()->item(0, 0)->text(), QStringLiteral("1"));

    // Clear filter and switch tabs
    pane.filterInput()->clear();
    QCOMPARE(pane.storesTable()->rowCount(), 2);
    pane.resourceTabs()->setCurrentIndex(4); // Placement Rules
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("voter")));
    pane.resourceTabs()->setCurrentIndex(5); // Health
    QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("pd-1")));

    // Cycle built-in themes cleanly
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
}

void TiKvPdWorkbenchTest::testIconResourceExists() {
    QVERIFY(QFile::exists(QStringLiteral(":/database-icons/tikv_pd.png")));
}

QTEST_MAIN(TiKvPdWorkbenchTest)
#include "tikv_pd_workbench_test.moc"
