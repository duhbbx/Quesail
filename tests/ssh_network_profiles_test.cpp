#include "quesail/ssh_network_profiles.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <memory>

using namespace quesail;

namespace {

class MockSshTunnel final : public SshTunnel {
public:
    explicit MockSshTunnel(int assignedPort, std::atomic<int> *destroyCounter = nullptr)
        : port_(assignedPort), destroyCounter_(destroyCounter) {}

    ~MockSshTunnel() override {
        active_ = false;
        if (destroyCounter_)
            destroyCounter_->fetch_add(1);
    }

    int port() const override { return port_; }
    bool active() const override { return active_; }

private:
    int port_ = 0;
    bool active_ = true;
    std::atomic<int> *destroyCounter_ = nullptr;
};

SshNetworkProfile makeSampleProfile(const QString &id, SshProfileScope scope) {
    SshNetworkProfile p;
    p.id = id;
    p.name = QStringLiteral("Prod Bastion %1").arg(id);
    p.sshHost = QStringLiteral("bastion.internal.example");
    p.sshPort = 2222;
    p.sshUser = QStringLiteral("tunnel_ops");
    p.authMode = SshAuthentication::PublicKey;
    p.privateKeyPath = QStringLiteral("~/.ssh/id_ed25519");
    p.jumpHosts = QStringLiteral("jump1@10.0.0.1:22,10.0.0.2");
    p.proxyCommand = QStringLiteral("nc -X connect -x 127.0.0.1:8080 %h %p");
    p.fixedLocalPort = 0;
    p.useCompression = true;
    p.keepAliveIntervalSec = 20;
    p.connectTimeoutSec = 10;
    p.bypassHostKeyVerification = false;
    p.scope = scope;
    p.updatedAtUtcIso = QStringLiteral("2026-12-16T00:00:00Z");
    return p;
}

ConnectionProfile makeBaseDbConnection(const QString &dbHost = QStringLiteral("10.20.30.40"),
                                       int dbPort = 5432) {
    ConnectionProfile conn;
    conn.id = QStringLiteral("conn-pg-1");
    conn.driver = DatabaseKind::PostgreSQL;
    conn.host = dbHost;
    conn.port = dbPort;
    conn.user = QStringLiteral("app_reader");
    return conn;
}

} // namespace

class SshNetworkProfilesTest final : public QObject {
    Q_OBJECT

private slots:
    void profileSerializationAndZeroSecretGuarantee() {
        const SshNetworkProfile globalProfile = makeSampleProfile(
            QStringLiteral("net-global"), SshProfileScope::Global);
        const SshNetworkProfile workspaceProfile = makeSampleProfile(
            QStringLiteral("net-ws"), SshProfileScope::WorkspaceProject);

        const QJsonObject serializedGlobal = serializeSshNetworkProfile(globalProfile);
        QVERIFY(!serializedGlobal.contains(QStringLiteral("password")));
        QVERIFY(!serializedGlobal.contains(QStringLiteral("passphrase")));
        QVERIFY(!serializedGlobal.contains(QStringLiteral("sshPassword")));
        QVERIFY(!serializedGlobal.contains(QStringLiteral("sshPassphrase")));
        QCOMPARE(parseSshNetworkProfile(serializedGlobal), globalProfile);

        // Inject forbidden secret keys into JSON input and verify parse ignores and re-serialization strips them.
        QJsonObject dirtyJson = serializeSshNetworkProfile(workspaceProfile);
        dirtyJson.insert(QStringLiteral("password"), QStringLiteral("redacted-fixture-input"));
        dirtyJson.insert(QStringLiteral("passphrase"), QStringLiteral("redacted-fixture-input"));
        dirtyJson.insert(QStringLiteral("sshPassword"), QStringLiteral("redacted-fixture-input"));
        dirtyJson.insert(QStringLiteral("sshPassphrase"), QStringLiteral("redacted-fixture-input"));
        dirtyJson.insert(QStringLiteral("secret"), QStringLiteral("redacted-fixture-input"));

        QString parseErr;
        const SshNetworkProfile parsedWs = parseSshNetworkProfile(dirtyJson, &parseErr);
        QVERIFY2(parseErr.isEmpty(), qPrintable(parseErr));
        QCOMPARE(parsedWs, workspaceProfile);
        QCOMPARE(parsedWs.scope, SshProfileScope::WorkspaceProject);

        const QJsonObject cleanedJson = serializeSshNetworkProfile(parsedWs);
        QVERIFY(!cleanedJson.contains(QStringLiteral("password")));
        QVERIFY(!cleanedJson.contains(QStringLiteral("passphrase")));
        QVERIFY(!cleanedJson.contains(QStringLiteral("sshPassword")));
        QVERIFY(!cleanedJson.contains(QStringLiteral("sshPassphrase")));
        QVERIFY(!cleanedJson.contains(QStringLiteral("secret")));

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString storePath = QDir(tempDir.path()).filePath(QStringLiteral("ssh_network_profiles.json"));

        QString saveErr;
        const QVector<SshNetworkProfile> toSave{globalProfile, workspaceProfile};
        QVERIFY2(saveSshNetworkProfiles(storePath, toSave, &saveErr), qPrintable(saveErr));

        QFile rawFile(storePath);
        QVERIFY(rawFile.open(QIODevice::ReadOnly));
        const QByteArray rawBytes = rawFile.readAll();
        QVERIFY(!rawBytes.contains("\"password\""));
        QVERIFY(!rawBytes.contains("\"passphrase\""));

        QVector<SshNetworkProfile> loaded;
        QString loadErr;
        QVERIFY2(loadSshNetworkProfiles(storePath, loaded, &loadErr), qPrintable(loadErr));
        QCOMPARE(loaded, toSave);
    }

    void sharedTunnelPoolReuseAndIsolation() {
        std::atomic<int> openCount{0};
        std::atomic<int> destroyCount{0};
        std::atomic<int> nextPort{41000};

        SshSharedTunnelPool pool([&](const ConnectionProfile &, int requestedLocalPort) {
            openCount.fetch_add(1);
            const int port = requestedLocalPort > 0 ? requestedLocalPort : nextPort.fetch_add(1);
            return std::make_unique<MockSshTunnel>(port, &destroyCount);
        });

        const SshNetworkProfile netA = makeSampleProfile(QStringLiteral("p-a"), SshProfileScope::Global);
        const SshNetworkProfile netB = makeSampleProfile(QStringLiteral("p-b"), SshProfileScope::WorkspaceProject);

        // Two distinct DB connections sharing identical SSH & target specs reuse the same tunnel.
        ConnectionProfile conn1 = applySshNetworkProfile(netA, makeBaseDbConnection());
        ConnectionProfile conn2 = applySshNetworkProfile(netB, makeBaseDbConnection());
        conn2.id = QStringLiteral("conn-pg-2");

        QCOMPARE(computeSshTunnelShareKey(conn1).canonicalKey,
                 computeSshTunnelShareKey(conn2).canonicalKey);

        QString err;
        auto lease1 = pool.acquire(conn1, 0, &err);
        QVERIFY2(lease1 != nullptr, qPrintable(err));
        QVERIFY(lease1->active());
        QVERIFY(!lease1->isReused());
        QCOMPARE(openCount.load(), 1);
        QCOMPARE(pool.activeTunnelCount(), 1);
        QCOMPARE(pool.totalAcquireCount(), quint64(1));
        QCOMPARE(pool.reusedHitCount(), quint64(0));

        auto lease2 = pool.acquire(conn2, 0, &err);
        QVERIFY2(lease2 != nullptr, qPrintable(err));
        QVERIFY(lease2->active());
        QVERIFY(lease2->isReused());
        QCOMPARE(lease2->localPort(), lease1->localPort());
        QCOMPARE(openCount.load(), 1);
        QCOMPARE(pool.activeTunnelCount(), 1);
        QCOMPARE(pool.totalAcquireCount(), quint64(2));
        QCOMPARE(pool.reusedHitCount(), quint64(1));

        // Isolation 1: distinct SSH credentials / user never share.
        SshNetworkProfile diffUser = netA;
        diffUser.sshUser = QStringLiteral("other_ops");
        ConnectionProfile connDiffUser = applySshNetworkProfile(diffUser, makeBaseDbConnection());
        QVERIFY(computeSshTunnelShareKey(connDiffUser).canonicalKey !=
                computeSshTunnelShareKey(conn1).canonicalKey);
        auto leaseDiffUser = pool.acquire(connDiffUser, 0, &err);
        QVERIFY(leaseDiffUser != nullptr);
        QVERIFY(!leaseDiffUser->isReused());
        QCOMPARE(openCount.load(), 2);
        QCOMPARE(pool.activeTunnelCount(), 2);

        // Isolation 2: distinct runtime secret token never shares.
        ConnectionProfile connSecretA = conn1;
        connSecretA.ssh.password = QStringLiteral("ephemeral-mock-a");
        ConnectionProfile connSecretB = conn1;
        connSecretB.ssh.password = QStringLiteral("ephemeral-mock-b");
        QVERIFY(computeSshTunnelShareKey(connSecretA).canonicalKey !=
                computeSshTunnelShareKey(connSecretB).canonicalKey);
        auto leaseSecretA = pool.acquire(connSecretA, 0, &err);
        auto leaseSecretB = pool.acquire(connSecretB, 0, &err);
        QVERIFY(leaseSecretA != nullptr);
        QVERIFY(leaseSecretB != nullptr);
        QVERIFY(!leaseSecretA->isReused());
        QVERIFY(!leaseSecretB->isReused());
        QCOMPARE(openCount.load(), 4);

        // Isolation 3: distinct ProxyCommand never shares.
        SshNetworkProfile diffProxy = netA;
        diffProxy.proxyCommand = QStringLiteral("cloudflared access ssh --hostname %h");
        ConnectionProfile connDiffProxy = applySshNetworkProfile(diffProxy, makeBaseDbConnection());
        QVERIFY(computeSshTunnelShareKey(connDiffProxy).canonicalKey !=
                computeSshTunnelShareKey(conn1).canonicalKey);
        auto leaseDiffProxy = pool.acquire(connDiffProxy, 0, &err);
        QVERIFY(leaseDiffProxy != nullptr);
        QVERIFY(!leaseDiffProxy->isReused());
        QCOMPARE(openCount.load(), 5);

        // Isolation 4: distinct target port never shares.
        ConnectionProfile connDiffTargetPort =
            applySshNetworkProfile(netA, makeBaseDbConnection(QStringLiteral("10.20.30.40"), 5433));
        QVERIFY(computeSshTunnelShareKey(connDiffTargetPort).canonicalKey !=
                computeSshTunnelShareKey(conn1).canonicalKey);
        auto leaseDiffPort = pool.acquire(connDiffTargetPort, 0, &err);
        QVERIFY(leaseDiffPort != nullptr);
        QVERIFY(!leaseDiffPort->isReused());
        QCOMPARE(openCount.load(), 6);
        QCOMPARE(pool.activeTunnelCount(), 6);

        // RAII Lease destruction releases slots cleanly.
        lease1.reset();
        // lease2 still holds the shared tunnel -> still active.
        QCOMPARE(pool.activeTunnelCount(), 6);
        lease2.reset();
        // Now both leases for conn1/conn2 are gone -> slot released!
        QCOMPARE(pool.activeTunnelCount(), 5);
        QCOMPARE(destroyCount.load(), 1);

        leaseDiffUser.reset();
        leaseSecretA.reset();
        leaseSecretB.reset();
        leaseDiffProxy.reset();
        leaseDiffPort.reset();
        QCOMPARE(pool.activeTunnelCount(), 0);
        QCOMPARE(destroyCount.load(), 6);
    }

    void tunnelDiagnosticsAndConflicts() {
        const SshTunnelFailureDiagnosis fwdDiag = diagnoseSshTunnelFailure(
            QStringLiteral("channel 3: open failed: administratively prohibited: open failed"),
            true,
            15432);
        QCOMPARE(fwdDiag.kind, SshTunnelFailureKind::TcpForwardingDisabled);
        QVERIFY(fwdDiag.serverCheckCommand.contains(QStringLiteral("/etc/ssh/sshd_config")));
        QVERIFY(fwdDiag.serverCheckCommand.contains(QStringLiteral("AllowTcpForwarding"), Qt::CaseInsensitive));
        QVERIFY(!fwdDiag.actionSteps.isEmpty());

        const SshTunnelFailureDiagnosis proxyDiag = diagnoseSshTunnelFailure(
            QStringLiteral("kex_exchange_identification: Connection closed by ProxyCommand"),
            false,
            0);
        QCOMPARE(proxyDiag.kind, SshTunnelFailureKind::ProxyCommandMissingOrFailed);

        const SshTunnelFailureDiagnosis hostKeyDiag = diagnoseSshTunnelFailure(
            QStringLiteral("REMOTE HOST IDENTIFICATION HAS CHANGED! Offending ED25519 key"),
            false,
            0);
        QCOMPARE(hostKeyDiag.kind, SshTunnelFailureKind::HostKeyMismatchOrUntrusted);

        const SshTunnelFailureDiagnosis portDiag = diagnoseSshTunnelFailure(
            QStringLiteral("bind: Address already in use"),
            false,
            15432);
        QCOMPARE(portDiag.kind, SshTunnelFailureKind::LocalPortAlreadyInUse);
        QVERIFY(portDiag.serverCheckCommand.contains(QStringLiteral("15432")));

        // HTTP + SSH mutual exclusion conflict
        ConnectionProfile conflictProfile = makeBaseDbConnection();
        conflictProfile.ssh.enabled = true;
        conflictProfile.http.enabled = true;
        QString explanation;
        QVERIFY(hasSshAndHttpTunnelConflict(conflictProfile, &explanation));
        QVERIFY(!explanation.isEmpty());

        SshSharedTunnelPool pool;
        QString acquireErr;
        QVERIFY(pool.acquire(conflictProfile, 0, &acquireErr) == nullptr);
        QVERIFY(!acquireErr.isEmpty());

        conflictProfile.http.enabled = false;
        QVERIFY(!hasSshAndHttpTunnelConflict(conflictProfile, &explanation));
        QVERIFY(explanation.isEmpty());
    }

    void zmodemAndCrossServerSftpPlan() {
        const QByteArray zrqChunk = QByteArray("rz\r") + QByteArray::fromHex("2a2a18423030") + QByteArray("00000000000000\r\n");
        const ZmodemDetection zrq = detectZmodemSequence(zrqChunk);
        QCOMPARE(zrq.kind, ZmodemFrameKind::ReceiveInitZrqInit);
        QCOMPARE(zrq.offset, 3);
        QVERIFY(!zrq.description.isEmpty());

        const QByteArray zrChunk = QByteArray::fromHex("2a2a18423031") + QByteArray("0100000023be50\r\n");
        const ZmodemDetection zr = detectZmodemSequence(zrChunk);
        QCOMPARE(zr.kind, ZmodemFrameKind::SendInitZrInit);
        QCOMPARE(zr.offset, 0);

        const QByteArray zfinChunk = QByteArray("done:") + QByteArray::fromHex("2a2a18423038") + QByteArray("00000000022d\r\n");
        const ZmodemDetection zfin = detectZmodemSequence(zfinChunk);
        QCOMPARE(zfin.kind, ZmodemFrameKind::FinishZfin);
        QCOMPARE(zfin.offset, 5);

        const ZmodemDetection none = detectZmodemSequence(QByteArray("normal terminal output"));
        QCOMPARE(none.kind, ZmodemFrameKind::None);
        QCOMPARE(none.offset, -1);

        // Cross-server SFTP plan validation
        SshNetworkProfile src = makeSampleProfile(QStringLiteral("src"), SshProfileScope::Global);
        src.sshHost = QStringLiteral("10.0.1.10");
        src.sshPort = 22;
        src.sshUser = QStringLiteral("backup");

        SshNetworkProfile dst = makeSampleProfile(QStringLiteral("dst"), SshProfileScope::Global);
        dst.sshHost = QStringLiteral("10.0.2.20");
        dst.sshPort = 2222;
        dst.sshUser = QStringLiteral("restore");

        const CrossServerSftpTransferPlan validPlan = buildCrossServerSftpTransferPlan(
            src,
            QStringLiteral("/var/backups/prod.dump"),
            dst,
            QStringLiteral("/data/staging/prod.dump"),
            true);
        QVERIFY2(validPlan.valid, qPrintable(validPlan.error));
        QVERIFY(validPlan.preflightChecks.size() >= 3);
        QVERIFY(!validPlan.transferSummary.isEmpty());
        QVERIFY(validPlan.verifyHashCommand.contains(QStringLiteral("sha256sum")));

        // Reject traversal & empty & shell metacharacter paths
        const CrossServerSftpTransferPlan traversalPlan = buildCrossServerSftpTransferPlan(
            src,
            QStringLiteral("/var/backups/../../etc/shadow"),
            dst,
            QStringLiteral("/data/staging/out.dump"),
            true);
        QVERIFY(!traversalPlan.valid);
        QVERIFY(!traversalPlan.error.isEmpty());

        const CrossServerSftpTransferPlan emptyPathPlan = buildCrossServerSftpTransferPlan(
            src,
            QStringLiteral("   "),
            dst,
            QStringLiteral("/data/staging/out.dump"),
            true);
        QVERIFY(!emptyPathPlan.valid);
        QVERIFY(!emptyPathPlan.error.isEmpty());

        const CrossServerSftpTransferPlan injectionPlan = buildCrossServerSftpTransferPlan(
            src,
            QStringLiteral("/var/backups/dump.sql"),
            dst,
            QStringLiteral("/tmp/a;rm -rf /"),
            true);
        QVERIFY(!injectionPlan.valid);
        QVERIFY(!injectionPlan.error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(SshNetworkProfilesTest)
#include "ssh_network_profiles_test.moc"
