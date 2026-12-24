// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_stream_load_page.hpp"
#include "doris_tools_dialog.hpp"
#include "extended_catalog.hpp"

#include "quesail/database.hpp"
#include "quesail/doris_stream_load.hpp"
#include "quesail/node_actions.hpp"

#include <QByteArray>
#include <QLineEdit>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtTest/QtTest>

#include <functional>

using namespace quesail;

namespace {

class MockDorisCatalogDb final : public Database {
public:
    std::function<QueryResult(const QString &)> handler;
    QStringList executed;

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executed.append(sql);
        return handler ? handler(sql) : QueryResult{};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("2.1.6"); }
};

ConnectionProfile dorisProfile() {
    ConnectionProfile p;
    p.id = QStringLiteral("doris-test");
    p.name = QStringLiteral("Doris Test");
    p.driver = DatabaseKind::Doris;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 9030;
    p.user = QStringLiteral("doris_user");
    p.password = QStringLiteral("s3cr3t-pass");
    p.database = QStringLiteral("dw");
    return p;
}

} // namespace

class DorisSuiteTest final : public QObject {
    Q_OBJECT

private slots:
    void multiCatalogTreePreviewDefinitionAndActions() {
        const auto p = dorisProfile();
        const auto cancel = cancellation();
        MockDorisCatalogDb db;
        db.handler = [](const QString &sql) -> QueryResult {
            QueryResult r;
            if (sql == QLatin1String("SHOW DATABASES")) {
                r.columns = QStringList{QStringLiteral("Database")};
                r.rows = {{QStringLiteral("dw")}};
            } else if (sql == QLatin1String("SHOW CATALOGS")) {
                r.columns = QStringList{QStringLiteral("CatalogId"), QStringLiteral("CatalogName"),
                                        QStringLiteral("Type"), QStringLiteral("Comment")};
                r.rows = {
                    {0, QStringLiteral("internal"), QStringLiteral("internal"), QStringLiteral("Default internal")},
                    {100, QStringLiteral("iceberg_ctl"), QStringLiteral("iceberg"), QStringLiteral("Lakehouse")},
                };
            } else if (sql == QLatin1String("SHOW DATABASES FROM `iceberg_ctl`")) {
                r.columns = QStringList{QStringLiteral("Database")};
                r.rows = {{QStringLiteral("sales")}};
            } else if (sql == QLatin1String("SHOW TABLES FROM `iceberg_ctl`.`sales`;")) {
                r.columns = QStringList{QStringLiteral("Tables_in_sales")};
                r.rows = {{QStringLiteral("events")}};
            } else if (sql == QLatin1String("DESCRIBE `iceberg_ctl`.`sales`.`events`")) {
                r.columns = QStringList{QStringLiteral("Field"), QStringLiteral("Type")};
                r.rows = {{QStringLiteral("id"), QStringLiteral("BIGINT")}, {QStringLiteral("ts"), QStringLiteral("DATETIME")}};
            }
            return r;
        };

        // Connection root includes externalCatalogs folder
        CatalogNode root;
        root.kind = QStringLiteral("connection");
        const auto rootRes = loadExtendedCatalog(db, p, root, cancel);
        QVERIFY2(rootRes.error.isEmpty(), qPrintable(rootRes.error));
        bool sawExtFolder = false;
        for (int i = 0; i < int(rootRes.nodes.size()); ++i) {
            if (rootRes.nodes.at(i).kind == QLatin1String("externalCatalogs"))
                sawExtFolder = true;
        }
        QVERIFY(sawExtFolder);

        // externalCatalogs skips internal
        CatalogNode extFolder;
        extFolder.kind = QStringLiteral("externalCatalogs");
        const auto catRes = loadExtendedCatalog(db, p, extFolder, cancel);
        QCOMPARE(int(catRes.nodes.size()), 1);
        const CatalogNode catNode = catRes.nodes.at(0);
        QCOMPARE(catNode.kind, QStringLiteral("externalCatalog"));
        QCOMPARE(catNode.name, QStringLiteral("iceberg_ctl"));
        QCOMPARE(extendedDefinition(p, catNode), QStringLiteral("SHOW CREATE CATALOG `iceberg_ctl`"));

        // externalCatalog -> externalCatalogDb -> externalCatalogTable -> columns
        const auto dbRes = loadExtendedCatalog(db, p, catNode, cancel);
        QCOMPARE(int(dbRes.nodes.size()), 1);
        const CatalogNode dbNode = dbRes.nodes.at(0);
        QCOMPARE(dbNode.kind, QStringLiteral("externalCatalogDb"));
        const auto tblRes = loadExtendedCatalog(db, p, dbNode, cancel);
        QCOMPARE(int(tblRes.nodes.size()), 1);
        const CatalogNode tblNode = tblRes.nodes.at(0);
        QCOMPARE(tblNode.kind, QStringLiteral("externalCatalogTable"));
        QCOMPARE(extendedPreview(p, tblNode), QStringLiteral("SELECT * FROM `iceberg_ctl`.`sales`.`events` LIMIT 100"));
        QCOMPARE(extendedDefinition(p, tblNode), QStringLiteral("SHOW CREATE TABLE `iceberg_ctl`.`sales`.`events`"));
        const auto colRes = loadExtendedCatalog(db, p, tblNode, cancel);
        QCOMPARE(int(colRes.nodes.size()), 2);
        QCOMPARE(colRes.nodes.at(0).name, QStringLiteral("id"));

        // Context menu actions
        QVERIFY(nodeActions(extFolder, false, p.driver).contains(NodeAction::Refresh));
        QVERIFY(nodeActions(catNode, false, p.driver).contains(NodeAction::Definition));
        QVERIFY(nodeActions(dbNode, false, p.driver).contains(NodeAction::NewQuery));
        const auto tblActs = nodeActions(tblNode, false, p.driver);
        QVERIFY(tblActs.contains(NodeAction::Preview));
        QVERIFY(tblActs.contains(NodeAction::Definition));
        QVERIFY(tblActs.contains(NodeAction::NewQuery));
    }

    void streamLoadUrlHeadersCurlAndResponseParsing() {
        DorisStreamLoadRequest req;
        req.host = QStringLiteral("127.0.0.1");
        req.httpPort = 8030;
        req.database = QStringLiteral("dw");
        req.table = QStringLiteral("events");
        req.label = QStringLiteral("lbl_001");
        req.format = DorisStreamLoadFormat::Csv;
        req.columnSeparator = QStringLiteral("|");
        req.strictMode = true;
        req.maxFilterRatio = 0.05;
        req.filePath = QStringLiteral("/tmp/data.csv");

        QCOMPARE(buildDorisStreamLoadUrl(req).toString(),
                 QStringLiteral("http://127.0.0.1:8030/api/dw/events/_stream_load"));

        const auto csvHeaders = buildDorisStreamLoadHeaders(req);
        bool sawFormatCsv = false, sawSep = false, sawStrict = false;
        for (int i = 0; i < int(csvHeaders.size()); ++i) {
            if (csvHeaders.at(i).first == "format" && csvHeaders.at(i).second == "csv") sawFormatCsv = true;
            if (csvHeaders.at(i).first == "column_separator" && csvHeaders.at(i).second == "|") sawSep = true;
            if (csvHeaders.at(i).first == "strict_mode" && csvHeaders.at(i).second == "true") sawStrict = true;
        }
        QVERIFY(sawFormatCsv && sawSep && sawStrict);

        const QString curl = buildDorisStreamLoadCurlPreview(req, QStringLiteral("doris_user"));
        QVERIFY(curl.contains(QLatin1String("doris_user:***")));
        QVERIFY(!curl.contains(QLatin1String("s3cr3t-pass")));
        QVERIFY(curl.contains(QLatin1String("/api/dw/events/_stream_load")));

        req.format = DorisStreamLoadFormat::JsonLines;
        const auto jlHeaders = buildDorisStreamLoadHeaders(req);
        bool sawByLine = false;
        for (int i = 0; i < int(jlHeaders.size()); ++i)
            if (jlHeaders.at(i).first == "read_json_by_line" && jlHeaders.at(i).second == "true") sawByLine = true;
        QVERIFY(sawByLine);

        const QByteArray json = R"({"TxnId":42,"Label":"lbl_001","Status":"Success","Message":"OK","NumberTotalRows":10,"NumberLoadedRows":9,"NumberFilteredRows":1,"LoadBytes":256,"LoadTimeMs":12})";
        const auto parsed = parseDorisStreamLoadResponse(json, 200);
        QVERIFY(parsed.success);
        QCOMPARE(parsed.txnId, QStringLiteral("42"));
        QCOMPARE(parsed.numberTotalRows, qint64(10));
        QCOMPARE(parsed.numberLoadedRows, qint64(9));
        QCOMPARE(parsed.numberFilteredRows, qint64(1));
    }

    void streamLoadFollowsFeToBe307RedirectWithBasicAuth() {
        QTcpServer beServer;
        QVERIFY(beServer.listen(QHostAddress::LocalHost, 0));
        const quint16 bePort = beServer.serverPort();

        QByteArray beCapturedHeaders;
        QByteArray beCapturedBody;
        QObject::connect(&beServer, &QTcpServer::newConnection, &beServer, [&] {
            QTcpSocket *sock = beServer.nextPendingConnection();
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, &beCapturedHeaders, &beCapturedBody] {
                const QByteArray chunk = sock->readAll();
                beCapturedHeaders.append(chunk);
                const int sep = beCapturedHeaders.indexOf("\r\n\r\n");
                if (sep >= 0) {
                    beCapturedBody = beCapturedHeaders.mid(sep + 4);
                    const QByteArray body = R"({"TxnId":99,"Label":"redir_lbl","Status":"Success","Message":"OK","NumberTotalRows":2,"NumberLoadedRows":2,"NumberFilteredRows":0,"LoadBytes":12,"LoadTimeMs":5})";
                    const QByteArray resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                                            QByteArray::number(int(body.size())) + "\r\nConnection: close\r\n\r\n" + body;
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                }
            });
        });

        QTcpServer feServer;
        QVERIFY(feServer.listen(QHostAddress::LocalHost, 0));
        const quint16 fePort = feServer.serverPort();
        QObject::connect(&feServer, &QTcpServer::newConnection, &feServer, [&] {
            QTcpSocket *sock = feServer.nextPendingConnection();
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, bePort] {
                sock->readAll();
                const QByteArray resp = "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:" +
                                        QByteArray::number(bePort) +
                                        "/api/dw/events/_stream_load\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                sock->write(resp);
                sock->flush();
                sock->disconnectFromHost();
            });
        });

        const auto p = dorisProfile();
        DorisStreamLoadRequest req;
        req.host = QStringLiteral("127.0.0.1");
        req.httpPort = int(fePort);
        req.database = QStringLiteral("dw");
        req.table = QStringLiteral("events");
        req.label = QStringLiteral("redir_lbl");
        req.payload = QByteArrayLiteral("1,alice\n2,bob");

        DorisStreamLoadResult res;
        QThread *worker = QThread::create([&] {
            res = executeDorisStreamLoad(p, req, cancellation());
        });
        worker->start();
        QVERIFY(QTest::qWaitFor([&] { return worker->isFinished(); }, 5000));
        worker->wait();
        delete worker;

        QVERIFY2(res.success, qPrintable(res.message));
        QCOMPARE(res.txnId, QStringLiteral("99"));
        QCOMPARE(res.numberLoadedRows, qint64(2));
        const QByteArray expectedAuth = "Basic " + (p.user + QLatin1Char(':') + p.password).toUtf8().toBase64();
        QVERIFY(beCapturedHeaders.contains("PUT /api/dw/events/_stream_load"));
        QVERIFY(beCapturedHeaders.toLower().contains(("authorization: " + expectedAuth).toLower()));
        QVERIFY(beCapturedBody.contains("1,alice"));
    }

    void dorisToolsDialogHostsStreamLoadPage() {
        const auto p = dorisProfile();
        ui::DorisToolsDialog dlg(p);
        dlg.switchToPage(4);
        QCOMPARE(dlg.currentPageIndex(), 4);
        auto *page = dlg.streamLoadPage();
        QVERIFY(page != nullptr);
        page->setTarget(QStringLiteral("dw"), QStringLiteral("orders"), QStringLiteral("/tmp/orders.csv"));
        dlg.previewStreamLoadCurl();
        const QString console = dlg.consoleText();
        QVERIFY(console.contains(QLatin1String("doris_user:***")));
        QVERIFY(!console.contains(QLatin1String("s3cr3t-pass")));
        QVERIFY(console.contains(QLatin1String("/api/dw/orders/_stream_load")));
    }
};

QTEST_MAIN(DorisSuiteTest)
#include "doris_suite_test.moc"
