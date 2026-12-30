// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/chrome_buttons.hpp"
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/devops_platform_workbench_pane.hpp"
#include "../apps/desktop/select.hpp"
#include <QComboBox>
#include "quesail/devops_platform_client.hpp"
#include "quesail/types.hpp"
#include "quesail/ui_theme.hpp"

#include <QByteArray>
#include <QHash>
#include <QHostAddress>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QToolButton>
#include <QtTest>

#include <functional>

using namespace quesail;
using namespace quesail::ui;

namespace {

struct RecordedRequest {
    QByteArray method;
    QByteArray target;
    QHash<QByteArray, QByteArray> headers;
    QByteArray body;
};

struct MockResponse {
    int statusCode = 200;
    QByteArray reason = QByteArrayLiteral("OK");
    QByteArray contentType = QByteArrayLiteral("application/json");
    QByteArray body;
};

class LoopbackHttpServer final : public QObject {
    Q_OBJECT
public:
    using Handler = std::function<MockResponse(const RecordedRequest &)>;

    explicit LoopbackHttpServer(Handler handler)
        : handler_(std::move(handler)) {}

    bool start() {
        moveToThread(&thread_);
        bool ok = false;
        QObject::connect(&thread_, &QThread::finished, this, [this]() {
            if (server_) {
                server_->close();
                delete server_;
                server_ = nullptr;
            }
        }, Qt::DirectConnection);
        thread_.start();
        QMetaObject::invokeMethod(this, [this, &ok]() {
            server_ = new QTcpServer();
            QObject::connect(server_, &QTcpServer::newConnection, this, [this]() {
                while (server_->hasPendingConnections()) {
                    QTcpSocket *sock = server_->nextPendingConnection();
                    handleSocket(sock);
                }
            });
            ok = server_->listen(QHostAddress::LocalHost, 0);
            if (ok)
                port_ = server_->serverPort();
        }, Qt::BlockingQueuedConnection);
        return ok;
    }

    void stop() {
        if (!thread_.isRunning())
            return;
        QMetaObject::invokeMethod(this, [this]() {
            if (server_)
                server_->close();
        }, Qt::BlockingQueuedConnection);
        thread_.quit();
        thread_.wait(3000);
    }

    ~LoopbackHttpServer() override {
        stop();
    }

    quint16 port() const { return port_; }

    QVector<RecordedRequest> requests() const {
        QMutexLocker locker(&mu_);
        return recorded_;
    }

    void clearRequests() {
        QMutexLocker locker(&mu_);
        recorded_.clear();
    }

private:
    void handleSocket(QTcpSocket *sock) {
        auto buffer = std::make_shared<QByteArray>();
        auto responded = std::make_shared<bool>(false);
        QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        QObject::connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buffer, responded]() {
            if (*responded)
                return;
            buffer->append(sock->readAll());
            const int headerEnd = buffer->indexOf("\r\n\r\n");
            if (headerEnd < 0)
                return;

            const QByteArray headerBlock = buffer->left(headerEnd);
            const QList<QByteArray> lines = headerBlock.split('\n');
            if (lines.isEmpty())
                return;

            const QList<QByteArray> startParts = lines.at(0).trimmed().split(' ');
            if (int(startParts.size()) < 2)
                return;

            RecordedRequest req;
            req.method = startParts.at(0).trimmed();
            req.target = startParts.at(1).trimmed();

            int contentLength = 0;
            for (int i = 1; i < int(lines.size()); ++i) {
                const QByteArray line = lines.at(i).trimmed();
                const int colon = line.indexOf(':');
                if (colon <= 0)
                    continue;
                const QByteArray key = line.left(colon).trimmed().toLower();
                const QByteArray val = line.mid(colon + 1).trimmed();
                req.headers.insert(key, val);
                if (key == "content-length")
                    contentLength = val.toInt();
            }

            const int totalNeeded = headerEnd + 4 + contentLength;
            if (int(buffer->size()) < totalNeeded)
                return;

            *responded = true;
            req.body = buffer->mid(headerEnd + 4, contentLength);
            {
                QMutexLocker locker(&mu_);
                recorded_.append(req);
            }

            const MockResponse resp = handler_ ? handler_(req) : MockResponse{};
            QByteArray wire;
            wire.append("HTTP/1.1 ");
            wire.append(QByteArray::number(resp.statusCode));
            wire.append(' ');
            wire.append(resp.reason);
            wire.append("\r\nContent-Type: ");
            wire.append(resp.contentType);
            wire.append("\r\nContent-Length: ");
            wire.append(QByteArray::number(int(resp.body.size())));
            wire.append("\r\nConnection: close\r\n\r\n");
            wire.append(resp.body);
            sock->write(wire);
            sock->flush();
            sock->disconnectFromHost();
        });
    }

    Handler handler_;
    QThread thread_;
    QTcpServer *server_ = nullptr;
    quint16 port_ = 0;
    mutable QMutex mu_;
    QVector<RecordedRequest> recorded_;
};

QByteArray sampleArgoAppsJson() {
    return QByteArrayLiteral(
        "{\"items\":["
        "{\"metadata\":{\"name\":\"payments-api\"},"
        "\"spec\":{\"project\":\"core\",\"destination\":{\"server\":\"https://kubernetes.default.svc\",\"namespace\":\"prod\"},"
        "\"source\":{\"repoURL\":\"https://git.example.com/infra\",\"path\":\"apps/payments\",\"targetRevision\":\"main\"}},"
        "\"status\":{\"sync\":{\"status\":\"Synced\",\"revision\":\"abc123def456789\"},"
        "\"health\":{\"status\":\"Healthy\",\"message\":\"ok\"},"
        "\"operationState\":{\"phase\":\"Succeeded\",\"message\":\"successfully synced\"}}},"
        "{\"metadata\":{\"name\":\"billing-worker\"},"
        "\"spec\":{\"project\":\"finance\",\"destination\":{\"server\":\"https://kubernetes.default.svc\",\"namespace\":\"staging\"},"
        "\"source\":{\"repoURL\":\"https://git.example.com/infra\",\"path\":\"apps/billing\",\"targetRevision\":\"main\"}},"
        "\"status\":{\"sync\":{\"status\":\"OutOfSync\",\"revision\":\"9876543210fed\"},"
        "\"health\":{\"status\":\"Degraded\",\"message\":\"1 pod CrashLoopBackOff\"}}}"
        "]}");
}

QByteArray sampleArgoTreeJson() {
    return QByteArrayLiteral(
        "{\"nodes\":["
        "{\"group\":\"apps\",\"version\":\"v1\",\"kind\":\"Deployment\",\"namespace\":\"prod\","
        "\"name\":\"payments-api\",\"uid\":\"u-1\",\"health\":{\"status\":\"Healthy\",\"message\":\"ready\"}},"
        "{\"group\":\"\",\"version\":\"v1\",\"kind\":\"Pod\",\"namespace\":\"prod\","
        "\"name\":\"payments-api-7f9c\",\"uid\":\"u-2\",\"health\":{\"status\":\"Healthy\"},"
        "\"parentRefs\":[{\"kind\":\"ReplicaSet\",\"name\":\"payments-api-rs\"}]}"
        "]}");
}

QByteArray sampleArgoSingleAppJson(const char *syncStatus, const char *healthStatus) {
    QByteArray out = QByteArrayLiteral(
        "{\"metadata\":{\"name\":\"payments-api\"},"
        "\"spec\":{\"project\":\"core\",\"destination\":{\"namespace\":\"prod\"}},"
        "\"status\":{\"sync\":{\"status\":\"");
    out.append(syncStatus);
    out.append(QByteArrayLiteral("\",\"revision\":\"deadbeef1234\"},\"health\":{\"status\":\""));
    out.append(healthStatus);
    out.append(QByteArrayLiteral("\"}}}")) ;
    return out;
}

QByteArray sampleKeycloakTokenJson() {
    return QByteArrayLiteral("{\"access_token\":\"kc-ephemeral-jwt-999\",\"token_type\":\"Bearer\",\"expires_in\":60}");
}

QByteArray sampleKeycloakOidcJson(const QByteArray &realm) {
    QByteArray out = QByteArrayLiteral("{\"issuer\":\"http://127.0.0.1/realms/");
    out.append(realm);
    out.append(QByteArrayLiteral(
        "\",\"authorization_endpoint\":\"http://127.0.0.1/realms/"));
    out.append(realm);
    out.append(QByteArrayLiteral(
        "/protocol/openid-connect/auth\",\"token_endpoint\":\"http://127.0.0.1/realms/"));
    out.append(realm);
    out.append(QByteArrayLiteral(
        "/protocol/openid-connect/token\",\"userinfo_endpoint\":\"http://127.0.0.1/realms/"));
    out.append(realm);
    out.append(QByteArrayLiteral(
        "/protocol/openid-connect/userinfo\",\"jwks_uri\":\"http://127.0.0.1/realms/"));
    out.append(realm);
    out.append(QByteArrayLiteral(
        "/protocol/openid-connect/certs\",\"end_session_endpoint\":\"http://127.0.0.1/realms/"));
    out.append(realm);
    out.append(QByteArrayLiteral("/protocol/openid-connect/logout\"}"));
    return out;
}

QByteArray sampleKeycloakRealmsJson() {
    return QByteArrayLiteral(
        "[{\"realm\":\"master\",\"displayName\":\"Keycloak\",\"enabled\":true},"
        "{\"realm\":\"quesail\",\"displayName\":\"Quesail Corp\",\"enabled\":true}]");
}

QByteArray sampleKeycloakClientsJson() {
    return QByteArrayLiteral(
        "[{\"id\":\"c-1\",\"clientId\":\"admin-cli\",\"name\":\"Admin CLI\","
        "\"protocol\":\"openid-connect\",\"enabled\":true,\"publicClient\":true,\"rootUrl\":\"\"},"
        "{\"id\":\"c-2\",\"clientId\":\"web-portal\",\"name\":\"Web Portal\","
        "\"protocol\":\"openid-connect\",\"enabled\":false,\"publicClient\":false,\"rootUrl\":\"https://app.example.com\"}]");
}

QByteArray sampleKeycloakUsersJson(const QByteArray &search) {
    if (!search.isEmpty() && search.toLower().contains("bob")) {
        return QByteArrayLiteral(
            "[{\"id\":\"u-2\",\"username\":\"bob\",\"email\":\"bob@example.com\","
            "\"firstName\":\"Bob\",\"lastName\":\"Lin\",\"enabled\":true,"
            "\"emailVerified\":false,\"createdTimestamp\":1700001000000}]");
    }
    return QByteArrayLiteral(
        "[{\"id\":\"u-1\",\"username\":\"alice\",\"email\":\"alice@example.com\","
        "\"firstName\":\"Alice\",\"lastName\":\"Chen\",\"enabled\":true,"
        "\"emailVerified\":true,\"createdTimestamp\":1700000000000},"
        "{\"id\":\"u-2\",\"username\":\"bob\",\"email\":\"bob@example.com\","
        "\"firstName\":\"Bob\",\"lastName\":\"Lin\",\"enabled\":false,"
        "\"emailVerified\":false,\"createdTimestamp\":1700001000000}]");
}

QByteArray sampleKeycloakRolesJson() {
    return QByteArrayLiteral(
        "[{\"id\":\"r-1\",\"name\":\"admin\",\"description\":\"Administrator\",\"composite\":true,\"clientRole\":false},"
        "{\"id\":\"r-2\",\"name\":\"viewer\",\"description\":\"Read only\",\"composite\":false,\"clientRole\":true}]");
}

bool hasEllipsis(const QString &text) {
    return text.contains(QChar(0x2026)) || text.contains(QStringLiteral("..."));
}

} // namespace

class DevopsPlatformWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void urlBuildersAndRedaction() {
        ConnectionProfile p;
        p.driver = DatabaseKind::ArgoCd;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 8443;
        p.tls = true;
        QCOMPARE(buildDevopsBaseUrl(p), QStringLiteral("https://127.0.0.1:8443"));
        QCOMPARE(buildArgoCdVersionUrl(p), QStringLiteral("https://127.0.0.1:8443/api/v1/version"));
        QCOMPARE(buildArgoCdApplicationsUrl(p), QStringLiteral("https://127.0.0.1:8443/api/v1/applications"));
        QCOMPARE(buildArgoCdResourceTreeUrl(p, QStringLiteral("my app")),
                 QStringLiteral("https://127.0.0.1:8443/api/v1/applications/my%20app/resource-tree"));
        QCOMPARE(buildArgoCdApplicationRefreshUrl(p, QStringLiteral("payments-api"), true),
                 QStringLiteral("https://127.0.0.1:8443/api/v1/applications/payments-api?refresh=hard"));
        QCOMPARE(buildArgoCdApplicationSyncUrl(p, QStringLiteral("payments-api")),
                 QStringLiteral("https://127.0.0.1:8443/api/v1/applications/payments-api/sync"));

        p.host = QStringLiteral("http://kc.internal:8080/auth/");
        p.port = 443;
        p.driver = DatabaseKind::Keycloak;
        p.database = QStringLiteral("acme");
        QCOMPARE(buildDevopsBaseUrl(p), QStringLiteral("http://kc.internal:8080/auth"));
        QCOMPARE(resolveKeycloakRealm(p), QStringLiteral("acme"));
        QCOMPARE(buildKeycloakOidcDiscoveryUrl(p),
                 QStringLiteral("http://kc.internal:8080/auth/realms/acme/.well-known/openid-configuration"));
        QCOMPARE(buildKeycloakTokenUrl(p),
                 QStringLiteral("http://kc.internal:8080/auth/realms/master/protocol/openid-connect/token"));
        QCOMPARE(buildKeycloakRealmsUrl(p),
                 QStringLiteral("http://kc.internal:8080/auth/admin/realms"));
        QCOMPARE(buildKeycloakClientsUrl(p),
                 QStringLiteral("http://kc.internal:8080/auth/admin/realms/acme/clients"));
        const QString usersUrl = buildKeycloakUsersUrl(p, QStringLiteral("quesail"), QStringLiteral("alice smith"), 50);
        QVERIFY(usersUrl.startsWith(QStringLiteral("http://kc.internal:8080/auth/admin/realms/quesail/users?")));
        QVERIFY(usersUrl.contains(QStringLiteral("search=alice")));
        QVERIFY(usersUrl.contains(QStringLiteral("max=50")));
        QCOMPARE(buildKeycloakRolesUrl(p, QStringLiteral("quesail")),
                 QStringLiteral("http://kc.internal:8080/auth/admin/realms/quesail/roles"));

        p.host = QStringLiteral("::1");
        p.port = 9000;
        p.tls = false;
        QCOMPARE(buildDevopsBaseUrl(p), QStringLiteral("http://[::1]:9000"));

        const QString secret = QStringLiteral("super-secret-token-123");
        const QString redacted = redactDevopsSecret(QStringLiteral("Failed with super-secret-token-123"), secret);
        QVERIFY(!redacted.contains(secret));
        QVERIFY(redacted.contains(QStringLiteral("***")));
    }

    void argoCdParsers() {
        QString err;
        QCOMPARE(parseArgoCdVersionJson(QByteArrayLiteral("{\"Version\":\"v2.12.3\"}"), &err),
                 QStringLiteral("v2.12.3"));
        QVERIFY(err.isEmpty());

        bool truncated = false;
        const auto apps = parseArgoCdApplicationsJson(sampleArgoAppsJson(), &truncated, &err);
        QVERIFY(err.isEmpty());
        QVERIFY(!truncated);
        QCOMPARE(int(apps.size()), 2);
        QCOMPARE(apps.at(0).name, QStringLiteral("payments-api"));
        QCOMPARE(apps.at(0).project, QStringLiteral("core"));
        QCOMPARE(apps.at(0).namespaceName, QStringLiteral("prod"));
        QCOMPARE(apps.at(0).syncStatus, QStringLiteral("Synced"));
        QCOMPARE(apps.at(0).healthStatus, QStringLiteral("Healthy"));
        QCOMPARE(apps.at(0).operationPhase, QStringLiteral("Succeeded"));
        QCOMPARE(apps.at(1).syncStatus, QStringLiteral("OutOfSync"));
        QCOMPARE(apps.at(1).healthStatus, QStringLiteral("Degraded"));

        const auto nodes = parseArgoCdResourceTreeJson(sampleArgoTreeJson(), &truncated, &err);
        QVERIFY(err.isEmpty());
        QVERIFY(!truncated);
        QCOMPARE(int(nodes.size()), 2);
        QCOMPARE(nodes.at(0).kind, QStringLiteral("Deployment"));
        QCOMPARE(nodes.at(1).parentRefsSummary, QStringLiteral("ReplicaSet/payments-api-rs"));

        // Invalid JSON produces error message
        QString badErr;
        const auto badApps = parseArgoCdApplicationsJson(QByteArrayLiteral("not-json"), nullptr, &badErr);
        QVERIFY(badApps.isEmpty());
        QVERIFY(!badErr.isEmpty());
    }

    void keycloakParsers() {
        QString err;
        QCOMPARE(parseKeycloakAccessTokenJson(sampleKeycloakTokenJson(), &err),
                 QStringLiteral("kc-ephemeral-jwt-999"));
        QVERIFY(err.isEmpty());

        const auto oidc = parseKeycloakOidcDiscoveryJson(sampleKeycloakOidcJson(QByteArrayLiteral("quesail")), &err);
        QVERIFY(oidc.ok);
        QVERIFY(err.isEmpty());
        QVERIFY(oidc.issuer.endsWith(QStringLiteral("/realms/quesail")));
        QVERIFY(oidc.tokenEndpoint.contains(QStringLiteral("/protocol/openid-connect/token")));

        const auto realms = parseKeycloakRealmsJson(sampleKeycloakRealmsJson(), &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(realms.size()), 2);
        QCOMPARE(realms.at(1).realm, QStringLiteral("quesail"));

        const auto clients = parseKeycloakClientsJson(sampleKeycloakClientsJson(), nullptr, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(clients.size()), 2);
        QCOMPARE(clients.at(0).clientId, QStringLiteral("admin-cli"));
        QVERIFY(clients.at(0).publicClient);
        QVERIFY(!clients.at(1).enabled);

        const auto users = parseKeycloakUsersJson(sampleKeycloakUsersJson(QByteArray()), nullptr, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(users.size()), 2);
        QCOMPARE(users.at(0).username, QStringLiteral("alice"));
        QCOMPARE(users.at(0).createdTimestampMs, qint64(1700000000000));
        QVERIFY(users.at(0).emailVerified);

        const auto roles = parseKeycloakRolesJson(sampleKeycloakRolesJson(), nullptr, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(roles.size()), 2);
        QCOMPARE(roles.at(0).name, QStringLiteral("admin"));
        QVERIFY(roles.at(0).composite);
        QVERIFY(roles.at(1).clientRole);

        QString errJsonMsg;
        const auto errUsers = parseKeycloakUsersJson(
            QByteArrayLiteral("{\"error\":\"HTTP 403 Forbidden\"}"), nullptr, &errJsonMsg);
        QVERIFY(errUsers.isEmpty());
        QCOMPARE(errJsonMsg, QStringLiteral("HTTP 403 Forbidden"));
    }

    void argoCdLoopbackClient() {
        const QString token = QStringLiteral("argo-secret-tok-777");
        LoopbackHttpServer server([token](const RecordedRequest &req) -> MockResponse {
            MockResponse r;
            if (req.headers.value("authorization") != QByteArray("Bearer ") + token.toUtf8()) {
                r.statusCode = 401;
                r.reason = QByteArrayLiteral("Unauthorized");
                const QByteArray provided = req.headers.value("authorization").mid(7);
                r.body = QByteArrayLiteral("{\"message\":\"invalid token ") + provided + QByteArrayLiteral("\"}");
                return r;
            }
            if (req.method == "GET" && req.target == "/api/v1/version") {
                r.body = QByteArrayLiteral("{\"Version\":\"v2.13.0\"}");
                return r;
            }
            if (req.method == "GET" && req.target == "/api/v1/applications") {
                r.body = sampleArgoAppsJson();
                return r;
            }
            if (req.method == "GET" && req.target == "/api/v1/applications/payments-api/resource-tree") {
                r.body = sampleArgoTreeJson();
                return r;
            }
            if (req.method == "GET" && req.target == "/api/v1/applications/payments-api?refresh=hard") {
                r.body = sampleArgoSingleAppJson("Synced", "Healthy");
                return r;
            }
            if (req.method == "POST" && req.target == "/api/v1/applications/payments-api/sync") {
                r.body = sampleArgoSingleAppJson("Synced", "Progressing");
                return r;
            }
            r.statusCode = 404;
            r.reason = QByteArrayLiteral("Not Found");
            r.body = QByteArrayLiteral("{\"message\":\"not found\"}");
            return r;
        });
        QVERIFY(server.start());
        const auto guard = qScopeGuard([&server]() { server.stop(); });

        ConnectionProfile p;
        p.driver = DatabaseKind::ArgoCd;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.password = token;

        QString summary, err;
        QVERIFY(testDevopsPlatformConnection(p, &summary, &err, 5000));
        QVERIFY(summary.contains(QStringLiteral("v2.13.0")));

        const auto apps = listArgoCdApplications(p, nullptr, &err, 5000);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(apps.size()), 2);

        const auto tree = fetchArgoCdResourceTree(p, QStringLiteral("payments-api"), nullptr, &err, 5000);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tree.size()), 2);

        const auto refreshRes = refreshArgoCdApplication(p, QStringLiteral("payments-api"), true, 5000);
        QVERIFY(refreshRes.ok);
        QCOMPARE(refreshRes.syncStatus, QStringLiteral("Synced"));

        const auto syncRes = syncArgoCdApplication(p, QStringLiteral("payments-api"), true, true, 5000);
        QVERIFY(syncRes.ok);
        QCOMPARE(syncRes.healthStatus, QStringLiteral("Progressing"));

        // Verify POST body contained prune/dryRun flags
        const auto reqs = server.requests();
        bool sawSyncPost = false;
        for (int i = 0; i < int(reqs.size()); ++i) {
            if (reqs.at(i).method == "POST" && reqs.at(i).target == "/api/v1/applications/payments-api/sync") {
                sawSyncPost = true;
                QVERIFY(reqs.at(i).body.contains("\"prune\":true"));
                QVERIFY(reqs.at(i).body.contains("\"dryRun\":true"));
            }
        }
        QVERIFY(sawSyncPost);

        // Verify secret redaction on 401 error
        ConnectionProfile bad = p;
        bad.password = QStringLiteral("wrong-secret");
        QString badErr;
        QVERIFY(!testDevopsPlatformConnection(bad, nullptr, &badErr, 5000));
        QVERIFY(!badErr.contains(token));
        QVERIFY(!badErr.contains(QStringLiteral("wrong-secret")));
    }

    void keycloakLoopbackClientBearerAndPasswordGrant() {
        const QString adminPass = QStringLiteral("kc-admin-pass+1&2");
        const QString expectedToken = QStringLiteral("kc-ephemeral-jwt-999");

        LoopbackHttpServer server([expectedToken](const RecordedRequest &req) -> MockResponse {
            MockResponse r;
            if (req.method == "POST" && req.target == "/realms/master/protocol/openid-connect/token") {
                if (!req.body.contains("grant_type=password") ||
                    !req.body.contains("client_id=admin-cli") ||
                    !req.body.contains("username=admin") ||
                    !req.body.contains("password=kc-admin-pass%2B1%262")) {
                    r.statusCode = 401;
                    r.reason = QByteArrayLiteral("Unauthorized");
                    r.body = QByteArrayLiteral("{\"error\":\"invalid_grant\",\"error_description\":\"bad nope-secret-val\"}");
                    return r;
                }
                r.body = sampleKeycloakTokenJson();
                return r;
            }
            if (req.method == "GET" && req.target == "/realms/quesail/.well-known/openid-configuration") {
                r.body = sampleKeycloakOidcJson(QByteArrayLiteral("quesail"));
                return r;
            }
            if (req.headers.value("authorization") != QByteArray("Bearer ") + expectedToken.toUtf8()) {
                r.statusCode = 401;
                r.reason = QByteArrayLiteral("Unauthorized");
                r.body = QByteArrayLiteral("{\"error\":\"HTTP 401 Unauthorized\"}");
                return r;
            }
            if (req.target == "/admin/realms") {
                r.body = sampleKeycloakRealmsJson();
                return r;
            }
            if (req.target == "/admin/realms/quesail/clients") {
                r.body = sampleKeycloakClientsJson();
                return r;
            }
            if (req.target.startsWith("/admin/realms/quesail/users")) {
                r.body = sampleKeycloakUsersJson(req.target);
                return r;
            }
            if (req.target == "/admin/realms/quesail/roles") {
                r.body = sampleKeycloakRolesJson();
                return r;
            }
            r.statusCode = 404;
            r.reason = QByteArrayLiteral("Not Found");
            return r;
        });
        QVERIFY(server.start());
        const auto guard = qScopeGuard([&server]() { server.stop(); });

        // 1) Password-grant mode
        ConnectionProfile pw;
        pw.driver = DatabaseKind::Keycloak;
        pw.host = QStringLiteral("127.0.0.1");
        pw.port = server.port();
        pw.tls = false;
        pw.database = QStringLiteral("quesail");
        pw.user = QStringLiteral("admin");
        pw.password = adminPass;

        QString summary, err;
        QVERIFY(testDevopsPlatformConnection(pw, &summary, &err, 5000));
        QVERIFY(summary.contains(QStringLiteral("quesail")));

        const auto oidc = fetchKeycloakOidcDiscovery(pw, QStringLiteral("quesail"), 5000);
        QVERIFY(oidc.ok);
        QVERIFY(oidc.jwksUri.contains(QStringLiteral("/certs")));

        const auto clients = listKeycloakClients(pw, QStringLiteral("quesail"), QString(), nullptr, &err, 5000);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(clients.size()), 2);

        const auto users = listKeycloakUsers(pw, QStringLiteral("quesail"), QStringLiteral("bob"), QString(), nullptr, &err, 5000);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(users.size()), 1);
        QCOMPARE(users.at(0).username, QStringLiteral("bob"));

        const auto roles = listKeycloakRoles(pw, QStringLiteral("quesail"), QString(), nullptr, &err, 5000);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(roles.size()), 2);

        // 2) Direct Bearer mode (empty username must NOT call /token)
        server.clearRequests();
        ConnectionProfile bearer = pw;
        bearer.user.clear();
        bearer.password = expectedToken;
        const auto realms = listKeycloakRealms(bearer, QString(), &err, 5000);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(realms.size()), 2);
        const auto bearerReqs = server.requests();
        for (int i = 0; i < int(bearerReqs.size()); ++i) {
            QVERIFY(!bearerReqs.at(i).target.contains("/protocol/openid-connect/token"));
        }

        // 3) Password redaction on failure
        ConnectionProfile wrong = pw;
        wrong.password = QStringLiteral("nope-secret-val");
        QString wrongErr;
        QVERIFY(exchangeKeycloakAccessToken(wrong, &wrongErr, 5000).isEmpty());
        QVERIFY(!wrongErr.contains(adminPass));
        QVERIFY(!wrongErr.contains(QStringLiteral("nope-secret-val")));
    }

    void argoCdPaneSmokeTest() {
        LoopbackHttpServer server([](const RecordedRequest &req) -> MockResponse {
            MockResponse r;
            if (req.target == "/api/v1/applications") {
                r.body = sampleArgoAppsJson();
                return r;
            }
            if (req.target == "/api/v1/applications/payments-api/resource-tree") {
                r.body = sampleArgoTreeJson();
                return r;
            }
            if (req.target == "/api/v1/applications/payments-api?refresh=hard") {
                r.body = sampleArgoSingleAppJson("Synced", "Healthy");
                return r;
            }
            r.statusCode = 404;
            return r;
        });
        QVERIFY(server.start());
        const auto guard = qScopeGuard([&server]() { server.stop(); });

        ConnectionProfile p;
        p.driver = DatabaseKind::ArgoCd;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.password = QStringLiteral("tok");

        DevopsPlatformWorkbenchPane pane(p);
        QVERIFY(pane.isArgoCdMode());
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("doPrimaryTable")) != nullptr);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("doSecondaryTable")) != nullptr);
        QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("doFilterInput")) != nullptr);
        QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("doDetailEdit")) != nullptr);

        // Action labels must not contain ellipsis
        const auto buttons = pane.findChildren<QToolButton *>();
        for (int i = 0; i < int(buttons.size()); ++i) {
            QVERIFY(!hasEllipsis(buttons.at(i)->text()));
        }

        pane.refreshAll();
        QTRY_COMPARE_WITH_TIMEOUT(pane.primaryTable()->rowCount(), 2, 5000);

        // Filter by text
        pane.filterInput()->setText(QStringLiteral("billing"));
        QCOMPARE(pane.primaryTable()->rowCount(), 1);
        pane.filterInput()->clear();
        QCOMPARE(pane.primaryTable()->rowCount(), 2);

        // Filter by Sync status
        const int syncedIdx = pane.syncFilterSelect()->findData(QStringLiteral("Synced"));
        QVERIFY(syncedIdx >= 0);
        pane.syncFilterSelect()->setCurrentIndex(syncedIdx);
        QCOMPARE(pane.primaryTable()->rowCount(), 1);

        // Select row and verify detail JSON + resource tree load
        pane.primaryTable()->selectRow(0);
        QTRY_COMPARE_WITH_TIMEOUT(pane.secondaryTable()->rowCount(), 2, 5000);
        QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("payments-api")));

        // Hard refresh action
        pane.triggerHardRefreshSelected();
        QTRY_VERIFY_WITH_TIMEOUT(pane.hardRefreshBtn()->isEnabled(), 5000);

        // Cycle through built-in themes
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

    void keycloakPaneSmokeTest() {
        LoopbackHttpServer server([](const RecordedRequest &req) -> MockResponse {
            MockResponse r;
            if (req.method == "POST" && req.target == "/realms/master/protocol/openid-connect/token") {
                r.body = sampleKeycloakTokenJson();
                return r;
            }
            if (req.target == "/admin/realms") {
                r.body = sampleKeycloakRealmsJson();
                return r;
            }
            if (req.target.contains("/.well-known/openid-configuration")) {
                r.body = sampleKeycloakOidcJson(QByteArrayLiteral("quesail"));
                return r;
            }
            if (req.target.endsWith("/clients")) {
                r.body = sampleKeycloakClientsJson();
                return r;
            }
            if (req.target.contains("/users")) {
                r.body = sampleKeycloakUsersJson(req.target);
                return r;
            }
            if (req.target.endsWith("/roles")) {
                r.body = sampleKeycloakRolesJson();
                return r;
            }
            r.statusCode = 404;
            return r;
        });
        QVERIFY(server.start());
        const auto guard = qScopeGuard([&server]() { server.stop(); });

        ConnectionProfile p;
        p.driver = DatabaseKind::Keycloak;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.database = QStringLiteral("quesail");
        p.user = QStringLiteral("admin");
        p.password = QStringLiteral("secret");

        DevopsPlatformWorkbenchPane pane(p);
        QVERIFY(pane.isKeycloakMode());
        QVERIFY(pane.findChild<QComboBox *>(QStringLiteral("doRealmSelect")) != nullptr);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("doPrimaryTable")) != nullptr);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("doSecondaryTable")) != nullptr);
        QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("doFilterInput")) != nullptr);
        QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("doDetailEdit")) != nullptr);

        const auto buttons = pane.findChildren<QToolButton *>();
        for (int i = 0; i < int(buttons.size()); ++i) {
            QVERIFY(!hasEllipsis(buttons.at(i)->text()));
        }

        pane.refreshAll();
        QTRY_COMPARE_WITH_TIMEOUT(pane.primaryTable()->rowCount(), 2, 5000);
        QCOMPARE(pane.secondaryTable()->rowCount(), 2);
        QCOMPARE(pane.rolesTable()->rowCount(), 2);
        QCOMPARE(pane.realmSelect()->count(), 2);

        // Client row detail JSON
        pane.primaryTable()->selectRow(0);
        QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("admin-cli")));

        // OIDC tab shows discovery JSON
        pane.modeTabs()->setCurrentWidget(pane.oidcTable());
        QVERIFY(pane.detailEdit()->toPlainText().contains(QStringLiteral("openid-connect/token")));

        // Search users hits server with search=bob
        pane.filterInput()->setText(QStringLiteral("bob"));
        pane.searchKeycloakUsers();
        QTRY_COMPARE_WITH_TIMEOUT(pane.secondaryTable()->rowCount(), 1, 5000);
        QCOMPARE(pane.secondaryTable()->item(0, 0)->text(), QStringLiteral("bob"));

        // Clear filter so clients list restores cleanly
        pane.filterInput()->clear();
        QCOMPARE(pane.primaryTable()->rowCount(), 2);

        const QString prevTheme = quesail::currentThemeId();
        quesail::setCurrentThemeId(QStringLiteral("dark"));
        QCoreApplication::processEvents();
        quesail::setCurrentThemeId(prevTheme);
    }
};

QTEST_MAIN(DevopsPlatformWorkbenchTest)
#include "devops_platform_workbench_test.moc"
