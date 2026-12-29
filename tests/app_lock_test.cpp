// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "app_lock_controller.hpp"
#include "app_lock_overlay.hpp"
#include "application_settings.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/app_lock.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenuBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

QByteArray legacySha256Hex(const QByteArray &salt, const QString &passcode) {
    QByteArray cur = salt + QByteArrayLiteral(":") + passcode.toUtf8();
    for (int i = 0; i < 10000; ++i) {
        cur = QCryptographicHash::hash(cur + QByteArrayLiteral(":") + passcode.toUtf8(),
                                       QCryptographicHash::Sha256);
    }
    return cur.toHex();
}

} // namespace

class AppLockTest final : public QObject {
    Q_OBJECT

private slots:
    void pbkdf2AndLegacyPasscodeVerification() {
        AppLockPolicyConfig base;
        base.enabled = true;
        base.idleMinutes = 10;
        const AppLockPolicyConfig cfg = configureMasterPasscode(QStringLiteral("S3cr3t!Pass"), base);
        QVERIFY(cfg.enabled);
        QVERIFY(cfg.passcodeHashHex.startsWith(QStringLiteral("pbkdf2_sha256:600000:")));
        QCOMPARE(cfg.passcodeSaltHex.size(), 64);
        QVERIFY(verifyMasterPasscode(cfg, QStringLiteral("S3cr3t!Pass")));
        QVERIFY(!verifyMasterPasscode(cfg, QStringLiteral("WrongPass")));
        QVERIFY(!verifyMasterPasscode(cfg, QString()));

        // Legacy 10,000-round SHA-256 hash remains verifiable for seamless upgrade.
        AppLockPolicyConfig legacy;
        legacy.enabled = true;
        const QByteArray salt = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        legacy.passcodeSaltHex = QString::fromLatin1(salt.toHex());
        legacy.passcodeHashHex = QString::fromLatin1(legacySha256Hex(salt, QStringLiteral("OldPass123")));
        QVERIFY(verifyMasterPasscode(legacy, QStringLiteral("OldPass123")));
        QVERIFY(!verifyMasterPasscode(legacy, QStringLiteral("OldPass124")));

        // Disabled or blank password clears salt and hash.
        AppLockPolicyConfig off = configureMasterPasscode(QStringLiteral("   "), base);
        QVERIFY(!off.enabled);
        QVERIFY(off.passcodeSaltHex.isEmpty());
        QVERIFY(off.passcodeHashHex.isEmpty());
    }

    void exponentialBackoffThrottle() {
        AppLockThrottle throttle;
        const qint64 t0 = 1000000;
        for (int i = 0; i < 4; ++i)
            QCOMPARE(throttle.recordFailure(t0), 0);
        QCOMPARE(throttle.failureCount(), 4);
        QCOMPARE(throttle.remainingWaitSeconds(t0), 0);

        QCOMPARE(throttle.recordFailure(t0), 5);
        QCOMPARE(throttle.remainingWaitSeconds(t0), 5);
        QCOMPARE(throttle.recordFailure(t0 + 6000), 15);
        QCOMPARE(throttle.recordFailure(t0 + 22000), 30);
        QCOMPARE(throttle.recordFailure(t0 + 53000), 60);
        QCOMPARE(throttle.recordFailure(t0 + 120000), 60);

        throttle.recordSuccess();
        QCOMPARE(throttle.failureCount(), 0);
        QCOMPARE(throttle.remainingWaitSeconds(t0 + 120000), 0);
    }

    void crossProcessMcpLockAndStaleRecovery() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString wsDir = QDir(dir.path()).filePath(QStringLiteral("ws"));
        QDir().mkpath(wsDir);
        const QString workspace = localStorePath(wsDir);

        ConnectionProfile p;
        p.id = QStringLiteral("lock-test-conn");
        p.name = QStringLiteral("Lock Test Conn");
        p.driver = DatabaseKind::SQLite;
        p.database = dir.filePath(QStringLiteral("dummy.sqlite"));
        p.credentialSource = CredentialSource::Passwordless;
        ProfileStore(workspace).save({p});

        QJsonObject policy;
        setAgentPermission(policy, p, AgentPermission::ReadOnly);
        saveAgentPolicy(workspace, policy);

        // Unlocked initially -> tool succeeds.
        QVERIFY(runAgentTool(workspace, QStringLiteral("quesail_connections"), {}));

        // Locked with current live PID and pauseMcp=true -> APP_LOCKED.
        WorkspaceAppLockState lockedState;
        lockedState.locked = true;
        lockedState.pauseMcp = true;
        lockedState.lockOnColdStart = false;
        lockedState.ownerPid = QCoreApplication::applicationPid();
        lockedState.reason = QStringLiteral("manual");
        writeWorkspaceAppLockState(workspace, lockedState);
        QVERIFY(isWorkspaceAppLockedForAgent(workspace));
        QCOMPARE(runAgentTool(workspace, QStringLiteral("quesail_connections"), {}).code,
                 QStringLiteral("APP_LOCKED"));

        // pauseMcp=false allows MCP access even while locked.
        lockedState.pauseMcp = false;
        writeWorkspaceAppLockState(workspace, lockedState);
        QVERIFY(!isWorkspaceAppLockedForAgent(workspace));

        // Dead PID with lockOnColdStart=false -> stale lock auto-recovers.
        lockedState.pauseMcp = true;
        lockedState.lockOnColdStart = false;
        lockedState.ownerPid = 99999999; // non-existent PID
        if (!isWorkspaceProcessAlive(lockedState.ownerPid)) {
            writeWorkspaceAppLockState(workspace, lockedState);
            QVERIFY(!isWorkspaceAppLockedForAgent(workspace));
            // Dead PID with lockOnColdStart=true -> remains locked.
            lockedState.lockOnColdStart = true;
            writeWorkspaceAppLockState(workspace, lockedState);
            QVERIFY(isWorkspaceAppLockedForAgent(workspace));
        }

        // Clearing lock restores normal access.
        clearWorkspaceAppLockState(workspace);
        QVERIFY(!isWorkspaceAppLockedForAgent(workspace));
        QVERIFY(runAgentTool(workspace, QStringLiteral("quesail_connections"), {}));
    }

    void settingsExportOmitsPasscodeSecrets() {
        ApplicationSettings s;
        AppLockPolicyConfig base;
        base.enabled = true;
        const auto cfg = configureMasterPasscode(QStringLiteral("ExportTest!1"), base);
        applyAppLockPolicyConfig(s, cfg);
        const QByteArray exported = exportSanitizedSettingsBundle(s);
        const QJsonObject obj = QJsonDocument::fromJson(exported).object();
        QVERIFY(!obj.contains(QStringLiteral("appLockSaltHex")));
        QVERIFY(!obj.contains(QStringLiteral("appLockHashHex")));
        QVERIFY(obj.value(QStringLiteral("appLockEnabled")).toBool());
        QVERIFY(obj.contains(QStringLiteral("appLockPauseMcp")));
        QVERIFY(obj.contains(QStringLiteral("appLockBiometricEnabled")));
    }

    void desktopOverlayHidesWorkspaceAndWindows() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString wsDir = QDir(dir.path()).filePath(QStringLiteral("ws"));
        QDir().mkpath(wsDir);
        const QString workspace = localStorePath(wsDir);

        QMainWindow mainWin;
        mainWin.setWindowTitle(QStringLiteral("Quesail — prod-db"));
        auto *workspaceView = new QWidget(&mainWin);
        workspaceView->setObjectName(QStringLiteral("mockWorkspaceView"));
        mainWin.setCentralWidget(workspaceView);
        mainWin.menuBar()->addMenu(QStringLiteral("File"));
        mainWin.show();

        QWidget auxWindow;
        auxWindow.setWindowTitle(QStringLiteral("Aux Tool"));
        auxWindow.show();

        AppLockPolicyConfig base;
        base.enabled = true;
        base.pauseMcp = true;
        base.biometricEnabled = false;
        const AppLockPolicyConfig cfg = configureMasterPasscode(QStringLiteral("UnlockMe9"), base);

        quesail::ui::AppLockController controller(&mainWin, workspace, cfg);
        controller.setTitleRestoreCallback([&mainWin] {
            mainWin.setWindowTitle(QStringLiteral("Quesail — prod-db"));
        });

        controller.lock(QStringLiteral("manual"), QStringLiteral("Test lock"));
        QVERIFY(controller.isLocked());
        QVERIFY(!workspaceView->isVisible());
        QVERIFY(controller.overlay()->isVisible());
        QVERIFY(!mainWin.menuBar()->isEnabled());
        QVERIFY(!auxWindow.isVisible());
        QVERIFY(mainWin.windowTitle().contains(QStringLiteral("已锁定")));
        QVERIFY(isWorkspaceAppLockedForAgent(workspace));

        // Wrong password keeps workspace locked.
        controller.overlay()->passwordInput()->setText(QStringLiteral("wrong"));
        controller.overlay()->unlockButton()->click();
        QVERIFY(controller.isLocked());
        QVERIFY(!workspaceView->isVisible());

        // Correct password unlocks and restores everything.
        controller.overlay()->passwordInput()->setText(QStringLiteral("UnlockMe9"));
        controller.overlay()->unlockButton()->click();
        QVERIFY(!controller.isLocked());
        QVERIFY(workspaceView->isVisible());
        QVERIFY(mainWin.menuBar()->isEnabled());
        QVERIFY(auxWindow.isVisible());
        QCOMPARE(mainWin.windowTitle(), QStringLiteral("Quesail — prod-db"));
        QVERIFY(!isWorkspaceAppLockedForAgent(workspace));

        auxWindow.close();
        mainWin.close();
    }
};

QTEST_MAIN(AppLockTest)
#include "app_lock_test.moc"
