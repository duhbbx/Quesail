// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cloud_table_workbench_pane.hpp"
#include "quesail/cloud_table_client.hpp"
#include "quesail/sftp_storage_client.hpp"
#include "quesail/types.hpp"

#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QLabel>
#include <QMetaObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest/QtTest>
#include <memory>

using namespace quesail;

namespace {

class BannerServer final : public QTcpServer {
public:
    explicit BannerServer(QByteArray banner, QObject *parent = nullptr)
        : QTcpServer(parent), banner_(std::move(banner)) {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *sock = nextPendingConnection()) {
                sock->write(banner_);
                sock->flush();
                sock->disconnectFromHost();
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });
    }

private:
    QByteArray banner_;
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
                        if (line.toLower().startsWith("content-length:")) {
                            contentLength = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdrEnd + 4 + contentLength)
                        return;

                    *responded = true;
                    lastRequest_ = *buf;
                    const int firstNl = headerBlock.indexOf("\r\n");
                    const QByteArray reqLine = firstNl >= 0 ? headerBlock.left(firstNl) : headerBlock;
                    const QList<QByteArray> parts = reqLine.split(' ');
                    const QByteArray method = parts.size() > 0 ? parts.at(0) : QByteArray();
                    const QByteArray path = parts.size() > 1 ? parts.at(1) : QByteArray();

                    int status = 404;
                    QByteArray body = R"({"error":"not found"})";
                    for (int i = 0; i < int(routes_.size()); ++i) {
                        const Route &r = routes_.at(i);
                        if (r.method == method && path.startsWith(r.pathPrefix)) {
                            status = r.statusCode;
                            body = r.body;
                            break;
                        }
                    }

                    QByteArray resp;
                    resp.append("HTTP/1.1 ");
                    resp.append(QByteArray::number(status));
                    resp.append(status == 200 ? " OK\r\n" : " Error\r\n");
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

    QByteArray lastRequest() const { return lastRequest_; }

private:
    QVector<Route> routes_;
    QByteArray lastRequest_;
};

} // namespace

class SftpAndCloudTablesTest final : public QObject {
    Q_OBJECT

private slots:
    void sanitizeSftpPathChecks() {
        QCOMPARE(sanitizeSftpRemotePath(QString()), QStringLiteral("/"));
        QCOMPARE(sanitizeSftpRemotePath(QStringLiteral("/")), QStringLiteral("/"));
        QCOMPARE(sanitizeSftpRemotePath(QStringLiteral("data/logs/")), QStringLiteral("/data/logs"));
        QCOMPARE(sanitizeSftpRemotePath(QStringLiteral("/a//b/./c")), QStringLiteral("/a/b/c"));
        QCOMPARE(sanitizeSftpRemotePath(QStringLiteral("a\\b\\c")), QStringLiteral("/a/b/c"));

        // Traversal and control chars rejected
        QVERIFY(sanitizeSftpRemotePath(QStringLiteral("..")).isEmpty());
        QVERIFY(sanitizeSftpRemotePath(QStringLiteral("/a/../b")).isEmpty());
        QVERIFY(sanitizeSftpRemotePath(QStringLiteral("../secret")).isEmpty());
        QVERIFY(sanitizeSftpRemotePath(QStringLiteral("/foo/bar\nrm -rf /")).isEmpty());
        QVERIFY(sanitizeSftpRemotePath(QStringLiteral("/foo/") + QLatin1Char('\x01') + QStringLiteral("bar")).isEmpty());
    }

    void parseSftpListingLines() {
        const SftpStorageEntry dir = parseSftpLongListingLine(
            QStringLiteral("drwxr-xr-x    2 root     root         4096 Jan 15 10:20 my folder"),
            QStringLiteral("/var/data"));
        QVERIFY(dir.isDirectory);
        QCOMPARE(dir.name, QStringLiteral("my folder"));
        QCOMPARE(dir.fullPath, QStringLiteral("/var/data/my folder"));
        QCOMPARE(dir.owner, QStringLiteral("root"));
        QCOMPARE(dir.sizeBytes, qint64(4096));
        QCOMPARE(dir.permissions, QStringLiteral("drwxr-xr-x"));

        const SftpStorageEntry file = parseSftpLongListingLine(
            QStringLiteral("-rw-r--r--    1 alice    staff      123456 2026-01-15 10:20 report.csv"),
            QStringLiteral("/"));
        QVERIFY(!file.isDirectory);
        QCOMPARE(file.name, QStringLiteral("report.csv"));
        QCOMPARE(file.fullPath, QStringLiteral("/report.csv"));
        QCOMPARE(file.sizeBytes, qint64(123456));

        const SftpStorageEntry link = parseSftpLongListingLine(
            QStringLiteral("lrwxrwxrwx    1 root     root           11 Jan 15 10:20 latest -> v2.tar.gz"),
            QStringLiteral("/releases"));
        QCOMPARE(link.name, QStringLiteral("latest"));
        QCOMPARE(link.fullPath, QStringLiteral("/releases/latest"));

        QVERIFY(parseSftpLongListingLine(QStringLiteral("sftp> ls -l"), QStringLiteral("/")).name.isEmpty());
        QVERIFY(parseSftpLongListingLine(QStringLiteral("drwxr-xr-x 2 root root 4096 Jan 15 10:20 .."), QStringLiteral("/")).name.isEmpty());
        QVERIFY(parseSftpLongListingLine(QStringLiteral("total 32"), QStringLiteral("/")).name.isEmpty());
    }

    void sftpBannerProbeValidAndInvalid() {
        auto runProbe = [](const SftpStorageSpec &spec, QString *bannerOut, QString *errOut) {
            bool ok = false;
            QEventLoop loop;
            QThread *worker = QThread::create([&]() {
                ok = testSftpStorageConnection(spec, bannerOut, errOut, 3000);
                QMetaObject::invokeMethod(&loop, &QEventLoop::quit, Qt::QueuedConnection);
            });
            worker->start();
            loop.exec();
            worker->wait();
            delete worker;
            return ok;
        };

        BannerServer validServer(QByteArray("SSH-2.0-OpenSSH_9.6\r\n"));
        QVERIFY(validServer.listen(QHostAddress::LocalHost, 0));

        SftpStorageSpec spec;
        spec.host = QStringLiteral("127.0.0.1");
        spec.port = validServer.serverPort();
        QString banner;
        QString err;
        QVERIFY(runProbe(spec, &banner, &err));
        QCOMPARE(banner, QStringLiteral("SSH-2.0-OpenSSH_9.6"));

        BannerServer invalidServer(QByteArray("FTP-220 Ready\r\n"));
        QVERIFY(invalidServer.listen(QHostAddress::LocalHost, 0));
        spec.port = invalidServer.serverPort();
        QVERIFY(!runProbe(spec, &banner, &err));
        QVERIFY(!err.isEmpty());
    }

    void baseUrlDefaultsAndCustom() {
        ConnectionProfile p;
        p.host.clear();
        p.driver = DatabaseKind::FeishuBitable;
        QCOMPARE(buildCloudTableBaseUrl(p), QStringLiteral("https://open.feishu.cn"));

        p.driver = DatabaseKind::NotionDb;
        QCOMPARE(buildCloudTableBaseUrl(p), QStringLiteral("https://api.notion.com"));

        p.driver = DatabaseKind::Airtable;
        QCOMPARE(buildCloudTableBaseUrl(p), QStringLiteral("https://api.airtable.com"));

        p.driver = DatabaseKind::GoogleSheets;
        QCOMPARE(buildCloudTableBaseUrl(p), QStringLiteral("https://sheets.googleapis.com"));

        p.host = QStringLiteral("https://sheets.googleapis.com/v4/spreadsheets/sheet123/values/Sheet1");
        p.port = 0;
        p.database.clear();
        QCOMPARE(buildCloudTableBaseUrl(p), QStringLiteral("https://sheets.googleapis.com"));
        QCOMPARE(extractGoogleSpreadsheetId(p), QStringLiteral("sheet123"));

        p.database = QStringLiteral("explicit-id");
        QCOMPARE(extractGoogleSpreadsheetId(p), QStringLiteral("explicit-id"));

        p.host = QStringLiteral("127.0.0.1");
        p.port = 18080;
        p.tls = false;
        QCOMPARE(buildCloudTableBaseUrl(p), QStringLiteral("http://127.0.0.1:18080"));
    }

    void feishuParsers() {
        const QByteArray tablesJson = R"({
            "code": 0,
            "msg": "success",
            "data": {
                "items": [
                    {"table_id": "tbl1", "name": "订单表", "revision": 7}
                ]
            }
        })";
        QString err;
        const auto tables = parseFeishuTablesJson(tablesJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tables.size()), 1);
        QCOMPARE(tables.at(0).id, QStringLiteral("tbl1"));
        QCOMPARE(tables.at(0).name, QStringLiteral("订单表"));

        const QByteArray recordsJson = R"({
            "code": 0,
            "data": {
                "has_more": true,
                "page_token": "tok_2",
                "items": [
                    {
                        "record_id": "rec1",
                        "fields": {
                            "Title": [{"text": "Hello", "type": "text"}],
                            "Amount": 42,
                            "Tags": ["vip", "paid"],
                            "Owner": {"name": "Alice"}
                        }
                    }
                ]
            }
        })";
        const CloudTablePage page = parseFeishuRecordsJson(recordsJson, &err);
        QVERIFY(page.ok);
        QVERIFY(page.hasMore);
        QCOMPARE(page.nextCursor, QStringLiteral("tok_2"));
        QCOMPARE(int(page.rows.size()), 1);
        QCOMPARE(page.columns.at(0), QStringLiteral("record_id"));
        QCOMPARE(page.rows.at(0).at(page.columns.indexOf(QStringLiteral("Title"))), QStringLiteral("Hello"));
        QCOMPARE(page.rows.at(0).at(page.columns.indexOf(QStringLiteral("Amount"))), QStringLiteral("42"));
        QCOMPARE(page.rows.at(0).at(page.columns.indexOf(QStringLiteral("Tags"))), QStringLiteral("vip, paid"));
        QCOMPARE(page.rows.at(0).at(page.columns.indexOf(QStringLiteral("Owner"))), QStringLiteral("Alice"));
    }

    void notionParsers() {
        const QByteArray dbsJson = R"({
            "object": "list",
            "results": [
                {
                    "object": "database",
                    "id": "db-123",
                    "title": [{"plain_text": "Roadmap"}],
                    "description": [{"plain_text": "Q1 tasks"}],
                    "properties": {"Name": {"type": "title"}, "Score": {"type": "number"}}
                }
            ]
        })";
        QString err;
        const auto dbs = parseNotionDatabasesJson(dbsJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(dbs.size()), 1);
        QCOMPARE(dbs.at(0).id, QStringLiteral("db-123"));
        QCOMPARE(dbs.at(0).name, QStringLiteral("Roadmap"));
        QCOMPARE(int(dbs.at(0).fieldNames.size()), 2);

        const QByteArray queryJson = R"({
            "object": "list",
            "has_more": true,
            "next_cursor": "cur-9",
            "results": [
                {
                    "id": "pg-1",
                    "properties": {
                        "Name": {"type": "title", "title": [{"plain_text": "Ship"}]},
                        "Notes": {"type": "rich_text", "rich_text": [{"plain_text": "Alpha"}]},
                        "Score": {"type": "number", "number": 98.5},
                        "Priority": {"type": "select", "select": {"name": "High"}},
                        "Tags": {"type": "multi_select", "multi_select": [{"name": "core"}, {"name": "ui"}]},
                        "Due": {"type": "date", "date": {"start": "2026-01-01", "end": "2026-01-10"}},
                        "Done": {"type": "checkbox", "checkbox": true},
                        "Link": {"type": "url", "url": "https://example.com"},
                        "Email": {"type": "email", "email": "a@example.com"},
                        "Phone": {"type": "phone_number", "phone_number": "+12345"},
                        "Status": {"type": "status", "status": {"name": "In Progress"}},
                        "Owners": {"type": "people", "people": [{"name": "Bob"}, {"name": "Carol"}]},
                        "Calc": {"type": "formula", "formula": {"type": "string", "string": "OK"}}
                    }
                }
            ]
        })";
        const CloudTablePage page = parseNotionQueryJson(queryJson, &err);
        QVERIFY(page.ok);
        QVERIFY(page.hasMore);
        QCOMPARE(page.nextCursor, QStringLiteral("cur-9"));
        QCOMPARE(int(page.rows.size()), 1);
        auto cell = [&](const QString &col) {
            return page.rows.at(0).at(page.columns.indexOf(col));
        };
        QCOMPARE(cell(QStringLiteral("Name")), QStringLiteral("Ship"));
        QCOMPARE(cell(QStringLiteral("Notes")), QStringLiteral("Alpha"));
        QCOMPARE(cell(QStringLiteral("Score")), QStringLiteral("98.5"));
        QCOMPARE(cell(QStringLiteral("Priority")), QStringLiteral("High"));
        QCOMPARE(cell(QStringLiteral("Tags")), QStringLiteral("core, ui"));
        QCOMPARE(cell(QStringLiteral("Due")), QStringLiteral("2026-01-01 -> 2026-01-10"));
        QCOMPARE(cell(QStringLiteral("Done")), QStringLiteral("true"));
        QCOMPARE(cell(QStringLiteral("Link")), QStringLiteral("https://example.com"));
        QCOMPARE(cell(QStringLiteral("Email")), QStringLiteral("a@example.com"));
        QCOMPARE(cell(QStringLiteral("Phone")), QStringLiteral("+12345"));
        QCOMPARE(cell(QStringLiteral("Status")), QStringLiteral("In Progress"));
        QCOMPARE(cell(QStringLiteral("Owners")), QStringLiteral("Bob, Carol"));
        QCOMPARE(cell(QStringLiteral("Calc")), QStringLiteral("OK"));
    }

    void airtableParsers() {
        const QByteArray tablesJson = R"({
            "tables": [
                {
                    "id": "tblABC",
                    "name": "Contacts",
                    "description": "CRM",
                    "fields": [{"name": "Name"}, {"name": "Email"}]
                }
            ]
        })";
        QString err;
        const auto tables = parseAirtableTablesJson(tablesJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tables.size()), 1);
        QCOMPARE(tables.at(0).id, QStringLiteral("tblABC"));
        QCOMPARE(int(tables.at(0).fieldNames.size()), 2);

        const QByteArray recordsJson = R"({
            "offset": "itrNext",
            "records": [
                {"id": "recX", "fields": {"Name": "Dana", "Tags": ["lead", "q1"]}}
            ]
        })";
        const CloudTablePage page = parseAirtableRecordsJson(recordsJson, &err);
        QVERIFY(page.ok);
        QVERIFY(page.hasMore);
        QCOMPARE(page.nextCursor, QStringLiteral("itrNext"));
        QCOMPARE(page.rows.at(0).at(page.columns.indexOf(QStringLiteral("Name"))), QStringLiteral("Dana"));
        QCOMPARE(page.rows.at(0).at(page.columns.indexOf(QStringLiteral("Tags"))), QStringLiteral("lead, q1"));
    }

    void googleSheetsParsers() {
        const QByteArray metaJson = QByteArrayLiteral(
            "{\"properties\":{\"title\":\"Sales\"},\"sheets\":["
            "{\"properties\":{\"sheetId\":0,\"title\":\"Orders\",\"gridProperties\":{\"rowCount\":100,\"columnCount\":8}}},"
            "{\"properties\":{\"sheetId\":1,\"title\":\"Summary\"}}]}");
        QString err;
        const auto sheets = parseGoogleSheetsMetaJson(metaJson, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(sheets.size()), 2);
        QCOMPARE(sheets.at(0).id, QStringLiteral("Orders"));
        QCOMPARE(sheets.at(0).name, QStringLiteral("Orders"));
        QVERIFY(sheets.at(0).description.contains(QStringLiteral("Sales")));
        QCOMPARE(sheets.at(1).id, QStringLiteral("Summary"));

        const QByteArray valuesJson = QByteArrayLiteral(
            "{\"range\":\"Orders!A1:C5\",\"majorDimension\":\"ROWS\",\"values\":["
            "[\"id\",\"customer\",\"\"],"
            "[\"1\",\"Alice\",\"vip\"],"
            "[\"2\",\"Bob\"],"
            "[\"3\",\"Carol\",\"new\"]]}");
        const CloudTablePage page1 = parseGoogleSheetsValuesJson(valuesJson, 0, 2, &err);
        QVERIFY(page1.ok);
        QVERIFY(page1.hasMore);
        QCOMPARE(page1.nextCursor, QStringLiteral("2"));
        QCOMPARE(page1.columns, (QStringList{QStringLiteral("id"), QStringLiteral("customer"), QStringLiteral("col_3")}));
        QCOMPARE(int(page1.rows.size()), 2);
        QCOMPARE(page1.rows.at(0).at(1), QStringLiteral("Alice"));
        QCOMPARE(page1.rows.at(1).at(2), QString());

        const CloudTablePage page2 = parseGoogleSheetsValuesJson(valuesJson, 2, 2, &err);
        QVERIFY(page2.ok);
        QVERIFY(!page2.hasMore);
        QVERIFY(page2.nextCursor.isEmpty());
        QCOMPARE(int(page2.rows.size()), 1);
        QCOMPARE(page2.rows.at(0).at(1), QStringLiteral("Carol"));
        QCOMPARE(page2.rows.at(0).at(2), QStringLiteral("new"));

        const QByteArray apiErrJson = QByteArrayLiteral(
            "{\"error\":{\"code\":403,\"message\":\"The caller does not have permission\"}}");
        QString err2;
        const auto emptySheets = parseGoogleSheetsMetaJson(apiErrJson, &err2);
        QVERIFY(emptySheets.isEmpty());
        QCOMPARE(err2, QStringLiteral("The caller does not have permission"));
        const CloudTablePage errPage = parseGoogleSheetsValuesJson(apiErrJson, 0, 10, &err2);
        QVERIFY(!errPage.ok);
        QCOMPARE(errPage.error, QStringLiteral("The caller does not have permission"));
    }

    void mockHttpEndToEnd() {
        MockHttpServer server({
            {"GET", "/open-apis/bitable/v1/apps/app1/tables", 200,
             R"({"code":0,"data":{"items":[{"table_id":"t1","name":"FeishuTbl"}]}})"},
            {"GET", "/open-apis/bitable/v1/apps/app1/tables/t1/records", 200,
             R"({"code":0,"data":{"has_more":false,"items":[{"record_id":"r1","fields":{"K":"V"}}]}}"},
            {"POST", "/v1/search", 200,
             R"({"object":"list","results":[{"object":"database","id":"n1","title":[{"plain_text":"NotionTbl"}],"properties":{}}]})"},
            {"POST", "/v1/databases/n1/query", 200,
             R"({"object":"list","has_more":false,"results":[{"id":"p1","properties":{"Col":{"type":"title","title":[{"plain_text":"Val"}]}}}]})"},
            {"GET", "/v0/meta/bases/base1/tables", 200,
             R"({"tables":[{"id":"a1","name":"AirTbl","fields":[{"name":"F"}]}]})"},
            {"GET", "/v0/base1/a1", 200,
             R"({"records":[{"id":"rec1","fields":{"F":"Hello"}}]})"},
            {"GET", "/v4/spreadsheets/gs1/values/Sheet1", 200,
             QByteArrayLiteral("{\"values\":[[\"Name\",\"Qty\"],[\"Pen\",\"5\"],[\"Book\",\"2\"],[\"Cup\",\"9\"]]}")},
            {"GET", "/v4/spreadsheets/gs1", 200,
             QByteArrayLiteral("{\"properties\":{\"title\":\"Inv\"},\"sheets\":[{\"properties\":{\"sheetId\":0,\"title\":\"Sheet1\"}}]}")},
            {"GET", "/v4/spreadsheets/gs-err", 403,
             QByteArrayLiteral("{\"error\":{\"code\":403,\"message\":\"bad key secret-key-val\"}}")}
        });
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        // Feishu
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::FeishuBitable;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;
            p.database = QStringLiteral("app1");
            p.password = QStringLiteral("tok-secret");
            QString summary, err;
            QVERIFY(testCloudTableConnection(p, &summary, &err, 5000));
            const auto page = fetchCloudTablePage(p, QStringLiteral("t1"), {}, 10, 5000);
            QVERIFY(page.ok);
            QCOMPARE(int(page.rows.size()), 1);
        }

        // Notion
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::NotionDb;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;
            p.password = QStringLiteral("ntn-secret");
            QString err;
            const auto tables = listCloudTables(p, &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(tables.size()), 1);
            const auto page = fetchCloudTablePage(p, QStringLiteral("n1"), {}, 10, 5000);
            QVERIFY(page.ok);
            QCOMPARE(int(page.rows.size()), 1);
        }

        // Airtable
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Airtable;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;
            p.database = QStringLiteral("base1");
            p.password = QStringLiteral("pat-secret");
            QString err;
            const auto tables = listCloudTables(p, &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(tables.size()), 1);
            const auto page = fetchCloudTablePage(p, QStringLiteral("a1"), {}, 10, 5000);
            QVERIFY(page.ok);
            QCOMPARE(int(page.rows.size()), 1);
        }

        // Google Sheets (Bearer token & spreadsheet ID from host path)
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::GoogleSheets;
            p.host = QStringLiteral("http://127.0.0.1:%1/v4/spreadsheets/gs1").arg(server.serverPort());
            p.tls = false;
            p.password = QStringLiteral("oauth-tok-123");
            QString summary, err;
            QVERIFY(testCloudTableConnection(p, &summary, &err, 5000));
            QVERIFY(server.lastRequest().contains("Authorization: Bearer oauth-tok-123"));
            const auto page1 = fetchCloudTablePage(p, QStringLiteral("Sheet1"), {}, 2, 5000);
            QVERIFY(page1.ok);
            QVERIFY(page1.hasMore);
            QCOMPARE(page1.nextCursor, QStringLiteral("2"));
            QCOMPARE(int(page1.rows.size()), 2);
            const auto page2 = fetchCloudTablePage(p, QStringLiteral("Sheet1"), page1.nextCursor, 2, 5000);
            QVERIFY(page2.ok);
            QVERIFY(!page2.hasMore);
            QCOMPARE(int(page2.rows.size()), 1);
            QCOMPARE(page2.rows.at(0).at(0), QStringLiteral("Cup"));
        }

        // Google Sheets (API key mode via user="apikey" + secret redaction on error)
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::GoogleSheets;
            p.host = QStringLiteral("127.0.0.1");
            p.port = server.serverPort();
            p.tls = false;
            p.database = QStringLiteral("gs1");
            p.user = QStringLiteral("apikey");
            p.password = QStringLiteral("api-key-xyz");
            QString err;
            const auto tables = listCloudTables(p, &err, 5000);
            QVERIFY(err.isEmpty());
            QCOMPARE(int(tables.size()), 1);
            QVERIFY(server.lastRequest().contains("key=api-key-xyz"));
            QVERIFY(!server.lastRequest().contains("Authorization: Bearer"));

            p.database = QStringLiteral("gs-err");
            p.password = QStringLiteral("secret-key-val");
            QString errRedacted;
            const auto failTables = listCloudTables(p, &errRedacted, 5000);
            QVERIFY(failTables.isEmpty());
            QVERIFY(!errRedacted.isEmpty());
            QVERIFY(!errRedacted.contains(QStringLiteral("secret-key-val")));
        }
    }

    void csvExportRfc4180() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("out.csv"));

        CloudTablePage page;
        page.ok = true;
        page.columns = QStringList{QStringLiteral("name"), QStringLiteral("note")};
        page.rows.append(QStringList{QStringLiteral("Alice, Jr."), QStringLiteral("said \"hi\"\nline2")});

        const CloudTableExportResult res = exportCloudTableToCsv(page, path);
        QVERIFY(res.ok);
        QCOMPARE(res.rowCount, qint64(1));

        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray bytes = f.readAll();
        QCOMPARE(bytes, QByteArray("name,note\r\n\"Alice, Jr.\",\"said \"\"hi\"\"\nline2\"\r\n"));
    }

    void workbenchPaneSmokeAllKinds() {
        const DatabaseKind kinds[] = {
            DatabaseKind::FeishuBitable,
            DatabaseKind::NotionDb,
            DatabaseKind::Airtable,
            DatabaseKind::GoogleSheets
        };
        for (DatabaseKind kind : kinds) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = QStringLiteral("demo-base");
            quesail::ui::CloudTableWorkbenchPane pane(p);
            QVERIFY(pane.engineBadge() != nullptr);
            QVERIFY(pane.tableListWidget() != nullptr);
            QVERIFY(pane.dataTableWidget() != nullptr);
            QVERIFY(pane.detailEditor() != nullptr);
            QCOMPARE(pane.baseLabel()->text(), QStringLiteral("demo-base"));
        }
    }
};

QTEST_MAIN(SftpAndCloudTablesTest)
#include "sftp_and_cloud_tables_test.moc"
