#include "quesail/web_workbench.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QtTest>

using namespace quesail;

namespace {

struct HttpResult {
    int status = 0;
    QByteArray body;
    QByteArray contentType;
    QByteArray csp;
    QByteArray xContentTypeOptions;
    QByteArray xFrameOptions;
    QByteArray referrerPolicy;
};

HttpResult sendRequest(QNetworkAccessManager &nam, const QByteArray &verb, const QUrl &url,
                       const QByteArray &token = {}, const QByteArray &jsonBody = {}) {
    QNetworkRequest request(url);
    if (!token.isEmpty())
        request.setRawHeader("Authorization", QByteArrayLiteral("Bearer ") + token);
    if (!jsonBody.isEmpty())
        request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));

    QNetworkReply *reply = nullptr;
    if (verb == "GET")
        reply = nam.get(request);
    else if (verb == "POST")
        reply = nam.post(request, jsonBody);
    else
        reply = nam.sendCustomRequest(request, verb, jsonBody);

    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    if (!reply->isFinished())
        loop.exec();

    HttpResult out;
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.body = reply->readAll();
    out.contentType = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
    out.csp = reply->rawHeader("Content-Security-Policy");
    out.xContentTypeOptions = reply->rawHeader("X-Content-Type-Options");
    out.xFrameOptions = reply->rawHeader("X-Frame-Options");
    out.referrerPolicy = reply->rawHeader("Referrer-Policy");
    reply->deleteLater();
    return out;
}

} // namespace

class WebWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void servesSelfContainedWorkbenchHtmlAndHealth() {
        WebWorkbenchConfig config;
        config.port = 0;
        config.authToken = QUuid::createUuid().toString(QUuid::Id128);
        config.readOnlyMode = true;

        WebWorkbenchServer server(config);
        QString error;
        QVERIFY2(server.start(&error), qPrintable(error));
        QVERIFY(server.isListening());
        QVERIFY(server.serverPort() > 0);

        QNetworkAccessManager nam;
        const QString baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());

        const HttpResult page = sendRequest(nam, "GET", QUrl(baseUrl + QStringLiteral("/")));
        QCOMPARE(page.status, 200);
        QVERIFY(page.contentType.contains("text/html"));
        QVERIFY(page.body.contains("Quesail Web Workbench"));
        QVERIFY(page.body.contains("tokenInput"));
        QVERIFY(page.body.contains("connectionSelect"));
        QVERIFY(page.body.contains("sqlInput"));
        QVERIFY(page.body.contains("runBtn"));
        QVERIFY(page.body.contains("resultsTable"));
        QVERIFY(!page.body.contains("https://"));
        QVERIFY(!page.body.contains("http://"));

        const HttpResult health = sendRequest(nam, "GET", QUrl(baseUrl + QStringLiteral("/api/health")));
        QCOMPARE(health.status, 200);
        const QJsonObject healthObj = QJsonDocument::fromJson(health.body).object();
        QCOMPARE(healthObj.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QCOMPARE(healthObj.value(QStringLiteral("readOnly")).toBool(), true);

        server.stop();
        QVERIFY(!server.isListening());
    }

    void enforcesBearerAuthAndNeverLeaksSecrets() {
        const QString token = QStringLiteral("tok-") + QUuid::createUuid().toString(QUuid::Id128);
        WebWorkbenchConfig config;
        config.port = 0;
        config.authToken = token;
        config.readOnlyMode = true;

        ConnectionProfile profile;
        profile.id = QStringLiteral("conn-1");
        profile.name = QStringLiteral("Primary DB");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("db.internal");
        profile.port = 5432;
        profile.database = QStringLiteral("analytics");
        profile.environment = ConnectionEnvironment::Production;
        profile.readOnly = false;
        profile.user = QStringLiteral("db_admin_user");
        profile.password = QStringLiteral("fixture-db-secret-value");
        profile.ssh.enabled = true;
        profile.ssh.password = QStringLiteral("fixture-ssh-secret");
        profile.ssh.passphrase = QStringLiteral("fixture-ssh-passphrase");
        profile.http.password = QStringLiteral("fixture-http-secret");
        profile.ssl.damengKeystorePassword = QStringLiteral("fixture-keystore-secret");

        WebWorkbenchServer server(config);
        server.setProfilesProvider([profile] { return QVector<ConnectionProfile>{profile}; });
        QVERIFY(server.start());

        QNetworkAccessManager nam;
        const QUrl connectionsUrl(QStringLiteral("http://127.0.0.1:%1/api/connections").arg(server.serverPort()));

        const HttpResult missingAuth = sendRequest(nam, "GET", connectionsUrl);
        QCOMPARE(missingAuth.status, 401);
        QCOMPARE(QJsonDocument::fromJson(missingAuth.body).object().value(QStringLiteral("error")).toString(),
                 QStringLiteral("unauthorized"));

        const HttpResult wrongAuth = sendRequest(nam, "GET", connectionsUrl, QByteArrayLiteral("wrong-token"));
        QCOMPARE(wrongAuth.status, 401);
        QCOMPARE(QJsonDocument::fromJson(wrongAuth.body).object().value(QStringLiteral("error")).toString(),
                 QStringLiteral("unauthorized"));

        const HttpResult authorized = sendRequest(nam, "GET", connectionsUrl, token.toUtf8());
        QCOMPARE(authorized.status, 200);
        QVERIFY(!authorized.body.contains("fixture-db-secret-value"));
        QVERIFY(!authorized.body.contains("fixture-ssh-secret"));
        QVERIFY(!authorized.body.contains("fixture-ssh-passphrase"));
        QVERIFY(!authorized.body.contains("fixture-http-secret"));
        QVERIFY(!authorized.body.contains("fixture-keystore-secret"));
        QVERIFY(!authorized.body.contains("db_admin_user"));

        const QJsonArray array = QJsonDocument::fromJson(authorized.body).array();
        QCOMPARE(array.size(), 1);
        const QJsonObject item = array.first().toObject();
        const QSet<QString> expectedKeys{
            QStringLiteral("id"),       QStringLiteral("name"),     QStringLiteral("driver"),
            QStringLiteral("host"),     QStringLiteral("port"),     QStringLiteral("database"),
            QStringLiteral("environment"), QStringLiteral("readOnly"),
            QStringLiteral("scope"),    QStringLiteral("projectId"), QStringLiteral("projectName"),
        };
        const QStringList actualKeyList = item.keys();
        const QSet<QString> actualKeys(actualKeyList.cbegin(), actualKeyList.cend());
        QCOMPARE(actualKeys, expectedKeys);
        QCOMPARE(item.value(QStringLiteral("id")).toString(), QStringLiteral("conn-1"));
        QCOMPARE(item.value(QStringLiteral("name")).toString(), QStringLiteral("Primary DB"));
        QCOMPARE(item.value(QStringLiteral("driver")).toString(), QStringLiteral("postgres"));
        QCOMPARE(item.value(QStringLiteral("host")).toString(), QStringLiteral("db.internal"));
        QCOMPARE(item.value(QStringLiteral("port")).toInt(), 5432);
        QCOMPARE(item.value(QStringLiteral("database")).toString(), QStringLiteral("analytics"));
        QCOMPARE(item.value(QStringLiteral("environment")).toString(), QStringLiteral("prod"));
        QCOMPARE(item.value(QStringLiteral("readOnly")).toBool(), true);
    }

    void executesSqliteQueryAndEnforcesBoundsAndReadOnly() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("workbench.sqlite"));
        {
            QFile file(dbPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.close();
        }

        ConnectionProfile sqliteProfile;
        sqliteProfile.id = QStringLiteral("sqlite-local");
        sqliteProfile.name = QStringLiteral("Temp SQLite");
        sqliteProfile.driver = DatabaseKind::SQLite;
        sqliteProfile.database = dbPath;
        sqliteProfile.readOnly = false;

        const QString token = QStringLiteral("tok-") + QUuid::createUuid().toString(QUuid::Id128);
        WebWorkbenchConfig config;
        config.port = 0;
        config.authToken = token;
        config.maxResultRows = 2;
        config.maxResultBytes = 1024 * 1024;
        config.readOnlyMode = true;

        WebWorkbenchServer server(config);
        server.setProfilesProvider([sqliteProfile] { return QVector<ConnectionProfile>{sqliteProfile}; });
        QVERIFY(server.start());

        QNetworkAccessManager nam;
        const QUrl queryUrl(QStringLiteral("http://127.0.0.1:%1/api/query").arg(server.serverPort()));

        // Unauthorized query must fail with 401.
        const QByteArray selectBody = QJsonDocument(QJsonObject{
            {QStringLiteral("connectionId"), sqliteProfile.id},
            {QStringLiteral("database"), QString()},
            {QStringLiteral("sql"), QStringLiteral("SELECT 1 + 1 AS v, 'ok' AS msg")},
        }).toJson(QJsonDocument::Compact);

        const HttpResult unauthQuery = sendRequest(nam, "POST", queryUrl, {}, selectBody);
        QCOMPARE(unauthQuery.status, 401);

        // Authorized SELECT query succeeds with expected columns and rows.
        const HttpResult selectResult = sendRequest(nam, "POST", queryUrl, token.toUtf8(), selectBody);
        QCOMPARE(selectResult.status, 200);
        const QJsonObject selectJson = QJsonDocument::fromJson(selectResult.body).object();
        QCOMPARE(selectJson.value(QStringLiteral("error")).toString(), QString());
        QCOMPARE(selectJson.value(QStringLiteral("truncated")).toBool(), false);
        QVERIFY(selectJson.value(QStringLiteral("elapsedMs")).toVariant().toLongLong() >= 0);
        QCOMPARE(selectJson.value(QStringLiteral("affectedRows")).toVariant().toLongLong(), 0);
        const QJsonArray cols = selectJson.value(QStringLiteral("columns")).toArray();
        QCOMPARE(cols.size(), 2);
        QCOMPARE(cols.at(0).toString(), QStringLiteral("v"));
        QCOMPARE(cols.at(1).toString(), QStringLiteral("msg"));
        const QJsonArray rows = selectJson.value(QStringLiteral("rows")).toArray();
        QCOMPARE(rows.size(), 1);
        const QJsonArray firstRow = rows.at(0).toArray();
        QCOMPARE(firstRow.at(0).toInt(), 2);
        QCOMPARE(firstRow.at(1).toString(), QStringLiteral("ok"));

        // Bounded maxResultRows truncates larger result sets.
        const QByteArray boundedBody = QJsonDocument(QJsonObject{
            {QStringLiteral("connectionId"), sqliteProfile.id},
            {QStringLiteral("database"), QString()},
            {QStringLiteral("sql"), QStringLiteral("WITH RECURSIVE c(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM c WHERE n < 5) SELECT n FROM c")},
        }).toJson(QJsonDocument::Compact);
        const HttpResult boundedResult = sendRequest(nam, "POST", queryUrl, token.toUtf8(), boundedBody);
        QCOMPARE(boundedResult.status, 200);
        const QJsonObject boundedJson = QJsonDocument::fromJson(boundedResult.body).object();
        QCOMPARE(boundedJson.value(QStringLiteral("error")).toString(), QString());
        QCOMPARE(boundedJson.value(QStringLiteral("truncated")).toBool(), true);
        QCOMPARE(boundedJson.value(QStringLiteral("rows")).toArray().size(), 2);

        // Read-only mode blocks DDL/DML even if profile.readOnly was false.
        const QByteArray writeBody = QJsonDocument(QJsonObject{
            {QStringLiteral("connectionId"), sqliteProfile.id},
            {QStringLiteral("database"), QString()},
            {QStringLiteral("sql"), QStringLiteral("CREATE TABLE blocked_write (id INT)")},
        }).toJson(QJsonDocument::Compact);
        const HttpResult writeResult = sendRequest(nam, "POST", queryUrl, token.toUtf8(), writeBody);
        QCOMPARE(writeResult.status, 200);
        const QJsonObject writeJson = QJsonDocument::fromJson(writeResult.body).object();
        QVERIFY(!writeJson.value(QStringLiteral("error")).toString().isEmpty());
    }

    void loadsProfilesFromDataDirectoryAndRejectsOversizedBody() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("stored.sqlite"));
        {
            QFile file(dbPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.close();
        }

        ConnectionProfile stored;
        stored.id = QStringLiteral("stored-sqlite");
        stored.name = QStringLiteral("Stored SQLite");
        stored.driver = DatabaseKind::SQLite;
        stored.database = dbPath;

        ProfileStore store(localStorePath(dir.path()));
        store.save({stored});

        const QString token = QStringLiteral("tok-") + QUuid::createUuid().toString(QUuid::Id128);
        WebWorkbenchConfig config;
        config.port = 0;
        config.authToken = token;
        config.dataDirectory = dir.path();
        config.readOnlyMode = true;

        WebWorkbenchServer server(config);
        QVERIFY(server.start());

        QNetworkAccessManager nam;
        const QString baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
        const HttpResult conns = sendRequest(nam, "GET", QUrl(baseUrl + QStringLiteral("/api/connections")), token.toUtf8());
        QCOMPARE(conns.status, 200);
        const QJsonArray arr = QJsonDocument::fromJson(conns.body).array();
        QCOMPARE(arr.size(), 1);
        QCOMPARE(arr.at(0).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("stored-sqlite"));

        const QByteArray queryBody = QJsonDocument(QJsonObject{
            {QStringLiteral("connectionId"), stored.id},
            {QStringLiteral("database"), QString()},
            {QStringLiteral("sql"), QStringLiteral("SELECT 42 AS answer")},
        }).toJson(QJsonDocument::Compact);
        const HttpResult queryRes = sendRequest(nam, "POST", QUrl(baseUrl + QStringLiteral("/api/query")), token.toUtf8(), queryBody);
        QCOMPARE(queryRes.status, 200);
        const QJsonObject queryObj = QJsonDocument::fromJson(queryRes.body).object();
        QCOMPARE(queryObj.value(QStringLiteral("error")).toString(), QString());
        QCOMPARE(queryObj.value(QStringLiteral("rows")).toArray().at(0).toArray().at(0).toInt(), 42);

        // Oversized Content-Length (> 1 MiB) is rejected with 413 Payload Too Large.
        QTcpSocket rawSocket;
        rawSocket.connectToHost(QHostAddress::LocalHost, server.serverPort());
        QVERIFY(rawSocket.waitForConnected(5000));
        const QByteArray header =
            "POST /api/query HTTP/1.1\r\n"
            "Host: 127.0.0.1\r\n"
            "Authorization: Bearer " + token.toUtf8() + "\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: 2097152\r\n\r\n";
        rawSocket.write(header);
        rawSocket.flush();
        QElapsedTimer rawTimer;
        rawTimer.start();
        while (rawSocket.bytesAvailable() == 0 && rawTimer.elapsed() < 5000 &&
               rawSocket.state() != QAbstractSocket::UnconnectedState) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        if (rawSocket.bytesAvailable() == 0)
            rawSocket.waitForReadyRead(200);
        const QByteArray rawResponse = rawSocket.readAll();
        QVERIFY2(rawResponse.startsWith("HTTP/1.1 413 "), rawResponse.constData());
    }

    void enforcesSecurityHeadersExternalAuthAndSchemaEndpoint() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("schema_workbench.sqlite"));
        {
            QFile file(dbPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.close();
        }

        ConnectionProfile sqliteProfile;
        sqliteProfile.id = QStringLiteral("sqlite-schema");
        sqliteProfile.name = QStringLiteral("Schema SQLite");
        sqliteProfile.driver = DatabaseKind::SQLite;
        sqliteProfile.database = dbPath;
        sqliteProfile.readOnly = false;

        {
            auto db = connectDatabase(sqliteProfile);
            QVERIFY(db != nullptr);
            const auto r1 = db->execute(QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, total REAL)"),
                                        {}, cancellation());
            QVERIFY2(r1.error.isEmpty(), qPrintable(r1.error));
            const auto r2 = db->execute(QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT)"),
                                        {}, cancellation());
            QVERIFY2(r2.error.isEmpty(), qPrintable(r2.error));
            const auto r3 = db->execute(QStringLiteral("CREATE VIEW v_active_users AS SELECT id, name FROM users"),
                                        {}, cancellation());
            QVERIFY2(r3.error.isEmpty(), qPrintable(r3.error));
        }

        WebWorkbenchConfig config;
        config.port = 0;
        config.authToken = QString();
        config.readOnlyMode = true;
        config.externalTokenVerifier = [](const QString &bearerToken, QString *subjectOut) {
            if (bearerToken == QLatin1String("oidc-jwt-valid")) {
                if (subjectOut)
                    *subjectOut = QStringLiteral("alice@example.com");
                return true;
            }
            return false;
        };

        WebWorkbenchServer server(config);
        server.setProfilesProvider([sqliteProfile] { return QVector<ConnectionProfile>{sqliteProfile}; });
        QString startErr;
        QVERIFY2(server.start(&startErr), qPrintable(startErr));

        QNetworkAccessManager nam;
        const QString baseUrl = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());

        // Security headers are present on HTML and JSON responses, and HTML has schema sidebar
        const HttpResult htmlRes = sendRequest(nam, "GET", QUrl(baseUrl + QStringLiteral("/")));
        QCOMPARE(htmlRes.status, 200);
        QCOMPARE(htmlRes.csp,
                 QByteArrayLiteral("default-src 'self' 'unsafe-inline'; object-src 'none'; frame-ancestors 'none'"));
        QCOMPARE(htmlRes.xContentTypeOptions, QByteArrayLiteral("nosniff"));
        QCOMPARE(htmlRes.xFrameOptions, QByteArrayLiteral("DENY"));
        QCOMPARE(htmlRes.referrerPolicy, QByteArrayLiteral("no-referrer"));
        QVERIFY(htmlRes.body.contains("schemaBtn"));
        QVERIFY(htmlRes.body.contains("/api/schema"));
        QVERIFY(!htmlRes.body.contains("https://"));
        QVERIFY(!htmlRes.body.contains("http://"));

        // External OIDC-style verifier rejects invalid token and allows valid token
        const QUrl connsUrl(baseUrl + QStringLiteral("/api/connections"));
        const HttpResult expiredRes = sendRequest(nam, "GET", connsUrl, QByteArrayLiteral("oidc-jwt-expired"));
        QCOMPARE(expiredRes.status, 401);
        QCOMPARE(expiredRes.xFrameOptions, QByteArrayLiteral("DENY"));
        QCOMPARE(expiredRes.referrerPolicy, QByteArrayLiteral("no-referrer"));

        const HttpResult validOidcRes = sendRequest(nam, "GET", connsUrl, QByteArrayLiteral("oidc-jwt-valid"));
        QCOMPARE(validOidcRes.status, 200);
        QCOMPARE(QJsonDocument::fromJson(validOidcRes.body).array().size(), 1);

        // /api/schema enforces auth, validates connectionId, and returns bounded tables/views
        const QUrl missingAuthSchema(baseUrl + QStringLiteral("/api/schema?connectionId=sqlite-schema"));
        QCOMPARE(sendRequest(nam, "GET", missingAuthSchema).status, 401);

        const QUrl missingIdSchema(baseUrl + QStringLiteral("/api/schema"));
        QCOMPARE(sendRequest(nam, "GET", missingIdSchema, QByteArrayLiteral("oidc-jwt-valid")).status, 400);

        const QUrl unknownIdSchema(baseUrl + QStringLiteral("/api/schema?connectionId=does-not-exist"));
        QCOMPARE(sendRequest(nam, "GET", unknownIdSchema, QByteArrayLiteral("oidc-jwt-valid")).status, 404);

        const QUrl validSchemaUrl(
            baseUrl + QStringLiteral("/api/schema?connectionId=sqlite-schema&database="));
        const HttpResult schemaRes = sendRequest(nam, "GET", validSchemaUrl, QByteArrayLiteral("oidc-jwt-valid"));
        QCOMPARE(schemaRes.status, 200);
        QCOMPARE(schemaRes.csp,
                 QByteArrayLiteral("default-src 'self' 'unsafe-inline'; object-src 'none'; frame-ancestors 'none'"));
        const QJsonObject schemaObj = QJsonDocument::fromJson(schemaRes.body).object();
        QCOMPARE(schemaObj.value(QStringLiteral("truncated")).toBool(), false);
        const QJsonArray tables = schemaObj.value(QStringLiteral("tables")).toArray();
        QCOMPARE(tables.size(), 3);
        QCOMPARE(tables.at(0).toString(), QStringLiteral("orders"));
        QCOMPARE(tables.at(1).toString(), QStringLiteral("users"));
        QCOMPARE(tables.at(2).toString(), QStringLiteral("v_active_users"));
    }
};

QTEST_GUILESS_MAIN(WebWorkbenchTest)

#include "web_workbench_test.moc"
