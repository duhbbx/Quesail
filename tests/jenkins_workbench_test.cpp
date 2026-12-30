// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/jenkins_workbench_pane.hpp"
#include "quesail/jenkins_client.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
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
    QList<QPair<QByteArray, QByteArray>> extraHeaders;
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
            {
                QMutexLocker locker(&mutex_);
                requests_.append(rec);
            }
            resp = handler_(rec);
        } else {
            resp.statusCode = 400;
            resp.body = QByteArrayLiteral("{\"message\":\"bad request\"}");
        }

        const QByteArray statusText = resp.statusCode == 201 ? QByteArrayLiteral("Created")
                                      : resp.statusCode == 200 ? QByteArrayLiteral("OK")
                                      : resp.statusCode == 401 ? QByteArrayLiteral("Unauthorized")
                                      : resp.statusCode == 404 ? QByteArrayLiteral("Not Found")
                                                               : QByteArrayLiteral("Error");
        QByteArray wire;
        wire += QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(resp.statusCode) + ' ' +
                statusText + QByteArrayLiteral("\r\n");
        wire += QByteArrayLiteral("Content-Type: ") + resp.contentType + QByteArrayLiteral("\r\n");
        for (int i = 0; i < int(resp.extraHeaders.size()); ++i) {
            wire += resp.extraHeaders.at(i).first + QByteArrayLiteral(": ") +
                    resp.extraHeaders.at(i).second + QByteArrayLiteral("\r\n");
        }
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
    p.driver = DatabaseKind::Jenkins;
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

QByteArray serverInfoFixture() {
    return QByteArrayLiteral(
        "{\"mode\":\"NORMAL\",\"nodeDescription\":\"Jenkins controller\",\"jobs\":["
        "{\"_class\":\"org.jenkinsci.plugins.workflow.job.WorkflowJob\","
        "\"name\":\"api-service\",\"fullName\":\"team/backend/api-service\","
        "\"url\":\"http://localhost:8080/job/team/job/backend/job/api-service/\","
        "\"color\":\"blue\"},"
        "{\"_class\":\"hudson.model.FreeStyleProject\","
        "\"name\":\"nightly-sync\",\"fullName\":\"nightly-sync\","
        "\"url\":\"http://localhost:8080/job/nightly-sync/\","
        "\"color\":\"red_anime\"},"
        "{\"_class\":\"com.cloudbees.hudson.plugins.folder.Folder\","
        "\"name\":\"team\",\"fullName\":\"team\","
        "\"url\":\"http://localhost:8080/job/team/\","
        "\"color\":\"\"}"
        "]}");
}

QByteArray buildsFixture() {
    return QByteArrayLiteral(
        "{\"builds\":["
        "{\"number\":42,\"result\":\"SUCCESS\",\"duration\":12500,"
        "\"timestamp\":1735600000000,\"building\":false,"
        "\"url\":\"http://localhost:8080/job/team/job/backend/job/api-service/42/\"},"
        "{\"number\":41,\"result\":\"FAILURE\",\"duration\":3100,"
        "\"timestamp\":1735596400000,\"building\":false,"
        "\"url\":\"http://localhost:8080/job/team/job/backend/job/api-service/41/\"}"
        "]}");
}

QByteArray crumbFixture() {
    return QByteArrayLiteral(
        "{\"crumbRequestField\":\"Jenkins-Crumb\",\"crumb\":\"abc123crumb\"}");
}

} // namespace

class JenkinsWorkbenchTest final : public QObject {
    Q_OBJECT
private slots:
    void testBaseUrlAndJobPathEncoding();
    void testJsonParsersAndTruncation();
    void testSecretRedaction();
    void testLoopbackAuthCrumbTriggerAndConsole();
    void testPaneSmokeFilterAndThemes();
    void testIconResourceExists();
};

void JenkinsWorkbenchTest::testBaseUrlAndJobPathEncoding() {
    ConnectionProfile p;
    p.driver = DatabaseKind::Jenkins;
    p.host = QStringLiteral("ci.example.com");
    p.port = 0;
    p.tls = false;
    QCOMPARE(buildJenkinsBaseUrl(p), QStringLiteral("http://ci.example.com:8080"));

    p.tls = true;
    p.port = 8443;
    p.host = QStringLiteral("ci.example.com/jenkins/");
    QCOMPARE(buildJenkinsBaseUrl(p), QStringLiteral("https://ci.example.com:8443/jenkins"));

    p.host = QStringLiteral("https://ci.example.com:9443/ci///");
    QCOMPARE(buildJenkinsBaseUrl(p), QStringLiteral("https://ci.example.com:9443/ci"));

    QCOMPARE(encodeJenkinsJobPath(QString{}), QString{});
    QCOMPARE(encodeJenkinsJobPath(QStringLiteral("///")), QString{});
    QCOMPARE(encodeJenkinsJobPath(QStringLiteral("simple-job")),
             QStringLiteral("/job/simple-job"));
    QCOMPARE(encodeJenkinsJobPath(QStringLiteral("team/backend/api build")),
             QStringLiteral("/job/team/job/backend/job/api%20build"));
    QCOMPARE(encodeJenkinsJobPath(QStringLiteral("/folder/sub #1/")),
             QStringLiteral("/job/folder/job/sub%20%231"));

    QVERIFY(isJenkinsFolderClass(QStringLiteral("com.cloudbees.hudson.plugins.folder.Folder")));
    QVERIFY(!isJenkinsFolderClass(QStringLiteral("org.jenkinsci.plugins.workflow.job.WorkflowJob")));
    QCOMPARE(jenkinsColorStateKey(QStringLiteral("blue")), QStringLiteral("success"));
    QCOMPARE(jenkinsColorStateKey(QStringLiteral("red_anime")), QStringLiteral("running"));
    QCOMPARE(jenkinsColorStateKey(QStringLiteral("yellow")), QStringLiteral("unstable"));
    QCOMPARE(jenkinsColorStateKey(QStringLiteral("aborted")), QStringLiteral("aborted"));
    QCOMPARE(jenkinsColorStateKey(QStringLiteral("disabled")), QStringLiteral("disabled"));
}

void JenkinsWorkbenchTest::testJsonParsersAndTruncation() {
    QString err;
    bool truncated = false;
    const JenkinsServerInfo info = parseJenkinsServerInfoJson(serverInfoFixture(), &err, &truncated);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(!truncated);
    QCOMPARE(info.mode, QStringLiteral("NORMAL"));
    QCOMPARE(int(info.jobs.size()), 3);
    QCOMPARE(info.jobs.at(0).fullName, QStringLiteral("team/backend/api-service"));
    QVERIFY(!info.jobs.at(0).isFolder);
    QVERIFY(info.jobs.at(1).isBuilding);
    QVERIFY(info.jobs.at(2).isFolder);

    // Build history parser caps at kJenkinsMaxBuilds (50)
    QByteArray manyBuilds = QByteArrayLiteral("{\"builds\":[");
    for (int i = 1; i <= 55; ++i) {
        if (i > 1) manyBuilds.append(',');
        manyBuilds.append(QByteArrayLiteral("{\"number\":"));
        manyBuilds.append(QByteArray::number(i));
        manyBuilds.append(QByteArrayLiteral(",\"result\":\"SUCCESS\",\"duration\":100,\"timestamp\":1,\"building\":false}"));
    }
    manyBuilds.append(QByteArrayLiteral("]}"));
    err.clear();
    truncated = false;
    const QVector<JenkinsBuild> builds = parseJenkinsBuildsJson(manyBuilds, &err, &truncated);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(truncated);
    QCOMPARE(int(builds.size()), kJenkinsMaxBuilds);

    // Crumb parser
    err.clear();
    const JenkinsCrumb crumb = parseJenkinsCrumbJson(crumbFixture(), &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(crumb.enabled);
    QCOMPARE(crumb.crumbRequestField, QStringLiteral("Jenkins-Crumb"));
    QCOMPARE(crumb.crumb, QStringLiteral("abc123crumb"));

    err.clear();
    const JenkinsCrumb badCrumb = parseJenkinsCrumbJson(QByteArrayLiteral("{\"crumb\":\"only\"}"), &err);
    QVERIFY(!badCrumb.enabled);
    QVERIFY(!err.isEmpty());
}

void JenkinsWorkbenchTest::testSecretRedaction() {
    ConnectionProfile p;
    p.user = QStringLiteral("ci-bot");
    p.password = QStringLiteral("s3cr3t-api-token-99");
    const QString b64 = QString::fromLatin1(
        (p.user + QLatin1Char(':') + p.password).toUtf8().toBase64());

    const QString raw = QStringLiteral(
        "Failed auth Authorization: Basic %1 user=%2:%3 token=%3 bearer abcDEF12345")
                            .arg(b64, p.user, p.password);
    const QString redacted = redactJenkinsSecrets(raw, p);
    QVERIFY(!redacted.contains(p.password));
    QVERIFY(!redacted.contains(b64));
    QVERIFY(!redacted.contains(QStringLiteral("abcDEF12345")));
    QVERIFY(redacted.contains(QStringLiteral("***")));
}

void JenkinsWorkbenchTest::testLoopbackAuthCrumbTriggerAndConsole() {
    std::atomic<bool> crumbEnabled{true};
    std::atomic<bool> failAuth{false};
    LoopbackHttpServer server([&](const RecordedRequest &req) {
        MockResponse r;
        if (failAuth.load()) {
            r.statusCode = 401;
            r.body = QByteArrayLiteral("{\"message\":\"Unauthorized token=my-super-secret-token\"}");
            return r;
        }
        if (req.target.startsWith(QByteArrayLiteral("/api/json"))) {
            r.body = serverInfoFixture();
            return r;
        }
        if (req.target.startsWith(QByteArrayLiteral("/job/team/job/backend/job/api-service/api/json"))) {
            r.body = buildsFixture();
            return r;
        }
        if (req.target == QByteArrayLiteral("/job/team/job/backend/job/api-service/42/consoleText")) {
            r.contentType = QByteArrayLiteral("text/plain; charset=utf-8");
            r.body = QByteArrayLiteral("Started by user ci-bot\nFinished: SUCCESS\n");
            return r;
        }
        if (req.target == QByteArrayLiteral("/crumbIssuer/api/json")) {
            if (!crumbEnabled.load()) {
                r.statusCode = 404;
                r.body = QByteArrayLiteral("Not Found");
                return r;
            }
            r.extraHeaders.append(qMakePair(QByteArrayLiteral("Set-Cookie"),
                                            QByteArrayLiteral("JSESSIONID=mock-session-1; Path=/")));
            r.body = crumbFixture();
            return r;
        }
        if (req.method == QByteArrayLiteral("POST") &&
            req.target == QByteArrayLiteral("/job/team/job/backend/job/api-service/build")) {
            r.statusCode = 201;
            r.extraHeaders.append(qMakePair(QByteArrayLiteral("Location"),
                                            QByteArrayLiteral("http://127.0.0.1/queue/item/77/")));
            r.body = QByteArray();
            return r;
        }
        r.statusCode = 404;
        r.body = QByteArrayLiteral("{\"message\":\"not found\"}");
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    // 1. Basic Auth when user is non-empty
    const ConnectionProfile basicProfile =
        makeProfile(server.port(), QStringLiteral("alice"), QStringLiteral("tok-123"));
    const JenkinsTestResult testRes = testJenkinsConnection(basicProfile);
    QVERIFY2(testRes.ok, qPrintable(testRes.error));
    QCOMPARE(testRes.jobCount, 3);
    const QByteArray expectedBasic =
        QByteArrayLiteral("Basic ") + QByteArrayLiteral("alice:tok-123").toBase64();
    QCOMPARE(server.recorded().last().headers.value(QByteArrayLiteral("authorization")),
             expectedBasic);

    // 2. Bearer Auth when user is empty + nested folder builds + console text
    server.clearRecorded();
    const ConnectionProfile bearerProfile =
        makeProfile(server.port(), {}, QStringLiteral("bearer-tok-xyz"));
    QString err;
    const QVector<JenkinsBuild> builds =
        fetchJenkinsJobBuilds(bearerProfile, QStringLiteral("team/backend/api-service"), &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(int(builds.size()), 2);
    QCOMPARE(server.recorded().last().headers.value(QByteArrayLiteral("authorization")),
             QByteArrayLiteral("Bearer bearer-tok-xyz"));

    const JenkinsConsoleLog log =
        fetchJenkinsConsoleText(bearerProfile, QStringLiteral("team/backend/api-service"), 42);
    QVERIFY2(log.ok, qPrintable(log.error));
    QVERIFY(log.text.contains(QStringLiteral("Finished: SUCCESS")));

    // 3. Read-only blocks triggerBuild without sending any HTTP request
    server.clearRecorded();
    ConnectionProfile roProfile = basicProfile;
    roProfile.readOnly = true;
    const JenkinsOpResult roRes =
        triggerJenkinsBuild(roProfile, QStringLiteral("team/backend/api-service"));
    QVERIFY(!roRes.ok);
    QVERIFY(server.recorded().isEmpty());

    // 4. CSRF crumb + session cookie + POST trigger build (201 Created)
    server.clearRecorded();
    const JenkinsOpResult trigRes =
        triggerJenkinsBuild(basicProfile, QStringLiteral("team/backend/api-service"));
    QVERIFY2(trigRes.ok, qPrintable(trigRes.error));
    QCOMPARE(trigRes.statusCode, 201);
    QVERIFY(trigRes.queueUrl.contains(QStringLiteral("/queue/item/77/")));
    const QVector<RecordedRequest> reqs = server.recorded();
    QCOMPARE(int(reqs.size()), 2);
    QCOMPARE(reqs.at(0).target, QByteArrayLiteral("/crumbIssuer/api/json"));
    QCOMPARE(reqs.at(1).method, QByteArrayLiteral("POST"));
    QCOMPARE(reqs.at(1).headers.value(QByteArrayLiteral("jenkins-crumb")),
             QByteArrayLiteral("abc123crumb"));
    QVERIFY(reqs.at(1).headers.value(QByteArrayLiteral("cookie"))
                .contains(QByteArrayLiteral("JSESSIONID=mock-session-1")));

    // 5. CSRF disabled (crumbIssuer returns 404) still allows POST /build
    crumbEnabled.store(false);
    server.clearRecorded();
    const JenkinsOpResult noCrumbRes =
        triggerJenkinsBuild(basicProfile, QStringLiteral("team/backend/api-service"));
    QVERIFY2(noCrumbRes.ok, qPrintable(noCrumbRes.error));

    // 6. Secret redaction on HTTP 401 errors
    failAuth.store(true);
    const ConnectionProfile secretProfile =
        makeProfile(server.port(), QStringLiteral("alice"), QStringLiteral("my-super-secret-token"));
    const JenkinsTestResult authFail = testJenkinsConnection(secretProfile);
    QVERIFY(!authFail.ok);
    QVERIFY(!authFail.error.contains(QStringLiteral("my-super-secret-token")));
    QVERIFY(authFail.error.contains(QStringLiteral("***")));
}

void JenkinsWorkbenchTest::testPaneSmokeFilterAndThemes() {
    LoopbackHttpServer server([](const RecordedRequest &req) {
        MockResponse r;
        if (req.target.startsWith(QByteArrayLiteral("/api/json"))) {
            r.body = serverInfoFixture();
        } else if (req.target.startsWith(QByteArrayLiteral("/job/team/job/backend/job/api-service/api/json"))) {
            r.body = buildsFixture();
        } else if (req.target == QByteArrayLiteral("/job/team/job/backend/job/api-service/42/consoleText")) {
            r.contentType = QByteArrayLiteral("text/plain; charset=utf-8");
            r.body = QByteArrayLiteral("[INFO] Build #42 ok\nFinished: SUCCESS\n");
        } else if (req.target.startsWith(QByteArrayLiteral("/job/nightly-sync/api/json"))) {
            r.body = QByteArrayLiteral("{\"builds\":[]}");
        } else {
            r.statusCode = 404;
            r.body = QByteArrayLiteral("{}");
        }
        return r;
    });
    QVERIFY(server.start());
    const auto stopGuard = qScopeGuard([&server]() { server.stop(); });

    const ConnectionProfile profile =
        makeProfile(server.port(), QStringLiteral("dev"), QStringLiteral("tok"));
    JenkinsWorkbenchPane pane(profile);
    pane.resize(960, 640);
    pane.show();

    QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("jenkinsFilterInput")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("jenkinsJobsTable")) != nullptr);
    QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("jenkinsBuildsTable")) != nullptr);
    QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("jenkinsConsoleEdit")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("jenkinsTriggerBtn")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("jenkinsRefreshBtn")) != nullptr);
    QVERIFY(pane.findChild<QPushButton *>(QStringLiteral("jenkinsCopyLogBtn")) != nullptr);

    pane.refreshAll();
    QVERIFY(waitUntil([&pane]() { return pane.jobsTable()->rowCount() == 3; }));
    QVERIFY(waitUntil([&pane]() { return pane.buildsTable()->rowCount() == 2; }));
    QVERIFY(waitUntil([&pane]() {
        return pane.consoleEdit()->toPlainText().contains(QStringLiteral("Build #42 ok"));
    }));
    QVERIFY(pane.triggerButton()->isEnabled());

    // Copy log button copies console text to clipboard
    pane.copyLogButton()->click();
    QVERIFY(QGuiApplication::clipboard()->text().contains(QStringLiteral("Build #42 ok")));

    // Filter narrows jobs table
    pane.filterInput()->setText(QStringLiteral("nightly"));
    QCOMPARE(pane.jobsTable()->rowCount(), 1);
    QCOMPARE(pane.jobsTable()->item(0, 0)->text(), QStringLiteral("nightly-sync"));

    // Clear filter restores all jobs
    pane.filterInput()->clear();
    QCOMPARE(pane.jobsTable()->rowCount(), 3);

    // Folder row disables trigger button
    pane.jobsTable()->selectRow(2);
    QVERIFY(!pane.triggerButton()->isEnabled());

    // Read-only profile always disables trigger button
    ConnectionProfile roProfile = profile;
    roProfile.readOnly = true;
    JenkinsWorkbenchPane roPane(roProfile);
    QVERIFY(!roPane.triggerButton()->isEnabled());

    // Cycle built-in themes cleanly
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

void JenkinsWorkbenchTest::testIconResourceExists() {
    QVERIFY(QFile::exists(QStringLiteral(":/database-icons/jenkins.png")));
}

QTEST_MAIN(JenkinsWorkbenchTest)
#include "jenkins_workbench_test.moc"
