// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/chrome_buttons.hpp"
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/vespa_workbench_pane.hpp"
#include "quesail/types.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/vespa_client.hpp"

#include <QByteArray>
#include <QComboBox>
#include <QFile>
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
#include <memory>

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

bool hasEllipsis(const QString &text) {
    return text.contains(QChar(0x2026)) || text.contains(QStringLiteral("..."));
}

QByteArray sampleHealthUpJson() {
    return QByteArrayLiteral(
        "{\"time\":1700000000000,"
        "\"status\":{\"code\":\"up\",\"message\":\"All services healthy\"}}");
}

QByteArray sampleHealthDownJson() {
    return QByteArrayLiteral(
        "{\"status\":{\"code\":\"down\",\"message\":\"Content node offline\"}}");
}

QByteArray sampleApplicationStatusJson() {
    return QByteArrayLiteral(
        "{\"application\":{\"meta\":{\"tenant\":\"default\",\"application\":\"music\",\"generation\":7}},"
        "\"handlers\":["
        "{\"id\":\"com.yahoo.search.handler.SearchHandler\",\"class\":\"SearchHandler\","
        "\"bundle\":\"container-search\",\"serverBindings\":[\"http://*/search/*\"]}"
        "],"
        "\"chains\":{\"default\":[{\"id\":\"s1\"},{\"id\":\"s2\"}]},"
        "\"components\":["
        "{\"id\":\"my-ranker\",\"class\":\"MyRanker\",\"bundle\":\"app-bundle\",\"version\":\"1.0\"}"
        "]}");
}

QByteArray sampleSearchJson() {
    return QByteArrayLiteral(
        "{\"root\":{\"id\":\"toplevel\",\"relevance\":1.0,"
        "\"fields\":{\"totalCount\":42},"
        "\"coverage\":{\"coverage\":99.5,\"documents\":1200,\"full\":true},"
        "\"children\":["
        "{\"id\":\"id:music:album::1\",\"relevance\":0.9512,\"source\":\"music\","
        "\"fields\":{\"artist\":\"Coldplay\",\"album\":\"Parachutes\",\"year\":2000}},"
        "{\"id\":\"id:music:album::2\",\"relevance\":0.8240,\"source\":\"music\","
        "\"fields\":{\"artist\":\"Radiohead\",\"album\":\"OK Computer\",\"year\":1997}}"
        "]},"
        "\"timing\":{\"querytime\":0.011,\"searchtime\":0.016}}");
}

QByteArray sampleDocumentJson() {
    return QByteArrayLiteral(
        "{\"pathId\":\"/document/v1/music/album/docid/1\","
        "\"id\":\"id:music:album::1\","
        "\"fields\":{\"artist\":\"Coldplay\",\"album\":\"Parachutes\",\"year\":2000}}");
}

} // namespace

class VespaWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void iconResourceExists() {
        QVERIFY(QFile::exists(QStringLiteral(":/database-icons/vespa.png")));
    }

    void urlBuildersAndAuth() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Vespa;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 0;
        p.tls = false;

        QCOMPARE(buildVespaBaseUrl(p), QStringLiteral("http://127.0.0.1:8080"));
        QCOMPARE(buildVespaHealthUrl(p), QStringLiteral("http://127.0.0.1:8080/state/v1/health"));
        QCOMPARE(buildVespaApplicationStatusUrl(p), QStringLiteral("http://127.0.0.1:8080/ApplicationStatus"));

        const QString searchUrl = buildVespaSearchUrl(
            p,
            QStringLiteral("select * from album where artist contains \"a+b\""),
            999,
            QStringLiteral("bm25"));
        QVERIFY(searchUrl.startsWith(QStringLiteral("http://127.0.0.1:8080/search/?")));
        QVERIFY(searchUrl.contains(QStringLiteral("hits=400")));
        QVERIFY(searchUrl.contains(QStringLiteral("ranking=bm25")));
        QVERIFY(searchUrl.contains(QStringLiteral("a%2Bb")));

        const QString docUrl = buildVespaDocumentUrl(
            p, QStringLiteral("my ns"), QStringLiteral("doc/type"), QStringLiteral("id:1"));
        QCOMPARE(docUrl, QStringLiteral("http://127.0.0.1:8080/document/v1/my%20ns/doc%2Ftype/docid/id%3A1"));

        p.tls = true;
        p.port = 443;
        p.host = QStringLiteral("vespa.example.com/prefix/");
        QCOMPARE(buildVespaBaseUrl(p), QStringLiteral("https://vespa.example.com/prefix"));

        p.user.clear();
        p.password = QStringLiteral("tok-secret-123");
        QCOMPARE(buildVespaAuthHeader(p), QByteArrayLiteral("Bearer tok-secret-123"));
        QVERIFY(!redactVespaProfileSecrets(QStringLiteral("bad tok-secret-123"), p)
                     .contains(QStringLiteral("tok-secret-123")));

        p.user = QStringLiteral("alice");
        p.password = QStringLiteral("pass-456");
        const QByteArray expectedBasic = QByteArrayLiteral("Basic ") + QByteArrayLiteral("alice:pass-456").toBase64();
        QCOMPARE(buildVespaAuthHeader(p), expectedBasic);
        QVERIFY(!redactVespaProfileSecrets(QStringLiteral("auth fail pass-456"), p)
                     .contains(QStringLiteral("pass-456")));
    }

    void jsonParsers() {
        QString err;
        const VespaHealthInfo up = parseVespaHealthJson(sampleHealthUpJson(), &err);
        QVERIFY(err.isEmpty());
        QVERIFY(up.ok);
        QCOMPARE(up.status, QStringLiteral("up"));
        QCOMPARE(up.message, QStringLiteral("All services healthy"));

        const VespaHealthInfo down = parseVespaHealthJson(sampleHealthDownJson(), &err);
        QVERIFY(err.isEmpty());
        QVERIFY(!down.ok);
        QCOMPARE(down.status, QStringLiteral("down"));

        const VespaHealthInfo badHealth = parseVespaHealthJson(QByteArrayLiteral("not-json"), &err);
        QVERIFY(!badHealth.ok);
        QVERIFY(!err.isEmpty());

        err.clear();
        const VespaApplicationStatus appStatus = parseVespaApplicationStatusJson(sampleApplicationStatusJson(), &err);
        QVERIFY(err.isEmpty());
        QVERIFY(appStatus.ok);
        QCOMPARE(int(appStatus.entries.size()), 3);
        QVERIFY(appStatus.clusterSummary.contains(QStringLiteral("default/music")));
        QVERIFY(appStatus.clusterSummary.contains(QStringLiteral("Handlers 1 / Chains 1 / Components 1")));

        const VespaSearchResult sr = parseVespaSearchJson(sampleSearchJson(), &err);
        QVERIFY(err.isEmpty());
        QVERIFY(sr.ok);
        QCOMPARE(sr.totalCount, qint64(42));
        QVERIFY(sr.coverageFull);
        QCOMPARE(sr.coverageDocuments, qint64(1200));
        QCOMPARE(int(sr.hits.size()), 2);
        QCOMPARE(sr.hits.at(0).id, QStringLiteral("id:music:album::1"));
        QVERIFY(sr.hits.at(0).fieldsSummary.contains(QStringLiteral("artist=Coldplay")));
        QVERIFY(sr.rawJson.contains(QByteArrayLiteral("\"totalCount\": 42")));

        const VespaDocumentResult doc = parseVespaDocumentJson(sampleDocumentJson(), &err);
        QVERIFY(err.isEmpty());
        QVERIFY(doc.ok);
        QVERIFY(doc.found);
        QCOMPARE(doc.id, QStringLiteral("id:music:album::1"));
        QCOMPARE(doc.fields.value(QStringLiteral("artist")).toString(), QStringLiteral("Coldplay"));
    }

    void loopbackAuthAndRedaction() {
        const QByteArray secretToken = QByteArrayLiteral("super-secret-bearer-token-xyz");
        bool return401 = false;

        LoopbackHttpServer server([&](const RecordedRequest &req) -> MockResponse {
            MockResponse r;
            if (return401) {
                r.statusCode = 401;
                r.reason = QByteArrayLiteral("Unauthorized");
                r.body = QByteArrayLiteral("{\"message\":\"invalid token ") + secretToken + QByteArrayLiteral("\"}");
                return r;
            }
            if (req.target == "/state/v1/health") {
                r.body = sampleHealthUpJson();
                return r;
            }
            if (req.target == "/ApplicationStatus") {
                r.body = sampleApplicationStatusJson();
                return r;
            }
            if (req.target.startsWith("/search/?")) {
                r.body = sampleSearchJson();
                return r;
            }
            if (req.target == "/document/v1/music/album/docid/1") {
                r.body = sampleDocumentJson();
                return r;
            }
            r.statusCode = 404;
            r.reason = QByteArrayLiteral("Not Found");
            r.body = QByteArrayLiteral("{\"message\":\"missing\"}");
            return r;
        });
        QVERIFY(server.start());
        const auto guard = qScopeGuard([&server]() { server.stop(); });

        ConnectionProfile p;
        p.driver = DatabaseKind::Vespa;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.password = QString::fromLatin1(secretToken);

        QString summary;
        QString err;
        QVERIFY(testVespaConnection(p, &summary, &err, 5000));
        QVERIFY(summary.contains(QStringLiteral("up")));

        const auto reqs = server.requests();
        QVERIFY(!reqs.isEmpty());
        QCOMPARE(reqs.at(0).headers.value(QByteArrayLiteral("authorization")),
                 QByteArrayLiteral("Bearer ") + secretToken);

        const VespaDocumentResult notFound = fetchVespaDocument(
            p, QStringLiteral("music"), QStringLiteral("album"), QStringLiteral("missing"), 5000);
        QVERIFY(notFound.ok);
        QVERIFY(!notFound.found);

        // Verify 401 error redacts secret token
        return401 = true;
        err.clear();
        QVERIFY(!testVespaConnection(p, &summary, &err, 5000));
        QVERIFY(!err.contains(QString::fromLatin1(secretToken)));
        QVERIFY(err.contains(QStringLiteral("***")));
    }

    void paneSmokeTest() {
        LoopbackHttpServer server([](const RecordedRequest &req) -> MockResponse {
            MockResponse r;
            if (req.target == "/state/v1/health") {
                r.body = sampleHealthUpJson();
                return r;
            }
            if (req.target == "/ApplicationStatus") {
                r.body = sampleApplicationStatusJson();
                return r;
            }
            if (req.target.startsWith("/search/?")) {
                r.body = sampleSearchJson();
                return r;
            }
            if (req.target == "/document/v1/music/album/docid/1") {
                r.body = sampleDocumentJson();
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
        p.driver = DatabaseKind::Vespa;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;

        VespaWorkbenchPane pane(p);
        QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("vespaYqlEdit")) != nullptr);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("vespaHitsTable")) != nullptr);
        QVERIFY(pane.findChild<QPlainTextEdit *>(QStringLiteral("vespaJsonEdit")) != nullptr);
        QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("vespaDocIdInput")) != nullptr);
        QVERIFY(pane.findChild<QTableWidget *>(QStringLiteral("vespaHealthTable")) != nullptr);
        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("vespaExecuteBtn")) != nullptr);

        // Ensure no button label contains ellipsis
        const auto buttons = pane.findChildren<QToolButton *>();
        for (int i = 0; i < int(buttons.size()); ++i) {
            QVERIFY(!hasEllipsis(buttons.at(i)->text()));
        }

        // Execute search
        pane.rankingInput()->setText(QStringLiteral("default"));
        pane.executeSearch();
        QTRY_COMPARE_WITH_TIMEOUT(pane.hitsTable()->rowCount(), 2, 5000);
        QVERIFY(pane.jsonEdit()->toPlainText().contains(QStringLiteral("Parachutes")));
        QVERIFY(pane.summaryLabel()->text().contains(QStringLiteral("42")));

        // Document lookup
        pane.namespaceInput()->setText(QStringLiteral("music"));
        pane.docTypeInput()->setText(QStringLiteral("album"));
        pane.docIdInput()->setText(QStringLiteral("1"));
        pane.lookupDocument();
        QTRY_VERIFY_WITH_TIMEOUT(pane.docJsonEdit()->toPlainText().contains(QStringLiteral("Coldplay")), 5000);

        // Cluster status
        pane.refreshClusterStatus();
        QTRY_COMPARE_WITH_TIMEOUT(pane.healthTable()->rowCount(), 4, 5000);
        QVERIFY(pane.healthSummaryLabel()->text().contains(QStringLiteral("up")));

        // Theme switching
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
};

QTEST_MAIN(VespaWorkbenchTest)
#include "vespa_workbench_test.moc"
