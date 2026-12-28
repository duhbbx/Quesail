// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_options_editor.hpp"
#include "quesail/connection_archive.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/transport_test.hpp"
#include "quesail/ui_theme.hpp"
#include "select.hpp"
#include "ssh_jump_route_dialog.hpp"

#include <QCheckBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest/QtTest>

#if !defined(_WIN32)
#include <cerrno>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace quesail;

namespace {

struct TestCertBundle {
    bool ok = false;
    QString caCertPath;
    QString serverCertPath;
    QString serverKeyPath;
    QString wrongKeyPath;
    QSslCertificate serverCert;
    QSslKey serverKey;
};

bool runOpenSsl(const QStringList &args) {
    QProcess proc;
    proc.start(QStringLiteral("openssl"), args);
    if (!proc.waitForStarted(3000))
        return false;
    return proc.waitForFinished(10000) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
}

TestCertBundle generateTempCerts(const QTemporaryDir &dir) {
    TestCertBundle b;
    const QString caKey = dir.filePath(QStringLiteral("ca.key"));
    b.caCertPath = dir.filePath(QStringLiteral("ca.crt"));
    const QString srvCsr = dir.filePath(QStringLiteral("srv.csr"));
    b.serverKeyPath = dir.filePath(QStringLiteral("srv.key"));
    b.serverCertPath = dir.filePath(QStringLiteral("srv.crt"));
    b.wrongKeyPath = dir.filePath(QStringLiteral("wrong.key"));
    const QString extFile = dir.filePath(QStringLiteral("ext.cnf"));

    QFile ef(extFile);
    if (!ef.open(QIODevice::WriteOnly))
        return b;
    ef.write("subjectAltName=DNS:localhost,IP:127.0.0.1\n");
    ef.close();

    if (!runOpenSsl(QStringList{QStringLiteral("genrsa"), QStringLiteral("-out"), caKey, QStringLiteral("2048")}))
        return b;
    if (!runOpenSsl(QStringList{QStringLiteral("req"), QStringLiteral("-x509"), QStringLiteral("-new"), QStringLiteral("-nodes"),
                                QStringLiteral("-key"), caKey, QStringLiteral("-sha256"), QStringLiteral("-days"), QStringLiteral("7"),
                                QStringLiteral("-subj"), QStringLiteral("/CN=QuesailTestCA"), QStringLiteral("-out"), b.caCertPath}))
        return b;
    if (!runOpenSsl(QStringList{QStringLiteral("genrsa"), QStringLiteral("-out"), b.serverKeyPath, QStringLiteral("2048")}))
        return b;
    if (!runOpenSsl(QStringList{QStringLiteral("req"), QStringLiteral("-new"), QStringLiteral("-key"), b.serverKeyPath,
                                QStringLiteral("-subj"), QStringLiteral("/CN=localhost"), QStringLiteral("-out"), srvCsr}))
        return b;
    if (!runOpenSsl(QStringList{QStringLiteral("x509"), QStringLiteral("-req"), QStringLiteral("-in"), srvCsr,
                                QStringLiteral("-CA"), b.caCertPath, QStringLiteral("-CAkey"), caKey,
                                QStringLiteral("-CAcreateserial"), QStringLiteral("-out"), b.serverCertPath,
                                QStringLiteral("-days"), QStringLiteral("7"), QStringLiteral("-sha256"),
                                QStringLiteral("-extfile"), extFile}))
        return b;
    if (!runOpenSsl(QStringList{QStringLiteral("ecparam"), QStringLiteral("-name"), QStringLiteral("prime256v1"),
                                QStringLiteral("-genkey"), QStringLiteral("-noout"), QStringLiteral("-out"), b.wrongKeyPath}))
        return b;

    QFile cf(b.serverCertPath);
    QFile kf(b.serverKeyPath);
    if (cf.open(QIODevice::ReadOnly) && kf.open(QIODevice::ReadOnly)) {
        b.serverCert = QSslCertificate(cf.readAll(), QSsl::Pem);
        b.serverKey = QSslKey(kf.readAll(), QSsl::Rsa, QSsl::Pem, QSsl::PrivateKey);
        b.ok = !b.serverCert.isNull() && !b.serverKey.isNull();
    }
    return b;
}

#if !defined(_WIN32)
bool sendAllFd(int fd, const QByteArray &data, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    int sent = 0;
    const int total = int(data.size());
    while (sent < total) {
        const int remain = timeoutMs - int(timer.elapsed());
        if (remain <= 0)
            return false;
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int pr = ::poll(&pfd, 1, remain);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (pr == 0)
            return false;
        const ssize_t n = ::send(fd, data.constData() + sent, size_t(total - sent), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        sent += int(n);
    }
    return true;
}

QByteArray recvExactFd(int fd, int exactBytes, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    QByteArray out;
    out.reserve(exactBytes);
    while (int(out.size()) < exactBytes) {
        const int remain = timeoutMs - int(timer.elapsed());
        if (remain <= 0)
            break;
        struct pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, remain);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            break;
        const int need = exactBytes - int(out.size());
        QByteArray chunk(need, '\0');
        const ssize_t n = ::recv(fd, chunk.data(), size_t(need), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            break;
        }
        if (n == 0)
            break;
        out.append(chunk.constData(), int(n));
    }
    return out;
}
#endif

class LoopbackSslServer final : public QTcpServer {
public:
    enum class Mode { DirectTls, PgReject, PgAccept, MySqlNoSsl, MySqlWithSsl };
    Mode mode = Mode::DirectTls;
    QSslCertificate cert;
    QSslKey key;
    QByteArray capturedRequest;

protected:
    void incomingConnection(qintptr handle) override {
        auto *sock = new QSslSocket(this);
        QSslConfiguration cfg = QSslConfiguration::defaultConfiguration();
        cfg.setLocalCertificate(cert);
        cfg.setPrivateKey(key);
        cfg.setProtocol(QSsl::TlsV1_2OrLater);

        if (mode == Mode::MySqlWithSsl || mode == Mode::MySqlNoSsl) {
            // MySQL Greeting v10
            QByteArray payload;
            payload.append(char(10));
            payload.append("8.0.36");
            payload.append(char(0));
            payload.append(QByteArray(4, char(1)));
            payload.append(QByteArray(8, char('a')));
            payload.append(char(0));
            const quint16 capLow = (mode == Mode::MySqlWithSsl) ? 0xffff : (0xffff & ~0x0800);
            payload.append(char(capLow & 0xff));
            payload.append(char((capLow >> 8) & 0xff));
            payload.append(char(0x2d));
            payload.append(QByteArray(2, char(0)));
            payload.append(QByteArray(13, char(0)));
            QByteArray pkt;
            pkt.append(char(int(payload.size()) & 0xff));
            pkt.append(char((int(payload.size()) >> 8) & 0xff));
            pkt.append(char((int(payload.size()) >> 16) & 0xff));
            pkt.append(char(0));
            pkt.append(payload);

#if !defined(_WIN32)
            sendAllFd(int(handle), pkt, 5000);
            if (mode == Mode::MySqlWithSsl)
                capturedRequest = recvExactFd(int(handle), 36, 10000);
            if (!sock->setSocketDescriptor(handle)) {
                sock->deleteLater();
                return;
            }
            sock->setSslConfiguration(cfg);
            if (mode == Mode::MySqlWithSsl && int(capturedRequest.size()) == 36) {
                sock->startServerEncryption();
                sock->waitForEncrypted(10000);
            }
#else
            if (!sock->setSocketDescriptor(handle)) {
                sock->deleteLater();
                return;
            }
            sock->setSslConfiguration(cfg);
            sock->write(pkt);
            sock->waitForBytesWritten(5000);
            if (mode == Mode::MySqlWithSsl) {
                QElapsedTimer timer;
                timer.start();
                while (sock->bytesAvailable() < 36 && timer.elapsed() < 10000) {
                    const int remain = 10000 - int(timer.elapsed());
                    if (remain <= 0 || !sock->waitForReadyRead(remain))
                        break;
                }
                if (sock->bytesAvailable() >= 36) {
                    capturedRequest = sock->read(36);
                    sock->startServerEncryption();
                    sock->waitForEncrypted(10000);
                }
            }
#endif
            return;
        }

        if (!sock->setSocketDescriptor(handle)) {
            sock->deleteLater();
            return;
        }
        sock->setSslConfiguration(cfg);

        if (mode == Mode::DirectTls) {
            sock->startServerEncryption();
            sock->waitForEncrypted(10000);
            return;
        }
        if (mode == Mode::PgReject || mode == Mode::PgAccept) {
            if (sock->waitForReadyRead(10000)) {
                capturedRequest = sock->read(8);
                sock->write(mode == Mode::PgAccept ? "S" : "N", 1);
                sock->waitForBytesWritten(5000);
                if (mode == Mode::PgAccept) {
                    sock->startServerEncryption();
                    sock->waitForEncrypted(10000);
                }
            }
            return;
        }
    }
};

} // namespace

class TransportTest final : public QObject {
    Q_OBJECT

private slots:
    void resolveTlsProbeModeClassification() {
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::MySqlStartTls);
        p.driver = DatabaseKind::Doris;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::MySqlStartTls);
        p.driver = DatabaseKind::PostgreSQL;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::PostgresStartTls);
        p.driver = DatabaseKind::UxDb;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::PostgresStartTls);
        p.driver = DatabaseKind::Redis;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::DirectTls);
        p.driver = DatabaseKind::MongoDb;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::DirectTls);
        p.driver = DatabaseKind::SQLite;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::LocalPreflightOnly);
        p.driver = DatabaseKind::Oracle;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::LocalPreflightOnly);
        p.driver = DatabaseKind::Dameng;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::LocalPreflightOnly);
        p.driver = DatabaseKind::MySQL;
        p.http.enabled = true;
        QCOMPARE(resolveTlsProbeMode(p), TlsProbeMode::LocalPreflightOnly);
    }

    void localSslConfigurationValidation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const TestCertBundle certs = generateTempCerts(dir);
        if (!certs.ok)
            QSKIP("openssl CLI not available for generating ephemeral test certs");

        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.tls = true;
        p.ssl.caFile = certs.caCertPath;
        p.ssl.certificateFile = certs.serverCertPath;
        p.ssl.keyFile = certs.serverKeyPath;
        QVERIFY2(inspectLocalSslConfiguration(p).ok, qPrintable(inspectLocalSslConfiguration(p).error));

        ConnectionProfile badCa = p;
        badCa.ssl.caFile = dir.filePath(QStringLiteral("missing.crt"));
        QVERIFY(!inspectLocalSslConfiguration(badCa).ok);

        ConnectionProfile certOnly = p;
        certOnly.ssl.keyFile.clear();
        QVERIFY(!inspectLocalSslConfiguration(certOnly).ok);

        ConnectionProfile badAlgo = p;
        badAlgo.ssl.keyFile = certs.wrongKeyPath;
        QVERIFY(!inspectLocalSslConfiguration(badAlgo).ok);

        ConnectionProfile badVer = p;
        badVer.ssl.tlsVersions = QStringLiteral("SSLv3");
        QVERIFY(!inspectLocalSslConfiguration(badVer).ok);
    }

    void postgresStartTlsHandshakeLoopback() {
        QTemporaryDir dir;
        const TestCertBundle certs = generateTempCerts(dir);
        if (!certs.ok || !QSslSocket::supportsSsl())
            QSKIP("openssl/TLS backend unavailable");

        LoopbackSslServer srv;
        srv.cert = certs.serverCert;
        srv.key = certs.serverKey;
        srv.mode = LoopbackSslServer::Mode::PgAccept;
        QVERIFY(srv.listen(QHostAddress::LocalHost, 0));

        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        p.host = QStringLiteral("127.0.0.1");
        p.ssl.serverName = QStringLiteral("localhost");
        p.port = srv.serverPort();
        p.tls = true;
        p.ssl.verification = SslVerification::Identity;
        p.ssl.caFile = certs.caCertPath;
        p.advanced.connectTimeout = 10;

        const Cancellation cancel = cancellation();
        TransportTestResult okRes;
        QThread *t = QThread::create([&] { okRes = testSslTransport(p, cancel); });
        t->start();
        while (t->isRunning()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        t->wait();
        delete t;
        QVERIFY2(okRes.ok, qPrintable(okRes.error));
        QVERIFY(okRes.summary.contains(QStringLiteral("TLS")));
        QVERIFY(okRes.detail.contains(QStringLiteral("localhost")));

        srv.mode = LoopbackSslServer::Mode::PgReject;
        TransportTestResult rejRes;
        t = QThread::create([&] { rejRes = testSslTransport(p, cancel); });
        t->start();
        while (t->isRunning()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        t->wait();
        delete t;
        QVERIFY(!rejRes.ok);
        QVERIFY(rejRes.error.contains(QStringLiteral("'N'")));
    }

    void mysqlStartTlsHandshakeLoopback() {
        QTemporaryDir dir;
        const TestCertBundle certs = generateTempCerts(dir);
        if (!certs.ok || !QSslSocket::supportsSsl())
            QSKIP("openssl/TLS backend unavailable");

        LoopbackSslServer srv;
        srv.cert = certs.serverCert;
        srv.key = certs.serverKey;
        srv.mode = LoopbackSslServer::Mode::MySqlWithSsl;
        QVERIFY(srv.listen(QHostAddress::LocalHost, 0));

        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.host = QStringLiteral("127.0.0.1");
        p.port = srv.serverPort();
        p.tls = true;
        p.ssl.verification = SslVerification::Identity;
        p.ssl.caFile = certs.caCertPath;
        p.advanced.connectTimeout = 10;

        const Cancellation cancel = cancellation();
        TransportTestResult okRes;
        QThread *t = QThread::create([&] { okRes = testSslTransport(p, cancel); });
        t->start();
        while (t->isRunning()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        t->wait();
        delete t;
        QVERIFY2(okRes.ok, qPrintable(okRes.error));
        QCOMPARE(int(srv.capturedRequest.size()), 36);

        srv.mode = LoopbackSslServer::Mode::MySqlNoSsl;
        TransportTestResult noSslRes;
        t = QThread::create([&] { noSslRes = testSslTransport(p, cancel); });
        t->start();
        while (t->isRunning()) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
        t->wait();
        delete t;
        QVERIFY(!noSslRes.ok);
        QVERIFY(noSslRes.error.contains(QStringLiteral("CLIENT_SSL")));
    }

    void directTlsVerificationLevelsLoopback() {
        QTemporaryDir dir;
        const TestCertBundle certs = generateTempCerts(dir);
        if (!certs.ok || !QSslSocket::supportsSsl())
            QSKIP("openssl/TLS backend unavailable");

        LoopbackSslServer srv;
        srv.cert = certs.serverCert;
        srv.key = certs.serverKey;
        srv.mode = LoopbackSslServer::Mode::DirectTls;
        QVERIFY(srv.listen(QHostAddress::LocalHost, 0));

        ConnectionProfile p;
        p.driver = DatabaseKind::Redis;
        p.host = QStringLiteral("127.0.0.1");
        p.port = srv.serverPort();
        p.tls = true;
        p.ssl.serverName = QStringLiteral("wrong.example.com");
        p.ssl.caFile = certs.caCertPath;
        p.advanced.connectTimeout = 10;

        const Cancellation cancel = cancellation();
        auto run = [&](const ConnectionProfile &prof) {
            TransportTestResult r;
            QThread *t = QThread::create([&] { r = testSslTransport(prof, cancel); });
            t->start();
            while (t->isRunning())
                QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            t->wait();
            delete t;
            return r;
        };

        p.ssl.verification = SslVerification::Encryption;
        QVERIFY(run(p).ok);

        p.ssl.verification = SslVerification::CertificateAuthority;
        QVERIFY(run(p).ok);

        p.ssl.verification = SslVerification::Identity;
        QVERIFY(!run(p).ok);

        p.ssl.serverName = QStringLiteral("localhost");
        QVERIFY(run(p).ok);
    }

    void sshValidationAndOptionsEditorButtons() {
        const Cancellation cancel = cancellation();
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        QVERIFY(!testSshTransport(p, cancel).ok);
        p.ssh.enabled = true;
        QVERIFY(!testSshTransport(p, cancel).ok);
        p.ssh.host = QStringLiteral("127.0.0.1");
        QVERIFY(!testSshTransport(p, cancel).ok);

        QWidget host;
        ConnectionOptionsEditor editor(&host);
        auto *sshBtn = editor.sshPage->findChild<QPushButton *>(QStringLiteral("testSshConnection"));
        auto *sslBtn = editor.sslPage->findChild<QPushButton *>(QStringLiteral("testSslConnection"));
        auto *useSsh = editor.sshPage->findChild<QCheckBox *>(QStringLiteral("connection_useSsh"));
        auto *useTls = editor.tls;
        QVERIFY(sshBtn && sslBtn && useSsh && useTls);

        bool sshFired = false, sslFired = false;
        editor.testSshRequested = [&] { sshFired = true; };
        editor.testSslRequested = [&] { sslFired = true; };

        editor.updateKind(DatabaseKind::MySQL);
        useSsh->setChecked(false);
        useTls->setChecked(false);
        QVERIFY(!sshBtn->isEnabled());
        QVERIFY(!sslBtn->isEnabled());

        useTls->setChecked(true);
        QVERIFY(sslBtn->isEnabled());
        sslBtn->click();
        QVERIFY(sslFired);

        if (sshAvailable()) {
            useSsh->setChecked(true);
            QVERIFY(sshBtn->isEnabled());
            sshBtn->click();
            QVERIFY(sshFired);
        }

        editor.setSshTestResult(QStringLiteral("SSH OK"), QStringLiteral("#22aa66"), QStringLiteral("SSH-2.0"));
        auto *sshLbl = editor.sshPage->findChild<QLabel *>(QStringLiteral("sshTestResult"));
        QVERIFY(sshLbl && sshLbl->text() == QStringLiteral("SSH OK"));
        editor.setTransportTesting(true);
        QVERIFY(!sslBtn->isEnabled());
        QVERIFY(!sshBtn->isEnabled());
    }

    void inlineSshJumpSerializationAndValidation() {
        ConnectionProfile p;
        p.id = QStringLiteral("db-profile-1");
        p.driver = DatabaseKind::MySQL;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 3306;
        p.user = QStringLiteral("app");
        p.ssh.enabled = true;
        p.ssh.host = QStringLiteral("10.0.0.10");
        p.ssh.port = 22;
        p.ssh.user = QStringLiteral("ops");

        SshInlineJumpHop hop;
        hop.id = sshInlineJumpIdPrefix() + QStringLiteral("jump-temp-1");
        hop.name = QStringLiteral("临时跳板 A");
        hop.host = QStringLiteral("bastion.example.com");
        hop.port = 2222;
        hop.user = QStringLiteral("jumpuser");
        hop.authentication = SshAuthentication::Password;
        hop.hostKey = QStringLiteral("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIexample");
        hop.password = QStringLiteral("super-secret-session-only");
        hop.passphrase = QStringLiteral("super-secret-passphrase");

        p.ssh.jumpIds = QStringList{QStringLiteral("saved-ssh-1"), hop.id};
        p.ssh.inlineJumps.push_back(hop);

        validateConnectionOptions(p);

        const QJsonObject json = connectionOptionsJson(p);
        const QByteArray raw = QJsonDocument(json).toJson(QJsonDocument::Compact);
        QVERIFY(!raw.contains("super-secret-session-only"));
        QVERIFY(!raw.contains("super-secret-passphrase"));

        ConnectionProfile restored;
        restored.driver = DatabaseKind::MySQL;
        readConnectionOptions(restored, json);
        QCOMPARE(restored.ssh.jumpIds, p.ssh.jumpIds);
        QCOMPARE(int(restored.ssh.inlineJumps.size()), 1);
        QCOMPARE(restored.ssh.inlineJumps.at(0).id, hop.id);
        QCOMPARE(restored.ssh.inlineJumps.at(0).name, hop.name);
        QCOMPARE(restored.ssh.inlineJumps.at(0).host, hop.host);
        QCOMPARE(restored.ssh.inlineJumps.at(0).port, 2222);
        QCOMPARE(restored.ssh.inlineJumps.at(0).user, hop.user);
        QCOMPARE(restored.ssh.inlineJumps.at(0).hostKey, hop.hostKey);
        QVERIFY(restored.ssh.inlineJumps.at(0).password.isEmpty());
        QVERIFY(restored.ssh.inlineJumps.at(0).passphrase.isEmpty());

        auto expectInvalid = [](const ConnectionProfile &prof) {
            bool threw = false;
            try {
                validateConnectionOptions(prof);
            } catch (const std::runtime_error &) {
                threw = true;
            }
            return threw;
        };

        auto bad = p;
        bad.ssh.inlineJumps[0].host.clear();
        QVERIFY(expectInvalid(bad));

        bad = p;
        bad.ssh.inlineJumps[0].user.clear();
        QVERIFY(expectInvalid(bad));

        bad = p;
        bad.ssh.inlineJumps[0].port = 0;
        QVERIFY(expectInvalid(bad));

        bad = p;
        bad.ssh.inlineJumps.clear();
        QVERIFY(expectInvalid(bad));

        ConnectionProfile savedJump;
        savedJump.id = QStringLiteral("saved-ssh-1");
        savedJump.name = QStringLiteral("Saved SSH");
        savedJump.driver = DatabaseKind::Ssh;
        savedJump.host = savedJump.ssh.host = QStringLiteral("edge.example.com");
        savedJump.port = savedJump.ssh.port = 22;
        savedJump.user = savedJump.ssh.user = QStringLiteral("edge");
        savedJump.ssh.enabled = true;

        WorkspaceProfiles imported;
        imported.connections = {savedJump, p};
        const WorkspaceProfiles merged =
            mergeConnectionArchive(WorkspaceProfiles{}, imported, QStringLiteral("/tmp/test.sqlite"));
        QCOMPARE(int(merged.connections.size()), 2);
        const QString remappedSaved = merged.connections.at(0).id;
        QVERIFY(remappedSaved != savedJump.id);
        const QStringList expectedJumpIds{remappedSaved, hop.id};
        QCOMPARE(merged.connections.at(1).ssh.jumpIds, expectedJumpIds);
        QCOMPARE(int(merged.connections.at(1).ssh.inlineJumps.size()), 1);
        QCOMPARE(merged.connections.at(1).ssh.inlineJumps.at(0).id, hop.id);
    }

    void selectPaintAndInlineJumpLabels() {
        quesail::ui::Select combo;
        combo.setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo.setMinimumContentsLength(16);
        combo.addItem(QStringLiteral("本机 SSH 演示  (user@127.0.0.1:22)"));
        combo.resize(160, 30);
        const QPixmap pix = combo.grab();
        QVERIFY(!pix.isNull());
        QCOMPARE(pix.width(), 160);

        SshInlineJumpHop unnamed;
        unnamed.user = QStringLiteral("ops");
        unnamed.host = QStringLiteral("10.0.0.1");
        unnamed.port = 2222;
        const QString unnamedLabel = quesail::ui::formatSshInlineJumpLabel(unnamed);
        QVERIFY(unnamedLabel.contains(QStringLiteral("ops@10.0.0.1:2222")));

        SshInlineJumpHop named = unnamed;
        named.name = QStringLiteral("跳板机");
        const QString namedLabel = quesail::ui::formatSshInlineJumpLabel(named);
        QVERIFY(namedLabel.contains(QStringLiteral("跳板机")));
        QVERIFY(namedLabel.contains(QStringLiteral("ops@10.0.0.1:2222")));
    }

    void inlineTransportTestRowAlignmentAndTone() {
        QWidget host;
        ConnectionOptionsEditor editor(&host);
        const auto &c = activeThemeSpec().colors;

        editor.setSshTestResult(QStringLiteral("测试失败：请填写 SSH 主机"), c.danger);
        editor.setSslTestResult(QStringLiteral("SSL 握手成功 · 12 ms"), c.success);

        auto verifyRow = [](QWidget *page, const QString &btnName, const QString &labelName,
                            const QString &expectedTone) {
            QVERIFY(page != nullptr);
            page->resize(640, 480);
            page->show();
            QCoreApplication::processEvents();
            if (page->layout())
                page->layout()->activate();
            QCoreApplication::processEvents();

            auto *btn = page->findChild<QPushButton *>(btnName);
            auto *label = page->findChild<QLabel *>(labelName);
            QVERIFY(btn != nullptr);
            QVERIFY(label != nullptr);
            QVERIFY(label->alignment().testFlag(Qt::AlignVCenter));
            QVERIFY(label->alignment().testFlag(Qt::AlignLeft));
            QVERIFY(qAbs(btn->geometry().center().y() - label->geometry().center().y()) <= 1);
            QCOMPARE(label->property("resultTone").toString(), expectedTone);
            page->hide();
        };

        verifyRow(editor.sshPage, QStringLiteral("testSshConnection"),
                  QStringLiteral("sshTestResult"), QStringLiteral("danger"));
        verifyRow(editor.sslPage, QStringLiteral("testSslConnection"),
                  QStringLiteral("sslTestResult"), QStringLiteral("success"));

        editor.setSshTestResult({}, {});
        editor.setSslTestResult({}, {});
        auto *sshLabel = editor.sshPage->findChild<QLabel *>(QStringLiteral("sshTestResult"));
        auto *sslLabel = editor.sslPage->findChild<QLabel *>(QStringLiteral("sslTestResult"));
        QVERIFY(sshLabel != nullptr);
        QVERIFY(sslLabel != nullptr);
        QCOMPARE(sshLabel->property("resultTone").toString(), QString{});
        QCOMPARE(sslLabel->property("resultTone").toString(), QString{});
    }
};

QTEST_MAIN(TransportTest)
#include "transport_test.moc"
