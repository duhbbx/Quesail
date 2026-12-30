// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cloud_auth.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/credentials.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/types.hpp"
#include "quesail/vault_secret_client.hpp"

#include <QDir>
#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <mutex>

using namespace quesail;

namespace {

struct RecordedRequest {
    QString method;
    QString path;
    QHash<QString, QString> headers;
    QByteArray body;
};

class MockVaultServer final {
public:
    MockVaultServer() {
        thread_ = new QThread;
        worker_ = new Worker(this);
        worker_->moveToThread(thread_);
        QObject::connect(thread_, &QThread::started, worker_, &Worker::start);
        QObject::connect(thread_, &QThread::finished, worker_, &QObject::deleteLater);
        thread_->start();
        while (!ready_.load())
            QThread::msleep(5);
    }

    ~MockVaultServer() {
        if (thread_) {
            QMetaObject::invokeMethod(worker_, &Worker::stop, Qt::BlockingQueuedConnection);
            thread_->quit();
            thread_->wait();
            delete thread_;
        }
    }

    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:%1").arg(port_.load()); }

    QVector<RecordedRequest> requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

    void clearRequests() {
        std::lock_guard<std::mutex> lock(mutex_);
        requests_.clear();
    }

    void setDynamicTtl(qint64 ttlSec, bool renewable) {
        std::lock_guard<std::mutex> lock(mutex_);
        dynTtlSec_ = ttlSec;
        dynRenewable_ = renewable;
    }

private:
    class Worker final : public QObject {
    public:
        explicit Worker(MockVaultServer *owner) : owner_(owner) {}

        void start() {
            server_ = new QTcpServer(this);
            QObject::connect(server_, &QTcpServer::newConnection, this, [this] {
                while (QTcpSocket *sock = server_->nextPendingConnection()) {
                    auto buf = std::make_shared<QByteArray>();
                    QObject::connect(sock, &QTcpSocket::readyRead, this, [this, sock, buf] {
                        buf->append(sock->readAll());
                        const int headerEnd = int(buf->indexOf("\r\n\r\n"));
                        if (headerEnd < 0)
                            return;
                        const QByteArray headerBlock = buf->left(headerEnd);
                        const QList<QByteArray> lines = headerBlock.split('\n');
                        if (lines.isEmpty())
                            return;
                        const QList<QByteArray> first = lines.at(0).trimmed().split(' ');
                        if (first.size() < 2)
                            return;
                        RecordedRequest req;
                        req.method = QString::fromLatin1(first.at(0));
                        req.path = QString::fromLatin1(first.at(1));
                        int contentLength = 0;
                        for (int i = 1; i < int(lines.size()); ++i) {
                            const QByteArray line = lines.at(i).trimmed();
                            const int colon = int(line.indexOf(':'));
                            if (colon <= 0)
                                continue;
                            const QString k = QString::fromLatin1(line.left(colon)).trimmed().toLower();
                            const QString v = QString::fromLatin1(line.mid(colon + 1)).trimmed();
                            req.headers.insert(k, v);
                            if (k == QLatin1String("content-length"))
                                contentLength = v.toInt();
                        }
                        if (buf->size() < headerEnd + 4 + contentLength)
                            return;
                        req.body = buf->mid(headerEnd + 4, contentLength);
                        const auto reply = owner_->handle(req);
                        QByteArray resp = QStringLiteral("HTTP/1.1 %1 OK\r\nContent-Type: application/json\r\n"
                                                         "Content-Length: %2\r\nConnection: close\r\n\r\n")
                                              .arg(reply.first)
                                              .arg(reply.second.size())
                                              .toLatin1() +
                                          reply.second;
                        sock->write(resp);
                        sock->flush();
                        sock->disconnectFromHost();
                    });
                    QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
                }
            });
            server_->listen(QHostAddress::LocalHost, 0);
            owner_->port_.store(server_->serverPort());
            owner_->ready_.store(true);
        }

        void stop() {
            if (server_)
                server_->close();
        }

    private:
        MockVaultServer *owner_ = nullptr;
        QTcpServer *server_ = nullptr;
    };

    QPair<int, QByteArray> handle(const RecordedRequest &req) {
        int issueNum = 0;
        qint64 ttl = 3600;
        bool renewable = true;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requests_.append(req);
            ttl = dynTtlSec_;
            renewable = dynRenewable_;
            if (req.path == QLatin1String("/v1/database/creds/readonly"))
                issueNum = ++dynIssueCount_;
        }

        const auto json = [](const QJsonObject &obj) {
            return QJsonDocument(obj).toJson(QJsonDocument::Compact);
        };

        // AppRole login
        if (req.method == QLatin1String("POST") && req.path == QLatin1String("/v1/auth/approle/login")) {
            const QJsonObject body = QJsonDocument::fromJson(req.body).object();
            if (body.value(QStringLiteral("role_id")).toString() == QLatin1String("role-123") &&
                body.value(QStringLiteral("secret_id")).toString() == QLatin1String("secret-456")) {
                return {200, json({{QStringLiteral("auth"),
                                    QJsonObject{{QStringLiteral("client_token"), QStringLiteral("tok-approle")},
                                                {QStringLiteral("lease_duration"), 300},
                                                {QStringLiteral("renewable"), true}}}})};
            }
            return {403, json({{QStringLiteral("errors"), QJsonArray{QStringLiteral("invalid approle")}}})};
        }

        // Userpass login
        if (req.method == QLatin1String("POST") && req.path == QLatin1String("/v1/auth/corp-pass/login/alice")) {
            const QJsonObject body = QJsonDocument::fromJson(req.body).object();
            if (body.value(QStringLiteral("password")).toString() == QLatin1String("alice-pw")) {
                return {200, json({{QStringLiteral("auth"),
                                    QJsonObject{{QStringLiteral("client_token"), QStringLiteral("tok-userpass")},
                                                {QStringLiteral("lease_duration"), 300},
                                                {QStringLiteral("renewable"), true}}}})};
            }
            return {403, json({{QStringLiteral("errors"), QJsonArray{QStringLiteral("invalid userpass")}}})};
        }

        const QString tok = req.headers.value(QStringLiteral("x-vault-token"));
        if (tok != QLatin1String("tok-root") && tok != QLatin1String("tok-approle") &&
            tok != QLatin1String("tok-userpass")) {
            return {403, json({{QStringLiteral("errors"), QJsonArray{QStringLiteral("permission denied")}}})};
        }

        // KV v2 explicit /data/ and shorthand rewrite
        if (req.method == QLatin1String("GET") && req.path == QLatin1String("/v1/kv/data/prod/mysql")) {
            return {200, json({{QStringLiteral("data"),
                                QJsonObject{{QStringLiteral("data"),
                                             QJsonObject{{QStringLiteral("username"), QStringLiteral("mysql_app")},
                                                         {QStringLiteral("password"), QStringLiteral("s3cr3t-kv2")}}}}}})};
        }

        // KV v1 fallback (v2 path returns 404)
        if (req.method == QLatin1String("GET") && req.path == QLatin1String("/v1/legacy/data/db/pwd")) {
            return {404, json({{QStringLiteral("errors"), QJsonArray{}}})};
        }
        if (req.method == QLatin1String("GET") && req.path == QLatin1String("/v1/legacy/db/pwd")) {
            return {200, json({{QStringLiteral("data"),
                                QJsonObject{{QStringLiteral("password"), QStringLiteral("s3cr3t-kv1")}}}})};
        }

        // SSH / TLS transport secrets
        if (req.method == QLatin1String("GET") && req.path == QLatin1String("/v1/kv/data/transport/ssh")) {
            return {200, json({{QStringLiteral("data"),
                                QJsonObject{{QStringLiteral("data"),
                                             QJsonObject{{QStringLiteral("password"), QStringLiteral("ssh-vault-pw")},
                                                         {QStringLiteral("passphrase"), QStringLiteral("ssh-vault-pp")},
                                                         {QStringLiteral("jump_pw"), QStringLiteral("jump-vault-pw")},
                                                         {QStringLiteral("keystore_pw"), QStringLiteral("dm-ks-pw")}}}}}})};
        }

        // Database Secrets Engine dynamic creds
        if (req.method == QLatin1String("GET") && req.path == QLatin1String("/v1/database/creds/readonly")) {
            return {200, json({{QStringLiteral("lease_id"), QStringLiteral("database/creds/readonly/%1").arg(issueNum)},
                               {QStringLiteral("lease_duration"), ttl},
                               {QStringLiteral("renewable"), renewable},
                               {QStringLiteral("data"),
                                QJsonObject{{QStringLiteral("username"), QStringLiteral("v-ro-%1").arg(issueNum)},
                                            {QStringLiteral("password"), QStringLiteral("dyn-pw-%1").arg(issueNum)}}}})};
        }

        // Lease renew
        if (req.method == QLatin1String("POST") && req.path == QLatin1String("/v1/sys/leases/renew")) {
            const QJsonObject body = QJsonDocument::fromJson(req.body).object();
            const QString id = body.value(QStringLiteral("lease_id")).toString();
            return {200, json({{QStringLiteral("lease_id"), id},
                               {QStringLiteral("lease_duration"), 3600},
                               {QStringLiteral("renewable"), true}})};
        }

        // Database Secrets Engine static creds
        if (req.method == QLatin1String("GET") && req.path == QLatin1String("/v1/database/static-creds/analytics")) {
            return {200, json({{QStringLiteral("renewable"), false},
                               {QStringLiteral("data"),
                                QJsonObject{{QStringLiteral("username"), QStringLiteral("analytics_static")},
                                            {QStringLiteral("password"), QStringLiteral("static-pw-xyz")},
                                            {QStringLiteral("ttl"), 600}}}})};
        }

        return {404, json({{QStringLiteral("errors"), QJsonArray{QStringLiteral("not found")}}})};
    }

    mutable std::mutex mutex_;
    QVector<RecordedRequest> requests_;
    int dynIssueCount_ = 0;
    qint64 dynTtlSec_ = 3600;
    bool dynRenewable_ = true;
    std::atomic<bool> ready_{false};
    std::atomic<quint16> port_{0};
    QThread *thread_ = nullptr;
    Worker *worker_ = nullptr;
};

} // namespace

class VaultSecretClientTest final : public QObject {
    Q_OBJECT

private slots:
    void init() { clearVaultLeaseCache(); }
    void cleanup() { clearVaultLeaseCache(); }

    void tokenAuthNamespaceKvV2AndKvV1Fallback() {
        MockVaultServer server;

        // Explicit KV v2 path + Enterprise namespace + usernameField extraction
        SecretReference ref = parseSecretReferenceUri(QStringLiteral("vault://kv/data/prod/mysql#password"));
        ref.vaultAddress = server.baseUrl();
        ref.vaultNamespace = QStringLiteral("tenant-a");
        ref.vaultAuthSecret = QStringLiteral("tok-root");
        ref.usernameField = QStringLiteral("username");

        SecretResolutionResult res = resolveExternalSecret(ref);
        QVERIFY2(res.ok, qPrintable(res.error));
        QCOMPARE(res.value, QStringLiteral("s3cr3t-kv2"));
        QCOMPARE(res.username, QStringLiteral("mysql_app"));
        const auto reqs = server.requests();
        QCOMPARE(int(reqs.size()), 1);
        QCOMPARE(reqs.at(0).headers.value(QStringLiteral("x-vault-namespace")), QStringLiteral("tenant-a"));
        QCOMPARE(reqs.at(0).headers.value(QStringLiteral("x-vault-token")), QStringLiteral("tok-root"));

        // KV v2 shorthand rewrite (no /data/)
        server.clearRequests();
        SecretReference shortRef = ref;
        shortRef.referenceUri = QStringLiteral("vault://kv/prod/mysql#password");
        SecretResolutionResult shortRes = resolveExternalSecret(shortRef);
        QVERIFY2(shortRes.ok, qPrintable(shortRes.error));
        QCOMPARE(shortRes.value, QStringLiteral("s3cr3t-kv2"));
        QCOMPARE(server.requests().at(0).path, QStringLiteral("/v1/kv/data/prod/mysql"));

        // KV v1 fallback on 404
        server.clearRequests();
        SecretReference v1Ref = ref;
        v1Ref.referenceUri = QStringLiteral("vault://legacy/db/pwd#password");
        SecretResolutionResult v1Res = resolveExternalSecret(v1Ref);
        QVERIFY2(v1Res.ok, qPrintable(v1Res.error));
        QCOMPARE(v1Res.value, QStringLiteral("s3cr3t-kv1"));
        QCOMPARE(int(server.requests().size()), 2);
        QCOMPARE(server.requests().at(0).path, QStringLiteral("/v1/legacy/data/db/pwd"));
        QCOMPARE(server.requests().at(1).path, QStringLiteral("/v1/legacy/db/pwd"));
    }

    void appRoleAndUserpassAuthentication() {
        MockVaultServer server;

        SecretReference appRole;
        appRole.kind = SecretManagerKind::HashiCorpVault;
        appRole.vaultAddress = server.baseUrl();
        appRole.vaultAuthMethod = VaultAuthMethod::AppRole;
        appRole.vaultAuthId = QStringLiteral("role-123");
        appRole.vaultAuthSecret = QStringLiteral("secret-456");
        appRole.referenceUri = QStringLiteral("vault://kv/data/prod/mysql#password");

        SecretResolutionResult r1 = resolveVaultSecretHttp(appRole);
        QVERIFY2(r1.ok, qPrintable(r1.error));
        QCOMPARE(r1.value, QStringLiteral("s3cr3t-kv2"));
        QCOMPARE(int(server.requests().size()), 2);
        QCOMPARE(server.requests().at(0).path, QStringLiteral("/v1/auth/approle/login"));

        // Second call reuses cached AppRole client token (only 1 GET, no extra login).
        server.clearRequests();
        SecretResolutionResult r2 = resolveVaultSecretHttp(appRole);
        QVERIFY2(r2.ok, qPrintable(r2.error));
        QCOMPARE(int(server.requests().size()), 1);
        QCOMPARE(server.requests().at(0).method, QStringLiteral("GET"));

        // Userpass with custom mount path
        server.clearRequests();
        SecretReference userpass;
        userpass.kind = SecretManagerKind::HashiCorpVault;
        userpass.vaultAddress = server.baseUrl();
        userpass.vaultAuthMethod = VaultAuthMethod::Userpass;
        userpass.vaultAuthMount = QStringLiteral("corp-pass");
        userpass.vaultAuthId = QStringLiteral("alice");
        userpass.vaultAuthSecret = QStringLiteral("alice-pw");
        userpass.referenceUri = QStringLiteral("vault://kv/data/prod/mysql#password");

        SecretResolutionResult r3 = resolveVaultSecretHttp(userpass);
        QVERIFY2(r3.ok, qPrintable(r3.error));
        QCOMPARE(r3.value, QStringLiteral("s3cr3t-kv2"));
        QCOMPARE(server.requests().at(0).path, QStringLiteral("/v1/auth/corp-pass/login/alice"));
    }

    void databaseSecretsEngineDynamicLeaseCacheRenewAndStaticCreds() {
        MockVaultServer server;

        SecretReference dyn;
        dyn.kind = SecretManagerKind::HashiCorpVault;
        dyn.vaultAddress = server.baseUrl();
        dyn.vaultAuthSecret = QStringLiteral("tok-root");
        dyn.referenceUri = QStringLiteral("vault://database/creds/readonly");

        // 1. Fresh dynamic lease
        server.setDynamicTtl(3600, true);
        SecretResolutionResult first = resolveVaultSecretHttp(dyn);
        QVERIFY2(first.ok, qPrintable(first.error));
        QVERIFY(first.isDynamicCredential);
        QVERIFY(!first.fromCache);
        QVERIFY(first.renewable);
        QCOMPARE(first.username, QStringLiteral("v-ro-1"));
        QCOMPARE(first.value, QStringLiteral("dyn-pw-1"));
        QCOMPARE(first.leaseDurationSec, 3600LL);
        QCOMPARE(int(server.requests().size()), 1);

        // 2. Second call hits in-memory cache (0 network calls)
        SecretResolutionResult second = resolveVaultSecretHttp(dyn);
        QVERIFY2(second.ok, qPrintable(second.error));
        QVERIFY(second.fromCache);
        QCOMPARE(second.username, QStringLiteral("v-ro-1"));
        QCOMPARE(second.value, QStringLiteral("dyn-pw-1"));
        QCOMPARE(int(server.requests().size()), 1);

        // 3. Lease inside renew window triggers /v1/sys/leases/renew
        clearVaultLeaseCache();
        server.clearRequests();
        server.setDynamicTtl(10, true);
        SecretResolutionResult nearExp = resolveVaultSecretHttp(dyn);
        QVERIFY2(nearExp.ok, qPrintable(nearExp.error));
        QCOMPARE(nearExp.username, QStringLiteral("v-ro-2"));
        SecretResolutionResult renewed = resolveVaultSecretHttp(dyn);
        QVERIFY2(renewed.ok, qPrintable(renewed.error));
        QVERIFY(renewed.fromCache);
        QCOMPARE(renewed.leaseDurationSec, 3600LL);
        QCOMPARE(int(server.requests().size()), 2);
        QCOMPARE(server.requests().at(1).path, QStringLiteral("/v1/sys/leases/renew"));

        // 4. Static rotating creds
        server.clearRequests();
        SecretReference stat = dyn;
        stat.referenceUri = QStringLiteral("vault://database/static-creds/analytics");
        SecretResolutionResult statRes = resolveVaultSecretHttp(stat);
        QVERIFY2(statRes.ok, qPrintable(statRes.error));
        QCOMPARE(statRes.username, QStringLiteral("analytics_static"));
        QCOMPARE(statRes.value, QStringLiteral("static-pw-xyz"));
        QCOMPARE(statRes.leaseDurationSec, 600LL);

        // 5. resolveCredentials populates both user and password
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5432;
        profile.secretReference = dyn;
        const ConnectionProfile resolved = resolveCredentials(profile);
        QCOMPARE(resolved.user, QStringLiteral("v-ro-2"));
        QCOMPARE(resolved.password, QStringLiteral("dyn-pw-2"));
    }

    void transportSecretsInheritVaultContextAndZeroPlaintextPersistence() {
        MockVaultServer server;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = QDir(dir.path()).filePath(QStringLiteral("secrets.db"));

        ConnectionProfile profile;
        profile.id = QStringLiteral("vault-conn-1");
        profile.name = QStringLiteral("Vault Prod");
        profile.driver = DatabaseKind::Dameng;
        profile.host = QStringLiteral("db.internal");
        profile.port = 5236;
        profile.credentialStorePath = storePath;
        profile.credentialSource = CredentialSource::LocalEncrypted;
        profile.secretReference.kind = SecretManagerKind::HashiCorpVault;
        profile.secretReference.vaultAddress = server.baseUrl();
        profile.secretReference.vaultAuthSecret = QStringLiteral("tok-root");
        profile.secretReference.saveVaultAuthSecret = true;
        profile.secretReference.referenceUri = QStringLiteral("vault://database/creds/readonly");

        profile.ssh.enabled = true;
        profile.ssh.host = QStringLiteral("bastion.internal");
        profile.ssh.user = QStringLiteral("ops");
        profile.ssh.passwordSecretUri = QStringLiteral("vault://kv/data/transport/ssh#password");
        profile.ssh.passphraseSecretUri = QStringLiteral("vault://kv/data/transport/ssh#passphrase");
        SshInlineJumpHop hop;
        hop.id = QStringLiteral("inline:jump1");
        hop.host = QStringLiteral("jump.internal");
        hop.user = QStringLiteral("jump");
        hop.passwordSecretUri = QStringLiteral("vault://kv/data/transport/ssh#jump_pw");
        profile.ssh.inlineJumps.append(hop);

        profile.tls = true;
        profile.ssl.keystoreSecretUri = QStringLiteral("vault://kv/data/transport/ssh#keystore_pw");

        // Zero plaintext in JSON serialization
        const QJsonObject refJson = secretReferenceToJson(profile.secretReference);
        QVERIFY(!refJson.contains(QStringLiteral("vaultAuthSecret")));
        const QJsonObject optJson = connectionOptionsJson(profile);
        const QByteArray rawJson = QJsonDocument(optJson).toJson(QJsonDocument::Compact);
        QVERIFY(!rawJson.contains("tok-root"));
        QVERIFY(!rawJson.contains("ssh-vault-pw"));
        QVERIFY(!rawJson.contains("dm-ks-pw"));

        // Save encrypted auth secret and reload cleanly
        profile.secretsLoaded = true;
        saveConnectionSecrets(profile);

        ConnectionProfile reloaded = profile;
        reloaded.secretReference.vaultAuthSecret.clear();
        reloaded.secretsLoaded = false;
        readConnectionOptions(reloaded, optJson);
        QCOMPARE(reloaded.ssh.passwordSecretUri, profile.ssh.passwordSecretUri);
        QCOMPARE(reloaded.ssh.passphraseSecretUri, profile.ssh.passphraseSecretUri);
        QCOMPARE(reloaded.ssl.keystoreSecretUri, profile.ssl.keystoreSecretUri);
        QCOMPARE(reloaded.ssh.inlineJumps.at(0).passwordSecretUri, hop.passwordSecretUri);

        const ConnectionProfile resolved = resolveCredentials(reloaded);
        QCOMPARE(resolved.user, QStringLiteral("v-ro-1"));
        QCOMPARE(resolved.password, QStringLiteral("dyn-pw-1"));
        QCOMPARE(resolved.ssh.password, QStringLiteral("ssh-vault-pw"));
        QCOMPARE(resolved.ssh.passphrase, QStringLiteral("ssh-vault-pp"));
        QCOMPARE(resolved.ssh.inlineJumps.at(0).password, QStringLiteral("jump-vault-pw"));
        QCOMPARE(resolved.ssl.damengKeystorePassword, QStringLiteral("dm-ks-pw"));

        // Verify scrub wipes username, value, and leaseId
        SecretResolutionResult res;
        res.value = QStringLiteral("secret-value");
        res.username = QStringLiteral("temp-user");
        res.leaseId = QStringLiteral("lease-id");
        res.scrub();
        QVERIFY(res.value.isEmpty());
        QVERIFY(res.username.isEmpty());
        QVERIFY(res.leaseId.isEmpty());
    }
};

QTEST_MAIN(VaultSecretClientTest)
#include "vault_secret_client_test.moc"
