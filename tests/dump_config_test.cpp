// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_config_dialog.hpp"
#include "theme_style.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QStandardItemModel>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

using namespace quesail;
using namespace quesail::ui;

class DumpConfigTest final : public QObject {
    Q_OBJECT

private slots:
    void dumpCapabilitiesValidationAndPresets() {
        const auto dm = dumpCapabilitiesFor(DatabaseKind::Dameng);
        QVERIFY(dm.supportsSchemaLevel && dm.supportsParallel && dm.supportsTableParallel);
        QVERIFY(dm.supportsNativeQueryFilter && dm.supportsNativeCompression && dm.supportsNativeFileSplit);
        QVERIFY(dm.supportsNativeEncryption);
        QVERIFY(dm.compatibilityNote.contains(QStringLiteral("VARCHAR")));

        const auto pg = dumpCapabilitiesFor(DatabaseKind::PostgreSQL);
        QVERIFY(pg.supportsSchemaLevel && pg.supportsParallel && !pg.supportsNativeEncryption);
        QVERIFY(pg.compressionAlgorithms.contains(QStringLiteral("zstd")));

        const auto my = dumpCapabilitiesFor(DatabaseKind::MySQL);
        QVERIFY(!my.supportsParallel && !my.supportsNativeEncryption && !my.supportsNativeQueryFilter);

        DumpConfig cfg;
        const auto emptyRes = validateDumpConfig(cfg, DatabaseKind::Dameng);
        QVERIFY(!emptyRes.valid);
        QVERIFY(!emptyRes.errors.isEmpty());

        DumpTargetItem t;
        t.database = QStringLiteral("db");
        t.schema = QStringLiteral("APP");
        t.isSchema = true;
        cfg.targets.append(t);
        cfg.outputPath = QStringLiteral("/tmp/out");
        cfg.encrypt = true;
        cfg.encryptPassword.clear();
        QVERIFY(!validateDumpConfig(cfg, DatabaseKind::Dameng).valid);

        cfg.encryptPassword = QStringLiteral("secret-123");
        cfg.tableParallelism = 4;
        cfg.tablePool = 4;
        const auto warnRes = validateDumpConfig(cfg, DatabaseKind::Dameng);
        QVERIFY(warnRes.valid);
        QVERIFY(!warnRes.warnings.isEmpty());

        for (int i = 0; i < 55; ++i) {
            DumpTargetItem extra;
            extra.schema = QStringLiteral("S%1").arg(i);
            cfg.targets.append(extra);
        }
        const auto manyRes = validateDumpConfig(cfg, DatabaseKind::Dameng);
        QVERIFY(manyRes.valid);
        QVERIFY(!manyRes.warnings.isEmpty());

        applyDumpPreset(cfg, DumpPreset::StructureOnlySync, DatabaseKind::Dameng);
        QVERIFY(cfg.content.includeStructure && !cfg.content.includeData);
        QVERIFY(!cfg.targets.first().includeData);

        applyDumpPreset(cfg, DumpPreset::LargeTableBoost, DatabaseKind::Dameng);
        QCOMPARE(cfg.tableParallelism, 4);
        QCOMPARE(cfg.tablePool, 6);
        QVERIFY(cfg.compress && cfg.splitFileSizeMb > 0);
    }

    void dumpTemplatesNeverPersistPasswords() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString store = localStorePath(dir.path());

        DumpNamedTemplate tpl;
        tpl.name = QStringLiteral("dm-nightly");
        tpl.driverKey = QStringLiteral("dameng");
        tpl.config.level = DumpLevel::MultiSchema;
        tpl.config.outputMode = DumpOutputMode::SplitByObject;
        tpl.config.parallelism = 8;
        tpl.config.compress = true;
        tpl.config.encrypt = true;
        tpl.config.encryptPassword = QStringLiteral("SUPER_SECRET_NEVER_SAVE");
        tpl.config.excludeTablePatterns = {QStringLiteral("tmp_*"), QStringLiteral("log_*")};

        saveDumpTemplate(store, tpl);
        const auto loaded = loadDumpTemplates(store);
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().name, QStringLiteral("dm-nightly"));
        QCOMPARE(loaded.first().config.parallelism, 8);
        QCOMPARE(loaded.first().config.outputMode, DumpOutputMode::SplitByObject);
        QVERIFY(loaded.first().config.encryptPassword.isEmpty());

        LocalStore rawStore(store);
        const auto doc = rawStore.document(QStringLiteral("dump-config-templates"));
        QVERIFY(doc.has_value());
        QVERIFY(!doc->contains("SUPER_SECRET_NEVER_SAVE"));

        deleteDumpTemplate(store, QStringLiteral("dm-nightly"));
        QVERIFY(loadDumpTemplates(store).isEmpty());
    }

    void dumpCliPreviewRedactsPasswordsAcrossDialects() {
        DumpConfig cfg;
        cfg.level = DumpLevel::MultiSchema;
        cfg.outputPath = QStringLiteral("/tmp/export.dmp");
        cfg.parallelism = 4;
        cfg.tableParallelism = 4;
        cfg.tablePool = 6;
        cfg.compress = true;
        cfg.compressionLevel = 5;
        cfg.splitFileSizeMb = 2048;
        cfg.encrypt = true;
        cfg.encryptPassword = QStringLiteral("TOP_SECRET_ENC_PWD");
        cfg.globalWhereClause = QStringLiteral("WHERE status = 'ACTIVE'");
        cfg.excludeTablePatterns = {QStringLiteral("tmp_*")};
        DumpTargetItem t;
        t.database = QStringLiteral("sales");
        t.schema = QStringLiteral("APP");
        t.isSchema = true;
        cfg.targets.append(t);

        const auto checkRedacted = [&](DatabaseKind kind, const QString& expectedTool) {
            ConnectionProfile p;
            p.driver = kind;
            p.host = QStringLiteral("127.0.0.1");
            p.user = QStringLiteral("admin");
            p.password = QStringLiteral("TOP_SECRET_DB_PWD");
            p.database = QStringLiteral("sales");
            const QString preview = buildDumpCliPreview(p, cfg);
            QVERIFY2(preview.contains(expectedTool), qPrintable(preview));
            QVERIFY(!preview.contains(QStringLiteral("TOP_SECRET_DB_PWD")));
            QVERIFY(!preview.contains(QStringLiteral("TOP_SECRET_ENC_PWD")));
        };
        checkRedacted(DatabaseKind::Dameng, QStringLiteral("dexp"));
        checkRedacted(DatabaseKind::Oracle, QStringLiteral("expdp"));
        checkRedacted(DatabaseKind::PostgreSQL, QStringLiteral("pg_dump"));
        checkRedacted(DatabaseKind::MySQL, QStringLiteral("mysqldump"));
    }

    void dumpCrossSchemaDependencyPreflightAndAutoAdd() {
        QVector<DumpCrossDependency> allDeps = {
            {QStringLiteral("schema_a1"), QStringLiteral("V_ORDER"), QStringLiteral("VIEW"),
             QStringLiteral("schema_b1"), QStringLiteral("T_ORDER"), QStringLiteral("REFERENCE")},
            {QStringLiteral("schema_a1"), QStringLiteral("T_ITEM"), QStringLiteral("TABLE"),
             QStringLiteral("schema_b2"), QStringLiteral("T_PRODUCT"), QStringLiteral("FOREIGN_KEY")},
            {QStringLiteral("schema_a1"), QStringLiteral("SYN_PROD"), QStringLiteral("SYNONYM"),
             QStringLiteral("schema_c1"), QStringLiteral("T_PRODUCT"), QStringLiteral("SYNONYM")},
        };
        QVector<DumpTargetItem> targets;
        DumpTargetItem a1;
        a1.schema = QStringLiteral("schema_a1");
        a1.isSchema = true;
        targets.append(a1);

        const auto ext1 = filterExternalCrossDependencies(allDeps, targets);
        QCOMPARE(ext1.size(), 3);
        QVERIFY(ext1[1].summary().contains(QStringLiteral("外键")));

        for (const auto& d : ext1) {
            DumpTargetItem extra;
            extra.schema = d.targetSchema;
            extra.isSchema = true;
            targets.append(extra);
        }
        const auto ext2 = filterExternalCrossDependencies(allDeps, targets);
        QVERIFY(ext2.isEmpty());
    }

    void dumpExecutorSplitByObjectGzipAndSizeChunking() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QByteArray sampleSql =
            "CREATE TABLE \"S\".\"T1\" (\"ID\" INT PRIMARY KEY);\n\n"
            "CREATE VIEW \"S\".\"V1\" AS SELECT * FROM \"S\".\"T1\";\n\n"
            "CREATE INDEX \"S\".\"IDX_1\" ON \"S\".\"T1\" (\"ID\");\n\n"
            "INSERT INTO \"S\".\"T1\" (\"ID\") VALUES (1);\n\n"
            "ALTER TABLE \"S\".\"T1\" ADD CONSTRAINT \"FK_1\" FOREIGN KEY (\"ID\") REFERENCES \"S\".\"T1\"(\"ID\");\n\n"
            "CREATE OR REPLACE TRIGGER \"S\".\"TRG_1\" AFTER INSERT ON \"S\".\"T1\" BEGIN NULL; END;\n/\n\n"
            "CREATE TABLE \"S\".\"TMP_SKIP\" (\"ID\" INT);\n\n";

        DumpContentOptions opts;
        opts.cycleFreeOrder = true;
        opts.includeTriggers = true;
        const auto buckets = filterAndOrderDumpSql(
            sampleSql, sql::Dialect::Oracle, opts, {QStringLiteral("TMP_*")});
        const QByteArray ordered = buckets.combinedSql(true);
        QVERIFY(ordered.contains("CREATE TABLE \"S\".\"T1\""));
        QVERIFY(!ordered.contains("TMP_SKIP"));
        const int tblPos = ordered.indexOf("CREATE TABLE");
        const int dataPos = ordered.indexOf("INSERT INTO");
        const int fkPos = ordered.indexOf("FOREIGN KEY");
        const int trgPos = ordered.indexOf("CREATE OR REPLACE TRIGGER");
        QVERIFY(tblPos >= 0 && dataPos > tblPos && fkPos > dataPos && trgPos > fkPos);

        QString err;
        const QString splitDir = dir.filePath(QStringLiteral("split_out"));
        const auto splitFiles = writeSplitObjectDirectory(splitDir, buckets, opts, false, 6, true, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(splitFiles.size() >= 6);
        QVERIFY(QFileInfo::exists(QDir(splitDir).filePath(QStringLiteral("00_manifest.sql"))));
        QVERIFY(QFileInfo::exists(QDir(splitDir).filePath(QStringLiteral("01_tables.sql"))));
        QVERIFY(QFileInfo::exists(QDir(splitDir).filePath(QStringLiteral("05_data.sql"))));
        QVERIFY(QFileInfo::exists(QDir(splitDir).filePath(QStringLiteral("07_triggers.sql"))));

        // Gzip compression output verification
        const QString gzBase = dir.filePath(QStringLiteral("bundle.sql"));
        const auto gzFiles = writeDumpOutputFiles(gzBase, ordered, 0, true, 6, true, &err);
        if (err.isEmpty()) {
            QCOMPARE(gzFiles.size(), 1);
            QVERIFY(gzFiles.first().endsWith(QStringLiteral(".gz")));
            QFile gzFile(gzFiles.first());
            QVERIFY(gzFile.open(QIODevice::ReadOnly));
            const QByteArray header = gzFile.read(2);
            QCOMPARE(header, QByteArray("\x1f\x8b", 2));
        }

        // Dameng options WHERE & exclude filters
        struct MockDmDb final : Database {
            int fetched = 0;
            QStringList seenSql;
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& c) override {
                return executeBound(sql, {}, limits, c);
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits limits, const Cancellation&) override {
                if (limits.maxRows < 1 || limits.maxRows > 100000 || limits.maxBytes < 128 ||
                    limits.maxCellBytes < 1 || limits.maxCellBytes > 1048576) {
                    throw std::runtime_error("JDBC 结果缓存限制无效");
                }
                seenSql << sql;
                QueryResult r;
                if (sql.startsWith(QStringLiteral("SET SCHEMA")) || sql.contains(QStringLiteral("SET_FILTER")) ||
                    sql.contains(QStringLiteral("SET_COUNT")) || sql.contains(QStringLiteral("CLOSE")))
                    return r;
                if (sql.contains(QStringLiteral("SCHEMA_EXPORT")) || sql.contains(QStringLiteral("ADD_TRANSFORM"))) {
                    r.columns = {QStringLiteral("V")};
                    r.rows = {{1}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FETCH_CLOB"))) {
                    r.columns = {QStringLiteral("D")};
                    if (fetched++ == 0)
                        r.rows = {{QStringLiteral("CREATE TABLE \"S\".\"ORDERS\" (\"ID\" INT)")}};
                    else
                        r.rows = {{QVariant{}}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TABLES"))) {
                    r.columns = {QStringLiteral("TABLE_NAME")};
                    r.rows = {{QStringLiteral("ORDERS")}, {QStringLiteral("TMP_LOG")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLS"))) {
                    r.columns = {QStringLiteral("C"), QStringLiteral("T"), QStringLiteral("V"), QStringLiteral("H")};
                    r.rows = {{QStringLiteral("ID"), QStringLiteral("INT"), QStringLiteral("NO"), QStringLiteral("NO")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.SYSCOLUMNS")))
                    return r;
                if (sql.contains(QStringLiteral("FROM \"S\".\"ORDERS\""))) {
                    r.columns = {QStringLiteral("ID")};
                    r.columnTypes = {QStringLiteral("INT")};
                    r.rows = {{7}};
                    return r;
                }
                return r;
            }
        } dmDb;

        DamengSchemaExportOptions dmOpts;
        dmOpts.includeData = true;
        dmOpts.excludeTablePatterns = {QStringLiteral("TMP_*")};
        dmOpts.globalWhereClause = QStringLiteral("status = 'ACTIVE'");
        QBuffer out;
        QVERIFY(out.open(QIODevice::WriteOnly));
        writeDamengSchemaSql(dmDb, QStringLiteral("S"), out, {cancellation(), {}}, dmOpts);
        QVERIFY(dmDb.seenSql.join(QLatin1Char('\n')).contains(QStringLiteral("WHERE (status = 'ACTIVE')")));
        QVERIFY(!out.data().contains("TMP_LOG"));
        QVERIFY(out.data().contains("INSERT INTO \"S\".\"ORDERS\""));
    }

    void dumpConfigDialogUiThreePartLayoutSchemeAAndThemes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-ui");
        profile.name = QStringLiteral("skylerx-dm8");
        profile.driver = DatabaseKind::Dameng;
        profile.user = QStringLiteral("SYSDBA");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5236;

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("DAMENG");
        dbNode.name = QStringLiteral("DAMENG");
        CatalogNode s1;
        s1.kind = QStringLiteral("schema");
        s1.database = QStringLiteral("DAMENG");
        s1.schema = QStringLiteral("SCHEMA_A");
        s1.name = QStringLiteral("SCHEMA_A");
        CatalogNode s2 = s1;
        s2.schema = QStringLiteral("SCHEMA_B");
        s2.name = QStringLiteral("SCHEMA_B");

        DumpConfigDialog dlg(profile, {dbNode, s1, s2}, {s1, s2}, localStorePath(dir.path()), nullptr, nullptr, true);
        ui::applyTheme(&dlg);
        dlg.show();
        QApplication::processEvents();

        auto* tree = dlg.findChild<QTreeWidget*>(QStringLiteral("dumpObjectTree"));
        auto* search = dlg.findChild<QLineEdit*>(QStringLiteral("dumpTreeSearch"));
        auto* tbl = dlg.findChild<QTableView*>(QStringLiteral("dumpTargetsTable"));
        auto* pathInput = dlg.findChild<QLineEdit*>(QStringLiteral("dumpOutputPathInput"));
        auto* modeSelect = dlg.findChild<QWidget*>(QStringLiteral("dumpOutputModeSelect"));
        QVERIFY(tree && search && tbl && pathInput && modeSelect);
        QVERIFY2(pathInput->width() >= 300,
                 qPrintable(QStringLiteral("outputPathInput width=%1").arg(pathInput->width())));
        QPushButton* browseBtn = nullptr;
        for (auto* b : dlg.findChildren<QPushButton*>()) {
            if (b->text() == QStringLiteral("选择")) {
                browseBtn = b;
                break;
            }
        }
        QVERIFY(browseBtn != nullptr);
        QVERIFY2(qAbs(browseBtn->height() - pathInput->height()) <= 2,
                 qPrintable(QStringLiteral("browse=%1 path=%2").arg(browseBtn->height()).arg(pathInput->height())));
        QVERIFY2(qAbs(browseBtn->height() - modeSelect->height()) <= 2,
                 qPrintable(QStringLiteral("browse=%1 mode=%2").arg(browseBtn->height()).arg(modeSelect->height())));

        // Verify Advanced settings card layout & dependent control enablement
        auto* advToggle = dlg.findChild<QPushButton*>(QStringLiteral("dumpAdvancedToggle"));
        auto* encPwd = dlg.findChild<QLineEdit*>(QStringLiteral("dumpEncryptPasswordInput"));
        QVERIFY(advToggle && encPwd);
        advToggle->setChecked(true);
        QApplication::processEvents();
        QVERIFY2(encPwd->width() >= 220,
                 qPrintable(QStringLiteral("encryptPwd width=%1").arg(encPwd->width())));
        QVERIFY(!encPwd->isEnabled());
        for (auto* cb : dlg.findChildren<QCheckBox*>()) {
            if (cb->text() == QStringLiteral("启用加密")) {
                cb->setChecked(true);
                QApplication::processEvents();
                QVERIFY(encPwd->isEnabled());
                cb->setChecked(false);
                QApplication::processEvents();
                break;
            }
        }
        QVERIFY(!encPwd->isEnabled());
        QCOMPARE(dlg.currentConfig().targets.size(), 2);
        QVERIFY(dlg.isNextButtonEnabled());

        // Scheme A inline override checkbox toggles per-target includeData
        auto* model = qobject_cast<QStandardItemModel*>(tbl->model());
        QVERIFY(model && model->rowCount() == 2);
        model->item(1, 1)->setCheckState(Qt::Unchecked);
        QApplication::processEvents();
        QVERIFY(dlg.currentConfig().targets[0].includeData);
        QVERIFY(!dlg.currentConfig().targets[1].includeData);

        // Search filter + select-all only affects visible items
        search->setText(QStringLiteral("SCHEMA_A"));
        QApplication::processEvents();
        auto* root = tree->topLevelItem(0);
        QVERIFY(root && !root->child(0)->isHidden() && root->child(1)->isHidden());

        // Step 2 CLI preview redacts password
        auto* targetsTable = dlg.findChild<QTableView*>(QStringLiteral("dumpTargetsTable"));
        QVERIFY(targetsTable && targetsTable->horizontalHeader()->stretchLastSection());
        QCOMPARE(targetsTable->horizontalHeader()->sectionResizeMode(targetsTable->model()->columnCount() - 1),
                 QHeaderView::Stretch);

        auto* nextBtn = dlg.findChild<QPushButton*>(QStringLiteral("dumpNextBtn"));
        QVERIFY(nextBtn && nextBtn->isEnabled());
        nextBtn->click();
        QApplication::processEvents();
        QVERIFY(dlg.cliPreviewText().contains(QStringLiteral("dexp")));
        QVERIFY(dlg.cliPreviewText().contains(QStringLiteral("******")));

        auto* progTable = dlg.findChild<QTableView*>(QStringLiteral("dumpProgressTable"));
        QVERIFY(progTable && progTable->horizontalHeader()->stretchLastSection());
        const int progLastCol = progTable->model()->columnCount() - 1;
        QCOMPARE(progTable->horizontalHeader()->sectionResizeMode(progLastCol), QHeaderView::Stretch);
        int totalColW = 0;
        for (int col = 0; col <= progLastCol; ++col) {
            if (!progTable->horizontalHeader()->isSectionHidden(col))
                totalColW += progTable->horizontalHeader()->sectionSize(col);
        }
        QVERIFY2(totalColW >= progTable->viewport()->width() - 2,
                 qPrintable(QStringLiteral("totalColW=%1 viewportW=%2")
                                .arg(totalColW)
                                .arg(progTable->viewport()->width())));

        // Scenario preset buttons toggle select/deselect and switch exclusively
        QList<QPushButton*> presetBtns;
        for (auto* btn : dlg.findChildren<QPushButton*>()) {
            if (btn->property("dumpPresetChip").toBool())
                presetBtns.append(btn);
        }
        QCOMPARE(presetBtns.size(), 5);
        QPushButton* structOnlyBtn = nullptr;
        QPushButton* largeTableBtn = nullptr;
        for (auto* btn : presetBtns) {
            QVERIFY(btn->isCheckable());
            QVERIFY(!btn->isChecked());
            const auto p = static_cast<DumpPreset>(btn->property("dumpPreset").toInt());
            if (p == DumpPreset::StructureOnlySync) structOnlyBtn = btn;
            if (p == DumpPreset::LargeTableBoost) largeTableBtn = btn;
        }
        QVERIFY(structOnlyBtn && largeTableBtn);
        const bool initialIncludeData = dlg.currentConfig().content.includeData;
        const bool initialCompress = dlg.currentConfig().compress;
        structOnlyBtn->click();
        QApplication::processEvents();
        QVERIFY(structOnlyBtn->isChecked());
        QVERIFY(!largeTableBtn->isChecked());
        QVERIFY(!dlg.currentConfig().content.includeData);

        largeTableBtn->click();
        QApplication::processEvents();
        QVERIFY(!structOnlyBtn->isChecked());
        QVERIFY(largeTableBtn->isChecked());
        QCOMPARE(dlg.currentConfig().content.includeData, initialIncludeData);
        QVERIFY(dlg.currentConfig().compress);

        largeTableBtn->click();
        QApplication::processEvents();
        for (auto* btn : presetBtns)
            QVERIFY(!btn->isChecked());
        QCOMPARE(dlg.currentConfig().content.includeData, initialIncludeData);
        QCOMPARE(dlg.currentConfig().compress, initialCompress);

        // Verify all 4 built-in themes refresh cleanly
        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            QApplication::processEvents();
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));
    }

    void mysqlDumpCliArgsOrderNoLoginPathsFirst() {
        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.host = QStringLiteral("127.0.0.1");
        mysql.port = 3306;
        mysql.user = QStringLiteral("root");
        mysql.database = QStringLiteral("app");

        DumpConfig cfg;
        cfg.content.includeTriggers = true;
        cfg.content.includeRoutines = true;
        cfg.content.addDropStatements = false;
        cfg.excludeTablePatterns = {QStringLiteral("tmp_log"), QStringLiteral("skip_*")};

        DumpTargetItem target;
        target.database = QStringLiteral("app");

        const QStringList args = buildMysqlDumpCliArgs(
            mysql, cfg, target, QStringLiteral("/tmp/my.cnf"), true, true);
        QVERIFY(args.size() >= 3);
        QCOMPARE(args.at(0), QStringLiteral("--defaults-file=/tmp/my.cnf"));
        QCOMPARE(args.at(1), QStringLiteral("--no-login-paths"));
        const int noLoginIdx = args.indexOf(QStringLiteral("--no-login-paths"));
        const int singleTxnIdx = args.indexOf(QStringLiteral("--single-transaction"));
        QVERIFY(noLoginIdx >= 0 && singleTxnIdx >= 0 && noLoginIdx < singleTxnIdx);
        QVERIFY(args.contains(QStringLiteral("--protocol=TCP")));
        QVERIFY(args.contains(QStringLiteral("--set-gtid-purged=OFF")));
        QVERIFY(args.contains(QStringLiteral("--triggers")));
        QVERIFY(args.contains(QStringLiteral("--routines")));
        QVERIFY(args.contains(QStringLiteral("--ignore-table=app.tmp_log")));
        QVERIFY(!args.contains(QStringLiteral("--ignore-table=app.skip_*")));

        const QStringList retryArgs = buildMysqlDumpCliArgs(
            mysql, cfg, target, QStringLiteral("/tmp/my.cnf"), true, false, false, false);
        QVERIFY(!retryArgs.contains(QStringLiteral("--no-login-paths")));
        QVERIFY(!retryArgs.contains(QStringLiteral("--set-gtid-purged=OFF")));
        QVERIFY(retryArgs.contains(QStringLiteral("--no-data")));

        ConnectionProfile maria = mysql;
        maria.driver = DatabaseKind::MariaDB;
        maria.tls = false;
        const QStringList mariaArgs = buildMysqlDumpCliArgs(
            maria, cfg, target, QStringLiteral("/tmp/maria.cnf"), false, true);
        QCOMPARE(mariaArgs.at(0), QStringLiteral("--defaults-file=/tmp/maria.cnf"));
        QVERIFY(!mariaArgs.contains(QStringLiteral("--no-login-paths")));
        QVERIFY(!mariaArgs.contains(QStringLiteral("--set-gtid-purged=OFF")));
        QVERIFY(mariaArgs.contains(QStringLiteral("--no-create-info")));
        QVERIFY(mariaArgs.contains(QStringLiteral("--skip-ssl")));

        maria.tls = true;
        const QStringList mariaTlsArgs = buildMysqlDumpCliArgs(
            maria, cfg, target, QStringLiteral("/tmp/maria.cnf"), true, true);
        QVERIFY(mariaTlsArgs.contains(QStringLiteral("--ssl")));
    }

    void sqlServerSchemaExportSupportsSpecialColumnsAndClarifiesUnsupported() {
        class MockSqlServerPayments final : public Database {
        public:
            bool includeEncrypted = false;
            bool includeBoundRule = false;
            bool includeMissingMask = false;
            bool snapshot = false;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("16.00.1000"); }
            QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
                return executeBound(sql, {}, limits, cancel);
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>& params, QueryLimits,
                                     const Cancellation&) override {
                auto rows = [](std::initializer_list<QVector<QVariant>> list) {
                    QueryResult r;
                    for (const auto& row : list)
                        r.rows.push_back(row);
                    return r;
                };
                if (sql.startsWith(QStringLiteral("SELECT DB_NAME(),CONVERT(int,SERVERPROPERTY")))
                    return rows({{QStringLiteral("salesdb"), 16, 3, 1}});
                if (sql.contains(QStringLiteral("snapshot_isolation_state")))
                    return rows({{1}});
                if (sql.startsWith(QStringLiteral("SET ")))
                    return {};
                if (sql == QLatin1String("BEGIN TRANSACTION;")) { snapshot = true; return {}; }
                if (sql == QLatin1String("ROLLBACK TRANSACTION;") ||
                    sql == QLatin1String("IF @@TRANCOUNT > 0 ROLLBACK TRANSACTION;")) { snapshot = false; return {}; }
                if (sql.startsWith(QStringLiteral("SELECT name FROM sys.schemas")) &&
                    params == QVector<QVariant>{QStringLiteral("finance")})
                    return rows({{QStringLiteral("finance")}});
                if (sql.startsWith(QStringLiteral("SELECT o.object_id,o.parent_object_id")))
                    return rows({{77, 0, QStringLiteral("finance"), QStringLiteral("payments"), QStringLiteral("U"), QStringLiteral("2026-01-01")}});
                if (sql.startsWith(QStringLiteral("SELECT DISTINCT CASE WHEN o.type='D'")))
                    return {};
                if (sql.startsWith(QStringLiteral("SELECT temporal_type,is_memory_optimized")))
                    return rows({{0, 0, 0}});
                if (sql.startsWith(QStringLiteral("SELECT c.name,t.name,c.max_length"))) {
                    QueryResult r;
                    // 0..26 standard columns + 27..41 extended columns
                    auto mkCol = [](const QString& name, const QString& typeName, int maxLen, int prec, int scale,
                                    int nullable, const QVariant& collation, int isColSet, int xmlColId, int isFs,
                                    int encType, int isUdt, int ruleId, int isMasked,
                                    const QString& typeSchema, int isAsm, int isTblType,
                                    const QString& baseType, int tMaxLen, int tPrec, int tScale, int tNull,
                                    const QVariant& maskFn, const QVariant& encDesc, const QVariant& encAlg,
                                    const QVariant& cekName, const QVariant& xscSchema, const QVariant& xscName,
                                    int isXmlDoc) {
                        return QVector<QVariant>{
                            name, typeName, maxLen, prec, scale, nullable, collation, 0, QVariant{}, 0,
                            QVariant{}, QVariant{}, QVariant{}, QVariant{}, 0, 0, 0,
                            isColSet, 0, 0, xmlColId, isFs, encType, isUdt, ruleId, 0, isMasked,
                            typeSchema, isAsm, isTblType, baseType, tMaxLen, tPrec, tScale, tNull,
                            maskFn, encDesc, encAlg, cekName, xscSchema, xscName, isXmlDoc
                        };
                    };
                    r.rows.push_back(mkCol(QStringLiteral("id"), QStringLiteral("bigint"), 8, 19, 0, 0, QVariant{},
                                           0, 0, 0, 0, 0, 0, 0, QStringLiteral("sys"), 0, 0,
                                           QStringLiteral("bigint"), 8, 19, 0, 0, QVariant{}, QVariant{}, QVariant{},
                                           QVariant{}, QVariant{}, QVariant{}, 0));
                    r.rows.push_back(mkCol(QStringLiteral("amount"), QStringLiteral("money_amount"), 9, 18, 2, 0,
                                           QStringLiteral("SQL_Latin1_General_CP1_CI_AS"),
                                           0, 0, 0, 0, 1, 0, 0, QStringLiteral("finance"), 0, 0,
                                           QStringLiteral("decimal"), 9, 18, 2, 0, QVariant{}, QVariant{}, QVariant{},
                                           QVariant{}, QVariant{}, QVariant{}, 0));
                    r.rows.push_back(mkCol(QStringLiteral("email"), QStringLiteral("nvarchar"), 200, 0, 0, 1, QVariant{},
                                           0, 0, 0, 0, 0, 0, 1, QStringLiteral("sys"), 0, 0,
                                           QStringLiteral("nvarchar"), 200, 0, 0, 1,
                                           includeMissingMask ? QVariant{} : QVariant(QStringLiteral("default()")),
                                           QVariant{}, QVariant{}, QVariant{}, QVariant{}, QVariant{}, 0));
                    r.rows.push_back(mkCol(QStringLiteral("payload"), QStringLiteral("xml"), -1, 0, 0, 1, QVariant{},
                                           0, 5, 0, 0, 0, 0, 0, QStringLiteral("sys"), 0, 0,
                                           QStringLiteral("xml"), -1, 0, 0, 1, QVariant{}, QVariant{}, QVariant{},
                                           QVariant{}, QStringLiteral("dbo"), QStringLiteral("PaySchema"), 0));
                    r.rows.push_back(mkCol(QStringLiteral("receipt"), QStringLiteral("varbinary"), -1, 0, 0, 1, QVariant{},
                                           0, 0, 1, 0, 0, 0, 0, QStringLiteral("sys"), 0, 0,
                                           QStringLiteral("varbinary"), -1, 0, 0, 1, QVariant{}, QVariant{}, QVariant{},
                                           QVariant{}, QVariant{}, QVariant{}, 0));
                    r.rows.push_back(mkCol(QStringLiteral("sparse_set"), QStringLiteral("xml"), -1, 0, 0, 1, QVariant{},
                                           1, 0, 0, 0, 0, 0, 0, QStringLiteral("sys"), 0, 0,
                                           QStringLiteral("xml"), -1, 0, 0, 1, QVariant{}, QVariant{}, QVariant{},
                                           QVariant{}, QVariant{}, QVariant{}, 0));
                    if (includeEncrypted) {
                        r.rows.push_back(mkCol(QStringLiteral("card_no"), QStringLiteral("nvarchar"), 64, 0, 0, 1, QVariant{},
                                               0, 0, 0, 1, 0, 0, 0, QStringLiteral("sys"), 0, 0,
                                               QStringLiteral("nvarchar"), 64, 0, 0, 1, QVariant{},
                                               QStringLiteral("DETERMINISTIC"),
                                               QStringLiteral("AEAD_AES_256_CBC_HMAC_SHA_256"),
                                               QStringLiteral("CEK_Finance"), QVariant{}, QVariant{}, 0));
                    }
                    if (includeBoundRule) {
                        r.rows.push_back(mkCol(QStringLiteral("legacy_code"), QStringLiteral("int"), 4, 10, 0, 1, QVariant{},
                                               0, 0, 0, 0, 0, 99, 0, QStringLiteral("sys"), 0, 0,
                                               QStringLiteral("int"), 4, 10, 0, 1, QVariant{}, QVariant{}, QVariant{},
                                               QVariant{}, QVariant{}, QVariant{}, 0));
                    }
                    return r;
                }
                if (sql.startsWith(QStringLiteral("SELECT c.name,t.name,c.is_identity"))) {
                    QueryResult r;
                    r.rows.push_back({QStringLiteral("id"), QStringLiteral("bigint"), 0, 0, 0, 0, 1, QStringLiteral("bigint"), 0, 0});
                    r.rows.push_back({QStringLiteral("amount"), QStringLiteral("money_amount"), 0, 0, 0, 0, 0, QStringLiteral("decimal"), 0, 0});
                    r.rows.push_back({QStringLiteral("email"), QStringLiteral("nvarchar"), 0, 0, 0, 0, 0, QStringLiteral("nvarchar"), 0, 0});
                    r.rows.push_back({QStringLiteral("sparse_set"), QStringLiteral("xml"), 0, 0, 0, 0, 0, QStringLiteral("xml"), 1, 0});
                    if (includeEncrypted)
                        r.rows.push_back({QStringLiteral("card_no"), QStringLiteral("nvarchar"), 0, 0, 0, 0, 0, QStringLiteral("nvarchar"), 0, 1});
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM sys.security_predicates")))
                    return {};
                if (sql.startsWith(QStringLiteral("SELECT [id], [amount], [email] FROM [finance].[payments]"))) {
                    QueryResult r;
                    r.columns = {QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("email")};
                    r.rows.push_back({QStringLiteral("1"), QStringLiteral("12.50"), QStringLiteral("a@example.com")});
                    return r;
                }
                if (sql.startsWith(QStringLiteral("SELECT i.index_id,i.name,i.type")) ||
                    sql.startsWith(QStringLiteral("SELECT name,definition,is_disabled")) ||
                    sql.startsWith(QStringLiteral("SELECT f.object_id,f.name,OBJECT_SCHEMA_NAME")) ||
                    sql.startsWith(QStringLiteral("SELECT c.name,CONVERT(nvarchar(4000),ep.value)")))
                    return {};
                throw std::runtime_error(("Unexpected SQL: " + sql).toStdString());
            }
        };

        MockSqlServerPayments db;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.database = QStringLiteral("salesdb");
        CatalogNode node;
        node.kind = QStringLiteral("schema");
        node.database = QStringLiteral("salesdb");
        node.schema = QStringLiteral("finance");

        // 1. Structure + data with UDT alias type, DDM, Typed XML, FILESTREAM, COLUMN_SET
        QByteArray outBytes;
        QBuffer outBuf(&outBytes);
        QVERIFY(outBuf.open(QIODevice::WriteOnly));
        writeSqlServerSchemaSql(db, profile, node, outBuf, {cancellation(), {}}, true);
        const QString sqlText = QString::fromUtf8(outBytes);
        const int typePos = sqlText.indexOf(QStringLiteral("IF TYPE_ID(N'[finance].[money_amount]') IS NULL CREATE TYPE [finance].[money_amount] FROM [decimal](18,2) NOT NULL;"));
        const int tablePos = sqlText.indexOf(QStringLiteral("CREATE TABLE [finance].[payments]"));
        QVERIFY2(typePos >= 0 && tablePos > typePos, qPrintable(sqlText));
        QVERIFY2(sqlText.contains(QStringLiteral("[amount] [finance].[money_amount] NOT NULL")), qPrintable(sqlText));
        QVERIFY(!sqlText.contains(QStringLiteral("[amount] [finance].[money_amount] COLLATE")));
        QVERIFY2(sqlText.contains(QStringLiteral("[email] [nvarchar](100) MASKED WITH (FUNCTION = 'default()') NULL")), qPrintable(sqlText));
        QVERIFY2(sqlText.contains(QStringLiteral("[payload] [xml](CONTENT [dbo].[PaySchema]) NULL")), qPrintable(sqlText));
        QVERIFY2(sqlText.contains(QStringLiteral("[receipt] [varbinary](max) FILESTREAM NULL")), qPrintable(sqlText));
        QVERIFY2(sqlText.contains(QStringLiteral("[sparse_set] [xml] COLUMN_SET FOR ALL_SPARSE_COLUMNS NULL")), qPrintable(sqlText));
        QVERIFY2(sqlText.contains(QStringLiteral("VALUES (1, 12.50, N'a@example.com')")), qPrintable(sqlText));
        const int insertPos = sqlText.indexOf(QStringLiteral("INSERT INTO [finance].[payments]"));
        QVERIFY(insertPos > tablePos);
        QVERIFY(!sqlText.mid(insertPos).contains(QStringLiteral("[sparse_set]")));

        // 2. Always Encrypted: structure-only succeeds, data export fails with clear reason
        db.includeEncrypted = true;
        QByteArray encBytes;
        QBuffer encBuf(&encBytes);
        QVERIFY(encBuf.open(QIODevice::WriteOnly));
        writeSqlServerSchemaSql(db, profile, node, encBuf, {cancellation(), {}}, false);
        const QString encSql = QString::fromUtf8(encBytes);
        QVERIFY2(encSql.contains(QStringLiteral("ENCRYPTED WITH (COLUMN_ENCRYPTION_KEY = [CEK_Finance], ENCRYPTION_TYPE = DETERMINISTIC, ALGORITHM = 'AEAD_AES_256_CBC_HMAC_SHA_256')")), qPrintable(encSql));

        QByteArray encDataBytes;
        QBuffer encDataBuf(&encDataBytes);
        QVERIFY(encDataBuf.open(QIODevice::WriteOnly));
        bool caughtEnc = false;
        try {
            writeSqlServerSchemaSql(db, profile, node, encDataBuf, {cancellation(), {}}, true);
        } catch (const std::exception& e) {
            caughtEnc = QString::fromUtf8(e.what()).contains(QStringLiteral("Always Encrypted"));
        }
        QVERIFY(caughtEnc);
        db.includeEncrypted = false;

        // 3. Bound rule: fails with specific message instead of generic 特殊字段
        db.includeBoundRule = true;
        QByteArray ruleBytes;
        QBuffer ruleBuf(&ruleBytes);
        QVERIFY(ruleBuf.open(QIODevice::WriteOnly));
        QString ruleErr;
        try {
            writeSqlServerSchemaSql(db, profile, node, ruleBuf, {cancellation(), {}}, false);
        } catch (const std::exception& e) {
            ruleErr = QString::fromUtf8(e.what());
        }
        QVERIFY2(ruleErr.contains(QStringLiteral("绑定了传统规则")), qPrintable(ruleErr));
        QVERIFY(!ruleErr.contains(QStringLiteral("特殊字段")));
    }

    void dumpOutputPathAutoNumberingAndCompoundExtensions() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString err;

        const QString sqlPath = dir.filePath(QStringLiteral("foo.sql"));
        const auto w0 = writeDumpOutputFiles(sqlPath, QByteArray("SELECT 1;\n"), 0, false, 6, false, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(w0, QStringList{QFileInfo(sqlPath).absoluteFilePath()});

        const auto w1 = writeDumpOutputFiles(sqlPath, QByteArray("SELECT 2;\n"), 0, false, 6, false, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        const QString sql1 = dir.filePath(QStringLiteral("foo(1).sql"));
        QCOMPARE(w1, QStringList{QFileInfo(sql1).absoluteFilePath()});

        const auto w2 = writeDumpOutputFiles(sqlPath, QByteArray("SELECT 3;\n"), 0, false, 6, false, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        const QString sql2 = dir.filePath(QStringLiteral("foo(2).sql"));
        QCOMPARE(w2, QStringList{QFileInfo(sql2).absoluteFilePath()});

        // Passing foo(1).sql directly advances to foo(3).sql since foo(2).sql exists
        const auto w3 = writeDumpOutputFiles(sql1, QByteArray("SELECT 4;\n"), 0, false, 6, false, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        const QString sql3 = dir.filePath(QStringLiteral("foo(3).sql"));
        QCOMPARE(w3, QStringList{QFileInfo(sql3).absoluteFilePath()});

        QFile f0(sqlPath), f1(sql1), f2(sql2), f3(sql3);
        QVERIFY(f0.open(QIODevice::ReadOnly) && f0.readAll() == "SELECT 1;\n");
        QVERIFY(f1.open(QIODevice::ReadOnly) && f1.readAll() == "SELECT 2;\n");
        QVERIFY(f2.open(QIODevice::ReadOnly) && f2.readAll() == "SELECT 3;\n");
        QVERIFY(f3.open(QIODevice::ReadOnly) && f3.readAll() == "SELECT 4;\n");

        // overwrite = true writes in place without creating (N)
        const auto wOver = writeDumpOutputFiles(sqlPath, QByteArray("SELECT 99;\n"), 0, false, 6, true, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(wOver, QStringList{QFileInfo(sqlPath).absoluteFilePath()});
        QFile fOver(sqlPath);
        QVERIFY(fOver.open(QIODevice::ReadOnly) && fOver.readAll() == "SELECT 99;\n");

        // Compound extension .sql.gz numbering
        const QString gzPath = dir.filePath(QStringLiteral("foo.sql"));
        const auto gz0 = writeDumpOutputFiles(gzPath, QByteArray("SELECT 1;\n"), 0, true, 6, false, &err);
        if (err.isEmpty()) {
            QCOMPARE(gz0.size(), 1);
            QVERIFY2(gz0.first().endsWith(QStringLiteral("foo.sql.gz")), qPrintable(gz0.first()));
            const auto gz1 = writeDumpOutputFiles(gzPath, QByteArray("SELECT 2;\n"), 0, true, 6, false, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(gz1.size(), 1);
            QVERIFY2(gz1.first().endsWith(QStringLiteral("foo(1).sql.gz")), qPrintable(gz1.first()));
            QFile gzFile(gz1.first());
            QVERIFY(gzFile.open(QIODevice::ReadOnly));
            QCOMPARE(gzFile.read(2), QByteArray("\x1f\x8b", 2));
        }

        // Split-by-object directory collision numbering
        DumpSplitBuckets buckets;
        buckets.sections[DumpStatementBucket::Tables] = "CREATE TABLE T1 (ID INT);\n";
        DumpContentOptions opts;
        const QString splitDir = dir.filePath(QStringLiteral("split_out"));
        const auto s0 = writeSplitObjectDirectory(splitDir, buckets, opts, false, 6, false, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(s0.size() >= 2);
        QVERIFY(QFileInfo::exists(QDir(splitDir).filePath(QStringLiteral("00_manifest.sql"))));

        const auto s1 = writeSplitObjectDirectory(splitDir, buckets, opts, false, 6, false, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(s1.size() >= 2);
        const QString splitDir1 = dir.filePath(QStringLiteral("split_out(1)"));
        QVERIFY(QFileInfo::exists(QDir(splitDir1).filePath(QStringLiteral("00_manifest.sql"))));
        QVERIFY(QFileInfo::exists(QDir(splitDir1).filePath(QStringLiteral("01_tables.sql"))));
    }

    void filterAndOrderDumpSqlHandlesCommentOnlyEmptySchema() {
        const QByteArray emptySchemaHeader =
            "-- Quesail DM8 schema structure and data export\n"
            "-- Prepare referenced schemas and storage before restoring.\n\n";

        for (bool includeStruct : {true, false}) {
            DumpContentOptions opts;
            opts.includeStructure = includeStruct;
            opts.includeData = true;
            const auto buckets = filterAndOrderDumpSql(emptySchemaHeader, sql::Dialect::Oracle, opts);
            QCOMPARE(buckets.combinedSql(true), emptySchemaHeader);
        }

        // Genuine malformed SQL with non-comment tokens must still throw
        DumpContentOptions opts;
        bool threw = false;
        try {
            (void)filterAndOrderDumpSql("SELECT 'unclosed", sql::Dialect::Oracle, opts);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        QVERIFY(threw);
    }

    void dumpDialogSingleFileModeSuggestsTimestampedFilename() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-path");
        profile.name = QStringLiteral("skylerx-dm8");
        profile.driver = DatabaseKind::Dameng;
        profile.user = QStringLiteral("SYSDBA");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 5236;

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("DAMENG");
        dbNode.name = QStringLiteral("DAMENG");

        DumpConfigDialog dlg(profile, {dbNode}, {dbNode}, localStorePath(dir.path()), nullptr, nullptr, true);
        auto* modeSelect = dlg.findChild<QComboBox*>(QStringLiteral("dumpOutputModeSelect"));
        auto* pathInput = dlg.findChild<QLineEdit*>(QStringLiteral("dumpOutputPathInput"));
        QVERIFY(modeSelect && pathInput);

        pathInput->setText(dir.path());
        const int singleIdx = modeSelect->findData(int(DumpOutputMode::SingleFile));
        QVERIFY(singleIdx >= 0);
        modeSelect->setCurrentIndex(singleIdx);
        QApplication::processEvents();

        const QString singlePath = pathInput->text();
        const QFileInfo singleFi(singlePath);
        QCOMPARE(singleFi.absolutePath(), QFileInfo(dir.path()).absoluteFilePath());
        static const QRegularExpression kExpected(QStringLiteral(R"(^skylerx-dm8-\d{14}\.sql$)"));
        QVERIFY2(kExpected.match(singleFi.fileName()).hasMatch(), qPrintable(singleFi.fileName()));

        const int perTargetIdx = modeSelect->findData(int(DumpOutputMode::PerTargetFile));
        QVERIFY(perTargetIdx >= 0);
        modeSelect->setCurrentIndex(perTargetIdx);
        QApplication::processEvents();
        QCOMPARE(QDir::cleanPath(pathInput->text()), QDir::cleanPath(QFileInfo(dir.path()).absoluteFilePath()));
    }

    void dumpPresetGroupedMultiSelectCompatibility() {
        QVector<DumpPreset> sel;
        sel = toggleDumpPresetSelection(sel, DumpPreset::SchemaBackup);
        sel = toggleDumpPresetSelection(sel, DumpPreset::LargeTableBoost);
        QCOMPARE(sel, (QVector<DumpPreset>{DumpPreset::SchemaBackup, DumpPreset::LargeTableBoost}));

        DumpConfig cfg;
        applyDumpPresets(cfg, sel, DatabaseKind::Dameng);
        QCOMPARE(cfg.level, DumpLevel::MultiSchema);
        QVERIFY(cfg.content.includeData);
        QVERIFY(cfg.compress);
        QCOMPARE(cfg.splitFileSizeMb, qint64(512));
        QCOMPARE(cfg.tableParallelism, 4);
        QCOMPARE(cfg.tablePool, 6);

        // Switching base preset clears previous base preset while keeping LargeTableBoost
        sel = toggleDumpPresetSelection(sel, DumpPreset::FullMigration);
        QCOMPARE(sel, (QVector<DumpPreset>{DumpPreset::FullMigration, DumpPreset::LargeTableBoost}));

        // StructureOnlySync conflicts with LargeTableBoost, keeps FullMigration
        sel = toggleDumpPresetSelection(sel, DumpPreset::StructureOnlySync);
        QCOMPARE(sel, (QVector<DumpPreset>{DumpPreset::FullMigration, DumpPreset::StructureOnlySync}));
        DumpConfig structCfg;
        applyDumpPresets(structCfg, sel, DatabaseKind::Dameng);
        QCOMPARE(structCfg.level, DumpLevel::FullDatabase);
        QVERIFY(!structCfg.content.includeData);
        QVERIFY(structCfg.content.includeGrants);

        // FilteredExtract conflicts with FullMigration and StructureOnlySync
        sel = toggleDumpPresetSelection(sel, DumpPreset::FilteredExtract);
        QCOMPARE(sel, (QVector<DumpPreset>{DumpPreset::FilteredExtract}));
        sel = toggleDumpPresetSelection(sel, DumpPreset::LargeTableBoost);
        QCOMPARE(sel, (QVector<DumpPreset>{DumpPreset::FilteredExtract, DumpPreset::LargeTableBoost}));
        DumpConfig filtCfg;
        applyDumpPresets(filtCfg, sel, DatabaseKind::Dameng);
        QCOMPARE(filtCfg.level, DumpLevel::Tables);
        QVERIFY(filtCfg.compress);

        // UI multi-select check: 模式级备份 + 大表加速 both stay checked, unchecking 大表加速 restores compress
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-preset");
        profile.name = QStringLiteral("dm-preset");
        profile.driver = DatabaseKind::Dameng;
        DumpConfigDialog dlg(profile, {}, {}, localStorePath(dir.path()), nullptr, nullptr, true);
        QPushButton* schemaBtn = nullptr;
        QPushButton* largeBtn = nullptr;
        for (auto* btn : dlg.findChildren<QPushButton*>()) {
            if (!btn->property("dumpPresetChip").toBool()) continue;
            const auto p = static_cast<DumpPreset>(btn->property("dumpPreset").toInt());
            if (p == DumpPreset::SchemaBackup) schemaBtn = btn;
            if (p == DumpPreset::LargeTableBoost) largeBtn = btn;
        }
        QVERIFY(schemaBtn && largeBtn);
        schemaBtn->click();
        QApplication::processEvents();
        QVERIFY(!dlg.currentConfig().compress);
        largeBtn->click();
        QApplication::processEvents();
        QVERIFY(schemaBtn->isChecked() && largeBtn->isChecked());
        QVERIFY(dlg.currentConfig().compress);
        largeBtn->click();
        QApplication::processEvents();
        QVERIFY(schemaBtn->isChecked() && !largeBtn->isChecked());
        QVERIFY(!dlg.currentConfig().compress);
    }

    void dumpTaskSnapshotRoundTripRedactsPasswordAndRestoresDialog() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        DumpTaskSnapshot snap;
        snap.profileId = QStringLiteral("prof-dm-1");
        snap.hasStartedRun = true;
        snap.config.level = DumpLevel::MultiSchema;
        snap.config.outputPath = dir.path();
        snap.config.encrypt = true;
        snap.config.encryptPassword = QStringLiteral("NEVER_PERSIST_THIS_SECRET");

        DumpTargetItem t0;
        t0.database = QStringLiteral("DAMENG");
        t0.schema = QStringLiteral("S1");
        t0.isSchema = true;
        DumpTargetItem t1 = t0;
        t1.schema = QStringLiteral("S2");
        t1.includeData = false;
        snap.config.targets = {t0, t1};

        DumpTargetProgress r0;
        r0.targetIndex = 0;
        r0.targetLabel = t0.label();
        r0.state = DumpTargetRunState::Succeeded;
        r0.phase = QStringLiteral("已完成");
        r0.outputFiles = {dir.filePath(QStringLiteral("s1.sql"))};
        DumpTargetProgress r1;
        r1.targetIndex = 1;
        r1.targetLabel = t1.label();
        r1.state = DumpTargetRunState::Failed;
        r1.phase = QStringLiteral("失败");
        r1.error = QStringLiteral("permission denied");
        snap.targetResults = {r0, r1};

        const QJsonObject json = dumpTaskSnapshotToJson(snap);
        const QByteArray compact = QJsonDocument(json).toJson(QJsonDocument::Compact);
        QVERIFY(!compact.contains("NEVER_PERSIST_THIS_SECRET"));

        const auto loaded = dumpTaskSnapshotFromJson(QJsonDocument::fromJson(compact).object());
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->profileId, QStringLiteral("prof-dm-1"));
        QVERIFY(loaded->config.encryptPassword.isEmpty());
        QCOMPARE(loaded->config.targets.size(), 2);
        QVERIFY(loaded->config.targets[0].includeData);
        QVERIFY(!loaded->config.targets[1].includeData);
        QCOMPARE(loaded->targetResults.size(), 2);
        QCOMPARE(loaded->targetResults[1].state, DumpTargetRunState::Failed);
        QCOMPARE(loaded->targetResults[1].error, QStringLiteral("permission denied"));

        ConnectionProfile profile;
        profile.id = QStringLiteral("prof-dm-1");
        profile.name = QStringLiteral("dm");
        profile.driver = DatabaseKind::Dameng;
        QPointer<DumpConfigDialog> dlg = new DumpConfigDialog(
            profile, {}, {}, localStorePath(dir.path()), nullptr, nullptr, true);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->restoreFromSnapshot(*loaded, QStringLiteral("task-123"));
        dlg->show();
        QApplication::processEvents();

        auto* retryBtn = dlg->findChild<QPushButton*>(QStringLiteral("dumpRetryFailedBtn"));
        QVERIFY(retryBtn && retryBtn->isEnabled());
        QVERIFY(!dlg->testAttribute(Qt::WA_DeleteOnClose));

        dlg->close();
        QApplication::processEvents();
        QVERIFY(dlg != nullptr); // Hidden, NOT destroyed!
        QVERIFY(!dlg->isVisible());
        delete dlg;
    }
};

QTEST_MAIN(DumpConfigTest)
#include "dump_config_test.moc"
