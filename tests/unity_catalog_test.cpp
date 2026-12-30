// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/types.hpp"
#include "quesail/unity_catalog.hpp"
#include "unity_catalog_pane.hpp"

#include <QByteArray>
#include <QComboBox>
#include <QHostAddress>
#include <QListWidget>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QUrlQuery>
#include <QtTest>

#include <memory>

namespace {

class MockUnityCatalogServer : public QObject {
public:
    QString lastAuthHeader;
    QStringList seenPaths;
    bool returnUnauthorizedWithTokenEcho = false;
    QString echoedSecret;

    bool start(quint16 &portOut) {
        server_.setMaxPendingConnections(16);
        connect(&server_, &QTcpServer::newConnection, this, &MockUnityCatalogServer::acceptClients);
        if (!server_.listen(QHostAddress::LocalHost, 0))
            return false;
        portOut = server_.serverPort();
        return true;
    }

private:
    void writeResponse(QTcpSocket *socket, int status, const QByteArray &statusText, const QByteArray &body) {
        const QByteArray header =
            QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status) + ' ' + statusText +
            QByteArrayLiteral("\r\nContent-Type: application/json\r\nContent-Length: ") +
            QByteArray::number(int(body.size())) +
            QByteArrayLiteral("\r\nConnection: close\r\n\r\n");
        socket->write(header);
        socket->write(body);
        socket->disconnectFromHost();
    }

    void acceptClients() {
        while (QTcpSocket *socket = server_.nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer]() {
                buffer->append(socket->readAll());
                const int headerEnd = buffer->indexOf("\r\n\r\n");
                if (headerEnd < 0)
                    return;

                const QList<QByteArray> lines = buffer->left(headerEnd).split('\n');
                if (lines.isEmpty())
                    return;

                QString authHeader;
                for (int i = 1; i < int(lines.size()); ++i) {
                    const QByteArray line = lines.at(i).trimmed();
                    const int colon = line.indexOf(':');
                    if (colon <= 0)
                        continue;
                    if (line.left(colon).trimmed().toLower() == "authorization")
                        authHeader = QString::fromLatin1(line.mid(colon + 1).trimmed());
                }

                const QList<QByteArray> reqLine = lines.at(0).trimmed().split(' ');
                const QString rawTarget = reqLine.size() > 1 ? QString::fromLatin1(reqLine.at(1)) : QString();
                const int qPos = rawTarget.indexOf(QLatin1Char('?'));
                const QString path = qPos >= 0 ? rawTarget.left(qPos) : rawTarget;
                const QUrlQuery query(qPos >= 0 ? rawTarget.mid(qPos + 1) : QString());

                lastAuthHeader = authHeader;
                seenPaths.append(rawTarget);

                if (returnUnauthorizedWithTokenEcho) {
                    const QByteArray errBody =
                        QByteArrayLiteral("{\"error_code\":\"UNAUTHENTICATED\",\"message\":\"bad token ") +
                        echoedSecret.toUtf8() + QByteArrayLiteral("\"}");
                    writeResponse(socket, 401, QByteArrayLiteral("Unauthorized"), errBody);
                    return;
                }

                if (path == QLatin1String("/api/2.1/unity-catalog/catalogs")) {
                    const QString pageToken = query.queryItemValue(QStringLiteral("page_token"));
                    if (pageToken.isEmpty()) {
                        writeResponse(
                            socket,
                            200,
                            QByteArrayLiteral("OK"),
                            QByteArrayLiteral(
                                "{\"catalogs\":[{\"name\":\"unity\",\"comment\":\"Primary catalog\","
                                "\"owner\":\"admin\",\"created_at\":1700000000000}],"
                                "\"next_page_token\":\"page2\"}"));
                    } else if (pageToken == QLatin1String("page2")) {
                        writeResponse(
                            socket,
                            200,
                            QByteArrayLiteral("OK"),
                            QByteArrayLiteral(
                                "{\"catalogs\":[{\"name\":\"analytics\",\"comment\":\"BI catalog\"}]}"));
                    } else {
                        writeResponse(socket, 200, QByteArrayLiteral("OK"), QByteArrayLiteral("{\"catalogs\":[]}"));
                    }
                    return;
                }

                if (path == QLatin1String("/api/2.1/unity-catalog/schemas")) {
                    const QString catalog = query.queryItemValue(QStringLiteral("catalog_name"));
                    if (catalog == QLatin1String("unity")) {
                        writeResponse(
                            socket,
                            200,
                            QByteArrayLiteral("OK"),
                            QByteArrayLiteral(
                                "{\"schemas\":[{\"name\":\"default\",\"catalog_name\":\"unity\","
                                "\"comment\":\"Default schema\"},{\"name\":\"sales\",\"catalog_name\":\"unity\"}]}"));
                    } else {
                        writeResponse(
                            socket,
                            200,
                            QByteArrayLiteral("OK"),
                            QByteArrayLiteral("{\"schemas\":[{\"name\":\"marts\",\"catalog_name\":\"analytics\"}]}"));
                    }
                    return;
                }

                if (path == QLatin1String("/api/2.1/unity-catalog/tables")) {
                    writeResponse(
                        socket,
                        200,
                        QByteArrayLiteral("OK"),
                        QByteArrayLiteral(
                            "{\"tables\":[{\"name\":\"orders\",\"catalog_name\":\"unity\","
                            "\"schema_name\":\"default\",\"table_type\":\"EXTERNAL\","
                            "\"data_source_format\":\"DELTA\","
                            "\"storage_location\":\"s3://lake/unity/default/orders\","
                            "\"comment\":\"Customer orders\","
                            "\"columns\":[{\"name\":\"id\",\"type_text\":\"bigint\",\"nullable\":false,\"position\":0},"
                            "{\"name\":\"amount\",\"type_text\":\"double\",\"position\":1}]}]}"));
                    return;
                }

                if (path == QLatin1String("/api/2.1/unity-catalog/volumes")) {
                    writeResponse(
                        socket,
                        200,
                        QByteArrayLiteral("OK"),
                        QByteArrayLiteral(
                            "{\"volumes\":[{\"name\":\"raw_files\",\"catalog_name\":\"unity\","
                            "\"schema_name\":\"default\",\"volume_type\":\"EXTERNAL\","
                            "\"storage_location\":\"s3://lake/volumes/raw\","
                            "\"comment\":\"Landing files\"}]}"));
                    return;
                }

                if (path == QLatin1String("/api/2.1/unity-catalog/functions")) {
                    writeResponse(
                        socket,
                        200,
                        QByteArrayLiteral("OK"),
                        QByteArrayLiteral(
                            "{\"functions\":[{\"name\":\"calc_tax\",\"catalog_name\":\"unity\","
                            "\"schema_name\":\"default\",\"data_type\":\"DOUBLE\","
                            "\"routine_body\":\"SQL\",\"routine_definition\":\"SELECT price * 0.1\","
                            "\"comment\":\"Tax helper\","
                            "\"input_params\":{\"parameters\":[{\"name\":\"price\",\"type_text\":\"double\"}]}}]}"));
                    return;
                }

                writeResponse(
                    socket,
                    404,
                    QByteArrayLiteral("Not Found"),
                    QByteArrayLiteral("{\"error_code\":\"NOT_FOUND\",\"message\":\"route not found\"}"));
            });
        }
    }

    QTcpServer server_;
};

struct ScopedMockServer {
    QThread thread;
    MockUnityCatalogServer *mock = nullptr;
    quint16 port = 0;

    bool start() {
        mock = new MockUnityCatalogServer();
        mock->moveToThread(&thread);
        thread.start();
        bool started = false;
        QMetaObject::invokeMethod(
            mock,
            [this, &started]() { started = mock->start(port); },
            Qt::BlockingQueuedConnection);
        return started && port > 0;
    }

    void stopOnThread() {
        if (!thread.isRunning()) {
            delete mock;
            mock = nullptr;
            return;
        }
        if (mock) {
            QMetaObject::invokeMethod(
                mock,
                [this]() {
                    delete mock;
                    mock = nullptr;
                },
                Qt::BlockingQueuedConnection);
        }
        thread.quit();
        thread.wait();
    }

    ~ScopedMockServer() { stopOnThread(); }
};

quesail::ConnectionProfile makeMockProfile(quint16 port) {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("uc-test");
    p.name = QStringLiteral("Mock UC");
    p.driver = quesail::DatabaseKind::UnityCatalog;
    p.host = QStringLiteral("127.0.0.1");
    p.port = int(port);
    p.tls = false;
    return p;
}

} // namespace

class UnityCatalogTest : public QObject {
    Q_OBJECT

private slots:
    void testBuildBaseUrl() {
        quesail::ConnectionProfile p;
        p.host = QStringLiteral("localhost");
        p.port = 8080;
        p.tls = false;
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p), QStringLiteral("http://localhost:8080"));

        p.tls = true;
        p.port = 443;
        p.host = QStringLiteral("adb-123.azuredatabricks.net");
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p),
                 QStringLiteral("https://adb-123.azuredatabricks.net"));

        p.database = QStringLiteral("main");
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p),
                 QStringLiteral("https://adb-123.azuredatabricks.net"));

        p.database = QStringLiteral("/uc-proxy/");
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p),
                 QStringLiteral("https://adb-123.azuredatabricks.net/uc-proxy"));

        p.host = QStringLiteral("https://uc.example.com:8443/api/2.1/unity-catalog/");
        p.database.clear();
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p),
                 QStringLiteral("https://uc.example.com:8443"));

        p.host = QStringLiteral("http://uc.internal:80/prefix/api/2.1/unity-catalog");
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p),
                 QStringLiteral("http://uc.internal/prefix"));

        p.host = QStringLiteral("::1");
        p.port = 8081;
        p.tls = false;
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p), QStringLiteral("http://[::1]:8081"));

        p.host.clear();
        QCOMPARE(quesail::buildUnityCatalogBaseUrl(p), QString());
    }

    void testParseJsonHelpers() {
        QString err;
        QString nextToken;

        const QByteArray catalogsJson = QByteArrayLiteral(
            "{\"catalogs\":[{\"name\":\"unity\",\"comment\":\"main\",\"owner\":\"alice\","
            "\"storage_root\":\"s3://b/r\",\"catalog_type\":\"MANAGED_CATALOG\","
            "\"created_at\":1700000000123}],\"next_page_token\":\"tok1\"}");
        const auto catalogs = quesail::parseUcCatalogsJson(catalogsJson, &err, &nextToken);
        QVERIFY(err.isEmpty());
        QCOMPARE(nextToken, QStringLiteral("tok1"));
        QCOMPARE(int(catalogs.size()), 1);
        QCOMPARE(catalogs.at(0).name, QStringLiteral("unity"));
        QCOMPARE(catalogs.at(0).createdAtMs, qint64(1700000000123));

        const QByteArray schemasJson = QByteArrayLiteral(
            "{\"schemas\":[{\"name\":\"default\",\"catalog_name\":\"unity\",\"comment\":\"def\"}]}");
        const auto schemas = quesail::parseUcSchemasJson(schemasJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(schemas.size()), 1);
        QCOMPARE(schemas.at(0).fullName, QStringLiteral("unity.default"));

        const QByteArray tablesJson = QByteArrayLiteral(
            "{\"tables\":[{\"name\":\"events\",\"catalog_name\":\"unity\",\"schema_name\":\"default\","
            "\"table_type\":\"EXTERNAL\",\"data_source_format\":\"DELTA\","
            "\"storage_location\":\"s3://b/events\","
            "\"columns\":[{\"name\":\"id\",\"type_name\":\"LONG\",\"nullable\":false},"
            "{\"name\":\"ts\",\"type_text\":\"timestamp\"}]}]}");
        const auto tables = quesail::parseUcTablesJson(tablesJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tables.size()), 1);
        QCOMPARE(tables.at(0).fullName, QStringLiteral("unity.default.events"));
        QCOMPARE(int(tables.at(0).columns.size()), 2);
        QCOMPARE(tables.at(0).columns.at(0).typeText, QStringLiteral("LONG"));
        QCOMPARE(tables.at(0).columns.at(0).nullable, false);
        QCOMPARE(tables.at(0).columns.at(1).typeText, QStringLiteral("timestamp"));
        QCOMPARE(tables.at(0).columns.at(1).nullable, true);

        const QByteArray volumesJson = QByteArrayLiteral(
            "{\"volumes\":[{\"name\":\"landing\",\"catalog_name\":\"unity\",\"schema_name\":\"default\","
            "\"volume_type\":\"MANAGED\",\"storage_location\":\"s3://b/landing\"}]}");
        const auto volumes = quesail::parseUcVolumesJson(volumesJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(volumes.size()), 1);
        QCOMPARE(volumes.at(0).fullName, QStringLiteral("unity.default.landing"));

        const QByteArray funcsJson = QByteArrayLiteral(
            "{\"functions\":[{\"name\":\"add_one\",\"catalog_name\":\"unity\",\"schema_name\":\"default\","
            "\"data_type\":\"INT\",\"routine_body\":\"SQL\",\"routine_definition\":\"SELECT x + 1\","
            "\"input_params\":{\"parameters\":[{\"name\":\"x\",\"type_text\":\"int\"},"
            "{\"name\":\"y\",\"type_name\":\"INT\"}]}}]}");
        const auto funcs = quesail::parseUcFunctionsJson(funcsJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(funcs.size()), 1);
        QCOMPARE(funcs.at(0).fullName, QStringLiteral("unity.default.add_one"));
        QCOMPARE(funcs.at(0).inputParamsSummary, QStringLiteral("x int, y INT"));

        // Invalid JSON and API error envelope
        const auto bad = quesail::parseUcCatalogsJson(QByteArrayLiteral("{broken"), &err);
        QVERIFY(bad.isEmpty());
        QVERIFY(!err.isEmpty());

        err.clear();
        const auto apiErr = quesail::parseUcTablesJson(
            QByteArrayLiteral("{\"error_code\":\"PERMISSION_DENIED\",\"message\":\"denied\"}"), &err);
        QVERIFY(apiErr.isEmpty());
        QVERIFY(err.contains(QStringLiteral("PERMISSION_DENIED")));
        QVERIFY(err.contains(QStringLiteral("denied")));

        // Empty object response is accepted as empty list (UC OSS compatibility)
        err.clear();
        const auto emptyObj = quesail::parseUcVolumesJson(QByteArrayLiteral("{}"), &err);
        QVERIFY(err.isEmpty());
        QVERIFY(emptyObj.isEmpty());
    }

    void testBuildSqlSnippets() {
        quesail::ConnectionProfile p;
        p.host = QStringLiteral("uc.example.com");
        p.port = 8443;
        p.tls = true;
        p.password = QStringLiteral("super-secret-pat-value");

        quesail::UcTable t;
        t.catalogName = QStringLiteral("prod");
        t.schemaName = QStringLiteral("sales");
        t.name = QStringLiteral("orders'v1");
        t.storageLocation = QStringLiteral("s3://bucket/orders'v1");

        const QString duckSql = quesail::buildUcDuckDbSnippet(p, t);
        QVERIFY(duckSql.contains(QStringLiteral("INSTALL uc_catalog;")));
        QVERIFY(duckSql.contains(QStringLiteral("ENDPOINT 'https://uc.example.com:8443'")));
        QVERIFY(duckSql.contains(QStringLiteral("TOKEN '<YOUR_TOKEN>'")));
        QVERIFY(!duckSql.contains(p.password));
        QVERIFY(duckSql.contains(QStringLiteral("delta_scan('s3://bucket/orders''v1')")));

        const QString sparkSql = quesail::buildUcSparkSqlSnippet(t);
        QVERIFY(sparkSql.contains(QStringLiteral("SELECT * FROM `prod`.`sales`.`orders'v1` LIMIT 100;")));
        QVERIFY(sparkSql.contains(QStringLiteral("DESCRIBE EXTENDED `prod`.`sales`.`orders'v1`;")));
        QVERIFY(!sparkSql.contains(p.password));
    }

    void testRestOperationsAgainstMockServer() {
        ScopedMockServer srv;
        QVERIFY(srv.start());
        const auto stopGuard = qScopeGuard([&]() { srv.stopOnThread(); });

        quesail::ConnectionProfile profile = makeMockProfile(srv.port);
        profile.password = QStringLiteral("dapi-mock-token-123");

        QString summary;
        QString err;
        QVERIFY2(quesail::testUnityCatalogConnection(profile, &summary, &err, 3000), qPrintable(err));
        QVERIFY(summary.contains(QStringLiteral("2")));

        QString seenAuth;
        QMetaObject::invokeMethod(
            srv.mock,
            [&]() { seenAuth = srv.mock->lastAuthHeader; },
            Qt::BlockingQueuedConnection);
        QCOMPARE(seenAuth, QStringLiteral("Bearer dapi-mock-token-123"));

        const auto catalogs = quesail::listUcCatalogs(profile, &err, 3000);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(catalogs.size()), 2);
        QCOMPARE(catalogs.at(0).name, QStringLiteral("unity"));
        QCOMPARE(catalogs.at(1).name, QStringLiteral("analytics"));

        const auto schemas = quesail::listUcSchemas(profile, QStringLiteral("unity"), &err, 3000);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(schemas.size()), 2);
        QCOMPARE(schemas.at(0).fullName, QStringLiteral("unity.default"));

        const auto tables = quesail::listUcTables(profile, QStringLiteral("unity"), QStringLiteral("default"), &err, 3000);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(tables.size()), 1);
        QCOMPARE(tables.at(0).name, QStringLiteral("orders"));
        QCOMPARE(int(tables.at(0).columns.size()), 2);

        const auto volumes = quesail::listUcVolumes(profile, QStringLiteral("unity"), QStringLiteral("default"), &err, 3000);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(volumes.size()), 1);
        QCOMPARE(volumes.at(0).name, QStringLiteral("raw_files"));

        const auto funcs = quesail::listUcFunctions(profile, QStringLiteral("unity"), QStringLiteral("default"), &err, 3000);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(funcs.size()), 1);
        QCOMPARE(funcs.at(0).name, QStringLiteral("calc_tax"));
        QCOMPARE(funcs.at(0).inputParamsSummary, QStringLiteral("price double"));

        // Verify token redaction on HTTP 401
        QMetaObject::invokeMethod(
            srv.mock,
            [&]() {
                srv.mock->returnUnauthorizedWithTokenEcho = true;
                srv.mock->echoedSecret = profile.password;
            },
            Qt::BlockingQueuedConnection);
        err.clear();
        QVERIFY(!quesail::testUnityCatalogConnection(profile, nullptr, &err, 3000));
        QVERIFY(err.contains(QStringLiteral("401")));
        QVERIFY(!err.contains(profile.password));
        QVERIFY(err.contains(QStringLiteral("***")));
    }

    void testUnityCatalogPaneSmoke() {
        ScopedMockServer srv;
        QVERIFY(srv.start());
        const auto stopGuard = qScopeGuard([&]() { srv.stopOnThread(); });

        quesail::ConnectionProfile profile = makeMockProfile(srv.port);
        profile.password = QStringLiteral("do-not-display-secret");

        quesail::ui::UnityCatalogPane pane(profile);
        auto *catalogSelect = pane.findChild<QComboBox *>(QStringLiteral("ucCatalogSelect"));
        auto *schemaList = pane.findChild<QListWidget *>(QStringLiteral("ucSchemaList"));
        auto *tablesTable = pane.findChild<QTableWidget *>(QStringLiteral("ucTablesTable"));
        auto *volumesTable = pane.findChild<QTableWidget *>(QStringLiteral("ucVolumesTable"));
        auto *functionsTable = pane.findChild<QTableWidget *>(QStringLiteral("ucFunctionsTable"));
        auto *detailEdit = pane.findChild<QPlainTextEdit *>(QStringLiteral("ucDetailEdit"));

        QVERIFY(catalogSelect != nullptr);
        QVERIFY(schemaList != nullptr);
        QVERIFY(tablesTable != nullptr);
        QVERIFY(volumesTable != nullptr);
        QVERIFY(functionsTable != nullptr);
        QVERIFY(detailEdit != nullptr);

        pane.refreshAll();

        QTRY_COMPARE_WITH_TIMEOUT(catalogSelect->count(), 2, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(schemaList->count(), 2, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(tablesTable->rowCount(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(volumesTable->rowCount(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(functionsTable->rowCount(), 1, 5000);

        QTRY_VERIFY_WITH_TIMEOUT(detailEdit->toPlainText().contains(QStringLiteral("INSTALL uc_catalog;")), 5000);
        QVERIFY(detailEdit->toPlainText().contains(QStringLiteral("SELECT * FROM `unity`.`default`.`orders` LIMIT 100;")));
        QVERIFY(!detailEdit->toPlainText().contains(profile.password));

        if (auto *tabs = pane.objectsTabs()) {
            tabs->setCurrentIndex(1);
            QTRY_VERIFY_WITH_TIMEOUT(detailEdit->toPlainText().contains(QStringLiteral("raw_files")), 2000);
            tabs->setCurrentIndex(2);
            QTRY_VERIFY_WITH_TIMEOUT(detailEdit->toPlainText().contains(QStringLiteral("calc_tax")), 2000);
        }
    }
};

QTEST_MAIN(UnityCatalogTest)
#include "unity_catalog_test.moc"
