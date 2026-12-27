// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_controller.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/secret_store.hpp"
#include "workspace_session_store.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWidget>

using namespace quesail;

namespace {

ConnectionProfile makeMySqlProfile(const QString &id, const QString &name, const QString &host) {
    ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = DatabaseKind::MySQL;
    p.host = host;
    p.port = 3306;
    p.database = QStringLiteral("app");
    p.user = QStringLiteral("reader");
    p.credentialSource = CredentialSource::Prompt;
    p.savePassword = false;
    return p;
}

void autoAcceptPasswordDialog(QObject *ctx, const QString &password, bool remember, int *shownCount) {
    QTimer::singleShot(0, ctx, [password, remember, shownCount] {
        for (auto *w : QApplication::topLevelWidgets()) {
            if (auto *dlg = qobject_cast<ConnectionPasswordDialog *>(w); dlg && dlg->isVisible()) {
                if (shownCount)
                    ++(*shownCount);
                if (auto *pw = dlg->findChild<QLineEdit *>(QStringLiteral("connectionPasswordInput")))
                    pw->setText(password);
                if (auto *chk = dlg->findChild<QCheckBox *>(QStringLiteral("connectionPasswordRemember")))
                    chk->setChecked(remember);
                dlg->accept();
                return;
            }
        }
    });
}

} // namespace

class PasswordPersistenceTest final : public QObject {
    Q_OBJECT
private slots:
    void dbPasswordSurvivesRestartAndConcurrentMetadataUpdate() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = localStorePath(dir.path());
        ProfileStore store(dbPath);

        ConnectionProfile initial = makeMySqlProfile(
            QStringLiteral("p-db-restart"), QStringLiteral("Prod MySQL"), QStringLiteral("db.internal"));
        store.saveWorkspace({{initial}, {}});

        // First session: prompt and remember DB password.
        {
            QueryService service;
            QWidget owner;
            auto profiles = store.loadWorkspace().connections;
            ConnectionController ctrl(
                service, store, profiles, dbPath,
                {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
                 [](const QString &) { return true; }, nullptr},
                &owner);

            int shown = 0;
            autoAcceptPasswordDialog(&owner, QStringLiteral("s3cr3t-db-pw"), true, &shown);
            QVERIFY(ctrl.promptPassword(profiles[0]));
            QCOMPARE(shown, 1);
            QCOMPARE(profiles[0].password, QStringLiteral("s3cr3t-db-pw"));
            QVERIFY(profiles[0].savePassword);
            QCOMPARE(profiles[0].credentialSource, CredentialSource::LocalEncrypted);
        }

        // Simulate stale async updateServerInfo running against the disk store.
        QVERIFY(store.updateProfileMetadata(initial.id, [](ConnectionProfile &entry) {
            entry.serverVersion = QStringLiteral("8.4.0");
            entry.detectedVersion = DatabaseVersion::MySQL8_4;
            return true;
        }));

        // Simulated restart: brand new ProfileStore + ConnectionController + empty in-memory password.
        {
            ProfileStore freshStore(dbPath);
            auto loaded = freshStore.loadWorkspace().connections;
            QCOMPARE(loaded.size(), 1);
            QVERIFY(loaded[0].savePassword);
            QCOMPARE(loaded[0].credentialSource, CredentialSource::LocalEncrypted);
            QCOMPARE(loaded[0].serverVersion, QStringLiteral("8.4.0"));
            QVERIFY(loaded[0].password.isEmpty());

            QueryService service;
            QWidget owner;
            ConnectionController ctrl(
                service, freshStore, loaded, dbPath,
                {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
                 [](const QString &) { return true; }, nullptr},
                &owner);

            int shown = 0;
            autoAcceptPasswordDialog(&owner, QStringLiteral("should-not-prompt"), false, &shown);
            QVERIFY(ctrl.promptPassword(loaded[0]));
            QCOMPARE(shown, 0);
            QCOMPARE(loaded[0].password, QStringLiteral("s3cr3t-db-pw"));
        }
    }

    void saveProfileCredentialsIsolatedFromUnrelatedBrokenProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = localStorePath(dir.path());
        ProfileStore store(dbPath);

        ConnectionProfile good = makeMySqlProfile(
            QStringLiteral("p-good"), QStringLiteral("Good"), QStringLiteral("good.internal"));
        ConnectionProfile broken = makeMySqlProfile(
            QStringLiteral("p-broken"), QStringLiteral("Broken"), QStringLiteral("broken.internal"));
        store.saveWorkspace({{good, broken}, {}});

        // Corrupt the unrelated profile in-memory to simulate savePassword=true with missing secret.
        QVector<ConnectionProfile> inMem{good, broken};
        inMem[1].savePassword = true;
        inMem[1].credentialSource = CredentialSource::LocalEncrypted;
        inMem[1].password.clear();
        inMem[1].secretsLoaded = false;

        QueryService service;
        QWidget owner;
        ConnectionController ctrl(
            service, store, inMem, dbPath,
            {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
             [](const QString &) { return true; }, nullptr},
            &owner);

        int shown = 0;
        autoAcceptPasswordDialog(&owner, QStringLiteral("good-pw"), true, &shown);
        QVERIFY(ctrl.promptPassword(inMem[0]));
        QCOMPARE(shown, 1);

        // Reload and verify "good" persisted cleanly even though "broken" had missing secrets.
        auto reloaded = store.loadWorkspace().connections;
        QCOMPARE(reloaded.size(), 2);
        QVERIFY(reloaded[0].savePassword);
        reloaded[0].credentialStorePath = dbPath;
        loadConnectionSecrets(reloaded[0]);
        QCOMPARE(reloaded[0].password, QStringLiteral("good-pw"));
    }

    void saveConnectionSecretsPreservesExistingSlotWhenNewSlotIsEmpty() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = localStorePath(dir.path());
        ProfileStore store(dbPath);

        ConnectionProfile p = makeMySqlProfile(
            QStringLiteral("p-merge"), QStringLiteral("Merge"), QStringLiteral("merge.internal"));
        p.ssh.enabled = true;
        p.ssh.host = QStringLiteral("bastion.internal");
        p.ssh.port = 22;
        p.ssh.user = QStringLiteral("ops");
        p.ssh.authentication = SshAuthentication::Password;
        p.credentialSource = CredentialSource::LocalEncrypted;
        p.savePassword = true;
        p.password = QStringLiteral("db-keep-me");
        p.ssh.savePassword = true;
        p.ssh.password = QStringLiteral("ssh-keep-me");
        p.secretsLoaded = true;
        p.credentialStorePath = dbPath;
        store.saveWorkspace({{p}, {}});

        // Now save with db password empty in memory, only updating ssh password.
        ConnectionProfile partial = p;
        partial.password.clear();
        partial.ssh.password = QStringLiteral("ssh-updated");
        partial.secretsLoaded = true;
        partial.credentialStorePath = dbPath;
        QVERIFY(store.saveProfileCredentials(partial));

        ConnectionProfile reloaded = store.loadWorkspace().connections.first();
        reloaded.credentialStorePath = dbPath;
        loadConnectionSecrets(reloaded);
        QCOMPARE(reloaded.password, QStringLiteral("db-keep-me"));
        QCOMPARE(reloaded.ssh.password, QStringLiteral("ssh-updated"));
    }

    void sshPasswordRememberedViaPromptPersistsAcrossRestart() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = localStorePath(dir.path());
        ProfileStore store(dbPath);

        ConnectionProfile ssh = makeMySqlProfile(
            QStringLiteral("p-ssh"), QStringLiteral("Bastion"), QStringLiteral("db.internal"));
        ssh.driver = DatabaseKind::Ssh;
        ssh.ssh.enabled = true;
        ssh.ssh.host = QStringLiteral("bastion.internal");
        ssh.ssh.port = 22;
        ssh.ssh.user = QStringLiteral("ops");
        ssh.ssh.authentication = SshAuthentication::Password;
        store.saveWorkspace({{ssh}, {}});

        // First session: prompt SSH password and check remember.
        {
            QueryService service;
            QWidget owner;
            auto profiles = store.loadWorkspace().connections;
            ConnectionController ctrl(
                service, store, profiles, dbPath,
                {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
                 [](const QString &) { return true; }, nullptr},
                &owner);

            int shown = 0;
            autoAcceptPasswordDialog(&owner, QStringLiteral("ssh-secret-99"), true, &shown);
            QVERIFY(ctrl.promptPassword(profiles[0]));
            QCOMPARE(shown, 1);
            QCOMPARE(profiles[0].ssh.password, QStringLiteral("ssh-secret-99"));
            QVERIFY(profiles[0].ssh.savePassword);
        }

        // Simulated restart: no dialog should pop up and password should be restored.
        {
            ProfileStore freshStore(dbPath);
            auto loaded = freshStore.loadWorkspace().connections;
            QCOMPARE(loaded.size(), 1);
            QVERIFY(loaded[0].ssh.savePassword);
            QVERIFY(loaded[0].ssh.password.isEmpty());

            QueryService service;
            QWidget owner;
            ConnectionController ctrl(
                service, freshStore, loaded, dbPath,
                {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
                 [](const QString &) { return true; }, nullptr},
                &owner);

            int shown = 0;
            autoAcceptPasswordDialog(&owner, QStringLiteral("wrong"), false, &shown);
            QVERIFY(ctrl.promptPassword(loaded[0]));
            QCOMPARE(shown, 0);
            QCOMPARE(loaded[0].ssh.password, QStringLiteral("ssh-secret-99"));
        }
    }

    void failedSecretLoadDoesNotPoisonSecretsLoadedFlag() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = localStorePath(dir.path());
        ProfileStore store(dbPath);

        ConnectionProfile p = makeMySqlProfile(
            QStringLiteral("p-missing"), QStringLiteral("Missing"), QStringLiteral("missing.internal"));
        p.savePassword = true;
        p.credentialSource = CredentialSource::LocalEncrypted;
        p.credentialStorePath = dbPath;
        p.secretsLoaded = false;

        // Write profile directly without a corresponding secret row.
        LocalStore db(dbPath);
        db.transaction([&] {
            db.putDocument("connections",
                           QJsonDocument(QJsonObject{
                               {"version", 3},
                               {"connections", QJsonArray{connectionProfileJson(p)}},
                               {"groups", QJsonArray{}},
                           }).toJson());
        });

        QVector<ConnectionProfile> loaded = store.loadWorkspace().connections;
        QCOMPARE(loaded.size(), 1);
        QVERIFY(!loaded[0].secretsLoaded);

        QueryService service;
        QWidget owner;
        ConnectionController ctrl(
            service, store, loaded, dbPath,
            {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
             [](const QString &) { return true; }, nullptr},
            &owner);

        // prepareSilentCredentials fails cleanly and MUST leave secretsLoaded == false.
        QVERIFY(!ctrl.prepareSilentCredentials(loaded[0]));
        QVERIFY(!loaded[0].secretsLoaded);

        // Now simulate secret being restored externally, and verify retry succeeds.
        p.password = QStringLiteral("restored-pw");
        p.secretsLoaded = true;
        QVERIFY(store.saveProfileCredentials(p));
        QVERIFY(ctrl.prepareSilentCredentials(loaded[0]));
        QCOMPARE(loaded[0].password, QStringLiteral("restored-pw"));
        QVERIFY(loaded[0].secretsLoaded);
    }
};

QTEST_MAIN(PasswordPersistenceTest)
#include "password_persistence_test.moc"
