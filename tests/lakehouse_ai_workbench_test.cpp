// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/lakehouse_ai_workbench_pane.hpp"
#include "quesail/lakehouse_ai_workbench.hpp"
#include "quesail/ui_theme.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;
using namespace quesail::ui;

namespace {

bool writeSampleFile(const QString &path, const QByteArray &data) {
    QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return false;
    }
    const bool ok = f.write(data) == qint64(data.size());
    f.close();
    return ok;
}

class MockNessieServer final : public QObject {
public:
    struct RecordedRequest {
        QByteArray method;
        QString target;
        QByteArray authHeader;
        QByteArray body;
    };

    explicit MockNessieServer(QObject *parent = nullptr)
        : QObject(parent)
        , server_(this) {
        QObject::connect(&server_, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *sock = server_.nextPendingConnection()) {
                handleSocket(sock);
            }
        });
    }

    bool start() {
        return server_.listen(QHostAddress::LocalHost, 0);
    }

    quint16 port() const {
        return server_.serverPort();
    }

    QVector<RecordedRequest> requests;

private:
    void handleSocket(QTcpSocket *sock) {
        auto *buf = new QByteArray();
        QObject::connect(sock, &QTcpSocket::disconnected, sock, [sock, buf]() {
            delete buf;
            sock->deleteLater();
        });
        QObject::connect(sock, &QTcpSocket::readyRead, sock, [this, sock, buf]() {
            buf->append(sock->readAll());
            const int headerEnd = buf->indexOf("\r\n\r\n");
            if (headerEnd < 0) {
                return;
            }
            const QByteArray headerBytes = buf->left(headerEnd);
            const QList<QByteArray> lines = headerBytes.split('\n');
            if (lines.isEmpty()) {
                sock->disconnectFromHost();
                return;
            }
            int contentLength = 0;
            QByteArray authHeader;
            for (int i = 1; i < int(lines.size()); ++i) {
                const QByteArray line = lines.at(i).trimmed();
                const int colon = line.indexOf(':');
                if (colon <= 0) {
                    continue;
                }
                const QByteArray key = line.left(colon).trimmed().toLower();
                const QByteArray val = line.mid(colon + 1).trimmed();
                if (key == QByteArrayLiteral("content-length")) {
                    contentLength = val.toInt();
                } else if (key == QByteArrayLiteral("authorization")) {
                    authHeader = val;
                }
            }
            const int totalExpected = headerEnd + 4 + contentLength;
            if (int(buf->size()) < totalExpected) {
                return;
            }

            const QList<QByteArray> reqLine = lines.at(0).trimmed().split(' ');
            const QByteArray method = reqLine.size() >= 1 ? reqLine.at(0) : QByteArray();
            const QString target = reqLine.size() >= 2
                ? QString::fromUtf8(reqLine.at(1))
                : QString();
            const QByteArray body = buf->mid(headerEnd + 4, contentLength);
            buf->clear();

            RecordedRequest rec;
            rec.method = method;
            rec.target = target;
            rec.authHeader = authHeader;
            rec.body = body;
            requests.append(rec);

            int status = 404;
            QByteArray statusText = "Not Found";
            QByteArray respBody = QByteArrayLiteral("{\"message\":\"not found\"}");

            if (method == QByteArrayLiteral("GET") && target == QStringLiteral("/api/v2/config")) {
                status = 200;
                statusText = "OK";
                respBody = QByteArrayLiteral("{\"defaultBranch\":\"main\",\"maxSupportedApiVersion\":2}");
            } else if (method == QByteArrayLiteral("GET") && target == QStringLiteral("/api/v2/trees")) {
                status = 200;
                statusText = "OK";
                respBody = QByteArrayLiteral(
                    "{\"references\":["
                    "{\"type\":\"BRANCH\",\"name\":\"main\",\"hash\":\"aaa111222333\"},"
                    "{\"type\":\"TAG\",\"name\":\"v1.0\",\"hash\":\"bbb444555666\"}"
                    "]}");
            } else if (method == QByteArrayLiteral("GET") &&
                       target == QStringLiteral("/api/v2/trees/main/entries")) {
                status = 200;
                statusText = "OK";
                respBody = QByteArrayLiteral(
                    "{\"entries\":["
                    "{\"type\":\"NAMESPACE\",\"name\":{\"elements\":[\"analytics\"]}},"
                    "{\"type\":\"ICEBERG_TABLE\",\"name\":{\"elements\":[\"analytics\",\"events\"]},"
                    "\"content\":{\"metadataLocation\":\"s3://lake/analytics/events/metadata/v1.json\"}}"
                    "]}");
            } else if (method == QByteArrayLiteral("GET") &&
                       target.startsWith(QStringLiteral("/api/v2/trees/main/history"))) {
                status = 200;
                statusText = "OK";
                respBody = QByteArrayLiteral(
                    "{\"logEntries\":[{"
                    "\"commitMeta\":{\"hash\":\"aaa111222333\",\"author\":\"alice\","
                    "\"committer\":\"bot\",\"message\":\"create events table\","
                    "\"commitTime\":\"2026-12-30T01:02:03Z\"}}]}");
            } else if (method == QByteArrayLiteral("POST") &&
                       target.startsWith(QStringLiteral("/api/v2/trees?"))) {
                status = 200;
                statusText = "OK";
                respBody = QByteArrayLiteral("{\"reference\":{\"type\":\"BRANCH\",\"name\":\"dev\",\"hash\":\"aaa111222333\"}}");
            }

            const QByteArray response =
                QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status) + ' ' + statusText +
                QByteArrayLiteral("\r\nContent-Type: application/json\r\nContent-Length: ") +
                QByteArray::number(int(respBody.size())) +
                QByteArrayLiteral("\r\nConnection: close\r\n\r\n") +
                respBody;
            sock->write(response);
            sock->flush();
            sock->disconnectFromHost();
        });
    }

    QTcpServer server_;
};

} // namespace

class LakehouseAiWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void nessieUrlBuilderAndParsers() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Nessie;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 0;
        p.tls = false;
        QCOMPARE(buildNessieBaseUrl(p), QStringLiteral("http://127.0.0.1:19120"));

        p.tls = true;
        p.host = QStringLiteral("nessie.internal");
        p.port = 8443;
        QCOMPARE(buildNessieBaseUrl(p), QStringLiteral("https://nessie.internal:8443"));

        p.host = QStringLiteral("http://10.0.0.2:19121/api/v2/");
        QCOMPARE(buildNessieBaseUrl(p), QStringLiteral("http://10.0.0.2:19121"));

        p.host = QStringLiteral("::1");
        p.port = 19120;
        p.tls = false;
        QCOMPARE(buildNessieBaseUrl(p), QStringLiteral("http://[::1]:19120"));

        // References parser
        const auto refs = parseNessieReferencesJson(QByteArrayLiteral(
            "{\"references\":["
            "{\"type\":\"BRANCH\",\"name\":\"main\",\"hash\":\"h1\"},"
            "{\"type\":\"TAG\",\"name\":\"release-1\",\"hash\":\"h2\"}"
            "]}"));
        QCOMPARE(int(refs.size()), 2);
        QCOMPARE(refs.at(0).type, QStringLiteral("BRANCH"));
        QCOMPARE(refs.at(0).name, QStringLiteral("main"));
        QCOMPARE(refs.at(1).type, QStringLiteral("TAG"));
        QCOMPARE(refs.at(1).hash, QStringLiteral("h2"));

        // Entries parser
        const auto entries = parseNessieEntriesJson(QByteArrayLiteral(
            "{\"entries\":["
            "{\"type\":\"ICEBERG_TABLE\",\"name\":{\"elements\":[\"db\",\"orders\"]},\"content\":{\"metadataLocation\":\"s3://b/orders.json\"}},"
            "{\"type\":\"NAMESPACE\",\"name\":{\"elements\":[\"db\"]}}"
            "]}"));
        QCOMPARE(int(entries.size()), 2);
        QCOMPARE(entries.at(0).name, QStringLiteral("db.orders"));
        QCOMPARE(entries.at(0).elements, (QStringList{QStringLiteral("db"), QStringLiteral("orders")}));
        QCOMPARE(entries.at(0).metadataLocation, QStringLiteral("s3://b/orders.json"));
        QCOMPARE(entries.at(1).type, QStringLiteral("NAMESPACE"));

        // History parser
        const auto commits = parseNessieHistoryJson(QByteArrayLiteral(
            "{\"logEntries\":[{"
            "\"commitMeta\":{\"hash\":\"deadbeef\",\"authors\":[\"bob\"],\"committer\":\"ci\",\"message\":\"init\",\"commitTime\":\"2026-01-01T00:00:00Z\"}"
            "}]}"));
        QCOMPARE(int(commits.size()), 1);
        QCOMPARE(commits.at(0).hash, QStringLiteral("deadbeef"));
        QCOMPARE(commits.at(0).author, QStringLiteral("bob"));
        QCOMPARE(commits.at(0).committer, QStringLiteral("ci"));
        QCOMPARE(commits.at(0).message, QStringLiteral("init"));

        // Invalid JSON degrades cleanly
        QVERIFY(parseNessieReferencesJson("not-json").isEmpty());
        QVERIFY(parseNessieEntriesJson("{}").isEmpty());
        QVERIFY(parseNessieHistoryJson("[]").isEmpty());
    }

    void nessieLoopbackMockServerOps() {
        MockNessieServer mock;
        QVERIFY(mock.start());

        ConnectionProfile p;
        p.driver = DatabaseKind::Nessie;
        p.host = QStringLiteral("127.0.0.1");
        p.port = int(mock.port());
        p.tls = false;
        p.password = QStringLiteral("test-token");

        const NessieOpResult ping = testNessieConnection(p);
        QVERIFY2(ping.ok, qPrintable(ping.error));
        QVERIFY(ping.message.contains(QStringLiteral("main")));

        QString err;
        const auto refs = listNessieReferences(p, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(refs.size()), 2);
        QCOMPARE(refs.at(0).name, QStringLiteral("main"));

        const auto entries = listNessieEntries(p, QStringLiteral("main"), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(entries.size()), 2);
        QCOMPARE(entries.at(1).name, QStringLiteral("analytics.events"));
        QCOMPARE(entries.at(1).metadataLocation,
                 QStringLiteral("s3://lake/analytics/events/metadata/v1.json"));

        const auto commits = listNessieCommits(p, QStringLiteral("main"), 20, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(commits.size()), 1);
        QCOMPARE(commits.at(0).author, QStringLiteral("alice"));
        QCOMPARE(commits.at(0).message, QStringLiteral("create events table"));

        const NessieOpResult created = createNessieReference(
            p, QStringLiteral("dev"), QStringLiteral("main"), QStringLiteral("aaa111222333"), false);
        QVERIFY2(created.ok, qPrintable(created.error));

        QCOMPARE(int(mock.requests.size()), 5);
        QCOMPARE(mock.requests.at(0).authHeader, QByteArrayLiteral("Bearer test-token"));
        const auto &postReq = mock.requests.at(4);
        QCOMPARE(postReq.method, QByteArrayLiteral("POST"));
        QVERIFY(postReq.target.contains(QStringLiteral("name=dev")));
        QVERIFY(postReq.target.contains(QStringLiteral("type=BRANCH")));
        const QJsonObject postBody = QJsonDocument::fromJson(postReq.body).object();
        QCOMPARE(postBody.value(QStringLiteral("name")).toString(), QStringLiteral("main"));
        QCOMPARE(postBody.value(QStringLiteral("hash")).toString(), QStringLiteral("aaa111222333"));
    }

    void scanLanceDbDirectoryAndSnippets() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        const QString docsDir = tmp.filePath(QStringLiteral("docs.lance"));
        QVERIFY(writeSampleFile(docsDir + QStringLiteral("/_versions/1.manifest"), QByteArray(12, 'a')));
        QVERIFY(writeSampleFile(docsDir + QStringLiteral("/_versions/2.manifest"), QByteArray(18, 'b')));
        QVERIFY(writeSampleFile(docsDir + QStringLiteral("/data/0.lance"), QByteArray(120, 'c')));
        QVERIFY(writeSampleFile(docsDir + QStringLiteral("/_indices/vec/index.idx"), QByteArray(50, 'd')));

        const LanceScanResult scan = scanLanceDbDirectory(tmp.path());
        QVERIFY2(scan.error.isEmpty(), qPrintable(scan.error));
        QCOMPARE(int(scan.tables.size()), 1);

        const LanceTableInfo &tbl = scan.tables.at(0);
        QCOMPARE(tbl.name, QStringLiteral("docs"));
        QCOMPARE(tbl.versionCount, 2);
        QCOMPARE(tbl.fragmentCount, 1);
        QCOMPARE(tbl.indexCount, 1);
        QCOMPARE(tbl.latestManifest, QStringLiteral("2.manifest"));
        QCOMPARE(tbl.totalBytes, qint64(200));
        QVERIFY(tbl.modifiedAt.isValid());

        const QString duckSql = buildLanceDbDuckDbSnippet(tbl);
        QVERIFY(duckSql.contains(QStringLiteral("LOAD lance")));
        QVERIFY(duckSql.contains(QStringLiteral("docs.lance")));

        const QString pyCode = buildLanceDbPythonSnippet(tbl);
        QVERIFY(pyCode.contains(QStringLiteral("import lancedb")));
        QVERIFY(pyCode.contains(QStringLiteral("open_table(\"docs\")")));

        const LanceScanResult missing = scanLanceDbDirectory(tmp.filePath(QStringLiteral("does-not-exist")));
        QVERIFY(!missing.error.isEmpty());
    }

    void falkorDbHelpers() {
        QString ver;
        const QString moduleInfo = QStringLiteral(
            "# Server\r\n"
            "redis_version:7.2.4\r\n"
            "# Modules\r\n"
            "module:name=graph,ver=40206,api=1,filters=0\r\n");
        QVERIFY(detectFalkorDbFromInfo(moduleInfo, &ver));
        QCOMPARE(ver, QStringLiteral("40206"));

        const QString explicitInfo = QStringLiteral("falkordb_version:4.4.1\r\nredis_version:7.2.5\r\n");
        QVERIFY(detectFalkorDbFromInfo(explicitInfo, &ver));
        QCOMPARE(ver, QStringLiteral("4.4.1"));

        QVERIFY(!detectFalkorDbFromInfo(QStringLiteral("# Server\r\nredis_version:7.2.4\r\n"), &ver));
        QVERIFY(ver.isEmpty());

        const QStringList rwArgs =
            buildFalkorGraphQueryArgs(QStringLiteral("social"), QStringLiteral("MATCH (n) RETURN n"), false);
        QCOMPARE(rwArgs, (QStringList{QStringLiteral("GRAPH.QUERY"),
                                      QStringLiteral("social"),
                                      QStringLiteral("MATCH (n) RETURN n"),
                                      QStringLiteral("--compact")}));

        const QStringList roArgs =
            buildFalkorGraphQueryArgs(QStringLiteral("social"), QStringLiteral("MATCH (n) RETURN n"), true);
        QCOMPARE(roArgs.at(0), QStringLiteral("GRAPH.RO_QUERY"));
        QCOMPARE(roArgs.at(3), QStringLiteral("--compact"));

        QCOMPARE(formatFalkorCypherSnippet(QStringLiteral("Person")),
                 QStringLiteral("MATCH (n:Person) RETURN n LIMIT 25;"));
        QCOMPARE(formatFalkorCypherSnippet(QStringLiteral("User Profile")),
                 QStringLiteral("MATCH (n:`User Profile`) RETURN n LIMIT 25;"));
    }

    void workbenchPaneSmokeTest() {
        setCurrentThemeId(QStringLiteral("light"));

        ConnectionProfile nessieProfile;
        nessieProfile.driver = DatabaseKind::Nessie;
        nessieProfile.host = QStringLiteral("127.0.0.1");
        nessieProfile.port = 19120;
        nessieProfile.tls = false;

        LakehouseAiWorkbenchPane nessiePane(nessieProfile);
        nessiePane.resize(960, 600);
        QVERIFY(nessiePane.refSelect() != nullptr);
        QVERIFY(nessiePane.entriesTable() != nullptr);
        QVERIFY(nessiePane.historyTable() != nullptr);
        QVERIFY(nessiePane.lanceTable() == nullptr);

        setCurrentThemeId(QStringLiteral("dark"));
        QCoreApplication::processEvents();
        setCurrentThemeId(QStringLiteral("light"));

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        ConnectionProfile lanceProfile;
        lanceProfile.driver = DatabaseKind::LanceDb;
        lanceProfile.database = tmp.path();

        LakehouseAiWorkbenchPane lancePane(lanceProfile);
        lancePane.resize(960, 600);
        QVERIFY(lancePane.lanceTable() != nullptr);
        QVERIFY(lancePane.snippetViewer() != nullptr);
        QVERIFY(lancePane.rootPathLabel() != nullptr);
        QVERIFY(lancePane.refSelect() == nullptr);
        QVERIFY(lancePane.rootPathLabel()->text().contains(QDir::cleanPath(tmp.path())));
    }
};

QTEST_MAIN(LakehouseAiWorkbenchTest)
#include "lakehouse_ai_workbench_test.moc"
