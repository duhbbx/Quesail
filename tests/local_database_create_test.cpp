// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_dialog.hpp"
#include "firebird_embedded_installer.hpp"
#include "local_database_create_panel.hpp"
#include "namespace_dialog.hpp"
#include "new_local_database_dialog.hpp"
#include "sqlcipher_installer.hpp"
#include "sqlite_connection_panel.hpp"
#include "theme_style.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sqlite_ops.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <stdexcept>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTemporaryDir>
#include <QTest>

using namespace quesail;
using namespace quesail::ui;

namespace {
QueryResult execSql(Database& db, const QString& sql) {
    return db.execute(sql, {100, 1024 * 1024, 65536}, cancellation());
}
} // namespace

class LocalDatabaseCreateTest final : public QObject {
    Q_OBJECT

private slots:
    void pathNormalizationAndSuggestedName() {
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::SQLite));
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::DuckDb));
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::H2, true));
        QVERIFY(!supportsLocalDatabaseCreation(DatabaseKind::H2, false));
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::H2Legacy));
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::Access));
        QVERIFY(!supportsLocalDatabaseCreation(DatabaseKind::MySQL));

        const QString sq = normalizeLocalDatabasePath(DatabaseKind::SQLite, QStringLiteral("/tmp/demo"));
        QVERIFY(sq.endsWith(QStringLiteral("/demo.db")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::SQLite, sq), QStringLiteral("demo"));

        const QString sq2 = normalizeLocalDatabasePath(DatabaseKind::SQLite, QStringLiteral("/tmp/orders.sqlite3"));
        QVERIFY(sq2.endsWith(QStringLiteral("/orders.sqlite3")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::SQLite, sq2), QStringLiteral("orders"));

        const QString dk = normalizeLocalDatabasePath(DatabaseKind::DuckDb, QStringLiteral("/tmp/analytics"));
        QVERIFY(dk.endsWith(QStringLiteral("/analytics.duckdb")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::DuckDb, dk), QStringLiteral("analytics"));

        const QString h2a = normalizeLocalDatabasePath(DatabaseKind::H2, QStringLiteral("/tmp/app"));
        QVERIFY(h2a.endsWith(QStringLiteral("/app.mv.db")));
        const QString h2b = normalizeLocalDatabasePath(DatabaseKind::H2, QStringLiteral("/tmp/app.mv.db.mv.db"));
        QVERIFY(h2b.endsWith(QStringLiteral("/app.mv.db")));
        QVERIFY(!h2b.endsWith(QStringLiteral(".mv.db.mv.db")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::H2, h2b), QStringLiteral("app"));
        const QString h2c = normalizeLocalDatabasePath(DatabaseKind::H2, QStringLiteral("/tmp/app.mv"));
        QVERIFY(h2c.endsWith(QStringLiteral("/app.mv.db")));

        LocalDatabaseCreateOptions badH2;
        badH2.driver = DatabaseKind::H2;
        badH2.targetPath = QStringLiteral("/tmp/bad;name.mv.db");
        QVERIFY(!preflightLocalDatabaseCreate(badH2).ok);
        badH2.targetPath = QStringLiteral("/tmp/bad\\name.mv.db");
        QVERIFY(!preflightLocalDatabaseCreate(badH2).ok);
    }

    void preflightChecksNeverCreateFiles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        LocalDatabaseCreateOptions missingDir;
        missingDir.driver = DatabaseKind::SQLite;
        missingDir.targetPath = dir.filePath(QStringLiteral("no_such_dir/test.db"));
        QVERIFY(!preflightLocalDatabaseCreate(missingDir).ok);

        LocalDatabaseCreateOptions badPage;
        badPage.driver = DatabaseKind::SQLite;
        badPage.targetPath = dir.filePath(QStringLiteral("bad_page.db"));
        badPage.sqlitePageSize = 3000;
        QVERIFY(!preflightLocalDatabaseCreate(badPage).ok);
        QVERIFY(!QFileInfo::exists(badPage.targetPath));

        const QString validPath = dir.filePath(QStringLiteral("preflight_only.db"));
        LocalDatabaseCreateOptions okOpts;
        okOpts.driver = DatabaseKind::SQLite;
        okOpts.targetPath = validPath;
        const auto check = preflightLocalDatabaseCreate(okOpts);
        QVERIFY2(check.ok, qPrintable(check.message));
        QVERIFY(!QFileInfo::exists(validPath));

        QFile existing(validPath);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.write("placeholder");
        existing.close();
        QVERIFY(!preflightLocalDatabaseCreate(okOpts).ok);
        okOpts.overwriteExisting = true;
        QVERIFY(preflightLocalDatabaseCreate(okOpts).ok);
    }

    void createSqliteEmptyDatabaseAndConnect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        for (const auto mode : {SqliteJournalMode::Delete, SqliteJournalMode::Wal}) {
            LocalDatabaseCreateOptions opts;
            opts.driver = DatabaseKind::SQLite;
            opts.targetPath = dir.filePath(mode == SqliteJournalMode::Wal
                                               ? QStringLiteral("new_wal")
                                               : QStringLiteral("new_delete"));
            opts.sqliteJournalMode = mode;
            opts.sqlitePageSize = 8192;
            opts.sqliteForeignKeys = true;

            const auto res = createLocalDatabase(opts);
            QVERIFY2(res.ok, qPrintable(res.message));
            const QFileInfo info(res.normalizedPath);
            QVERIFY(info.isFile() && info.size() >= 100);

            // Re-running without overwrite must fail.
            QVERIFY(!createLocalDatabase(opts).ok);

            // Connect through normal profile path and verify read/write.
            ConnectionProfile profile;
            profile.driver = DatabaseKind::SQLite;
            profile.database = res.normalizedPath;
            auto db = connectDatabase(profile);
            QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE t_check (id INTEGER PRIMARY KEY, label TEXT);")).error.isEmpty());
            QVERIFY(execSql(*db, QStringLiteral("INSERT INTO t_check (id, label) VALUES (1, 'ok');")).error.isEmpty());
            const auto q = execSql(*db, QStringLiteral("SELECT label FROM t_check WHERE id = 1;"));
            QVERIFY2(q.error.isEmpty(), qPrintable(q.error));
            QCOMPARE(q.rows.size(), 1);
            QCOMPARE(q.rows.first().first().toString(), QStringLiteral("ok"));
            db.reset();

            // Overwrite creates a fresh empty database.
            opts.overwriteExisting = true;
            const auto replaced = createLocalDatabase(opts);
            QVERIFY2(replaced.ok, qPrintable(replaced.message));
            auto db2 = connectDatabase(profile);
            QVERIFY(db2->tables().isEmpty());
        }
    }

    void createDuckDbEmptyDatabaseAndConnect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalDatabaseCreateOptions opts;
        opts.driver = DatabaseKind::DuckDb;
        opts.targetPath = dir.filePath(QStringLiteral("analytics_empty"));

        bool ready = false;
        for (const auto& d : driverRegistry()) {
            if (d.id == DatabaseKind::DuckDb) {
                ready = d.ready;
                break;
            }
        }
        if (!ready) {
            const auto check = preflightLocalDatabaseCreate(opts);
            QVERIFY(!check.ok);
            QVERIFY(check.message.contains(QStringLiteral("DuckDB")));
            return;
        }
        const auto res = createLocalDatabase(opts);
        QVERIFY2(res.ok, qPrintable(res.message));
        QVERIFY(QFileInfo(res.normalizedPath).isFile());
        QVERIFY(QFileInfo(res.normalizedPath).size() > 0);

        ConnectionProfile profile;
        profile.driver = DatabaseKind::DuckDb;
        profile.database = res.normalizedPath;
        profile.tls = false;
        auto db = connectDatabase(profile);
        QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE metrics (id INTEGER, val DOUBLE);")).error.isEmpty());
        QVERIFY(execSql(*db, QStringLiteral("INSERT INTO metrics VALUES (1, 3.5);")).error.isEmpty());
        const auto q = execSql(*db, QStringLiteral("SELECT val FROM metrics WHERE id = 1;"));
        QVERIFY2(q.error.isEmpty(), qPrintable(q.error));
        QCOMPARE(q.rows.size(), 1);
        QCOMPARE(q.rows.first().first().toDouble(), 3.5);
    }

    void createH2LocalDatabasePreflightAndOptionalConnect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalDatabaseCreateOptions opts;
        opts.driver = DatabaseKind::H2;
        opts.targetPath = dir.filePath(QStringLiteral("local_h2"));
        opts.user = QStringLiteral("sa");
        opts.h2CompatibilityMode = QStringLiteral("MySQL");

        const QString jar = jdbcJarPath(DatabaseKind::H2, {});
        if (!jdbcBridgeSupported() || jar.isEmpty() || !QFileInfo(jar).isFile()) {
            const auto check = preflightLocalDatabaseCreate(opts);
            QVERIFY(!check.ok);
            return;
        }
        const auto res = createLocalDatabase(opts);
        QVERIFY2(res.ok, qPrintable(res.message));
        QVERIFY(QFileInfo(res.normalizedPath).isFile());

        ConnectionProfile profile;
        profile.driver = DatabaseKind::H2;
        profile.h2File = true;
        profile.database = res.normalizedPath;
        profile.user = QStringLiteral("sa");
        auto db = connectDatabase(profile);
        QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE demo (id INT PRIMARY KEY, name VARCHAR(40))")).error.isEmpty());
        QVERIFY(execSql(*db, QStringLiteral("INSERT INTO demo VALUES (1, 'h2ok')")).error.isEmpty());
        const auto q = execSql(*db, QStringLiteral("SELECT name FROM demo WHERE id = 1"));
        QVERIFY2(q.error.isEmpty(), qPrintable(q.error));
        QCOMPARE(q.rows.size(), 1);
        QCOMPARE(q.rows.first().first().toString(), QStringLiteral("h2ok"));
    }

    void connectionDialogCreateEmptySqliteEndToEnd() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;

        // Create mode for SQLite
        ConnectionProfile initial;
        initial.driver = DatabaseKind::SQLite;
        ConnectionDialog dlg(initial, false, {}, service);
        ui::applyTheme(&dlg);
        dlg.show();
        QApplication::processEvents();

        auto* panel = dlg.findChild<LocalDatabaseCreatePanel*>(QStringLiteral("localDatabaseCreatePanel"));
        QVERIFY(panel && panel->isVisible());
        auto* createRadio = dlg.findChild<QRadioButton*>(QStringLiteral("localDbCreateNew"));
        auto* browseBtn = dlg.findChild<QPushButton*>(QStringLiteral("browseDatabase"));
        auto* saveBtn = dlg.findChild<QPushButton*>(QStringLiteral("saveConnection"));
        auto* testBtn = dlg.findChild<QPushButton*>(QStringLiteral("testConnection"));
        auto* readOnlyChk = dlg.findChild<QCheckBox*>(QStringLiteral("connectionReadOnly"));
        auto* dbEdit = dlg.findChild<QLineEdit*>(QStringLiteral("databasePath"));
        auto* nameEdit = dlg.findChild<QLineEdit*>(QStringLiteral("connectionName"));
        QVERIFY(createRadio && browseBtn && saveBtn && testBtn && dbEdit && nameEdit);

        createRadio->setChecked(true);
        QApplication::processEvents();
        QCOMPARE(browseBtn->text(), QStringLiteral("选择位置"));
        QCOMPARE(saveBtn->text(), QStringLiteral("创建并保存"));
        if (readOnlyChk) {
            QVERIFY(!readOnlyChk->isEnabled());
            QVERIFY(!readOnlyChk->isChecked());
        }

        const QString targetRaw = dir.filePath(QStringLiteral("dialog_empty"));
        dbEdit->setText(targetRaw);
        nameEdit->setText(QStringLiteral("DialogSQLite"));
        QApplication::processEvents();

        // Preflight test must NOT write to disk.
        testBtn->click();
        QApplication::processEvents();
        const QString expectedNormalized = normalizeLocalDatabasePath(DatabaseKind::SQLite, targetRaw);
        QVERIFY(!QFileInfo::exists(expectedNormalized));

        // Verify all 4 themes refresh cleanly.
        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            QApplication::processEvents();
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));

        // Save creates empty DB asynchronously and accepts dialog.
        bool accepted = false;
        connect(&dlg, &QDialog::accepted, &dlg, [&] { accepted = true; });
        saveBtn->click();
        QElapsedTimer timer;
        timer.start();
        while (!accepted && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QTest::qWait(15);
        }
        QVERIFY(accepted);
        QVERIFY(QFileInfo(expectedNormalized).isFile());
        const auto savedProfile = dlg.profile();
        QCOMPARE(savedProfile.database, expectedNormalized);
        auto db = connectDatabase(savedProfile);
        QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE ping (id INTEGER PRIMARY KEY);")).error.isEmpty());

        // Editing mode must hide the create panel.
        ConnectionProfile editProf = savedProfile;
        ConnectionDialog editDlg(editProf, true, {}, service);
        editDlg.show();
        QApplication::processEvents();
        auto* editPanel = editDlg.findChild<LocalDatabaseCreatePanel*>(QStringLiteral("localDatabaseCreatePanel"));
        QVERIFY(editPanel && !editPanel->isVisible());

        // Access now supports local database creation in ConnectionDialog.
        ConnectionProfile accessProf;
        accessProf.driver = DatabaseKind::Access;
        ConnectionDialog accessDlg(accessProf, false, {}, service);
        accessDlg.show();
        QApplication::processEvents();
        auto* accessPanel = accessDlg.findChild<LocalDatabaseCreatePanel*>(QStringLiteral("localDatabaseCreatePanel"));
        QVERIFY(accessPanel && accessPanel->isVisible());

        // MySQL must hide the create panel.
        ConnectionProfile mysqlProf;
        mysqlProf.driver = DatabaseKind::MySQL;
        ConnectionDialog mysqlDlg(mysqlProf, false, {}, service);
        mysqlDlg.show();
        QApplication::processEvents();
        auto* mysqlPanel = mysqlDlg.findChild<LocalDatabaseCreatePanel*>(QStringLiteral("localDatabaseCreatePanel"));
        QVERIFY(mysqlPanel && !mysqlPanel->isVisible());
    }

    void accessPathNormalizationPreflightProfileAndOptionalLive() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::Access));

        const QString defAccdb = normalizeLocalDatabasePath(DatabaseKind::Access, dir.filePath(QStringLiteral("office")));
        QVERIFY(defAccdb.endsWith(QStringLiteral("/office.accdb")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::Access, defAccdb), QStringLiteral("office"));

        LocalDatabaseCreateOptions mdbOpt;
        mdbOpt.driver = DatabaseKind::Access;
        mdbOpt.accessFormatVersion = QStringLiteral("V2003");
        mdbOpt.targetPath = dir.filePath(QStringLiteral("legacy"));
        const QString mdbNorm = normalizeLocalDatabasePathForOptions(mdbOpt);
        QVERIFY(mdbNorm.endsWith(QStringLiteral("/legacy.mdb")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::Access, mdbNorm), QStringLiteral("legacy"));

        // Reject invalid version, mismatched extensions, and illegal JDBC path delimiters.
        LocalDatabaseCreateOptions badVer = mdbOpt;
        badVer.accessFormatVersion = QStringLiteral("V9999");
        QVERIFY(!preflightLocalDatabaseCreate(badVer).ok);

        LocalDatabaseCreateOptions mismatch1;
        mismatch1.driver = DatabaseKind::Access;
        mismatch1.accessFormatVersion = QStringLiteral("V2010");
        mismatch1.targetPath = dir.filePath(QStringLiteral("wrong.mdb"));
        QVERIFY(!preflightLocalDatabaseCreate(mismatch1).ok);

        LocalDatabaseCreateOptions mismatch2;
        mismatch2.driver = DatabaseKind::Access;
        mismatch2.accessFormatVersion = QStringLiteral("V2003");
        mismatch2.targetPath = dir.filePath(QStringLiteral("wrong.accdb"));
        QVERIFY(!preflightLocalDatabaseCreate(mismatch2).ok);

        LocalDatabaseCreateOptions badDelim;
        badDelim.driver = DatabaseKind::Access;
        badDelim.targetPath = dir.filePath(QStringLiteral("a;b.accdb"));
        QVERIFY(!preflightLocalDatabaseCreate(badDelim).ok);
        badDelim.targetPath = QStringLiteral("//server/share/db.accdb");
        QVERIFY(!preflightLocalDatabaseCreate(badDelim).ok);

        LocalDatabaseCreateOptions okOpts;
        okOpts.driver = DatabaseKind::Access;
        okOpts.accessFormatVersion = QStringLiteral("V2010");
        okOpts.targetPath = dir.filePath(QStringLiteral("sales"));
        LocalDatabaseCreateResult fakeRes;
        fakeRes.ok = true;
        fakeRes.normalizedPath = normalizeLocalDatabasePathForOptions(okOpts);
        const auto prof = buildCreatedLocalConnectionProfile(okOpts, fakeRes, {}, QStringLiteral("grp_acc"));
        QCOMPARE(prof.driver, DatabaseKind::Access);
        QCOMPARE(prof.name, QStringLiteral("sales"));
        QCOMPARE(prof.groupId, QStringLiteral("grp_acc"));
        QCOMPARE(prof.readOnly, false);
        QCOMPARE(prof.credentialSource, CredentialSource::Passwordless);

        const QString jar = jdbcJarPath(DatabaseKind::Access, {});
        if (!jdbcBridgeSupported() || jar.isEmpty() || !QFileInfo(jar).isFile()) {
            QVERIFY(!preflightLocalDatabaseCreate(okOpts).ok);
            return;
        }
        const auto created = createLocalDatabase(okOpts);
        QVERIFY2(created.ok, qPrintable(created.message));
        QVERIFY(QFileInfo(created.normalizedPath).isFile());
        auto db = connectDatabase(buildCreatedLocalConnectionProfile(okOpts, created, QStringLiteral("AccessLive")));
        QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE demo (id INT PRIMARY KEY, name VARCHAR(40))")).error.isEmpty());
        QVERIFY(execSql(*db, QStringLiteral("INSERT INTO demo VALUES (1, 'accok')")).error.isEmpty());
        const auto q = execSql(*db, QStringLiteral("SELECT name FROM demo WHERE id = 1"));
        QVERIFY2(q.error.isEmpty(), qPrintable(q.error));
        QCOMPARE(q.rows.size(), 1);
        QCOMPARE(q.rows.first().first().toString(), QStringLiteral("accok"));
    }

    void h2LegacyPathNormalizationPreflightProfileAndOptionalLive() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::H2Legacy));

        const QString norm = normalizeLocalDatabasePath(DatabaseKind::H2Legacy, dir.filePath(QStringLiteral("old_app")));
        QVERIFY(norm.endsWith(QStringLiteral("/old_app.mv.db")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::H2Legacy, norm), QStringLiteral("old_app"));

        LocalDatabaseCreateOptions badMode;
        badMode.driver = DatabaseKind::H2Legacy;
        badMode.targetPath = norm;
        badMode.h2CompatibilityMode = QStringLiteral("INVALID_MODE");
        QVERIFY(!preflightLocalDatabaseCreate(badMode).ok);

        LocalDatabaseCreateOptions badDelim;
        badDelim.driver = DatabaseKind::H2Legacy;
        badDelim.targetPath = dir.filePath(QStringLiteral("bad;name.mv.db"));
        QVERIFY(!preflightLocalDatabaseCreate(badDelim).ok);

        LocalDatabaseCreateOptions opts;
        opts.driver = DatabaseKind::H2Legacy;
        opts.targetPath = norm;
        opts.h2CompatibilityMode = QStringLiteral("LEGACY");
        opts.user = QStringLiteral("sa");

        const QString base = norm.left(norm.size() - 6);
        LocalDatabaseCreateResult fakeRes;
        fakeRes.ok = true;
        fakeRes.normalizedPath = norm;
        fakeRes.driverClass = QStringLiteral("org.h2.Driver");
        fakeRes.connectionUrl = QStringLiteral("jdbc:h2:file:") + base + QStringLiteral(";MODE=LEGACY;IFEXISTS=TRUE;AUTO_SERVER=TRUE");
        const auto prof = buildCreatedLocalConnectionProfile(opts, fakeRes, {}, QStringLiteral("grp_h2l"));
        QCOMPARE(prof.driver, DatabaseKind::H2Legacy);
        QCOMPARE(prof.name, QStringLiteral("old_app"));
        QCOMPARE(prof.jdbcDriverClass, QStringLiteral("org.h2.Driver"));
        QVERIFY(prof.jdbcConnectionUrl.contains(QStringLiteral("jdbc:h2:file:")));
        QVERIFY(prof.jdbcConnectionUrl.contains(QStringLiteral(";MODE=LEGACY;IFEXISTS=TRUE;AUTO_SERVER=TRUE")));
        validateManualJdbc(prof);
        const auto versions = compilerServerVersions(prof);
        QVERIFY(versions.queryEngine.has_value());
        QCOMPARE(versions.queryEngine->extension, sql::compiler::SqlExtension::H2LegacyMode);

        const QString jar = jdbcJarPath(DatabaseKind::H2Legacy, {});
        if (!jdbcBridgeSupported() || jar.isEmpty() || !QFileInfo(jar).isFile()) {
            QVERIFY(!preflightLocalDatabaseCreate(opts).ok);
            return;
        }
        const auto created = createLocalDatabase(opts);
        QVERIFY2(created.ok, qPrintable(created.message));
        QVERIFY(QFileInfo(created.normalizedPath).isFile());
        auto db = connectDatabase(buildCreatedLocalConnectionProfile(opts, created, QStringLiteral("H2LegacyLive")));
        QVERIFY(execSql(*db, QStringLiteral("SELECT 1")).error.isEmpty());
    }

    void sqlCipherPreflightProfileAndOptionalLive() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        LocalDatabaseCreateOptions opts;
        opts.driver = DatabaseKind::SQLite;
        opts.sqliteEncrypt = true;
        opts.targetPath = dir.filePath(QStringLiteral("secret_db"));

        // Empty password must fail.
        QVERIFY(!preflightLocalDatabaseCreate(opts).ok);

        opts.password = QStringLiteral("test-passphrase-123");
        opts.sqlCipherCompatibility = 2;
        QVERIFY(!preflightLocalDatabaseCreate(opts).ok);

        opts.sqlCipherCompatibility = 4;
        opts.sqlCipherKdfIter = 10;
        QVERIFY(!preflightLocalDatabaseCreate(opts).ok);

        opts.sqlCipherKdfIter = 0;
        opts.sqlCipherPageSize = 3000;
        QVERIFY(!preflightLocalDatabaseCreate(opts).ok);

        opts.sqlCipherPageSize = 4096;
        opts.sqlCipherLibraryPath = dir.filePath(QStringLiteral("nonexistent_sqlcipher.dylib"));
        QVERIFY(!preflightLocalDatabaseCreate(opts).ok);

        // Built profile must never retain plaintext password.
        LocalDatabaseCreateResult fakeRes;
        fakeRes.ok = true;
        fakeRes.normalizedPath = normalizeLocalDatabasePath(DatabaseKind::SQLite, opts.targetPath);
        const auto prof = buildCreatedLocalConnectionProfile(opts, fakeRes, QStringLiteral("SecretDb"), QStringLiteral("g1"));
        QVERIFY(prof.sqlite.sqlCipherEnabled);
        QCOMPARE(prof.sqlite.sqlCipherCompatibility, 4);
        QCOMPARE(prof.sqlite.sqlCipherPageSize, 4096);
        QCOMPARE(prof.sqlite.sqlCipherLibraryPath, opts.sqlCipherLibraryPath);
        QCOMPARE(prof.credentialSource, CredentialSource::Prompt);
        QVERIFY(!prof.savePassword);
        QVERIFY(prof.password.isEmpty());

        opts.sqlCipherLibraryPath.clear();
        opts.sqliteJournalMode = SqliteJournalMode::Delete;
        const QString libPath = sqliteCipherProbeLibrary();
        if (libPath.isEmpty()) {
            QVERIFY(!preflightLocalDatabaseCreate(opts).ok);
            return;
        }
        const auto created = createLocalDatabase(opts);
        QVERIFY2(created.ok, qPrintable(created.message));
        QFile f(created.normalizedPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray header = f.read(16);
        f.close();
        static const QByteArray kPlainMagic("SQLite format 3\0", 16);
        QVERIFY(header != kPlainMagic);

        // Wrong key fails; right key succeeds.
        ConnectionProfile wrong = buildCreatedLocalConnectionProfile(opts, created, QStringLiteral("Wrong"), {});
        wrong.password = QStringLiteral("wrong-key");
#if QT_VERSION >= QT_VERSION_CHECK(6, 3, 0)
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(wrong));
#else
        QVERIFY_EXCEPTION_THROWN(connectDatabase(wrong), std::runtime_error);
#endif

        ConnectionProfile right = buildCreatedLocalConnectionProfile(opts, created, QStringLiteral("Right"), {});
        right.password = opts.password;
        auto db = connectDatabase(right);
        QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE vault (id INTEGER PRIMARY KEY, val TEXT);")).error.isEmpty());
        QVERIFY(execSql(*db, QStringLiteral("INSERT INTO vault VALUES (1, 'enc');")).error.isEmpty());
        const auto q = execSql(*db, QStringLiteral("SELECT val FROM vault WHERE id = 1;"));
        QVERIFY2(q.error.isEmpty(), qPrintable(q.error));
        QCOMPARE(q.rows.first().first().toString(), QStringLiteral("enc"));
    }

    void hsqlDbAndDerbyPathNormalizationPreflightAndProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::HsqlDb));
        QVERIFY(supportsLocalDatabaseCreation(DatabaseKind::Derby));

        const QString hsqlNorm = normalizeLocalDatabasePath(DatabaseKind::HsqlDb, dir.filePath(QStringLiteral("my_hsql/")));
        QVERIFY(hsqlNorm.endsWith(QStringLiteral("/my_hsql")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::HsqlDb, hsqlNorm), QStringLiteral("my_hsql"));

        const QString derbyNorm = normalizeLocalDatabasePath(DatabaseKind::Derby, dir.filePath(QStringLiteral("my_derby/")));
        QVERIFY(derbyNorm.endsWith(QStringLiteral("/my_derby")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::Derby, derbyNorm), QStringLiteral("my_derby"));

        LocalDatabaseCreateOptions badOpt;
        badOpt.driver = DatabaseKind::HsqlDb;
        badOpt.targetPath = dir.filePath(QStringLiteral("bad;name"));
        QVERIFY(!preflightLocalDatabaseCreate(badOpt).ok);

        LocalDatabaseCreateOptions hsqlOpts;
        hsqlOpts.driver = DatabaseKind::HsqlDb;
        hsqlOpts.targetPath = hsqlNorm;
        hsqlOpts.user = QStringLiteral("SA");
        LocalDatabaseCreateResult hsqlRes;
        hsqlRes.ok = true;
        hsqlRes.normalizedPath = hsqlNorm;
        hsqlRes.driverClass = QStringLiteral("org.hsqldb.jdbc.JDBCDriver");
        hsqlRes.connectionUrl = QStringLiteral("jdbc:hsqldb:file:") + QDir(hsqlNorm).filePath(QStringLiteral("my_hsql")) + QStringLiteral(";ifexists=true");
        const auto hsqlProf = buildCreatedLocalConnectionProfile(hsqlOpts, hsqlRes, {}, QStringLiteral("grp1"));
        QCOMPARE(hsqlProf.name, QStringLiteral("my_hsql"));
        QCOMPARE(hsqlProf.groupId, QStringLiteral("grp1"));
        QCOMPARE(hsqlProf.jdbcDriverClass, QStringLiteral("org.hsqldb.jdbc.JDBCDriver"));
        QVERIFY(hsqlProf.jdbcConnectionUrl.contains(QStringLiteral(";ifexists=true")));
        QCOMPARE(hsqlProf.credentialSource, CredentialSource::Passwordless);

        const QString hsqlJar = jdbcJarPath(DatabaseKind::HsqlDb, {});
        if (!jdbcBridgeSupported() || hsqlJar.isEmpty() || !QFileInfo(hsqlJar).isFile()) {
            QVERIFY(!preflightLocalDatabaseCreate(hsqlOpts).ok);
        } else {
            const auto created = createLocalDatabase(hsqlOpts);
            QVERIFY2(created.ok, qPrintable(created.message));
            auto db = connectDatabase(buildCreatedLocalConnectionProfile(hsqlOpts, created, QStringLiteral("HSQL Test")));
            QVERIFY(execSql(*db, QStringLiteral("SELECT 1 FROM INFORMATION_SCHEMA.SYSTEM_USERS")).error.isEmpty());
        }

        LocalDatabaseCreateOptions derbyOpts;
        derbyOpts.driver = DatabaseKind::Derby;
        derbyOpts.targetPath = derbyNorm;
        const QString derbyJar = jdbcJarPath(DatabaseKind::Derby, {});
        if (!jdbcBridgeSupported() || derbyJar.isEmpty() || !QFileInfo(derbyJar).isFile()) {
            QVERIFY(!preflightLocalDatabaseCreate(derbyOpts).ok);
        } else {
            const auto created = createLocalDatabase(derbyOpts);
            QVERIFY2(created.ok, qPrintable(created.message));
            auto db = connectDatabase(buildCreatedLocalConnectionProfile(derbyOpts, created, QStringLiteral("Derby Test")));
            QVERIFY(execSql(*db, QStringLiteral("VALUES 1")).error.isEmpty());
        }
    }

    void duckDbInitialFileImportSqlAndEndToEnd() {
        QSet<QString> used;
        const QString t1 = sanitizeImportTableName(QStringLiteral("/tmp/2026-sales report.csv"), used);
        QCOMPARE(t1, QStringLiteral("t_2026_sales_report"));
        used.insert(t1.toLower());
        const QString t2 = sanitizeImportTableName(QStringLiteral("/tmp/2026-sales report.parquet"), used);
        QCOMPARE(t2, QStringLiteral("t_2026_sales_report_2"));

        const QString csvSql = buildDuckDbFileImportSql(QStringLiteral("/tmp/o'reilly.csv"), QStringLiteral("orders"));
        QVERIFY(csvSql.contains(QStringLiteral("read_csv_auto")));
        QVERIFY(csvSql.contains(QStringLiteral("o''reilly.csv")));
        QVERIFY(buildDuckDbFileImportSql(QStringLiteral("/tmp/a.parquet"), QStringLiteral("p")).contains(QStringLiteral("read_parquet")));
        QVERIFY(buildDuckDbFileImportSql(QStringLiteral("/tmp/a.jsonl"), QStringLiteral("j")).contains(QStringLiteral("read_json_auto")));
        QVERIFY(buildDuckDbFileImportSql(QStringLiteral("/tmp/a.exe"), QStringLiteral("bad")).isEmpty());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString csvPath = dir.filePath(QStringLiteral("items.csv"));
        QFile csv(csvPath);
        QVERIFY(csv.open(QIODevice::WriteOnly));
        csv.write("id,name\n1,alpha\n2,beta\n");
        csv.close();

        LocalDatabaseCreateOptions opts;
        opts.driver = DatabaseKind::DuckDb;
        opts.targetPath = dir.filePath(QStringLiteral("imported_db"));
        opts.duckDbImportFiles = {csvPath};

        bool ready = false;
        for (const auto& d : driverRegistry()) {
            if (d.id == DatabaseKind::DuckDb) { ready = d.ready; break; }
        }
        if (!ready) {
            QVERIFY(!preflightLocalDatabaseCreate(opts).ok);
            return;
        }
        const auto check = preflightLocalDatabaseCreate(opts);
        QVERIFY2(check.ok, qPrintable(check.message));

        LocalDatabaseCreateOptions badFile = opts;
        badFile.duckDbImportFiles = {dir.filePath(QStringLiteral("missing.csv"))};
        QVERIFY(!preflightLocalDatabaseCreate(badFile).ok);

        const auto res = createLocalDatabase(opts);
        QVERIFY2(res.ok, qPrintable(res.message));
        QCOMPARE(res.importedTables, (QStringList{QStringLiteral("items")}));
        const auto prof = buildCreatedLocalConnectionProfile(opts, res, QStringLiteral("ImportedDuck"));
        auto db = connectDatabase(prof);
        const auto q = execSql(*db, QStringLiteral("SELECT COUNT(*) FROM \"items\";"));
        QVERIFY2(q.error.isEmpty(), qPrintable(q.error));
        QCOMPARE(q.rows.first().first().toInt(), 2);
    }

    void newLocalDatabaseDialogEndToEnd() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        NewLocalDatabaseDialog dlg({{QStringLiteral("g1"), QStringLiteral("本地组")}}, QStringLiteral("g1"));
        ui::applyTheme(&dlg);
        dlg.show();
        QApplication::processEvents();

        auto* preview = dlg.findChild<QLabel*>(QStringLiteral("localDbPathPreview"));
        auto* dbName = dlg.findChild<QLineEdit*>(QStringLiteral("localDbNameInput"));
        auto* dirEdit = dlg.findChild<QLineEdit*>(QStringLiteral("localDbDirInput"));
        auto* dirBrowseBtn = dlg.findChild<QPushButton*>(QStringLiteral("localDbDirBrowseBtn"));
        auto* connName = dlg.findChild<QLineEdit*>(QStringLiteral("localDbConnNameInput"));
        auto* preflightBtn = dlg.findChild<QPushButton*>(QStringLiteral("localDbPreflightBtn"));
        auto* createBtn = dlg.findChild<QPushButton*>(QStringLiteral("localDbCreateSubmitBtn"));
        QVERIFY(preview && dbName && dirEdit && dirBrowseBtn && connName && preflightBtn && createBtn);

        const QRect dirEditRect(dirEdit->mapTo(&dlg, QPoint(0, 0)), dirEdit->size());
        const QRect dirBrowseRect(dirBrowseBtn->mapTo(&dlg, QPoint(0, 0)), dirBrowseBtn->size());
        QVERIFY2(qAbs(dirEditRect.top() - dirBrowseRect.top()) <= 1,
                 qPrintable(QStringLiteral("top mismatch: edit=%1 browse=%2").arg(dirEditRect.top()).arg(dirBrowseRect.top())));
        QVERIFY2(qAbs(dirEditRect.bottom() - dirBrowseRect.bottom()) <= 1,
                 qPrintable(QStringLiteral("bottom mismatch: edit=%1 browse=%2").arg(dirEditRect.bottom()).arg(dirBrowseRect.bottom())));

        dirEdit->setText(dir.path());
        dbName->setText(QStringLiteral("quick_demo"));
        QApplication::processEvents();
        QVERIFY(preview->text().endsWith(QStringLiteral("quick_demo.db")));

        // Verify engine cards are tall enough, row 1 sits below row 0, and driver status row never overlaps.
        auto* engineCard = dlg.findChild<QFrame*>(QStringLiteral("localDbEngineCard"));
        auto* driverRow = dlg.findChild<QWidget*>(QStringLiteral("localDbDriverRow"));
        auto* openDriversBtn = dlg.findChild<QPushButton*>(QStringLiteral("localDbOpenDriversBtn"));
        QVERIFY(engineCard && driverRow && openDriversBtn);

        const QStringList cardNames = {
            QStringLiteral("localEngine_sqlite"),
            QStringLiteral("localEngine_sqlcipher"),
            QStringLiteral("localEngine_duckdb"),
            QStringLiteral("localEngine_h2"),
            QStringLiteral("localEngine_h2_legacy"),
            QStringLiteral("localEngine_hsqldb"),
            QStringLiteral("localEngine_derby"),
            QStringLiteral("localEngine_firebird"),
            QStringLiteral("localEngine_access"),
        };
        for (const QString& cardName : cardNames) {
            auto* card = dlg.findChild<QPushButton*>(cardName);
            QVERIFY2(card, qPrintable(cardName));
            QVERIFY2(card->height() >= 54,
                     qPrintable(QStringLiteral("%1 height=%2").arg(cardName).arg(card->height())));
            QVERIFY2(card->width() >= 140,
                     qPrintable(QStringLiteral("%1 width=%2").arg(cardName).arg(card->width())));
        }
        auto* sqliteCard = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_sqlite"));
        auto* h2Card = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_h2"));
        auto* derbyCard = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_derby"));
        QVERIFY(sqliteCard && h2Card && derbyCard);
        const int row0Bottom = sqliteCard->mapTo(&dlg, QPoint(0, sqliteCard->height())).y();
        const int row1Top = h2Card->mapTo(&dlg, QPoint(0, 0)).y();
        const int row1Bottom = h2Card->mapTo(&dlg, QPoint(0, h2Card->height())).y();
        const int row2Top = derbyCard->mapTo(&dlg, QPoint(0, 0)).y();
        QVERIFY2(row1Top - row0Bottom >= 8, qPrintable(QStringLiteral("rowGap01=%1").arg(row1Top - row0Bottom)));
        QVERIFY2(row2Top - row1Bottom >= 8, qPrintable(QStringLiteral("rowGap12=%1").arg(row2Top - row1Bottom)));

        // Cycle through all 9 engine cards and verify path preview updates and driver row never overlaps row 2.
        const QList<QPair<QString, QString>> expectations = {
            {QStringLiteral("localEngine_sqlcipher"), QStringLiteral("quick_demo.db")},
            {QStringLiteral("localEngine_duckdb"), QStringLiteral(".duckdb")},
            {QStringLiteral("localEngine_h2"), QStringLiteral(".mv.db")},
            {QStringLiteral("localEngine_h2_legacy"), QStringLiteral(".mv.db")},
            {QStringLiteral("localEngine_hsqldb"), QStringLiteral("/quick_demo")},
            {QStringLiteral("localEngine_derby"), QStringLiteral("/quick_demo")},
            {QStringLiteral("localEngine_firebird"), QStringLiteral(".fdb")},
            {QStringLiteral("localEngine_access"), QStringLiteral(".accdb")},
            {QStringLiteral("localEngine_sqlite"), QStringLiteral("quick_demo.db")},
        };
        for (const auto& pair : expectations) {
            auto* btn = dlg.findChild<QPushButton*>(pair.first);
            QVERIFY2(btn, qPrintable(pair.first));
            btn->click();
            QApplication::processEvents();
            QVERIFY2(preview->text().endsWith(pair.second), qPrintable(preview->text()));
            const int row2Bottom = derbyCard->mapTo(&dlg, QPoint(0, derbyCard->height())).y();
            const int driverTop = driverRow->mapTo(&dlg, QPoint(0, 0)).y();
            const int driverBottom = driverRow->mapTo(&dlg, QPoint(0, driverRow->height())).y();
            const int engineBottom = engineCard->mapTo(&dlg, QPoint(0, engineCard->height())).y();
            QVERIFY2(driverTop >= row2Bottom + 4,
                     qPrintable(QStringLiteral("%1 driverTop=%2 row2Bottom=%3")
                                    .arg(pair.first).arg(driverTop).arg(row2Bottom)));
            QVERIFY2(driverBottom <= engineBottom,
                     qPrintable(QStringLiteral("%1 driverBottom=%2 engineBottom=%3")
                                    .arg(pair.first).arg(driverBottom).arg(engineBottom)));
        }

        // Verify H2 2.1 Legacy defaults compatibility mode to LEGACY.
        if (auto* h2LegBtn = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_h2_legacy"))) {
            h2LegBtn->click();
            QApplication::processEvents();
            auto* h2LegMode = dlg.findChild<QComboBox*>(QStringLiteral("localDbH2LegacyCompatMode"));
            QVERIFY(h2LegMode);
            QCOMPARE(h2LegMode->currentData().toString(), QStringLiteral("LEGACY"));
        }

        // Verify Access format switch toggles preview between .accdb and .mdb.
        if (auto* accBtn = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_access"))) {
            accBtn->click();
            QApplication::processEvents();
            auto* accFmt = dlg.findChild<QComboBox*>(QStringLiteral("localDbAccessFormat"));
            QVERIFY(accFmt);
            const int mdbIdx = accFmt->findData(QStringLiteral("V2003"));
            QVERIFY(mdbIdx >= 0);
            accFmt->setCurrentIndex(mdbIdx);
            QApplication::processEvents();
            QVERIFY2(preview->text().endsWith(QStringLiteral(".mdb")), qPrintable(preview->text()));
            const int accdbIdx = accFmt->findData(QStringLiteral("V2010"));
            accFmt->setCurrentIndex(accdbIdx);
            QApplication::processEvents();
            QVERIFY2(preview->text().endsWith(QStringLiteral(".accdb")), qPrintable(preview->text()));
        }

        // Verify SQLCipher password mismatch rejects without creating a file.
        if (auto* scBtn = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_sqlcipher"))) {
            scBtn->click();
            QApplication::processEvents();
            auto* scPwd = dlg.findChild<QLineEdit*>(QStringLiteral("localDbSqlCipherPassword"));
            auto* scConfirm = dlg.findChild<QLineEdit*>(QStringLiteral("localDbSqlCipherConfirmPassword"));
            auto* resLbl = dlg.findChild<QLabel*>(QStringLiteral("localDbResultLabel"));
            QVERIFY(scPwd && scConfirm && resLbl);
            scPwd->setText(QStringLiteral("abc123"));
            scConfirm->setText(QStringLiteral("xyz789"));
            createBtn->click();
            QApplication::processEvents();
            QVERIFY(resLbl->isVisible());
            QVERIFY(resLbl->text().contains(QStringLiteral("不一致")));
            QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("quick_demo.db"))));
        }

        // Also explicitly verify zero overlap when the "打开驱动管理" button is visible.
        if (auto* duckBtn = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_duckdb"))) {
            duckBtn->click();
            openDriversBtn->setVisible(true);
            QApplication::processEvents();
            const int row2Bottom = derbyCard->mapTo(&dlg, QPoint(0, derbyCard->height())).y();
            const int driverTop = driverRow->mapTo(&dlg, QPoint(0, 0)).y();
            const int driverBottom = driverRow->mapTo(&dlg, QPoint(0, driverRow->height())).y();
            const int btnBottom = openDriversBtn->mapTo(&dlg, QPoint(0, openDriversBtn->height())).y();
            const int engineBottom = engineCard->mapTo(&dlg, QPoint(0, engineCard->height())).y();
            QVERIFY2(driverTop >= row2Bottom + 4,
                     qPrintable(QStringLiteral("duck+btn driverTop=%1 row2Bottom=%2").arg(driverTop).arg(row2Bottom)));
            QVERIFY2(driverBottom <= engineBottom && btnBottom <= engineBottom,
                     qPrintable(QStringLiteral("duck+btn driverBottom=%1 btnBottom=%2 engineBottom=%3")
                                    .arg(driverBottom).arg(btnBottom).arg(engineBottom)));
            if (auto* sqBtn = dlg.findChild<QPushButton*>(QStringLiteral("localEngine_sqlite"))) {
                sqBtn->click();
                QApplication::processEvents();
            }
        }

        // Preflight must not write to disk.
        preflightBtn->click();
        QApplication::processEvents();
        const QString expectedDb = dir.filePath(QStringLiteral("quick_demo.db"));
        QVERIFY(!QFileInfo::exists(expectedDb));

        // Verify all 4 built-in themes.
        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            QApplication::processEvents();
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));

        connName->setText(QStringLiteral("QuickLocal"));
        bool accepted = false;
        connect(&dlg, &QDialog::accepted, &dlg, [&] { accepted = true; });
        createBtn->click();
        QElapsedTimer timer;
        timer.start();
        while (!accepted && timer.elapsed() < 5000) {
            QApplication::processEvents();
            QTest::qWait(15);
        }
        QVERIFY(accepted);
        QVERIFY(QFileInfo(expectedDb).isFile());
        const auto prof = dlg.createdProfile();
        QCOMPARE(prof.name, QStringLiteral("QuickLocal"));
        QCOMPARE(prof.groupId, QStringLiteral("g1"));
        QCOMPARE(prof.database, expectedDb);
        auto db = connectDatabase(prof);
        QVERIFY(execSql(*db, QStringLiteral("CREATE TABLE hello (id INTEGER PRIMARY KEY);")).error.isEmpty());
    }

    void inputAndButtonRowsAlignVerticallyUnderChromeStyle() {
        const QString prevStyleName = QApplication::style() ? QApplication::style()->objectName() : QString();
        auto* chromeStyle = new ui::ChromeStyle;
        QApplication::setStyle(chromeStyle);
        const auto restore = qScopeGuard([prevStyleName] {
            ui::setCurrentThemeId(QStringLiteral("light"));
            if (!prevStyleName.isEmpty()) {
                if (auto* s = QStyleFactory::create(prevStyleName))
                    QApplication::setStyle(s);
            }
        });

        QStyleOption opt;
        opt.rect = QRect(0, 0, 100, 30);
        QCOMPARE(chromeStyle->subElementRect(QStyle::SE_PushButtonLayoutItem, &opt, nullptr), opt.rect);
        QCOMPARE(chromeStyle->subElementRect(QStyle::SE_ComboBoxLayoutItem, &opt, nullptr), opt.rect);
        QCOMPARE(chromeStyle->subElementRect(QStyle::SE_CheckBoxLayoutItem, &opt, nullptr), opt.rect);
        QCOMPARE(chromeStyle->subElementRect(QStyle::SE_RadioButtonLayoutItem, &opt, nullptr), opt.rect);

        auto mappedRect = [](QWidget* w, QWidget* root) {
            return QRect(w->mapTo(root, QPoint(0, 0)), w->size());
        };

        // 1. NamespaceDialog SQLite database file + browse row.
        QueryService service;
        ConnectionProfile sqliteProfile;
        sqliteProfile.name = QStringLiteral("LocalTest");
        sqliteProfile.driver = DatabaseKind::SQLite;
        NamespaceDialog nsDlg(sqliteProfile, NamespaceKind::Database, service);
        ui::applyTheme(&nsDlg);
        nsDlg.show();
        QApplication::processEvents();
        auto* nsFile = nsDlg.findChild<QLineEdit*>(QStringLiteral("namespaceFile"));
        auto* nsBrowse = nsDlg.findChild<QPushButton*>(QStringLiteral("namespaceBrowse"));
        QVERIFY(nsFile && nsBrowse);
        const QRect nsFileRect = mappedRect(nsFile, &nsDlg);
        const QRect nsBrowseRect = mappedRect(nsBrowse, &nsDlg);
        QCOMPARE(nsFileRect.top(), nsBrowseRect.top());
        QCOMPARE(nsFileRect.bottom(), nsBrowseRect.bottom());
        nsDlg.close();

        // 2. NewLocalDatabaseDialog directory + browse row.
        NewLocalDatabaseDialog localDlg({}, QString{});
        ui::applyTheme(&localDlg);
        localDlg.show();
        QApplication::processEvents();
        auto* dirEdit = localDlg.findChild<QLineEdit*>(QStringLiteral("localDbDirInput"));
        auto* dirBrowse = localDlg.findChild<QPushButton*>(QStringLiteral("localDbDirBrowseBtn"));
        QVERIFY(dirEdit && dirBrowse);
        const QRect dirEditRect = mappedRect(dirEdit, &localDlg);
        const QRect dirBrowseRect = mappedRect(dirBrowse, &localDlg);
        QVERIFY2(qAbs(dirEditRect.top() - dirBrowseRect.top()) <= 1,
                 qPrintable(QStringLiteral("top mismatch: edit=%1 browse=%2").arg(dirEditRect.top()).arg(dirBrowseRect.top())));
        QVERIFY2(qAbs(dirEditRect.bottom() - dirBrowseRect.bottom()) <= 1,
                 qPrintable(QStringLiteral("bottom mismatch: edit=%1 browse=%2").arg(dirEditRect.bottom()).arg(dirBrowseRect.bottom())));
        localDlg.close();

        // 3. Generic QFormLayout + QHBoxLayout row with plain Qt controls.
        QDialog rowDlg;
        ui::applyTheme(&rowDlg);
        auto* form = new QFormLayout(&rowDlg);
        auto* row = new QWidget(&rowDlg);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        auto* edit = new QLineEdit(QStringLiteral("test.db"), row);
        auto* btnIcon = new QPushButton(QStringLiteral("选择"), row);
        QPixmap pm(16, 16);
        pm.fill(Qt::blue);
        btnIcon->setIcon(QIcon(pm));
        btnIcon->setIconSize(QSize(16, 16));
        auto* btnText = new QPushButton(QStringLiteral("选择"), row);
        auto* combo = new QComboBox(row);
        combo->addItem(QStringLiteral("option"));
        auto* spin = new QSpinBox(row);
        h->addWidget(edit, 1);
        h->addWidget(btnIcon);
        h->addWidget(btnText);
        h->addWidget(combo);
        h->addWidget(spin);
        form->addRow(QStringLiteral("数据库文件"), row);
        rowDlg.resize(620, 120);
        rowDlg.show();
        QApplication::processEvents();

        const QRect editRect = mappedRect(edit, &rowDlg);
        for (QWidget* w : QList<QWidget*>{btnIcon, btnText, combo}) {
            const QRect r = mappedRect(w, &rowDlg);
            QVERIFY2(qAbs(r.top() - editRect.top()) <= 1, qPrintable(QStringLiteral("top mismatch: w=%1 edit=%2").arg(r.top()).arg(editRect.top())));
            QVERIFY2(qAbs(r.bottom() - editRect.bottom()) <= 1, qPrintable(QStringLiteral("bottom mismatch: w=%1 edit=%2").arg(r.bottom()).arg(editRect.bottom())));
        }
        if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
            const QRect spinRect = mappedRect(spin, &rowDlg);
            QCOMPARE(spinRect.top(), editRect.top());
            QCOMPARE(spinRect.bottom(), editRect.bottom());
        }
        rowDlg.close();

        // 4. ConnectionDialog external credentials row (label + icon button + status label).
        ConnectionProfile pgProfile;
        pgProfile.driver = DatabaseKind::PostgreSQL;
        pgProfile.name = QStringLiteral("PgTest");
        pgProfile.host = QStringLiteral("127.0.0.1");
        pgProfile.port = 5432;
        pgProfile.database = QStringLiteral("postgres");
        ConnectionDialog connDlg(pgProfile, false, {}, service);
        ui::applyTheme(&connDlg);
        connDlg.show();
        QApplication::processEvents();
        auto* cloudBtn = connDlg.findChild<QPushButton*>(QStringLiteral("configureCloudSecret"));
        QVERIFY(cloudBtn);
        QVERIFY(cloudBtn->isVisible());
        auto* cloudRow = cloudBtn->parentWidget();
        QVERIFY(cloudRow);
        auto* statusLabel = cloudRow->findChild<QLabel*>(QStringLiteral("connectionHint"));
        QVERIFY(statusLabel);
        QWidget* fieldLabel = nullptr;
        for (auto* f : connDlg.findChildren<QFormLayout*>()) {
            if (QWidget* lbl = f->labelForField(cloudRow)) {
                fieldLabel = lbl;
                break;
            }
        }
        QVERIFY(fieldLabel);
        const QRect cloudBtnRect = mappedRect(cloudBtn, &connDlg);
        const QRect statusRect = mappedRect(statusLabel, &connDlg);
        const QRect fieldLabelRect = mappedRect(fieldLabel, &connDlg);
        QCOMPARE(cloudBtnRect.center().y(), statusRect.center().y());
        QCOMPARE(cloudBtnRect.center().y(), fieldLabelRect.center().y());
        connDlg.close();
    }

    void firebirdEmbeddedDpbValidationProbeAndProfile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString rawPath = dir.filePath(QStringLiteral("embedded_demo"));
        const QString norm = normalizeLocalDatabasePath(DatabaseKind::Firebird, rawPath);
        QVERIFY(norm.endsWith(QStringLiteral("embedded_demo.fdb")));
        QCOMPARE(suggestedConnectionNameForLocalPath(DatabaseKind::Firebird, norm), QStringLiteral("embedded_demo"));

        const QByteArray dpb = buildFirebirdEmbeddedDpb(QString{}, QStringLiteral("UTF8"), 8192, true);
        QVERIFY(dpb.size() > 16);
        QCOMPARE(static_cast<unsigned char>(dpb.at(0)), 1u);
        QVERIFY(dpb.contains("SYSDBA"));
        QVERIFY(dpb.contains("UTF8"));
        QVERIFY(dpb.contains("Providers = Engine13\nWireCrypt = Disabled\n"));
        QVERIFY(dpb.contains(QByteArray::fromHex("040400200000")));
        QVERIFY(dpb.contains(QByteArray::fromHex("3f0103")));
        QVERIFY(dpb.contains(QByteArray::fromHex("360100")));

        const QString fakeRoot = dir.filePath(QStringLiteral("fb_fake"));
        QDir().mkpath(fakeRoot + QStringLiteral("/lib"));
#if defined(Q_OS_MACOS)
        const QString libPath = fakeRoot + QStringLiteral("/lib/libfbclient.dylib");
        const QString pluginPath = fakeRoot + QStringLiteral("/plugins/libEngine13.dylib");
#elif defined(Q_OS_WIN)
        const QString libPath = fakeRoot + QStringLiteral("/fbclient.dll");
        const QString pluginPath = fakeRoot + QStringLiteral("/plugins/engine13.dll");
#else
        const QString libPath = fakeRoot + QStringLiteral("/lib/libfbclient.so");
        const QString pluginPath = fakeRoot + QStringLiteral("/plugins/libEngine13.so");
#endif
        {
            QFile f(libPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("stub");
        }
        const auto partial = probeFirebirdEmbeddedRuntime(fakeRoot);
        QVERIFY(!partial.available);
        QVERIFY(!partial.libraryPath.isEmpty());
        QVERIFY(!partial.hasEnginePlugin);
        QVERIFY(partial.detail.contains(QStringLiteral("Engine13")));

        QDir().mkpath(fakeRoot + QStringLiteral("/plugins"));
        {
            QFile f(pluginPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("stub");
        }
        const auto ready = probeFirebirdEmbeddedRuntime(fakeRoot);
        QVERIFY(ready.available);
        QVERIFY(ready.hasEnginePlugin);
        QCOMPARE(probeFirebirdEmbeddedRuntime(libPath).available, true);

        const QString existingFdb = dir.filePath(QStringLiteral("sample.fdb"));
        {
            QFile f(existingFdb);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("fdb");
        }
        ConnectionProfile emb;
        emb.driver = DatabaseKind::Firebird;
        emb.firebirdEmbedded = true;
        emb.tls = false;
        emb.database = existingFdb;
        QVERIFY(validateFirebirdConnectionOptions(emb).isEmpty());

        emb.ssh.enabled = true;
        QVERIFY(!validateFirebirdConnectionOptions(emb).isEmpty());
        emb.ssh.enabled = false;
        emb.tls = true;
        QVERIFY(!validateFirebirdConnectionOptions(emb).isEmpty());
        emb.tls = false;
        emb.database = dir.filePath(QStringLiteral("missing.fdb"));
        QVERIFY(!validateFirebirdConnectionOptions(emb).isEmpty());

        LocalDatabaseCreateOptions opts;
        opts.driver = DatabaseKind::Firebird;
        opts.targetPath = norm;
        opts.firebirdEmbeddedRoot = fakeRoot;
        LocalDatabaseCreateResult res;
        res.ok = true;
        res.normalizedPath = norm;
        const auto created = buildCreatedLocalConnectionProfile(opts, res, QStringLiteral("MyFbLocal"), QStringLiteral("g1"));
        QCOMPARE(created.driver, DatabaseKind::Firebird);
        QVERIFY(created.firebirdEmbedded);
        QCOMPARE(created.firebirdEmbeddedRoot, fakeRoot);
        QCOMPARE(created.user, QStringLiteral("SYSDBA"));
        QCOMPARE(created.credentialSource, CredentialSource::Passwordless);
        QVERIFY(created.host.isEmpty());
        QCOMPARE(created.port, 0);

        QueryService service;
        ConnectionProfile fbInit;
        fbInit.driver = DatabaseKind::Firebird;
        fbInit.host = QStringLiteral("127.0.0.1");
        fbInit.port = 3050;
        ConnectionDialog dlg(fbInit, false, {}, service);
        dlg.show();
        QApplication::processEvents();
        auto* modeCombo = dlg.findChild<QComboBox*>(QStringLiteral("h2ConnectionMode"));
        auto* panel = dlg.findChild<LocalDatabaseCreatePanel*>(QStringLiteral("localDatabaseCreatePanel"));
        QVERIFY(modeCombo && panel);
        QVERIFY(modeCombo->isVisible());
        QVERIFY(!panel->isVisible());
        modeCombo->setCurrentIndex(1);
        QApplication::processEvents();
        QVERIFY(panel->isVisible());
        QVERIFY(dlg.profile().firebirdEmbedded);
        dlg.close();
    }

    void firebirdEmbeddedManagedDownloadAndInstallerHelpers() {
        const auto dl = driverDownload(DriverPackage::FirebirdEmbedded);
        QCOMPARE(driverPackageKey(DriverPackage::FirebirdEmbedded), QStringLiteral("firebird-embedded"));
        QCOMPARE(packageComponentKind(DriverPackage::FirebirdEmbedded), DriverComponentKind::NativeSharedLibrary);
        QVERIFY(driverPackageDirectory(DriverPackage::FirebirdEmbedded).endsWith(QStringLiteral("/5.0.4")));
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN) || defined(Q_OS_LINUX)
        const QString plat = packagePlatform();
        if (!plat.isEmpty()) {
            QVERIFY(!dl.asset.isEmpty());
            QVERIFY(dl.url.toString().startsWith(QStringLiteral("https://github.com/FirebirdSQL/firebird/releases/download/v5.0.4/")));
            QCOMPARE(dl.sha256.size(), 32);
            QVERIFY(dl.archive);
        }
#endif

        // Mirror URL rewriting preserves official GitHub URL when OfficialGitHub is selected.
        const QUrl official(QStringLiteral("https://github.com/FirebirdSQL/firebird/releases/download/v5.0.4/Firebird-5.0.4.1812-0-macos-arm64.pkg"));
        DriverMirrorSettings off;
        off.source = DriverDownloadSource::OfficialGitHub;
        QCOMPARE(resolveFirebirdDownloadUrl(official, off), official);
        DriverMirrorSettings custom;
        custom.source = DriverDownloadSource::CustomMirror;
        custom.releaseMirrorPrefix = QStringLiteral("https://mirror.example.com");
        QCOMPARE(resolveFirebirdDownloadUrl(official, custom).toString(),
                 QStringLiteral("https://mirror.example.com/https://github.com/FirebirdSQL/firebird/releases/download/v5.0.4/Firebird-5.0.4.1812-0-macos-arm64.pkg"));
        custom.releaseMirrorPrefix = QStringLiteral("https://mirror.example.com/github.com");
        QCOMPARE(resolveFirebirdDownloadUrl(official, custom).toString(),
                 QStringLiteral("https://mirror.example.com/github.com/FirebirdSQL/firebird/releases/download/v5.0.4/Firebird-5.0.4.1812-0-macos-arm64.pkg"));

        // Payload runtime root discovery for macOS .pkg layout.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString pkgRes = dir.filePath(QStringLiteral("Firebird.pkg/Payload/Versions/A/Resources"));
        QDir().mkpath(pkgRes + QStringLiteral("/lib"));
        QDir().mkpath(pkgRes + QStringLiteral("/plugins"));
#if defined(Q_OS_MACOS)
        const QString libFile = pkgRes + QStringLiteral("/lib/libfbclient.dylib");
        const QString engFile = pkgRes + QStringLiteral("/plugins/libEngine13.dylib");
#elif defined(Q_OS_WIN)
        const QString libFile = pkgRes + QStringLiteral("/fbclient.dll");
        const QString engFile = pkgRes + QStringLiteral("/plugins/engine13.dll");
#else
        const QString libFile = pkgRes + QStringLiteral("/lib/libfbclient.so");
        const QString engFile = pkgRes + QStringLiteral("/plugins/libEngine13.so");
#endif
        {
            QFile f(libFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("stub");
        }
        {
            QFile f(engFile); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("stub");
        }
        QCOMPARE(findFirebirdRuntimeRootInPayload(dir.path()), QFileInfo(pkgRes).absoluteFilePath());

        // NewLocalDatabaseDialog exposes one-click download button when Firebird runtime is missing.
        const QByteArray prevEnv = qgetenv("QUESAIL_DRIVERS_DIR");
        qputenv("QUESAIL_DRIVERS_DIR", dir.filePath(QStringLiteral("empty-components")).toUtf8());
        const auto envGuard = qScopeGuard([&] {
            if (prevEnv.isEmpty()) qunsetenv("QUESAIL_DRIVERS_DIR");
            else qputenv("QUESAIL_DRIVERS_DIR", prevEnv);
        });
        NewLocalDatabaseDialog createDlg({}, {});
        createDlg.show();
        QApplication::processEvents();
        auto* dlBtn = createDlg.findChild<QPushButton*>(QStringLiteral("localDbDownloadFirebirdBtn"));
        QVERIFY(dlBtn != nullptr);
        QVERIFY(!dlBtn->isVisible());
        for (auto* btn : createDlg.findChildren<QPushButton*>()) {
            if (btn->property("engineKind").toInt() == int(DatabaseKind::Firebird)) {
                btn->click();
                break;
            }
        }
        QApplication::processEvents();
        if (!probeFirebirdEmbeddedRuntime().available && !dl.asset.isEmpty())
            QVERIFY(dlBtn->isVisible());
        createDlg.close();

        // Opt-in live verification: install a real Firebird archive, create a temp .fdb, and query it.
        const QString livePkg = qEnvironmentVariable("QUESAIL_TEST_LIVE_FIREBIRD_PKG").trimmed();
        if (!livePkg.isEmpty()) {
            qunsetenv("QUESAIL_DRIVERS_DIR");
            const QString targetDir = driverPackageDirectory(DriverPackage::FirebirdEmbedded);
            QString installErr;
            const bool installed = installFirebirdEmbeddedFromArchive(
                livePkg, dl.asset, dl.sha256, targetDir, nullptr, {}, &installErr);
            QVERIFY2(installed, qPrintable(installErr));
            const auto liveProbe = probeFirebirdEmbeddedRuntime();
            QVERIFY2(liveProbe.available, qPrintable(liveProbe.detail));

            LocalDatabaseCreateOptions fbOpts;
            fbOpts.driver = DatabaseKind::Firebird;
            fbOpts.targetPath = dir.filePath(QStringLiteral("live_verify.fdb"));
            fbOpts.user = QStringLiteral("SYSDBA");
            fbOpts.firebirdCharset = QStringLiteral("UTF8");
            fbOpts.firebirdPageSize = 8192;
            const auto fbCreated = createLocalDatabase(fbOpts);
            QVERIFY2(fbCreated.ok, qPrintable(fbCreated.message));

            const auto liveProf = buildCreatedLocalConnectionProfile(fbOpts, fbCreated, QStringLiteral("LiveFb"), {});
            auto db = connectDatabase(liveProf);
            const auto cRes = db->execute(QStringLiteral("CREATE TABLE t_verify (id INT PRIMARY KEY)"), {}, cancellation());
            QVERIFY2(cRes.error.isEmpty(), qPrintable(cRes.error));
            const auto iRes = db->execute(QStringLiteral("INSERT INTO t_verify (id) VALUES (42)"), {}, cancellation());
            QVERIFY2(iRes.error.isEmpty(), qPrintable(iRes.error));
            const auto sRes = db->execute(QStringLiteral("SELECT id FROM t_verify"), {}, cancellation());
            QVERIFY2(sRes.error.isEmpty(), qPrintable(sRes.error));
            QCOMPARE(sRes.rows.size(), 1);
            QCOMPARE(sRes.rows.at(0).at(0).toInt(), 42);
        }
    }

    void firebirdEmbeddedNamespaceDialogAndCreateDrop() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        ConnectionProfile profile;
        profile.driver = DatabaseKind::Firebird;
        profile.firebirdEmbedded = true;
        profile.name = QStringLiteral("local_db");
        profile.database = dir.filePath(QStringLiteral("local_db.fdb"));
        profile.user = QStringLiteral("SYSDBA");
        profile.credentialSource = CredentialSource::Passwordless;

        QueryService service;
        NamespaceDialog dialog(profile, NamespaceKind::Database, service);
        dialog.show();
        auto* name = dialog.findChild<QLineEdit*>(QStringLiteral("namespaceName"));
        auto* file = dialog.findChild<QLineEdit*>(QStringLiteral("namespaceFile"));
        auto* browse = dialog.findChild<QPushButton*>(QStringLiteral("namespaceBrowse"));
        auto* charset = dialog.findChild<QComboBox*>(QStringLiteral("namespaceCharset"));
        auto* preview = dialog.findChild<QPlainTextEdit*>(QStringLiteral("namespaceSqlPreview"));
        auto* ok = dialog.findChild<QPushButton*>(QStringLiteral("executeNamespaceCreate"));
        QVERIFY(name && file && browse && charset && preview && ok);
        QVERIFY(!file->isHidden());
        QCOMPARE(charset->currentText(), QStringLiteral("UTF8"));

        // Auto-fills sibling .fdb path from database name and shows local file preview.
        name->setText(QStringLiteral("aaa"));
        QCOMPARE(file->text(), QFileInfo(dir.filePath(QStringLiteral("aaa.fdb"))).absoluteFilePath());
        QVERIFY(ok->isEnabled());
        QVERIFY(preview->toPlainText().contains(QStringLiteral("Firebird")));
        QVERIFY(preview->toPlainText().contains(QStringLiteral("UTF8")));
        QVERIFY(preview->toPlainText().contains(QStringLiteral("aaa.fdb")));

        // Invalid local paths disable creation.
        file->setText(QStringLiteral("relative/aaa.fdb"));
        QVERIFY(!ok->isEnabled());
        file->setText(dir.filePath(QStringLiteral("bad.txt")));
        QVERIFY(!ok->isEnabled());
        file->setText(dir.filePath(QStringLiteral("security5.fdb")));
        QVERIFY(!ok->isEnabled());
        file->setText(dir.filePath(QStringLiteral("aaa.fdb")));
        QVERIFY(ok->isEnabled());
        dialog.close();

        // Remote Firebird keeps server-path UI and SQL preview.
        ConnectionProfile remote = profile;
        remote.firebirdEmbedded = false;
        NamespaceDialog remoteDlg(remote, NamespaceKind::Database, service);
        remoteDlg.show();
        auto* remoteName = remoteDlg.findChild<QLineEdit*>(QStringLiteral("namespaceName"));
        auto* remoteFile = remoteDlg.findChild<QLineEdit*>(QStringLiteral("namespaceFile"));
        auto* remotePreview = remoteDlg.findChild<QPlainTextEdit*>(QStringLiteral("namespaceSqlPreview"));
        QVERIFY(remoteName && remoteFile && remotePreview);
        QVERIFY(remoteFile->isHidden());
        remoteName->setText(QStringLiteral("/var/lib/firebird/data/remote_db.fdb"));
        QVERIFY(remotePreview->toPlainText().contains(QStringLiteral("CREATE DATABASE '/var/lib/firebird/data/remote_db.fdb'")));
        remoteDlg.close();

        // namespaceSql validation for embedded Firebird.
        NamespaceDraft draft;
        draft.kind = NamespaceKind::Database;
        draft.name = QStringLiteral("aaa");
        draft.charset = QStringLiteral("UTF8");
        draft.filePath = dir.filePath(QStringLiteral("aaa.fdb"));
        QCOMPARE(namespaceSql(profile, draft), QString{});

        draft.filePath = QStringLiteral("relative.fdb");
        QVERIFY_EXCEPTION_THROWN(namespaceSql(profile, draft), std::runtime_error);
        draft.filePath = dir.filePath(QStringLiteral("security5.fdb"));
        QVERIFY_EXCEPTION_THROWN(namespaceSql(profile, draft), std::runtime_error);
        draft.filePath = dir.filePath(QStringLiteral("wrong.sqlite"));
        QVERIFY_EXCEPTION_THROWN(namespaceSql(profile, draft), std::runtime_error);
        draft.filePath = dir.filePath(QStringLiteral("aaa.fdb"));
        draft.charset = QStringLiteral("BAD-CHARSET!");
        QVERIFY_EXCEPTION_THROWN(namespaceSql(profile, draft), std::runtime_error);
        draft.charset = QStringLiteral("UTF8");

        // Existing file is rejected without modification.
        const QString existingPath = dir.filePath(QStringLiteral("existing.fdb"));
        {
            QFile existing(existingPath);
            QVERIFY(existing.open(QIODevice::WriteOnly));
            existing.write("keep-me");
        }
        NamespaceDraft existingDraft = draft;
        existingDraft.filePath = existingPath;
        const auto existingRes = createNamespace(profile, existingDraft, cancellation());
        QVERIFY(!existingRes.applied);
        QVERIFY(!existingRes.error.isEmpty());
        {
            QFile check(existingPath);
            QVERIFY(check.open(QIODevice::ReadOnly));
            QCOMPARE(check.readAll(), QByteArrayLiteral("keep-me"));
        }

        // Pre-cancelled creation does not create a file.
        auto cancel = cancellation();
        cancel->store(true);
        const auto cancelledRes = createNamespace(profile, draft, cancel);
        QVERIFY(!cancelledRes.applied);
        QVERIFY(cancelledRes.cancelled);
        QVERIFY(!QFileInfo::exists(draft.filePath));

        // Live create -> connect -> query -> drop round-trip when Firebird Embedded runtime is installed.
        if (!probeFirebirdEmbeddedRuntime().available)
            return;

        const auto created = createNamespace(profile, draft, cancellation());
        QVERIFY2(created.applied, qPrintable(created.error));
        QVERIFY(created.error.isEmpty());
        QVERIFY(QFileInfo(draft.filePath).isFile());

        ConnectionProfile createdProfile = profile;
        createdProfile.database = draft.filePath;
        auto db = connectFirebirdEmbedded(createdProfile);
        const auto res = execSql(*db, QStringLiteral("SELECT 1 FROM RDB$DATABASE"));
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.rows.size(), 1);
        QCOMPARE(res.rows.at(0).at(0).toInt(), 1);
        db.reset();

        const auto dropped = dropNamespace(createdProfile, NamespaceKind::Database,
                                           createdProfile.database, cancellation());
        QVERIFY2(dropped.applied, qPrintable(dropped.error));
        QVERIFY(dropped.error.isEmpty());
        QVERIFY(!QFileInfo::exists(draft.filePath));
    }

    void readOnlyViewAllowsConnectionTestAndColorsStatus() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("view_test.sqlite"));
        {
            ConnectionProfile seed;
            seed.driver = DatabaseKind::SQLite;
            seed.database = dbPath;
            NamespaceDraft draft;
            draft.kind = NamespaceKind::Database;
            draft.name = QStringLiteral("view_test");
            draft.filePath = dbPath;
            const auto created = createNamespace(seed, draft, cancellation());
            QVERIFY2(created.applied, qPrintable(created.error));
        }

        const QString prevTheme = quesail::currentThemeId();
        const auto restoreTheme = qScopeGuard([&] { quesail::setCurrentThemeId(prevTheme); });

        // Success case in read-only "查看连接" dialog
        {
            ConnectionProfile prof;
            prof.id = QStringLiteral("ro-ok");
            prof.name = QStringLiteral("RO SQLite OK");
            prof.driver = DatabaseKind::SQLite;
            prof.database = dbPath;
            QueryService service;
            ConnectionDialog dlg(prof, true, {}, service, nullptr, false, true);
            dlg.show();

            auto* testBtn = dlg.findChild<QPushButton*>(QStringLiteral("testConnection"));
            auto* saveBtn = dlg.findChild<QPushButton*>(QStringLiteral("saveConnection"));
            auto* status = dlg.findChild<QLabel*>(QStringLiteral("connectionTestResult"));
            QVERIFY(testBtn && saveBtn && status);
            QVERIFY(testBtn->isVisibleTo(&dlg) && testBtn->isEnabled());
            QVERIFY(!saveBtn->isVisibleTo(&dlg) && !saveBtn->isEnabled());

            testBtn->click();
            QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("连接成功")), 10000);
            QCOMPARE(status->property("resultTone").toString(), QStringLiteral("success"));
            QCOMPARE(status->palette().color(QPalette::WindowText),
                     QColor(quesail::activeThemeSpec().colors.success));
            QVERIFY(!saveBtn->isVisibleTo(&dlg) && !saveBtn->isEnabled());

            // Switching theme re-applies matching green/red QSS rules
            quesail::setCurrentThemeId(QStringLiteral("dark"));
            quesail::ui::notifyThemeRefreshes();
            QVERIFY2(dlg.styleSheet().contains(quesail::activeThemeSpec().colors.success),
                     qPrintable(QStringLiteral("expected=%1 stylesheet=%2")
                                    .arg(quesail::activeThemeSpec().colors.success, dlg.styleSheet().left(300))));
            QVERIFY(dlg.styleSheet().contains(quesail::activeThemeSpec().colors.danger));
            quesail::setCurrentThemeId(QStringLiteral("light"));
            quesail::ui::notifyThemeRefreshes();
            QVERIFY(dlg.styleSheet().contains(quesail::activeThemeSpec().colors.success));
        }

        // Failure case in read-only "查看连接" dialog (missing SQLite file)
        {
            ConnectionProfile bad;
            bad.id = QStringLiteral("ro-fail");
            bad.name = QStringLiteral("RO SQLite Fail");
            bad.driver = DatabaseKind::SQLite;
            bad.database = dir.filePath(QStringLiteral("missing.sqlite"));
            QueryService service;
            ConnectionDialog dlg(bad, true, {}, service, nullptr, false, true);
            dlg.show();

            auto* testBtn = dlg.findChild<QPushButton*>(QStringLiteral("testConnection"));
            auto* status = dlg.findChild<QLabel*>(QStringLiteral("connectionTestResult"));
            QVERIFY(testBtn && status);
            testBtn->click();
            QTRY_VERIFY_WITH_TIMEOUT(!status->property("resultTone").toString().isEmpty(), 10000);
            QCOMPARE(status->property("resultTone").toString(), QStringLiteral("danger"));
            QCOMPARE(status->palette().color(QPalette::WindowText),
                     QColor(quesail::activeThemeSpec().colors.danger));
        }
    }

    void sqlCipherManagedDownloadManifestAndInstallerHelpers() {
        const auto dl = driverDownload(DriverPackage::SqlCipher);
        QCOMPARE(driverPackageKey(DriverPackage::SqlCipher), QStringLiteral("sqlcipher"));
        QCOMPARE(packageComponentKind(DriverPackage::SqlCipher), DriverComponentKind::NativeSharedLibrary);
        QVERIFY(driverPackageDirectory(DriverPackage::SqlCipher).endsWith(QStringLiteral("/4.6.1")));
        const QString plat = packagePlatform();
        if (!plat.isEmpty()) {
            QVERIFY(dl.archive);
            QVERIFY(dl.asset.startsWith(QStringLiteral("Quesail-Driver-SqlCipher-4.6.1-p1-")));
            QVERIFY(dl.asset.contains(plat));
        }

        // Manifest parsing + selection for DriverPackage::SqlCipher.
        const QString fakeSha = QString(64, QLatin1Char('a'));
        const QString testPlat = plat.isEmpty() ? QStringLiteral("macos-arm64") : plat;
        const QString testAsset = QStringLiteral("Quesail-Driver-SqlCipher-4.6.1-p1-%1.tar.gz").arg(testPlat);
        const QByteArray manifestJson = QStringLiteral(
            "{\n"
            "  \"schemaVersion\": 1,\n"
            "  \"publishedAt\": \"2026-12-30T00:00:00Z\",\n"
            "  \"components\": {\n"
            "    \"sqlcipher\": {\n"
            "      \"p1\": {\n"
            "        \"workerVersion\": \"4.6.1\",\n"
            "        \"engineVersion\": \"4.6.1\",\n"
            "        \"assets\": {\n"
            "          \"%1\": {\n"
            "            \"file\": \"%2\",\n"
            "            \"url\": \"https://github.com/duhbbx/Quesail/releases/download/worker-sqlcipher-v4.6.1/%2\",\n"
            "            \"sha256\": \"%3\",\n"
            "            \"size\": 1024000\n"
            "          }\n"
            "        }\n"
            "      }\n"
            "    }\n"
            "  }\n"
            "}").arg(testPlat, testAsset, fakeSha).toUtf8();
        const auto parsed = parseComponentManifest(manifestJson);
        QVERIFY(parsed.valid);
        const auto selected = selectComponentAsset(parsed, DriverPackage::SqlCipher, testPlat);
        QVERIFY(selected.has_value());
        QCOMPARE(selected->file, testAsset);
        QCOMPARE(selected->sha256, QByteArray::fromHex(fakeSha.toLatin1()));
        const auto resolved = driverDownloadFromManifest(parsed, DriverPackage::SqlCipher, testPlat);
        QCOMPARE(resolved.asset, testAsset);
        QCOMPARE(resolved.sha256, QByteArray::fromHex(fakeSha.toLatin1()));
        QVERIFY(resolved.archive);

        // Archive install verification + automatic discovery via sqliteCipherProbeLibrary().
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray prevEnv = qgetenv("QUESAIL_DRIVERS_DIR");
        const QString fakeDriversRoot = dir.filePath(QStringLiteral("drivers"));
        qputenv("QUESAIL_DRIVERS_DIR", fakeDriversRoot.toUtf8());
        const auto envGuard = qScopeGuard([&] {
            if (prevEnv.isEmpty()) qunsetenv("QUESAIL_DRIVERS_DIR");
            else qputenv("QUESAIL_DRIVERS_DIR", prevEnv);
        });

#if !defined(Q_OS_WIN)
        const QString pkgSrc = dir.filePath(QStringLiteral("pkg-src"));
        QVERIFY(QDir().mkpath(pkgSrc));
        {
            QFile lib(QDir(pkgSrc).filePath(sqlCipherPackageLibraryName()));
            QVERIFY(lib.open(QIODevice::WriteOnly));
            lib.write("stub-sqlcipher-binary");
        }
        {
            QFile lic(QDir(pkgSrc).filePath(QStringLiteral("LICENSE")));
            QVERIFY(lic.open(QIODevice::WriteOnly));
            lic.write("BSD-3-Clause");
        }
        const QString archivePath = dir.filePath(QStringLiteral("sqlcipher-test.tar.gz"));
        QProcess tar;
        tar.start(QStringLiteral("tar"),
                  QStringList{QStringLiteral("-czf"), archivePath, QStringLiteral("-C"), pkgSrc,
                              sqlCipherPackageLibraryName(), QStringLiteral("LICENSE")});
        QVERIFY(tar.waitForFinished(10000));
        QCOMPARE(tar.exitCode(), 0);

        QFile archFile(archivePath);
        QVERIFY(archFile.open(QIODevice::ReadOnly));
        const QByteArray realSha = QCryptographicHash::hash(archFile.readAll(), QCryptographicHash::Sha256);
        archFile.close();

        const QString targetDir = driverPackageDirectory(DriverPackage::SqlCipher);
        QString errMsg;
        // Wrong SHA-256 must be rejected without installing.
        const QByteArray badSha = QByteArray::fromHex(QByteArray(64, '0'));
        QVERIFY(!installSqlCipherFromArchive(archivePath, QStringLiteral("sqlcipher-test.tar.gz"),
                                             badSha, targetDir, nullptr, {}, &errMsg));
        QVERIFY(!QFileInfo::exists(targetDir));

        // Valid SHA-256 installs cleanly and sqliteCipherProbeLibrary() finds it automatically.
        errMsg.clear();
        QVERIFY2(installSqlCipherFromArchive(archivePath, QStringLiteral("sqlcipher-test.tar.gz"),
                                             realSha, targetDir, nullptr, {}, &errMsg),
                 qPrintable(errMsg));
        const QString probed = sqliteCipherProbeLibrary();
        QVERIFY2(!probed.isEmpty(), "Expected managed SQLCipher library to be discovered");
        QCOMPARE(QFileInfo(probed).fileName(), sqlCipherPackageLibraryName());
        QVERIFY(QFileInfo(probed).absoluteFilePath().startsWith(QFileInfo(targetDir).absoluteFilePath()));

        // Reset managed directory to verify download buttons are visible when missing.
        QDir(fakeDriversRoot).removeRecursively();
#endif

        // NewLocalDatabaseDialog exposes one-click download button for SQLCipher without overlapping row 2.
        NewLocalDatabaseDialog createDlg({}, {});
        ui::applyTheme(&createDlg);
        createDlg.show();
        QApplication::processEvents();
        auto* scCard = createDlg.findChild<QPushButton*>(QStringLiteral("localEngine_sqlcipher"));
        auto* derbyCard = createDlg.findChild<QPushButton*>(QStringLiteral("localEngine_derby"));
        auto* driverRow = createDlg.findChild<QWidget*>(QStringLiteral("localDbDriverRow"));
        auto* engineCard = createDlg.findChild<QFrame*>(QStringLiteral("localDbEngineCard"));
        auto* scDlBtn = createDlg.findChild<QPushButton*>(QStringLiteral("localDbDownloadSqlCipherBtn"));
        QVERIFY(scCard && derbyCard && driverRow && engineCard && scDlBtn);
        QVERIFY(!scDlBtn->isVisible());
        scCard->click();
        QApplication::processEvents();
        if (sqliteCipherProbeLibrary().isEmpty() && !dl.asset.isEmpty()) {
            QVERIFY(scDlBtn->isVisible());
            const int row2Bottom = derbyCard->mapTo(&createDlg, QPoint(0, derbyCard->height())).y();
            const int driverTop = driverRow->mapTo(&createDlg, QPoint(0, 0)).y();
            const int driverBottom = driverRow->mapTo(&createDlg, QPoint(0, driverRow->height())).y();
            const int engineBottom = engineCard->mapTo(&createDlg, QPoint(0, engineCard->height())).y();
            QVERIFY2(driverTop >= row2Bottom + 4,
                     qPrintable(QStringLiteral("driverTop=%1 row2Bottom=%2").arg(driverTop).arg(row2Bottom)));
            QVERIFY2(driverBottom <= engineBottom,
                     qPrintable(QStringLiteral("driverBottom=%1 engineBottom=%2").arg(driverBottom).arg(engineBottom)));
        }
        createDlg.close();

        // SqliteConnectionPanel exposes download button when SQLCipher is checked and library is missing.
        SqliteConnectionPanel panel;
        panel.show();
        quesail::SqliteConnectionOptions sqOpt;
        sqOpt.sqlCipherEnabled = true;
        panel.load(sqOpt);
        QApplication::processEvents();
        auto* panelDlBtn = panel.findChild<QPushButton*>(QStringLiteral("sqliteDownloadSqlCipherBtn"));
        QVERIFY(panelDlBtn);
        if (sqliteCipherProbeLibrary().isEmpty() && !dl.asset.isEmpty())
            QVERIFY(panelDlBtn->isVisible());
        panel.close();
    }
};

QTEST_MAIN(LocalDatabaseCreateTest)
#include "local_database_create_test.moc"
