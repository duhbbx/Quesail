// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "obs_ops_workbench_pane.hpp"
#include "quesail/obs_ops_client.hpp"
#include "quesail/types.hpp"
#include "theme_style.hpp"

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTableWidget>
#include <QThread>
#include <QtTest/QtTest>
#include <memory>

using namespace quesail;

namespace {

struct RecordedRequest {
    QByteArray method;
    QByteArray path;
    QByteArray rawHeaders;
    QByteArray body;
};

class MockHttpServer final : public QTcpServer {
public:
    struct Route {
        QByteArray method;
        QByteArray pathPrefix;
        int statusCode = 200;
        QByteArray body;
    };

    explicit MockHttpServer(QVector<Route> routes, QObject *parent = nullptr)
        : QTcpServer(parent), routes_(std::move(routes)) {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *sock = nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                auto responded = std::make_shared<bool>(false);
                connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buf, responded]() {
                    if (*responded)
                        return;
                    buf->append(sock->readAll());
                    const int hdrEnd = buf->indexOf("\r\n\r\n");
                    if (hdrEnd < 0)
                        return;
                    const QByteArray headerBlock = buf->left(hdrEnd);
                    int contentLength = 0;
                    const QList<QByteArray> hdrLines = headerBlock.split('\n');
                    for (int i = 1; i < int(hdrLines.size()); ++i) {
                        const QByteArray line = hdrLines.at(i).trimmed();
                        if (line.toLower().startsWith("content-length:"))
                            contentLength = line.mid(15).trimmed().toInt();
                    }
                    if (int(buf->size()) < hdrEnd + 4 + contentLength)
                        return;

                    *responded = true;
                    const int firstNl = headerBlock.indexOf("\r\n");
                    const QByteArray reqLine = firstNl >= 0 ? headerBlock.left(firstNl) : headerBlock;
                    const QList<QByteArray> parts = reqLine.split(' ');
                    const QByteArray method = int(parts.size()) > 0 ? parts.at(0) : QByteArray();
                    const QByteArray path = int(parts.size()) > 1 ? parts.at(1) : QByteArray();
                    const QByteArray reqBody = buf->mid(hdrEnd + 4, contentLength);

                    int status = 404;
                    QByteArray respBody = QByteArrayLiteral("{\"error\":\"not found\"}");
                    {
                        QMutexLocker locker(&mutex_);
                        requests_.append(RecordedRequest{method, path, headerBlock, reqBody});
                        for (int i = 0; i < int(routes_.size()); ++i) {
                            const Route &r = routes_.at(i);
                            if (r.method == method && path.startsWith(r.pathPrefix)) {
                                status = r.statusCode;
                                respBody = r.body;
                                break;
                            }
                        }
                    }

                    QByteArray resp;
                    resp.append("HTTP/1.1 ");
                    resp.append(QByteArray::number(status));
                    resp.append(status >= 200 && status < 300 ? " OK\r\n" : " Error\r\n");
                    resp.append("Content-Type: application/json\r\n");
                    resp.append("Content-Length: ");
                    resp.append(QByteArray::number(respBody.size()));
                    resp.append("\r\nConnection: close\r\n\r\n");
                    resp.append(respBody);
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });
    }

    QVector<RecordedRequest> requests() const {
        QMutexLocker locker(&mutex_);
        return requests_;
    }

private:
    mutable QMutex mutex_;
    QVector<Route> routes_;
    QVector<RecordedRequest> requests_;
};

class ScopedMockServer {
public:
    explicit ScopedMockServer(QVector<MockHttpServer::Route> routes) {
        server_ = new MockHttpServer(std::move(routes));
        server_->moveToThread(&thread_);
        thread_.start();
        auto cleanup = qScopeGuard([this]() { stopOnThread(); });
        bool started = false;
        quint16 boundPort = 0;
        QMetaObject::invokeMethod(server_, [this, &started, &boundPort]() {
            started = server_->listen(QHostAddress::LocalHost, 0);
            boundPort = server_->serverPort();
        }, Qt::BlockingQueuedConnection);
        ok_ = started;
        port_ = boundPort;
        if (ok_)
            cleanup.dismiss();
    }

    ~ScopedMockServer() {
        stopOnThread();
        delete server_;
        server_ = nullptr;
    }

    void stopOnThread() {
        if (!thread_.isRunning())
            return;
        if (server_) {
            QMetaObject::invokeMethod(server_, [this]() {
                if (server_) {
                    server_->close();
                    server_->deleteLater();
                    server_ = nullptr;
                }
            }, Qt::BlockingQueuedConnection);
        }
        thread_.quit();
        thread_.wait(3000);
    }

    bool isListening() const { return ok_; }
    int port() const { return int(port_); }
    QVector<RecordedRequest> requests() const {
        return server_ ? server_->requests() : QVector<RecordedRequest>{};
    }

private:
    QThread thread_;
    MockHttpServer *server_ = nullptr;
    bool ok_ = false;
    quint16 port_ = 0;
};

ConnectionProfile makeProfile(DatabaseKind driver, int port, bool tls = false) {
    ConnectionProfile p;
    p.id = QStringLiteral("obs-test-") + QString::number(static_cast<int>(driver));
    p.name = QStringLiteral("Test Obs");
    p.driver = driver;
    p.host = QStringLiteral("127.0.0.1");
    p.port = port;
    p.tls = tls;
    return p;
}

bool containsHeader(const QByteArray &rawHeaders, const QByteArray &needle) {
    return rawHeaders.toLower().contains(needle.toLower());
}

} // namespace

class ObsOpsWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void testBaseUrlAndRedaction();
    void testAlertmanagerParsers();
    void testGrafanaParsers();
    void testSentryParsers();
    void testPyroscopeParsers();
    void testAlertmanagerMockServer();
    void testGrafanaMockServer();
    void testSentryMockServer();
    void testPyroscopeMockServerAndFallback();
    void testUnauthorizedRedactsSecret();
    void testWorkbenchPaneSmoke();
};

void ObsOpsWorkbenchTest::testBaseUrlAndRedaction() {
    ConnectionProfile p;
    p.driver = DatabaseKind::Alertmanager;
    p.host = QStringLiteral("am.internal");
    p.port = 0;
    p.tls = false;
    QCOMPARE(buildObsOpsBaseUrl(p), QStringLiteral("http://am.internal:9093"));

    p.driver = DatabaseKind::Sentry;
    p.host = QStringLiteral("sentry.example.com");
    p.port = 443;
    p.tls = true;
    QCOMPARE(buildObsOpsBaseUrl(p), QStringLiteral("https://sentry.example.com"));

    p.driver = DatabaseKind::Grafana;
    p.host = QStringLiteral("https://ops.example.com/grafana/");
    QCOMPARE(buildObsOpsBaseUrl(p), QStringLiteral("https://ops.example.com/grafana"));

    p.transportHost = QStringLiteral("127.0.0.1");
    p.transportPort = 13000;
    QCOMPARE(buildObsOpsBaseUrl(p), QStringLiteral("https://127.0.0.1:13000/grafana"));

    const QString secret = QStringLiteral("s3cr3t-tok3n!");
    const QString user = QStringLiteral("admin");
    const QString b64 = QString::fromLatin1((user.toUtf8() + ':' + secret.toUtf8()).toBase64());
    const QString redacted = redactObsOpsSecret(QStringLiteral("err ") + secret + QStringLiteral(" / ") + b64, user, secret);
    QVERIFY(!redacted.contains(secret));
    QVERIFY(!redacted.contains(b64));
    QVERIFY(redacted.contains(QStringLiteral("***")));
}

void ObsOpsWorkbenchTest::testAlertmanagerParsers() {
    const QByteArray statusJson = QByteArrayLiteral("{\"versionInfo\":{\"version\":\"0.27.0\"},\"cluster\":{\"status\":\"ready\"}}");
    QString err;
    QCOMPARE(parseAlertmanagerStatusVersion(statusJson, &err), QStringLiteral("0.27.0"));
    QVERIFY(err.isEmpty());

    const QByteArray alertsJson = QByteArrayLiteral(
        "[{\"fingerprint\":\"fp1\",\"labels\":{\"alertname\":\"HighCPU\",\"severity\":\"critical\",\"instance\":\"node-1\"},"
        "\"annotations\":{\"summary\":\"CPU > 90%\"},\"status\":{\"state\":\"active\"},"
        "\"startsAt\":\"2026-12-01T00:00:00Z\",\"endsAt\":\"2026-12-01T01:00:00Z\"}]");
    const auto alerts = parseAlertmanagerAlertsJson(alertsJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(alerts.size()), 1);
    QCOMPARE(alerts.at(0).alertName, QStringLiteral("HighCPU"));
    QCOMPARE(alerts.at(0).severity, QStringLiteral("critical"));
    QCOMPARE(alerts.at(0).state, QStringLiteral("active"));
    QCOMPARE(alerts.at(0).instance, QStringLiteral("node-1"));
    QCOMPARE(alerts.at(0).summary, QStringLiteral("CPU > 90%"));

    const QByteArray silencesJson = QByteArrayLiteral(
        "[{\"id\":\"sil-1\",\"status\":{\"state\":\"active\"},\"createdBy\":\"ops\",\"comment\":\"maint\","
        "\"matchers\":[{\"name\":\"alertname\",\"value\":\"HighCPU\",\"isRegex\":false,\"isEqual\":true},"
        "{\"name\":\"env\",\"value\":\"prod.*\",\"isRegex\":true,\"isEqual\":true}],"
        "\"startsAt\":\"2026-12-01T00:00:00Z\",\"endsAt\":\"2026-12-01T02:00:00Z\"}]");
    const auto silences = parseAlertmanagerSilencesJson(silencesJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(silences.size()), 1);
    QCOMPARE(silences.at(0).id, QStringLiteral("sil-1"));
    QVERIFY(silences.at(0).matchersSummary.contains(QStringLiteral("alertname=HighCPU")));
    QVERIFY(silences.at(0).matchersSummary.contains(QStringLiteral("env=~prod.*")));

    const QVector<AlertmanagerSilenceMatcher> matchers{AlertmanagerSilenceMatcher{QStringLiteral("alertname"), QStringLiteral("DiskFull"), false, true}};
    const QByteArray payload = buildAlertmanagerSilencePayload(matchers, QStringLiteral("alice"), QStringLiteral("upgrade"), 30);
    const QJsonObject obj = QJsonDocument::fromJson(payload).object();
    QCOMPARE(obj.value(QStringLiteral("createdBy")).toString(), QStringLiteral("alice"));
    QCOMPARE(obj.value(QStringLiteral("comment")).toString(), QStringLiteral("upgrade"));
    QVERIFY(obj.value(QStringLiteral("matchers")).isArray());

    QCOMPARE(parseAlertmanagerSilenceCreatedId(QByteArrayLiteral("{\"silenceID\":\"abc-123\"}"), &err), QStringLiteral("abc-123"));
    QVERIFY(err.isEmpty());

    parseAlertmanagerAlertsJson(QByteArrayLiteral("{bad json"), &err);
    QVERIFY(!err.isEmpty());
}

void ObsOpsWorkbenchTest::testGrafanaParsers() {
    QString err;
    QCOMPARE(parseGrafanaHealthJson(QByteArrayLiteral("{\"database\":\"ok\",\"version\":\"11.2.0\"}"), &err), QStringLiteral("11.2.0 (ok)"));
    QVERIFY(err.isEmpty());

    const QByteArray searchJson = QByteArrayLiteral(
        "[{\"uid\":\"d1\",\"title\":\"Node Overview\",\"type\":\"dash-db\",\"folderTitle\":\"Infra\",\"url\":\"/d/d1\",\"tags\":[\"linux\",\"prod\"]}]");
    const auto items = parseGrafanaSearchJson(searchJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(items.size()), 1);
    QCOMPARE(items.at(0).uid, QStringLiteral("d1"));
    QCOMPARE(items.at(0).tagsSummary, QStringLiteral("linux, prod"));

    const QByteArray dsJson = QByteArrayLiteral(
        "[{\"id\":7,\"uid\":\"prom-1\",\"name\":\"Prometheus\",\"type\":\"prometheus\",\"url\":\"http://prom:9090\",\"isDefault\":true,\"access\":\"proxy\"}]");
    const auto ds = parseGrafanaDataSourcesJson(dsJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(ds.size()), 1);
    QCOMPARE(ds.at(0).id, qint64(7));
    QVERIFY(ds.at(0).isDefault);

    const QByteArray rulesJson = QByteArrayLiteral(
        "[{\"uid\":\"r1\",\"title\":\"High Latency\",\"folderUID\":\"f1\",\"ruleGroup\":\"api\",\"condition\":\"C\",\"execErrState\":\"Alerting\",\"noDataState\":\"NoData\",\"for\":\"5m\"}]");
    const auto rules = parseGrafanaAlertRulesJson(rulesJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(rules.size()), 1);
    QCOMPARE(rules.at(0).ruleGroup, QStringLiteral("api"));
    QCOMPARE(rules.at(0).duration, QStringLiteral("5m"));

    parseGrafanaSearchJson(QByteArrayLiteral("{}"), &err);
    QVERIFY(!err.isEmpty());
}

void ObsOpsWorkbenchTest::testSentryParsers() {
    QString err;
    const QByteArray projJson = QByteArrayLiteral(
        "[{\"id\":\"42\",\"slug\":\"web-app\",\"name\":\"Web App\",\"platform\":\"javascript\",\"status\":\"active\",\"organization\":{\"slug\":\"acme\"}}]");
    const auto projects = parseSentryProjectsJson(projJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(projects.size()), 1);
    QCOMPARE(projects.at(0).orgSlug, QStringLiteral("acme"));
    QCOMPARE(projects.at(0).slug, QStringLiteral("web-app"));

    const QByteArray issuesJson = QByteArrayLiteral(
        "[{\"id\":\"9001\",\"shortId\":\"WEB-1\",\"title\":\"TypeError: x is undefined\",\"culprit\":\"app.js\",\"level\":\"error\",\"status\":\"unresolved\",\"count\":\"128\",\"userCount\":17,\"project\":{\"slug\":\"web-app\"}}]");
    const auto issues = parseSentryIssuesJson(issuesJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(issues.size()), 1);
    QCOMPARE(issues.at(0).id, QStringLiteral("9001"));
    QCOMPARE(issues.at(0).userCount, qint64(17));
    QCOMPARE(issues.at(0).count, QStringLiteral("128"));

    const QByteArray eventsJson = QByteArrayLiteral(
        "[{\"id\":\"e1\",\"eventID\":\"deadbeef\",\"title\":\"TypeError\",\"message\":\"boom\",\"platform\":\"javascript\",\"dateCreated\":\"2026-12-01T00:00:00Z\",\"tags\":[{\"key\":\"environment\",\"value\":\"production\"}]}]");
    const auto events = parseSentryEventsJson(eventsJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(events.size()), 1);
    QCOMPARE(events.at(0).eventId, QStringLiteral("deadbeef"));
    QCOMPARE(events.at(0).environment, QStringLiteral("production"));

    parseSentryIssuesJson(QByteArrayLiteral("invalid"), &err);
    QVERIFY(!err.isEmpty());
}

void ObsOpsWorkbenchTest::testPyroscopeParsers() {
    QString err;
    const QByteArray appsJson = QByteArrayLiteral("[{\"name\":\"api.cpu\",\"spyName\":\"gospy\",\"sampleRate\":100,\"units\":\"samples\"}]");
    const auto apps = parsePyroscopeAppsJson(appsJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(apps.size()), 1);
    QCOMPARE(apps.at(0).name, QStringLiteral("api.cpu"));

    const QByteArray labelJson = QByteArrayLiteral("{\"names\":[\"svc-a\",\"svc-b\"]}");
    const auto labelApps = parsePyroscopeLabelValuesJson(labelJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(labelApps.size()), 2);
    QCOMPARE(labelApps.at(1).name, QStringLiteral("svc-b"));

    // Level 0: total [0, 100) self 0 (name 0)
    // Level 1: main  [0, 100) self 20 (name 1)
    // Level 2: work  [0, 60)  self 50 (name 2), main recursive [0, 20) self 10 (name 1)
    // Note: recursive main [60, 80) is inside level 1 main [0, 100), so totalSamples for main MUST stay 100 while selfSamples becomes 30!
    const QByteArray fbJson = QByteArrayLiteral(
        "{\"metadata\":{\"name\":\"api.cpu\",\"units\":\"samples\"},\"flamebearer\":{"
        "\"format\":\"single\",\"numTicks\":100,\"units\":\"samples\","
        "\"names\":[\"total\",\"main\",\"work\"],"
        "\"levels\":[[0,100,0,0],[0,100,20,1],[0,60,50,2,0,20,10,1]]}}");
    const auto fb = parsePyroscopeFlamebearerJson(fbJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(fb.numTicks, qint64(100));
    QCOMPARE(int(fb.topFunctions.size()), 3);
    QCOMPARE(fb.topFunctions.at(0).functionName, QStringLiteral("work"));
    QCOMPARE(fb.topFunctions.at(0).selfSamples, qint64(50));
    QCOMPARE(fb.topFunctions.at(0).totalSamples, qint64(60));
    QCOMPARE(qRound(fb.topFunctions.at(0).selfPercent), 50);
    QCOMPARE(fb.topFunctions.at(1).functionName, QStringLiteral("main"));
    QCOMPARE(fb.topFunctions.at(1).selfSamples, qint64(30));
    QCOMPARE(fb.topFunctions.at(1).totalSamples, qint64(100));
    QCOMPARE(qRound(fb.topFunctions.at(1).totalPercent), 100);
}

void ObsOpsWorkbenchTest::testAlertmanagerMockServer() {
    ScopedMockServer server(QVector<MockHttpServer::Route>{
        {"GET", "/api/v2/status", 200, QByteArrayLiteral("{\"versionInfo\":{\"version\":\"0.27.0\"}}")},
        {"GET", "/api/v2/alerts", 200, QByteArrayLiteral("[{\"fingerprint\":\"a1\",\"labels\":{\"alertname\":\"CpuHigh\",\"severity\":\"warning\"},\"status\":{\"state\":\"active\"}}]")},
        {"GET", "/api/v2/silences", 200, QByteArrayLiteral("[{\"id\":\"s1\",\"status\":{\"state\":\"active\"},\"createdBy\":\"ops\",\"matchers\":[]}]")},
        {"POST", "/api/v2/silences", 200, QByteArrayLiteral("{\"silenceID\":\"s-new\"}")},
        {"DELETE", "/api/v2/silence/s1", 200, QByteArrayLiteral("{}")}
    });
    QVERIFY(server.isListening());

    ConnectionProfile p = makeProfile(DatabaseKind::Alertmanager, server.port());
    p.password = QStringLiteral("bearer-secret-1");

    QString summary, err;
    QVERIFY(testObsOpsConnection(p, &summary, &err, 5000));
    QVERIFY(summary.contains(QStringLiteral("0.27.0")));
    QCOMPARE(int(fetchAlertmanagerAlerts(p, &err, 5000).size()), 1);
    QCOMPARE(int(fetchAlertmanagerSilences(p, &err, 5000).size()), 1);
    const QString created = createAlertmanagerSilence(
        p, QVector<AlertmanagerSilenceMatcher>{AlertmanagerSilenceMatcher{QStringLiteral("alertname"), QStringLiteral("CpuHigh"), false, true}},
        QStringLiteral("tester"), QStringLiteral("planned"), 15, &err, 5000);
    QCOMPARE(created, QStringLiteral("s-new"));
    QVERIFY(expireAlertmanagerSilence(p, QStringLiteral("s1"), &err, 5000));

    const auto reqs = server.requests();
    QCOMPARE(int(reqs.size()), 5);
    QVERIFY(containsHeader(reqs.at(0).rawHeaders, QByteArrayLiteral("Authorization: Bearer bearer-secret-1")));
    QCOMPARE(reqs.at(3).method, QByteArrayLiteral("POST"));
    QVERIFY(reqs.at(3).body.contains("CpuHigh"));
    QCOMPARE(reqs.at(4).method, QByteArrayLiteral("DELETE"));
    QCOMPARE(reqs.at(4).path, QByteArrayLiteral("/api/v2/silence/s1"));
}

void ObsOpsWorkbenchTest::testGrafanaMockServer() {
    ScopedMockServer server(QVector<MockHttpServer::Route>{
        {"GET", "/api/health", 200, QByteArrayLiteral("{\"database\":\"ok\",\"version\":\"11.0.0\"}")},
        {"GET", "/api/search", 200, QByteArrayLiteral("[{\"uid\":\"dash-1\",\"title\":\"API\",\"type\":\"dash-db\"}]")},
        {"GET", "/api/datasources", 200, QByteArrayLiteral("[{\"id\":1,\"name\":\"Loki\",\"type\":\"loki\"}]")},
        {"GET", "/api/v1/provisioning/alert-rules", 200, QByteArrayLiteral("[{\"uid\":\"r-1\",\"title\":\"ErrRate\"}]")},
        {"GET", "/api/dashboards/uid/dash-1", 200, QByteArrayLiteral("{\"dashboard\":{\"title\":\"API\"}}")}
    });
    QVERIFY(server.isListening());

    ConnectionProfile p = makeProfile(DatabaseKind::Grafana, server.port());
    p.user = QStringLiteral("admin");
    p.password = QStringLiteral("pw-123");
    p.database = QStringLiteral("2");

    QString summary, err;
    QVERIFY(testObsOpsConnection(p, &summary, &err, 5000));
    QCOMPARE(int(fetchGrafanaSearch(p, {}, &err, 5000).size()), 1);
    QCOMPARE(int(fetchGrafanaDataSources(p, &err, 5000).size()), 1);
    QCOMPARE(int(fetchGrafanaAlertRules(p, &err, 5000).size()), 1);
    const QByteArray dash = fetchGrafanaDashboardJson(p, QStringLiteral("dash-1"), &err, 5000);
    QVERIFY(dash.contains("API"));

    const auto reqs = server.requests();
    QVERIFY(containsHeader(reqs.at(0).rawHeaders, QByteArrayLiteral("Authorization: Basic ")));
    QVERIFY(containsHeader(reqs.at(0).rawHeaders, QByteArrayLiteral("X-Grafana-Org-Id: 2")));
}

void ObsOpsWorkbenchTest::testSentryMockServer() {
    ScopedMockServer server(QVector<MockHttpServer::Route>{
        {"GET", "/api/0/projects/", 200, QByteArrayLiteral("[{\"id\":\"1\",\"slug\":\"backend\",\"name\":\"Backend\",\"organization\":{\"slug\":\"org1\"}}]")},
        {"GET", "/api/0/projects/org1/backend/issues/", 200, QByteArrayLiteral("[{\"id\":\"55\",\"shortId\":\"BE-55\",\"title\":\"NullPtr\",\"status\":\"unresolved\",\"count\":\"9\"}]")},
        {"GET", "/api/0/issues/55/events/", 200, QByteArrayLiteral("[{\"id\":\"ev1\",\"eventID\":\"e-100\",\"title\":\"NullPtr\"}]")},
        {"PUT", "/api/0/issues/55/", 200, QByteArrayLiteral("{\"status\":\"resolved\"}")}
    });
    QVERIFY(server.isListening());

    ConnectionProfile p = makeProfile(DatabaseKind::Sentry, server.port());
    p.password = QStringLiteral("sntrys_token");

    QString summary, err;
    QVERIFY(testObsOpsConnection(p, &summary, &err, 5000));
    QCOMPARE(int(fetchSentryProjects(p, &err, 5000).size()), 1);
    QCOMPARE(int(fetchSentryIssues(p, QStringLiteral("org1"), QStringLiteral("backend"), {}, &err, 5000).size()), 1);
    QCOMPARE(int(fetchSentryEvents(p, QStringLiteral("55"), &err, 5000).size()), 1);
    QVERIFY(updateSentryIssueStatus(p, QStringLiteral("55"), QStringLiteral("resolved"), &err, 5000));
    QVERIFY(!updateSentryIssueStatus(p, QStringLiteral("55"), QStringLiteral("bogus"), &err, 5000));

    const auto reqs = server.requests();
    QCOMPARE(reqs.at(4).method, QByteArrayLiteral("PUT"));
    QCOMPARE(reqs.at(4).path, QByteArrayLiteral("/api/0/issues/55/"));
    QVERIFY(reqs.at(4).body.contains("resolved"));
}

void ObsOpsWorkbenchTest::testPyroscopeMockServerAndFallback() {
    ScopedMockServer primaryServer(QVector<MockHttpServer::Route>{
        {"GET", "/ready", 200, QByteArrayLiteral("ready")},
        {"GET", "/api/v1/apps", 200, QByteArrayLiteral("[{\"name\":\"gateway.cpu\"}]")},
        {"GET", "/pyroscope/render", 200, QByteArrayLiteral("{\"flamebearer\":{\"numTicks\":50,\"names\":[\"root\",\"fnA\"],\"levels\":[[0,50,0,0],[0,50,50,1]]}}")}
    });
    QVERIFY(primaryServer.isListening());
    ConnectionProfile p = makeProfile(DatabaseKind::Pyroscope, primaryServer.port());
    QString summary, err;
    QVERIFY(testObsOpsConnection(p, &summary, &err, 5000));
    const auto apps = fetchPyroscopeApps(p, &err, 5000);
    QCOMPARE(int(apps.size()), 1);
    QCOMPARE(apps.at(0).name, QStringLiteral("gateway.cpu"));
    const auto fb = fetchPyroscopeRender(p, QStringLiteral("gateway.cpu"), QStringLiteral("now-1h"), QStringLiteral("now"), &err, 5000);
    QCOMPARE(fb.numTicks, qint64(50));
    QCOMPARE(fb.topFunctions.at(0).functionName, QStringLiteral("fnA"));

    ScopedMockServer fallbackServer(QVector<MockHttpServer::Route>{
        {"GET", "/api/v1/apps", 404, QByteArrayLiteral("{\"error\":\"not found\"}")},
        {"POST", "/querier.v1.QuerierService/LabelValues", 200, QByteArrayLiteral("{\"names\":[\"orders\",\"billing\"]}")}
    });
    QVERIFY(fallbackServer.isListening());
    ConnectionProfile fp = makeProfile(DatabaseKind::Pyroscope, fallbackServer.port());
    const auto fApps = fetchPyroscopeApps(fp, &err, 5000);
    QCOMPARE(int(fApps.size()), 2);
    QCOMPARE(fApps.at(0).name, QStringLiteral("orders"));
}

void ObsOpsWorkbenchTest::testUnauthorizedRedactsSecret() {
    const QString secret = QStringLiteral("top-secret-password-xyz");
    const QByteArray body = QByteArrayLiteral("{\"message\":\"invalid token top-secret-password-xyz\"}");
    ScopedMockServer server(QVector<MockHttpServer::Route>{
        {"GET", "/api/v2/status", 401, body}
    });
    QVERIFY(server.isListening());
    ConnectionProfile p = makeProfile(DatabaseKind::Alertmanager, server.port());
    p.password = secret;

    QString summary, err;
    QVERIFY(!testObsOpsConnection(p, &summary, &err, 5000));
    QVERIFY(!err.isEmpty());
    QVERIFY(!err.contains(secret));
    QVERIFY(err.contains(QStringLiteral("401")));
}

void ObsOpsWorkbenchTest::testWorkbenchPaneSmoke() {
    const QVector<DatabaseKind> kinds{
        DatabaseKind::Alertmanager,
        DatabaseKind::Grafana,
        DatabaseKind::Sentry,
        DatabaseKind::Pyroscope
    };
    for (int i = 0; i < int(kinds.size()); ++i) {
        ConnectionProfile p = makeProfile(kinds.at(i), 9999);
        quesail::ui::ObsOpsWorkbenchPane pane(p);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("obsPrimaryTable")) != nullptr);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("obsSecondaryTable")) != nullptr);
        QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("obsDetailEdit")) != nullptr);
        QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("obsFilterInput")) != nullptr);
        quesail::ui::notifyThemeRefreshes();
    }
}

QTEST_MAIN(ObsOpsWorkbenchTest)
#include "obs_ops_workbench_test.moc"
