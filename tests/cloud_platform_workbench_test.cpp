// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cloud_platform_workbench_pane.hpp"
#include "quesail/cloud_platform_client.hpp"
#include "quesail/types.hpp"

#include <QHostAddress>
#include <QLabel>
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

class MockHttpServer final : public QTcpServer {
public:
    struct Route {
        QByteArray method;
        QByteArray pathPrefix;
        int statusCode = 200;
        QByteArray body;
    };

    struct RecordedRequest {
        QByteArray method;
        QByteArray target;
        QByteArray rawHeaders;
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
                        if (line.toLower().startsWith("content-length:")) {
                            contentLength = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (int(buf->size()) < hdrEnd + 4 + contentLength)
                        return;

                    *responded = true;
                    const int firstNl = headerBlock.indexOf("\r\n");
                    const QByteArray reqLine = firstNl >= 0 ? headerBlock.left(firstNl) : headerBlock;
                    const QList<QByteArray> parts = reqLine.split(' ');
                    const QByteArray method = int(parts.size()) > 0 ? parts.at(0) : QByteArray();
                    const QByteArray target = int(parts.size()) > 1 ? parts.at(1) : QByteArray();
                    const QByteArray reqBody = buf->mid(hdrEnd + 4, contentLength);

                    RecordedRequest rec;
                    rec.method = method;
                    rec.target = target;
                    rec.rawHeaders = headerBlock;
                    rec.body = reqBody;
                    requests_.append(rec);

                    int status = 404;
                    QByteArray body = QByteArrayLiteral("{\"error\":\"not found\"}");
                    for (int i = 0; i < int(routes_.size()); ++i) {
                        const Route &r = routes_.at(i);
                        if (r.method == method && target.startsWith(r.pathPrefix)) {
                            status = r.statusCode;
                            body = r.body;
                            break;
                        }
                    }

                    QByteArray resp;
                    resp.append("HTTP/1.1 ");
                    resp.append(QByteArray::number(status));
                    resp.append(status >= 200 && status < 300 ? " OK\r\n" : " Error\r\n");
                    resp.append("Content-Type: application/json\r\n");
                    resp.append("Content-Length: ");
                    resp.append(QByteArray::number(body.size()));
                    resp.append("\r\nConnection: close\r\n\r\n");
                    resp.append(body);
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });
    }

    QVector<RecordedRequest> requests() const { return requests_; }
    void clearRequests() { requests_.clear(); }

private:
    QVector<Route> routes_;
    QVector<RecordedRequest> requests_;
};

void stopOnThread(QThread &thread) {
    if (!thread.isRunning())
        return;
    thread.quit();
    thread.wait(5000);
}

} // namespace

class CloudPlatformWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void urlBuilders() {
        ConnectionProfile sb;
        sb.driver = DatabaseKind::Supabase;
        sb.host = QStringLiteral("https://xyzabc.supabase.co/");
        QCOMPARE(buildCloudPlatformBaseUrl(sb), QStringLiteral("https://xyzabc.supabase.co"));
        QCOMPARE(buildSupabaseTableRowsUrl(sb, QStringLiteral("orders"), 50, 100),
                 QStringLiteral("https://xyzabc.supabase.co/rest/v1/orders?limit=50&offset=100"));

        ConnectionProfile neon;
        neon.driver = DatabaseKind::Neon;
        neon.host.clear();
        QCOMPARE(buildCloudPlatformBaseUrl(neon), QStringLiteral("https://console.neon.tech"));
        neon.host = QStringLiteral("127.0.0.1");
        neon.port = 9443;
        neon.tls = false;
        QCOMPARE(buildCloudPlatformBaseUrl(neon), QStringLiteral("http://127.0.0.1:9443"));

        ConnectionProfile pb;
        pb.driver = DatabaseKind::PocketBase;
        pb.host.clear();
        QCOMPARE(buildCloudPlatformBaseUrl(pb), QStringLiteral("http://127.0.0.1:8090"));
        pb.host = QStringLiteral("127.0.0.1");
        pb.port = 8091;
        pb.tls = false;
        const QString pbUrl = buildPocketBaseRecordsUrl(
            pb, QStringLiteral("posts"), 2, 25, QStringLiteral("status='open'"));
        QVERIFY(pbUrl.startsWith(QStringLiteral("http://127.0.0.1:8091/api/collections/posts/records?")));
        QVERIFY(pbUrl.contains(QStringLiteral("page=2")));
        QVERIFY(pbUrl.contains(QStringLiteral("perPage=25")));
        QVERIFY(pbUrl.contains(QStringLiteral("filter=")));
    }

    void pgDraftBuildersStripSecrets() {
        ConnectionProfile sb;
        sb.driver = DatabaseKind::Supabase;
        sb.name = QStringLiteral("Prod SB");
        sb.host = QStringLiteral("https://abcdef123.supabase.co");
        sb.user = QStringLiteral("postgres");
        sb.password = QStringLiteral("sb-service-role-secret");
        sb.savePassword = true;
        const ConnectionProfile sbDraft = buildSupabasePgDraft(sb);
        QCOMPARE(sbDraft.driver, DatabaseKind::PostgreSQL);
        QCOMPARE(sbDraft.host, QStringLiteral("db.abcdef123.supabase.co"));
        QCOMPARE(sbDraft.port, 5432);
        QVERIFY(sbDraft.tls);
        QVERIFY(sbDraft.password.isEmpty());
        QVERIFY(!sbDraft.savePassword);
        QCOMPARE(sbDraft.credentialSource, CredentialSource::Prompt);

        ConnectionProfile neon;
        neon.driver = DatabaseKind::Neon;
        neon.name = QStringLiteral("Staging Neon");
        neon.password = QStringLiteral("neon-api-key-secret");
        neon.savePassword = true;
        const ConnectionProfile neonDraft = buildNeonPgDraft(
            neon, QStringLiteral("ep-cool-pine-123.us-east-2.aws.neon.tech"));
        QCOMPARE(neonDraft.driver, DatabaseKind::PostgreSQL);
        QCOMPARE(neonDraft.host, QStringLiteral("ep-cool-pine-123.us-east-2.aws.neon.tech"));
        QCOMPARE(neonDraft.port, 5432);
        QVERIFY(neonDraft.tls);
        QVERIFY(neonDraft.password.isEmpty());
        QVERIFY(!neonDraft.savePassword);
        QCOMPARE(neonDraft.database, QStringLiteral("neondb"));
    }

    void jsonParsers() {
        QString err;
        const QByteArray openApi = QByteArrayLiteral(
            "{\"definitions\":{\"users\":{\"description\":\"User accounts\",\"properties\":{\"id\":{},\"email\":{}}}},"
            "\"paths\":{\"/orders\":{},\"/rpc/do_work\":{}}}");
        const auto tables = parseSupabaseOpenApiTablesJson(openApi, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tables.size()), 2);
        QCOMPARE(tables.at(0).name, QStringLiteral("orders"));
        QCOMPARE(tables.at(1).name, QStringLiteral("users"));
        QCOMPARE(int(tables.at(1).columns.size()), 2);

        const QByteArray rowsJson = QByteArrayLiteral("[{\"id\":1,\"name\":\"Alice\"},{\"id\":2,\"name\":\"Bob\"}]");
        const auto sbPage = parseSupabaseRowsJson(rowsJson, 2, 0, &err);
        QVERIFY(sbPage.ok);
        QVERIFY(sbPage.hasMore);
        QCOMPARE(int(sbPage.rows.size()), 2);

        const QByteArray bucketsJson = QByteArrayLiteral(
            "[{\"id\":\"avatars\",\"name\":\"avatars\",\"public\":true,\"file_size_limit\":1024}]");
        const auto buckets = parseSupabaseBucketsJson(bucketsJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(buckets.size()), 1);
        QVERIFY(buckets.at(0).isPublic);
        QCOMPARE(buckets.at(0).fileSizeLimit, qint64(1024));

        const QByteArray usersJson = QByteArrayLiteral(
            "{\"users\":[{\"id\":\"u1\",\"email\":\"a@b.com\",\"role\":\"authenticated\",\"email_confirmed_at\":\"2026-01-01\"}]}");
        const auto users = parseSupabaseAuthUsersJson(usersJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(users.size()), 1);
        QVERIFY(users.at(0).confirmed);

        const QByteArray projectsJson = QByteArrayLiteral(
            "{\"projects\":[{\"id\":\"proj-1\",\"name\":\"Demo\",\"region_id\":\"aws-us-east-2\",\"pg_version\":16}]}");
        const auto projects = parseNeonProjectsJson(projectsJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(projects.size()), 1);
        QCOMPARE(projects.at(0).pgVersion, 16);

        const QByteArray branchesJson = QByteArrayLiteral(
            "{\"branches\":[{\"id\":\"br-1\",\"project_id\":\"proj-1\",\"name\":\"main\",\"primary\":true,\"current_state\":\"ready\"}]}");
        const auto branches = parseNeonBranchesJson(branchesJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(branches.size()), 1);
        QVERIFY(branches.at(0).isPrimary);

        const QByteArray endpointsJson = QByteArrayLiteral(
            "{\"endpoints\":[{\"id\":\"ep-1\",\"project_id\":\"proj-1\",\"host\":\"ep-1.neon.tech\",\"type\":\"read_write\",\"current_state\":\"active\",\"autoscaling_limit_min_cu\":0.25,\"autoscaling_limit_max_cu\":2}]}");
        const auto endpoints = parseNeonEndpointsJson(endpointsJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(endpoints.size()), 1);
        QCOMPARE(endpoints.at(0).host, QStringLiteral("ep-1.neon.tech"));

        const QByteArray healthJson = QByteArrayLiteral(
            "{\"code\":200,\"message\":\"API is healthy.\",\"data\":{\"canBackup\":true}}");
        const auto health = parsePocketBaseHealthJson(healthJson, &err);
        QVERIFY(health.ok);
        QVERIFY(health.canBackup);

        const QByteArray colsJson = QByteArrayLiteral(
            "{\"items\":[{\"id\":\"c1\",\"name\":\"posts\",\"type\":\"base\",\"fields\":[{\"name\":\"title\"}]}]}");
        const auto cols = parsePocketBaseCollectionsJson(colsJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(cols.size()), 1);
        QCOMPARE(cols.at(0).fieldNames, QStringList{QStringLiteral("title")});

        const QByteArray pbRecJson = QByteArrayLiteral(
            "{\"page\":1,\"perPage\":50,\"totalItems\":1,\"totalPages\":2,\"items\":[{\"id\":\"r1\",\"title\":\"Hi\"}]}");
        const auto pbPage = parsePocketBaseRecordsJson(pbRecJson, &err);
        QVERIFY(pbPage.ok);
        QVERIFY(pbPage.hasMore);
        QCOMPARE(int(pbPage.rows.size()), 1);

        // Invalid JSON fails cleanly
        QString badErr;
        QVERIFY(parseNeonProjectsJson(QByteArrayLiteral("{broken"), &badErr).isEmpty());
        QVERIFY(!badErr.isEmpty());
    }

    void loopbackMockServersAllEngines() {
        QVector<MockHttpServer::Route> routes;
        routes.append(MockHttpServer::Route{
            "GET", "/rest/v1/items", 200,
            QByteArrayLiteral("[{\"id\":10,\"title\":\"ItemA\"}]")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/rest/v1/", 200,
            QByteArrayLiteral("{\"definitions\":{\"items\":{\"properties\":{\"id\":{},\"title\":{}}}}}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/storage/v1/bucket", 200,
            QByteArrayLiteral("[{\"id\":\"media\",\"name\":\"media\",\"public\":false}]")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/auth/v1/admin/users", 200,
            QByteArrayLiteral("{\"users\":[{\"id\":\"u1\",\"email\":\"dev@example.com\",\"role\":\"authenticated\"}]}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/api/v2/projects/p1/branches", 200,
            QByteArrayLiteral("{\"branches\":[{\"id\":\"b1\",\"name\":\"main\",\"primary\":true,\"current_state\":\"ready\"}]}")
        });
        routes.append(MockHttpServer::Route{
            "POST", "/api/v2/projects/p1/endpoints/e1/start", 200,
            QByteArrayLiteral("{\"endpoint\":{\"id\":\"e1\",\"current_state\":\"active\"}}")
        });
        routes.append(MockHttpServer::Route{
            "POST", "/api/v2/projects/p1/endpoints/e1/suspend", 200,
            QByteArrayLiteral("{\"endpoint\":{\"id\":\"e1\",\"current_state\":\"idle\"}}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/api/v2/projects/p1/endpoints", 200,
            QByteArrayLiteral("{\"endpoints\":[{\"id\":\"e1\",\"host\":\"e1.neon.tech\",\"type\":\"read_write\",\"current_state\":\"idle\"}]}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/api/v2/projects", 200,
            QByteArrayLiteral("{\"projects\":[{\"id\":\"p1\",\"name\":\"MainProj\",\"region_id\":\"aws-us-east-1\",\"pg_version\":17}]}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/api/health", 200,
            QByteArrayLiteral("{\"code\":200,\"message\":\"API is healthy.\"}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/api/collections/posts/records", 200,
            QByteArrayLiteral("{\"page\":1,\"perPage\":50,\"totalItems\":1,\"totalPages\":1,\"items\":[{\"id\":\"rec1\",\"title\":\"Hello\"}]}")
        });
        routes.append(MockHttpServer::Route{
            "POST", "/api/collections/posts/records", 200,
            QByteArrayLiteral("{\"id\":\"rec2\",\"title\":\"Created\"}")
        });
        routes.append(MockHttpServer::Route{
            "DELETE", "/api/collections/posts/records/rec2", 204,
            QByteArray()
        });
        routes.append(MockHttpServer::Route{
            "GET", "/api/collections", 200,
            QByteArrayLiteral("{\"items\":[{\"id\":\"col1\",\"name\":\"posts\",\"type\":\"base\"}]}")
        });
        routes.append(MockHttpServer::Route{
            "GET", "/rest/v1/secret_fail", 401,
            QByteArrayLiteral("{\"message\":\"bad key sb-leak-token\"}")
        });

        MockHttpServer server(routes);
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        // 1. Supabase
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Supabase;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;
            p.password = QStringLiteral("sb-test-key");

            QString summary, err;
            QVERIFY(testCloudPlatformConnection(p, &summary, &err, 5000));
            QVERIFY(err.isEmpty());
            const auto reqs = server.requests();
            QVERIFY(!reqs.isEmpty());
            const QByteArray hdrLower = reqs.last().rawHeaders.toLower();
            QVERIFY2(hdrLower.contains("apikey: sb-test-key"), reqs.last().rawHeaders.constData());
            QVERIFY2(hdrLower.contains("authorization: bearer sb-test-key"), reqs.last().rawHeaders.constData());

            const auto page = fetchSupabaseRows(p, QStringLiteral("items"), 50, 0, 5000);
            QVERIFY(page.ok);
            QCOMPARE(int(page.rows.size()), 1);

            const auto buckets = listSupabaseBuckets(p, &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(buckets.size()), 1);

            const auto users = listSupabaseAuthUsers(p, &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(users.size()), 1);

            // Redact secret from error responses
            ConnectionProfile failP = p;
            failP.password = QStringLiteral("sb-leak-token");
            const auto failPage = fetchSupabaseRows(failP, QStringLiteral("secret_fail"), 10, 0, 5000);
            QVERIFY(!failPage.ok);
            QVERIFY(!failPage.error.contains(QStringLiteral("sb-leak-token")));
        }

        // 2. Neon
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Neon;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;
            p.password = QStringLiteral("neon-test-key");

            QString summary, err;
            QVERIFY(testCloudPlatformConnection(p, &summary, &err, 5000));
            const auto branches = listNeonBranches(p, QStringLiteral("p1"), &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(branches.size()), 1);
            const auto endpoints = listNeonEndpoints(p, QStringLiteral("p1"), &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(endpoints.size()), 1);
            QVERIFY(startNeonEndpoint(p, QStringLiteral("p1"), QStringLiteral("e1"), 5000).ok);
            QVERIFY(suspendNeonEndpoint(p, QStringLiteral("p1"), QStringLiteral("e1"), 5000).ok);
        }

        // 3. PocketBase
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PocketBase;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;

            QString summary, err;
            QVERIFY(testCloudPlatformConnection(p, &summary, &err, 5000));
            const auto cols = listPocketBaseCollections(p, &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(cols.size()), 1);
            const auto recs = listPocketBaseRecords(
                p, QStringLiteral("posts"), 1, 50, QStringLiteral("title~'H'"), 5000);
            QVERIFY(recs.ok);
            QCOMPARE(int(recs.rows.size()), 1);
            const auto created = createPocketBaseRecord(
                p, QStringLiteral("posts"), QByteArrayLiteral("{\"title\":\"Created\"}"), 5000);
            QVERIFY(created.ok);
            const auto deleted = deletePocketBaseRecord(
                p, QStringLiteral("posts"), QStringLiteral("rec2"), 5000);
            QVERIFY(deleted.ok);
        }
    }

    void workbenchPaneSmokeAllModes() {
        QThread guardThread;
        auto cleanup = qScopeGuard([&guardThread]() { stopOnThread(guardThread); });

        // Supabase pane
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Supabase;
            p.host = QStringLiteral("https://demo123.supabase.co");
            quesail::ui::CloudPlatformWorkbenchPane pane(p);
            QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("cpResourceTable")) != nullptr);
            QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("cpRecordsTable")) != nullptr);
            QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("cpDetailJsonEdit")) != nullptr);
            QVERIFY(pane.findChild<QWidget *>(QStringLiteral("cpFilterInput")) != nullptr);
            QVERIFY(pane.findChild<QWidget *>(QStringLiteral("cpDraftPgBtn")) != nullptr);

            int draftCount = 0;
            ConnectionProfile draft;
            QObject::connect(&pane, &quesail::ui::CloudPlatformWorkbenchPane::createConnectionDraftRequested,
                             &pane, [&draftCount, &draft](const ConnectionProfile &d) {
                                 ++draftCount;
                                 draft = d;
                             });
            pane.requestPgDraft();
            QCOMPARE(draftCount, 1);
            QCOMPARE(draft.driver, DatabaseKind::PostgreSQL);
            QCOMPARE(draft.host, QStringLiteral("db.demo123.supabase.co"));
        }

        // Neon pane
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Neon;
            quesail::ui::CloudPlatformWorkbenchPane pane(p);
            QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("cpResourceTable")) != nullptr);
            QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("cpRecordsTable")) != nullptr);
            QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("cpDetailJsonEdit")) != nullptr);
            QVERIFY(pane.findChild<QWidget *>(QStringLiteral("cpFilterInput")) != nullptr);
            QVERIFY(pane.findChild<QWidget *>(QStringLiteral("cpDraftPgBtn")) != nullptr);
        }

        // PocketBase pane
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PocketBase;
            p.host = QStringLiteral("http://127.0.0.1:8090");
            quesail::ui::CloudPlatformWorkbenchPane pane(p);
            QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("cpResourceTable")) != nullptr);
            QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("cpRecordsTable")) != nullptr);
            QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("cpDetailJsonEdit")) != nullptr);
            QVERIFY(pane.findChild<QWidget *>(QStringLiteral("cpFilterInput")) != nullptr);
            auto *draftBtn = pane.findChild<QWidget *>(QStringLiteral("cpDraftPgBtn"));
            QVERIFY(draftBtn != nullptr);
            QVERIFY(!draftBtn->isVisibleTo(&pane));
        }
    }
};

QTEST_MAIN(CloudPlatformWorkbenchTest)
#include "cloud_platform_workbench_test.moc"
