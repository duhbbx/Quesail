// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "oci_registry_pane.hpp"
#include "quesail/oci_registry.hpp"

#include <QAbstractEventDispatcher>
#include <QApplication>
#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QLineEdit>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QUrlQuery>
#include <atomic>

using namespace quesail;

namespace {

class MockOciRegistryServer final : public QObject {
    Q_OBJECT
public:
    MockOciRegistryServer() {
        tagsByRepo_.insert(QStringLiteral("team/app"), QStringList{QStringLiteral("latest"), QStringLiteral("v1.0")});
        tagsByRepo_.insert(QStringLiteral("library/nginx"), QStringList{QStringLiteral("1.27")});
    }

    quint16 port() const { return port_.load(); }
    int tokenExchangeCount() const { return tokenExchanges_.load(); }
    int deletedCount() const { return deletedCount_.load(); }

    void startOnThread(QThread &thread) {
        moveToThread(&thread);
        thread.start();
        bool started = false;
        QMetaObject::invokeMethod(
            this,
            [this, &started] {
                server_ = new QTcpServer(this);
                connect(server_, &QTcpServer::newConnection, this, &MockOciRegistryServer::acceptAll);
                started = server_->listen(QHostAddress::LocalHost, 0);
                if (started) {
                    port_.store(server_->serverPort());
                }
            },
            Qt::BlockingQueuedConnection);
        QVERIFY(started);
    }

    void stopOnThread(QThread &thread) {
        if (!thread.isRunning()) {
            return;
        }
        QMetaObject::invokeMethod(
            this,
            [this] {
                if (server_) {
                    server_->close();
                    delete server_;
                    server_ = nullptr;
                }
            },
            Qt::BlockingQueuedConnection);
        thread.quit();
        thread.wait(5000);
    }

    QString expectedUser = QStringLiteral("alice");
    QString expectedPass = QStringLiteral("s3cr3t");
    QString issuedToken = QStringLiteral("mock-bearer-token-xyz");
    QString manifestDigest = QStringLiteral("sha256:1111222233334444555566667777888899990000aaaabbbbccccddddeeeeffff");

private slots:
    void acceptAll() {
        while (server_ && server_->hasPendingConnections()) {
            QTcpSocket *sock = server_->nextPendingConnection();
            auto *buf = new QByteArray;
            connect(sock, &QTcpSocket::readyRead, this, [this, sock, buf] {
                buf->append(sock->readAll());
                const int hdrEnd = buf->indexOf("\r\n\r\n");
                if (hdrEnd < 0) {
                    return;
                }
                const QByteArray raw = *buf;
                buf->clear();
                handleRequest(sock, raw.left(hdrEnd));
            });
            connect(sock, &QTcpSocket::disconnected, sock, [sock, buf] {
                delete buf;
                sock->deleteLater();
            });
        }
    }

private:
    static void writeHttpResponse(QTcpSocket *sock,
                                  int code,
                                  const QByteArray &reason,
                                  const QByteArray &body,
                                  const QList<QPair<QByteArray, QByteArray>> &extraHeaders = {}) {
        QByteArray out = "HTTP/1.1 " + QByteArray::number(code) + ' ' + reason + "\r\n";
        out += "Content-Type: application/json\r\n";
        out += "Content-Length: " + QByteArray::number(int(body.size())) + "\r\n";
        out += "Connection: close\r\n";
        for (int i = 0; i < int(extraHeaders.size()); ++i) {
            out += extraHeaders.at(i).first + ": " + extraHeaders.at(i).second + "\r\n";
        }
        out += "\r\n";
        out += body;
        sock->write(out);
        sock->flush();
        sock->disconnectFromHost();
    }

    QByteArray challengeHeader(const QString &scope) const {
        return QByteArrayLiteral("Bearer realm=\"http://127.0.0.1:") +
               QByteArray::number(port_.load()) +
               QByteArrayLiteral("/token\",service=\"local-registry\",scope=\"") +
               scope.toUtf8() + QByteArrayLiteral("\"");
    }

    void handleRequest(QTcpSocket *sock, const QByteArray &headerBlock) {
        const QList<QByteArray> lines = headerBlock.split('\n');
        if (lines.isEmpty()) {
            writeHttpResponse(sock, 400, "Bad Request", R"({"errors":[]})");
            return;
        }
        const QList<QByteArray> reqParts = lines.at(0).trimmed().split(' ');
        if (int(reqParts.size()) < 2) {
            writeHttpResponse(sock, 400, "Bad Request", R"({"errors":[]})");
            return;
        }
        const QByteArray method = reqParts.at(0);
        const QUrl reqUrl(QString::fromUtf8(reqParts.at(1)));
        const QString path = reqUrl.path();

        QHash<QByteArray, QByteArray> headers;
        for (int i = 1; i < int(lines.size()); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            const int colon = line.indexOf(':');
            if (colon > 0) {
                headers.insert(line.left(colon).trimmed().toLower(),
                               line.mid(colon + 1).trimmed());
            }
        }
        const QByteArray auth = headers.value(QByteArrayLiteral("authorization"));

        if (path == QLatin1String("/token")) {
            tokenExchanges_.fetch_add(1);
            const QByteArray expectedBasic =
                QByteArrayLiteral("Basic ") + (expectedUser.toUtf8() + ':' + expectedPass.toUtf8()).toBase64();
            if (auth != expectedBasic) {
                writeHttpResponse(sock, 401, "Unauthorized", R"({"details":"invalid credentials"})");
                return;
            }
            QJsonObject obj;
            obj.insert(QStringLiteral("token"), issuedToken);
            writeHttpResponse(sock, 200, "OK", QJsonDocument(obj).toJson(QJsonDocument::Compact));
            return;
        }

        const QByteArray expectedBearer = QByteArrayLiteral("Bearer ") + issuedToken.toUtf8();
        if (auth != expectedBearer) {
            writeHttpResponse(
                sock, 401, "Unauthorized",
                R"({"errors":[{"code":"UNAUTHORIZED"}]})",
                {{QByteArrayLiteral("WWW-Authenticate"), challengeHeader(QStringLiteral("registry:catalog:*"))}});
            return;
        }

        if (path == QLatin1String("/v2/") && method == QByteArrayLiteral("GET")) {
            writeHttpResponse(
                sock, 200, "OK", QByteArrayLiteral("{}"),
                {{QByteArrayLiteral("Docker-Distribution-Api-Version"), QByteArrayLiteral("registry/2.0")}});
            return;
        }

        if (path == QLatin1String("/v2/_catalog") && method == QByteArrayLiteral("GET")) {
            QMutexLocker locker(&mutex_);
            QJsonArray arr;
            QStringList keys = tagsByRepo_.keys();
            keys.sort();
            for (int i = 0; i < int(keys.size()); ++i) {
                arr.append(keys.at(i));
            }
            QJsonObject obj;
            obj.insert(QStringLiteral("repositories"), arr);
            writeHttpResponse(sock, 200, "OK", QJsonDocument(obj).toJson(QJsonDocument::Compact));
            return;
        }

        if (path.startsWith(QLatin1String("/v2/")) && path.endsWith(QLatin1String("/tags/list")) &&
            method == QByteArrayLiteral("GET")) {
            const QString repo = path.mid(4, int(path.size()) - 4 - int(QStringLiteral("/tags/list").size()));
            QMutexLocker locker(&mutex_);
            const QStringList tags = tagsByRepo_.value(repo);
            QJsonArray arr;
            for (int i = 0; i < int(tags.size()); ++i) {
                arr.append(tags.at(i));
            }
            QJsonObject obj;
            obj.insert(QStringLiteral("name"), repo);
            obj.insert(QStringLiteral("tags"), arr);
            writeHttpResponse(sock, 200, "OK", QJsonDocument(obj).toJson(QJsonDocument::Compact));
            return;
        }

        const int manifestIdx = path.indexOf(QLatin1String("/manifests/"));
        if (path.startsWith(QLatin1String("/v2/")) && manifestIdx > 4) {
            const QString repo = path.mid(4, manifestIdx - 4);
            const QString ref = path.mid(manifestIdx + int(QStringLiteral("/manifests/").size()));
            if (method == QByteArrayLiteral("GET")) {
                const QByteArray manifest = R"({
                    "schemaVersion": 2,
                    "mediaType": "application/vnd.docker.distribution.manifest.v2+json",
                    "config": {
                        "mediaType": "application/vnd.docker.container.image.v1+json",
                        "size": 1024,
                        "digest": "sha256:configdigest"
                    },
                    "layers": [
                        {
                            "mediaType": "application/vnd.docker.image.rootfs.diff.tar.gzip",
                            "size": 2048,
                            "digest": "sha256:layer1"
                        },
                        {
                            "mediaType": "application/vnd.docker.image.rootfs.diff.tar.gzip",
                            "size": 4096,
                            "digest": "sha256:layer2"
                        }
                    ]
                })";
                writeHttpResponse(
                    sock, 200, "OK", manifest,
                    {{QByteArrayLiteral("Docker-Content-Digest"), manifestDigest.toUtf8()},
                     {QByteArrayLiteral("Content-Type"),
                      QByteArrayLiteral("application/vnd.docker.distribution.manifest.v2+json")}});
                return;
            }
            if (method == QByteArrayLiteral("DELETE")) {
                QMutexLocker locker(&mutex_);
                if (ref == manifestDigest) {
                    deletedCount_.fetch_add(1);
                    QStringList tags = tagsByRepo_.value(repo);
                    tags.removeAll(QStringLiteral("v1.0"));
                    tagsByRepo_.insert(repo, tags);
                    writeHttpResponse(sock, 202, "Accepted", QByteArray());
                    return;
                }
                writeHttpResponse(sock, 404, "Not Found", R"({"errors":[{"code":"MANIFEST_UNKNOWN"}]})");
                return;
            }
        }

        writeHttpResponse(sock, 404, "Not Found", R"({"errors":[{"code":"NOT_FOUND"}]})");
    }

    QTcpServer *server_ = nullptr;
    std::atomic<quint16> port_{0};
    std::atomic<int> tokenExchanges_{0};
    std::atomic<int> deletedCount_{0};
    QMutex mutex_;
    QHash<QString, QStringList> tagsByRepo_;
};

ConnectionProfile makeProfile(const QString &host, int port, bool tls) {
    ConnectionProfile p;
    p.driver = DatabaseKind::DockerRegistry;
    p.host = host;
    p.port = port;
    p.tls = tls;
    return p;
}

} // namespace

class OciRegistryTest final : public QObject {
    Q_OBJECT

private slots:
    void parseWwwAuthenticateBearerCases() {
        const auto basic = parseWwwAuthenticateBearer(QByteArrayLiteral("Basic realm=\"Registry\""));
        QVERIFY(!basic.has_value());

        const auto standard = parseWwwAuthenticateBearer(QByteArrayLiteral(
            "Bearer realm=\"https://auth.docker.io/token\",service=\"registry.docker.io\",scope=\"repository:library/nginx:pull\""));
        QVERIFY(standard.has_value());
        QCOMPARE(standard->realm, QStringLiteral("https://auth.docker.io/token"));
        QCOMPARE(standard->service, QStringLiteral("registry.docker.io"));
        QCOMPARE(standard->scope, QStringLiteral("repository:library/nginx:pull"));

        const auto combined = parseWwwAuthenticateBearer(QByteArrayLiteral(
            "Basic realm=\"fallback\", bearer realm=\"http://127.0.0.1:8080/auth\", service=harbor, scope=\"registry:catalog:*\""));
        QVERIFY(combined.has_value());
        QCOMPARE(combined->realm, QStringLiteral("http://127.0.0.1:8080/auth"));
        QCOMPARE(combined->service, QStringLiteral("harbor"));
        QCOMPARE(combined->scope, QStringLiteral("registry:catalog:*"));

        const auto missingRealm = parseWwwAuthenticateBearer(QByteArrayLiteral("Bearer service=\"abc\""));
        QVERIFY(!missingRealm.has_value());
    }

    void baseUrlAndDockerPullCommand() {
        QCOMPARE(buildOciRegistryBaseUrl(makeProfile(QStringLiteral("ghcr.io"), 443, true)),
                 QStringLiteral("https://ghcr.io"));
        QCOMPARE(buildOciRegistryBaseUrl(makeProfile(QStringLiteral("http://127.0.0.1:80/v2/"), 0, true)),
                 QStringLiteral("http://127.0.0.1"));
        QCOMPARE(buildOciRegistryBaseUrl(makeProfile(QStringLiteral("harbor.local"), 8443, true)),
                 QStringLiteral("https://harbor.local:8443"));
        QCOMPARE(buildOciRegistryBaseUrl(makeProfile(QStringLiteral("127.0.0.1"), 5000, false)),
                 QStringLiteral("http://127.0.0.1:5000"));

        QCOMPARE(buildDockerPullCommand(makeProfile(QStringLiteral("https://ghcr.io:443"), 443, true),
                                        QStringLiteral("org/app"), QStringLiteral("v2.0")),
                 QStringLiteral("docker pull ghcr.io/org/app:v2.0"));
        QCOMPARE(buildDockerPullCommand(makeProfile(QStringLiteral("http://localhost:80"), 80, false),
                                        QStringLiteral("/library/redis/"), QStringLiteral("7")),
                 QStringLiteral("docker pull localhost/library/redis:7"));
        QCOMPARE(buildDockerPullCommand(makeProfile(QStringLiteral("harbor.internal"), 5000, false),
                                        QStringLiteral("team/db"), QStringLiteral("sha256:abcdef")),
                 QStringLiteral("docker pull harbor.internal:5000/team/db@sha256:abcdef"));
    }

    void parseCatalogTagsAndManifests() {
        const QStringList repos = parseOciCatalogJson(
            R"({"repositories":["z/app","a/db","z/app",""]})");
        QCOMPARE(repos, (QStringList{QStringLiteral("a/db"), QStringLiteral("z/app")}));

        const QStringList tags = parseOciTagsJson(
            R"({"name":"a/db","tags":["2.0","1.0","2.0"]})");
        QCOMPARE(tags, (QStringList{QStringLiteral("1.0"), QStringLiteral("2.0")}));

        QVERIFY(parseOciTagsJson(R"({"name":"empty","tags":null})").isEmpty());
        QVERIFY(parseOciCatalogJson(QByteArrayLiteral("not json")).isEmpty());

        const QByteArray v2Manifest = R"({
            "schemaVersion": 2,
            "mediaType": "application/vnd.docker.distribution.manifest.v2+json",
            "config": {"digest": "sha256:cfg123", "size": 500},
            "layers": [
                {"digest": "sha256:l1", "mediaType": "application/vnd.oci.image.layer.v1.tar+gzip", "size": 1000},
                {"digest": "sha256:l2", "mediaType": "application/vnd.oci.image.layer.v1.tar+gzip", "size": 2500}
            ]
        })";
        const OciManifestSummary v2 = parseOciManifestJson(v2Manifest, QStringLiteral("sha256:root"));
        QVERIFY(!v2.isIndex);
        QCOMPARE(v2.digest, QStringLiteral("sha256:root"));
        QCOMPARE(v2.configDigest, QStringLiteral("sha256:cfg123"));
        QCOMPARE(int(v2.layers.size()), 2);
        QCOMPARE(v2.totalSizeBytes, qint64(3500));
        QVERIFY(v2.prettyJson.contains(QLatin1String("sha256:l1")));

        const QByteArray ociIndex = R"({
            "schemaVersion": 2,
            "mediaType": "application/vnd.oci.image.index.v1+json",
            "manifests": [
                {
                    "digest": "sha256:amd64",
                    "size": 1200,
                    "platform": {"os": "linux", "architecture": "amd64"}
                },
                {
                    "digest": "sha256:arm64",
                    "size": 1300,
                    "platform": {"os": "linux", "architecture": "arm64", "variant": "v8"}
                }
            ]
        })";
        const OciManifestSummary idx = parseOciManifestJson(ociIndex, QStringLiteral("sha256:idx"), 64);
        QVERIFY(idx.isIndex);
        QCOMPARE(int(idx.platforms.size()), 2);
        QCOMPARE(idx.platforms.at(1).os, QStringLiteral("linux"));
        QCOMPARE(idx.platforms.at(1).architecture, QStringLiteral("arm64"));
        QCOMPARE(idx.platforms.at(1).variant, QStringLiteral("v8"));
        QCOMPARE(idx.totalSizeBytes, qint64(2500));
        QVERIFY(int(idx.prettyJson.toUtf8().size()) < 256);
    }

    void endToEndLoopbackBearerFlow() {
        QThread serverThread;
        MockOciRegistryServer mock;
        mock.startOnThread(serverThread);

        ConnectionProfile badProfile = makeProfile(QStringLiteral("127.0.0.1"), int(mock.port()), false);
        badProfile.user = QStringLiteral("alice");
        badProfile.password = QStringLiteral("wrong-password-do-not-leak");
        QString badErr;
        QVERIFY(!testOciRegistryConnection(badProfile, nullptr, &badErr, 4000));
        QVERIFY(!badErr.isEmpty());
        QVERIFY(!badErr.contains(badProfile.password));

        ConnectionProfile profile = makeProfile(QStringLiteral("127.0.0.1"), int(mock.port()), false);
        profile.user = mock.expectedUser;
        profile.password = mock.expectedPass;

        QString info;
        QString err;
        QVERIFY2(testOciRegistryConnection(profile, &info, &err, 4000), qPrintable(err));
        QVERIFY(info.contains(QLatin1String("registry/2.0")));
        QVERIFY(mock.tokenExchangeCount() >= 2);

        const QStringList repos = listOciRepositories(profile, 500, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(repos, (QStringList{QStringLiteral("library/nginx"), QStringLiteral("team/app")}));

        const QStringList tags = listOciTags(profile, QStringLiteral("team/app"), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(tags, (QStringList{QStringLiteral("latest"), QStringLiteral("v1.0")}));

        const OciManifestSummary summary =
            fetchOciManifest(profile, QStringLiteral("team/app"), QStringLiteral("v1.0"), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(summary.digest, mock.manifestDigest);
        QVERIFY(!summary.isIndex);
        QCOMPARE(int(summary.layers.size()), 2);
        QCOMPARE(summary.totalSizeBytes, qint64(6144));

        const OciOpResult del = deleteOciManifest(profile, QStringLiteral("team/app"), mock.manifestDigest);
        QVERIFY2(del.ok, qPrintable(del.error));
        QCOMPARE(mock.deletedCount(), 1);

        const QStringList tagsAfter = listOciTags(profile, QStringLiteral("team/app"), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(tagsAfter, (QStringList{QStringLiteral("latest")}));

        mock.stopOnThread(serverThread);
    }

    void paneSmokeTest() {
        QThread serverThread;
        MockOciRegistryServer mock;
        mock.startOnThread(serverThread);
        const auto stopGuard = qScopeGuard([&] { mock.stopOnThread(serverThread); });

        ConnectionProfile profile = makeProfile(QStringLiteral("127.0.0.1"), int(mock.port()), false);
        profile.user = mock.expectedUser;
        profile.password = mock.expectedPass;

        quesail::ui::OciRegistryPane pane(profile);
        pane.resize(960, 600);

        auto *reposTable = pane.findChild<QTableWidget *>(QStringLiteral("ociReposTable"));
        auto *tagsTable = pane.findChild<QTableWidget *>(QStringLiteral("ociTagsTable"));
        auto *layersTable = pane.findChild<QTableWidget *>(QStringLiteral("ociLayersTable"));
        auto *jsonEdit = pane.findChild<QPlainTextEdit *>(QStringLiteral("ociManifestJsonEdit"));
        auto *filterInput = pane.findChild<QLineEdit *>(QStringLiteral("ociRepoFilterInput"));
        QVERIFY(reposTable != nullptr);
        QVERIFY(tagsTable != nullptr);
        QVERIFY(layersTable != nullptr);
        QVERIFY(jsonEdit != nullptr);
        QVERIFY(filterInput != nullptr);

        QTRY_COMPARE_WITH_TIMEOUT(reposTable->rowCount(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tagsTable->rowCount() >= 1, 5000);

        filterInput->setText(QStringLiteral("team"));
        QCOMPARE(reposTable->rowCount(), 1);
        filterInput->clear();
        QCOMPARE(reposTable->rowCount(), 2);

        reposTable->setCurrentCell(1, 0);
        QTRY_COMPARE_WITH_TIMEOUT(tagsTable->rowCount(), 2, 5000);
        tagsTable->setCurrentCell(1, 0);

        const auto buttons = pane.findChildren<QPushButton *>();
        QPushButton *viewManifestBtn = nullptr;
        for (int i = 0; i < int(buttons.size()); ++i) {
            if (buttons.at(i)->text().contains(QLatin1String("Manifest"))) {
                viewManifestBtn = buttons.at(i);
                break;
            }
        }
        QVERIFY(viewManifestBtn != nullptr);
        viewManifestBtn->click();

        QTRY_COMPARE_WITH_TIMEOUT(layersTable->rowCount(), 2, 5000);
        QVERIFY(jsonEdit->toPlainText().contains(QLatin1String("sha256:layer1")));

        // Let pending events settle before stopGuard stops the mock server.
        QTest::qWait(50);
    }
};

QTEST_MAIN(OciRegistryTest)
#include "oci_registry_test.moc"
