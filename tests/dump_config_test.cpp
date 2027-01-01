// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_config_dialog.hpp"
#include "theme_style.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/local_store.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/pgwire_export.hpp"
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
        QVERIFY(my.supportsParallel && my.supportsTableParallel && my.supportsNativeQueryFilter && !my.supportsNativeEncryption);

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
        tpl.config.excludeTablePatterns = QStringList{QStringLiteral("tmp_*"), QStringLiteral("log_*")};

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
        cfg.excludeTablePatterns = QStringList{QStringLiteral("tmp_*")};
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
                    r.columns = QStringList{QStringLiteral("V")};
                    r.rows = {{1}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FETCH_CLOB"))) {
                    r.columns = QStringList{QStringLiteral("D")};
                    if (fetched++ == 0)
                        r.rows = {{QStringLiteral("CREATE TABLE \"S\".\"ORDERS\" (\"ID\" INT)")}};
                    else
                        r.rows = {{QVariant{}}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TABLES"))) {
                    r.columns = QStringList{QStringLiteral("TABLE_NAME")};
                    r.rows = {{QStringLiteral("ORDERS")}, {QStringLiteral("TMP_LOG")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLS"))) {
                    r.columns = QStringList{QStringLiteral("C"), QStringLiteral("T"), QStringLiteral("V"), QStringLiteral("H")};
                    r.rows = {{QStringLiteral("ID"), QStringLiteral("INT"), QStringLiteral("NO"), QStringLiteral("NO")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.SYSCOLUMNS")))
                    return r;
                if (sql.contains(QStringLiteral("FROM \"S\".\"ORDERS\""))) {
                    r.columns = QStringList{QStringLiteral("ID")};
                    r.columnTypes = QStringList{QStringLiteral("INT")};
                    r.rows = {{7}};
                    return r;
                }
                return r;
            }
        } dmDb;

        DamengSchemaExportOptions dmOpts;
        dmOpts.includeData = true;
        dmOpts.excludeTablePatterns = QStringList{QStringLiteral("TMP_*")};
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
        cfg.excludeTablePatterns = QStringList{QStringLiteral("tmp_log"), QStringLiteral("skip_*")};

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
        QVERIFY(args.contains(QStringLiteral("--column-statistics=0")));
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
                    r.columns = QStringList{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("email")};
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

    void damengSchemaExportSplitsBodiesOrdersDepsSkipsMtabAndStripsSchema() {
        // 1. Direct lexical schema stripping preserves string literals & suffix identifiers.
        const QByteArray stripped = stripDamengSchemaQualifier(
            QByteArrayLiteral("SELECT DM_DEMO.SEQ_DEMO.NEXTVAL, 'DM_DEMO.keep', OTHER.DM_DEMO.COL FROM \"DM_DEMO\".\"T_ORDER\""),
            QStringLiteral("DM_DEMO"));
        QVERIFY2(stripped.contains("SELECT SEQ_DEMO.NEXTVAL"), stripped.constData());
        QVERIFY2(stripped.contains("'DM_DEMO.keep'"), stripped.constData());
        QVERIFY2(stripped.contains("OTHER.DM_DEMO.COL"), stripped.constData());
        QVERIFY2(stripped.contains("FROM \"T_ORDER\""), stripped.constData());
        QVERIFY2(!stripped.contains("FROM \"DM_DEMO\"."), stripped.constData());

        // 2. Full DM_DEMO-style broken FETCH_CLOB order export.
        struct MockDmDemoDb final : Database {
            int fetchIdx = 0;
            QStringList items = {
                // Combined PACKAGE spec + BODY in single CLOB (no '/' separator)
                QStringLiteral(
                    "CREATE OR REPLACE PACKAGE DM_DEMO.PKG_ORDER_BIZ AS\n"
                    "    PROCEDURE P_CHANGE_STATUS(P_ORDER_ID IN BIGINT);\n"
                    "END PKG_ORDER_BIZ;\n\n"
                    "CREATE OR REPLACE PACKAGE BODY DM_DEMO.PKG_ORDER_BIZ AS\n"
                    "    PROCEDURE P_CHANGE_STATUS(P_ORDER_ID IN BIGINT) IS\n"
                    "    BEGIN\n"
                    "        UPDATE DM_DEMO.T_ORDER SET STATUS = 'PAID' WHERE ORDER_ID = P_ORDER_ID;\n"
                    "    END;\n"
                    "END PKG_ORDER_BIZ;"),
                // Collection TYPE before object TYPE
                QStringLiteral("CREATE OR REPLACE TYPE DM_DEMO.TY_ORDER_SUMMARY_TAB AS TABLE OF DM_DEMO.TY_ORDER_SUMMARY;"),
                // Combined TYPE spec + TYPE BODY in single CLOB
                QStringLiteral(
                    "CREATE OR REPLACE TYPE DM_DEMO.TY_ORDER_SUMMARY AS OBJECT (\n"
                    "    ORDER_NO VARCHAR(32),\n"
                    "    MEMBER FUNCTION GET_AMT RETURN DECIMAL\n"
                    ");\n\n"
                    "-- 对象类型体\n"
                    "CREATE OR REPLACE TYPE BODY DM_DEMO.TY_ORDER_SUMMARY AS\n"
                    "    MEMBER FUNCTION GET_AMT RETURN DECIMAL IS\n"
                    "    BEGIN\n"
                    "        RETURN 0;\n"
                    "    END;\n"
                    "END;"),
                QStringLiteral("CREATE SEQUENCE \"DM_DEMO\".\"SEQ_DEMO\" INCREMENT BY 1 START WITH 10000;"),
                QStringLiteral("CREATE MATERIALIZED VIEW DM_DEMO.MV_CUSTOMER_ORDER_STAT AS SELECT CUSTOMER_ID FROM DM_DEMO.T_CUSTOMER;"),
                QStringLiteral("CREATE OR REPLACE VIEW DM_DEMO.V_ORDER_DETAIL_SUMMARY AS SELECT ORDER_ID FROM DM_DEMO.T_ORDER;"),
                // Child tables BEFORE parent tables
                QStringLiteral(
                    "CREATE TABLE \"DM_DEMO\".\"T_ORDER_ITEM\" (\n"
                    "\"ITEM_ID\" BIGINT IDENTITY(1,1) NOT NULL,\n"
                    "\"ORDER_ID\" BIGINT NOT NULL,\n"
                    "\"PRODUCT_ID\" BIGINT NOT NULL,\n"
                    "CONSTRAINT \"FK_ITEM_ORDER\" FOREIGN KEY(\"ORDER_ID\") REFERENCES \"DM_DEMO\".\"T_ORDER\"(\"ORDER_ID\"),\n"
                    "CONSTRAINT \"FK_ITEM_PRODUCT\" FOREIGN KEY(\"PRODUCT_ID\") REFERENCES \"DM_DEMO\".\"T_PRODUCT\"(\"PRODUCT_ID\"));"),
                QStringLiteral(
                    "CREATE TABLE \"DM_DEMO\".\"T_ORDER\" (\n"
                    "\"ORDER_ID\" BIGINT IDENTITY(1,1) NOT NULL,\n"
                    "\"CUSTOMER_ID\" BIGINT NOT NULL,\n"
                    "\"NOTE\" VARCHAR(64),\n"
                    "CONSTRAINT \"FK_ORDER_CUSTOMER\" FOREIGN KEY(\"CUSTOMER_ID\") REFERENCES \"DM_DEMO\".\"T_CUSTOMER\"(\"CUSTOMER_ID\"));"),
                QStringLiteral("CREATE TABLE \"DM_DEMO\".\"T_PRODUCT\" (\"PRODUCT_ID\" BIGINT PRIMARY KEY);"),
                QStringLiteral("CREATE TABLE \"DM_DEMO\".\"T_CUSTOMER\" (\"CUSTOMER_ID\" BIGINT PRIMARY KEY);"),
                // Internal MView backing table & wrapped trigger (must be skipped!)
                QStringLiteral("CREATE TABLE \"DM_DEMO\".\"MTAB$_MV_CUSTOMER_ORDER_STAT\" (\"CUSTOMER_ID\" BIGINT);"),
                QStringLiteral("CREATE OR REPLACE TRIGGER \"DM_DEMO\".MTRG_REFRESH_MVIEW_1248 WRAPPED 'ABCDEF';"),
                QStringLiteral(
                    "CREATE OR REPLACE TRIGGER DM_DEMO.TRG_ORDER_STATUS_AUDIT\n"
                    "AFTER UPDATE ON DM_DEMO.T_ORDER FOR EACH ROW\n"
                    "BEGIN\n"
                    "    NULL;\n"
                    "END;"),
            };
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& c) override {
                return executeBound(sql, {}, limits, c);
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>& params, QueryLimits, const Cancellation&) override {
                QueryResult r;
                if (sql.startsWith(QStringLiteral("SET SCHEMA")) || sql.contains(QStringLiteral("SET_FILTER")) ||
                    sql.contains(QStringLiteral("SET_COUNT")) || sql.contains(QStringLiteral("CLOSE")))
                    return r;
                if (sql.contains(QStringLiteral("SCHEMA_EXPORT")) || sql.contains(QStringLiteral("ADD_TRANSFORM"))) {
                    r.columns = QStringList{QStringLiteral("V")};
                    r.rows = {{1}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FETCH_CLOB"))) {
                    r.columns = QStringList{QStringLiteral("D")};
                    r.rows = fetchIdx < items.size() ? QVector<QVector<QVariant>>{{items[fetchIdx++]}} : QVector<QVector<QVariant>>{{QVariant{}}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TABLES"))) {
                    r.columns = QStringList{QStringLiteral("TABLE_NAME")};
                    r.rows = {{QStringLiteral("MTAB$_MV_CUSTOMER_ORDER_STAT")}, {QStringLiteral("T_ORDER_ITEM")},
                              {QStringLiteral("T_ORDER")}, {QStringLiteral("T_PRODUCT")}, {QStringLiteral("T_CUSTOMER")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.ALL_CONSTRAINTS")))
                    return r;
                if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLS"))) {
                    const QString tbl = params.value(1).toString();
                    r.columns = QStringList{QStringLiteral("C"), QStringLiteral("T"), QStringLiteral("V"), QStringLiteral("H")};
                    if (tbl == QLatin1String("T_ORDER") || tbl == QLatin1String("T_ORDER_ITEM")) {
                        r.rows = {{QStringLiteral("ID"), QStringLiteral("BIGINT"), QStringLiteral("NO"), QStringLiteral("NO")},
                                  {QStringLiteral("REF_ID"), QStringLiteral("BIGINT"), QStringLiteral("NO"), QStringLiteral("NO")},
                                  {QStringLiteral("NOTE"), QStringLiteral("VARCHAR"), QStringLiteral("NO"), QStringLiteral("NO")}};
                    } else {
                        r.rows = {{QStringLiteral("ID"), QStringLiteral("BIGINT"), QStringLiteral("NO"), QStringLiteral("NO")}};
                    }
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM SYS.SYSCOLUMNS")))
                    return r;
                if (sql.contains(QStringLiteral("FROM \"DM_DEMO\".\"T_CUSTOMER\""))) {
                    r.columns = QStringList{QStringLiteral("CUSTOMER_ID")}; r.columnTypes = QStringList{QStringLiteral("BIGINT")}; r.rows = {{1}}; return r;
                }
                if (sql.contains(QStringLiteral("FROM \"DM_DEMO\".\"T_PRODUCT\""))) {
                    r.columns = QStringList{QStringLiteral("PRODUCT_ID")}; r.columnTypes = QStringList{QStringLiteral("BIGINT")}; r.rows = {{1}}; return r;
                }
                if (sql.contains(QStringLiteral("FROM \"DM_DEMO\".\"T_ORDER_ITEM\""))) {
                    r.columns = QStringList{QStringLiteral("ITEM_ID"), QStringLiteral("CUSTOMER_ID"), QStringLiteral("NOTE")};
                    r.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
                    r.rows = {{1, 1, QStringLiteral("ok")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM \"DM_DEMO\".\"T_ORDER\""))) {
                    r.columns = QStringList{QStringLiteral("ORDER_ID"), QStringLiteral("CUSTOMER_ID"), QStringLiteral("NOTE")};
                    r.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
                    r.rows = {{1, 1, QStringLiteral("DM_DEMO.keep")}};
                    return r;
                }
                return r;
            }
        } dmDb;

        DamengSchemaExportOptions opts;
        opts.includeStructure = true;
        opts.includeData = true;
        opts.includeViews = true;
        opts.includeRoutines = true;
        opts.includeTriggers = true;
        opts.includeConstraints = true;
        opts.includeIndexes = true;
        opts.cycleFreeOrder = true;
        opts.omitSchemaQualifier = true;

        QBuffer buf;
        QVERIFY(buf.open(QIODevice::WriteOnly));
        writeDamengSchemaSql(dmDb, QStringLiteral("DM_DEMO"), buf, {cancellation(), {}}, opts);
        const QByteArray out = buf.data();
        const QString text = QString::fromUtf8(out);

        // Internal MView backing objects must be completely excluded.
        QVERIFY(!text.contains(QStringLiteral("MTAB$_MV_CUSTOMER_ORDER_STAT")));
        QVERIFY(!text.contains(QStringLiteral("MTRG_REFRESH_MVIEW_1248")));

        // Verify string literal preserved, while no DM_DEMO. qualifier leaks outside string literals/comments.
        QVERIFY2(text.contains(QStringLiteral("'DM_DEMO.keep'")), qPrintable(text));
        const auto lexed = sql::lex(std::string_view(out.constData(), std::size_t(out.size())), sql::Dialect::Oracle);
        for (const auto& t : lexed.tokens) {
            if (t.kind == sql::TokenKind::Comment || t.kind == sql::TokenKind::String)
                continue;
            const QString tok = QString::fromUtf8(out.constData() + t.begin, qsizetype(t.end - t.begin));
            QVERIFY2(tok.compare(QStringLiteral("DM_DEMO"), Qt::CaseInsensitive) != 0 &&
                         tok.compare(QStringLiteral("\"DM_DEMO\""), Qt::CaseInsensitive) != 0,
                     qPrintable(QStringLiteral("Unexpected schema qualifier in output:\n") + text));
        }

        // Verify strict dependency ordering.
        const int posSeq = text.indexOf(QStringLiteral("CREATE SEQUENCE \"SEQ_DEMO\""));
        const int posTypeBase = text.indexOf(QStringLiteral("CREATE OR REPLACE TYPE TY_ORDER_SUMMARY AS OBJECT"));
        const int posTypeTab = text.indexOf(QStringLiteral("CREATE OR REPLACE TYPE TY_ORDER_SUMMARY_TAB"));
        const int posCust = text.indexOf(QStringLiteral("CREATE TABLE \"T_CUSTOMER\""));
        const int posProd = text.indexOf(QStringLiteral("CREATE TABLE \"T_PRODUCT\""));
        const int posOrder = text.indexOf(QStringLiteral("CREATE TABLE \"T_ORDER\""));
        const int posItem = text.indexOf(QStringLiteral("CREATE TABLE \"T_ORDER_ITEM\""));
        const int posView = text.indexOf(QStringLiteral("CREATE OR REPLACE VIEW V_ORDER_DETAIL_SUMMARY"));
        const int posTypeBody = text.indexOf(QStringLiteral("CREATE OR REPLACE TYPE BODY TY_ORDER_SUMMARY"));
        const int posPkgSpec = text.indexOf(QStringLiteral("CREATE OR REPLACE PACKAGE PKG_ORDER_BIZ"));
        const int posPkgBody = text.indexOf(QStringLiteral("CREATE OR REPLACE PACKAGE BODY PKG_ORDER_BIZ"));
        const int posInsCust = text.indexOf(QStringLiteral("INSERT INTO \"T_CUSTOMER\""));
        const int posInsOrder = text.indexOf(QStringLiteral("INSERT INTO \"T_ORDER\""));
        const int posInsItem = text.indexOf(QStringLiteral("INSERT INTO \"T_ORDER_ITEM\""));
        const int posMview = text.indexOf(QStringLiteral("CREATE MATERIALIZED VIEW MV_CUSTOMER_ORDER_STAT"));
        const int posTrg = text.indexOf(QStringLiteral("CREATE OR REPLACE TRIGGER TRG_ORDER_STATUS_AUDIT"));
        QVERIFY2(posSeq >= 0 && posSeq < posTypeBase && posTypeBase < posTypeTab &&
                     posTypeTab < posCust && posTypeTab < posProd &&
                     posCust < posOrder && posOrder < posItem && posProd < posItem &&
                     posItem < posView && posView < posTypeBody &&
                     posTypeBody < posPkgSpec && posPkgSpec < posPkgBody &&
                     posPkgBody < posInsCust && posInsCust < posInsOrder && posInsOrder < posInsItem &&
                     posInsItem < posMview && posMview < posTrg,
                 qPrintable(text));

        // Verify splitStatements cleanly parses EVERY statement in the generated script.
        const auto spans = sql::splitStatements(
            std::string_view(out.constData(), std::size_t(out.size())), sql::Dialect::Oracle);
        QVERIFY2(spans.size() >= 18, qPrintable(QString::number(spans.size())));
    }

    void tablesFolderExposesDumpAndDefaultsToTablesOnly() {
        for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL, DatabaseKind::SQLite,
                                DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::SQLServer,
                                DatabaseKind::DuckDb, DatabaseKind::Firebird}) {
            const auto actions = nodeActions(QStringLiteral("tables"), false, kind);
            QVERIFY2(actions.contains(NodeAction::DumpDatabaseSql),
                     qPrintable(QStringLiteral("Missing DumpDatabaseSql for %1").arg(databaseKindKey(kind))));
        }

        // Unsupported drivers must not expose DumpDatabaseSql on tables folder.
        QVERIFY(!nodeActions(QStringLiteral("tables"), false, DatabaseKind::Access).contains(NodeAction::DumpDatabaseSql));
        QVERIFY(!nodeActions(QStringLiteral("tables"), false, DatabaseKind::Databend).contains(NodeAction::DumpDatabaseSql));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // Schema-level database (PostgreSQL) preselects schema and checks only table options.
        {
            ConnectionProfile pg;
            pg.id = QStringLiteral("pg-tables-dump");
            pg.name = QStringLiteral("pg");
            pg.driver = DatabaseKind::PostgreSQL;
            CatalogNode dbNode;
            dbNode.kind = QStringLiteral("database");
            dbNode.database = QStringLiteral("mydb");
            dbNode.name = QStringLiteral("mydb");
            CatalogNode scNode;
            scNode.kind = QStringLiteral("schema");
            scNode.database = QStringLiteral("mydb");
            scNode.schema = QStringLiteral("public");
            scNode.name = QStringLiteral("public");
            CatalogNode tablesNode;
            tablesNode.kind = QStringLiteral("tables");
            tablesNode.database = QStringLiteral("mydb");
            tablesNode.schema = QStringLiteral("public");
            tablesNode.name = QStringLiteral("表");

            DumpConfigDialog dlg(pg, {dbNode, scNode}, {tablesNode}, localStorePath(dir.path()), nullptr, nullptr, true);
            const auto cfg = dlg.currentConfig();
            QCOMPARE(cfg.level, DumpLevel::MultiSchema);
            QCOMPARE(cfg.targets.size(), 1);
            QVERIFY(dlg.isNextButtonEnabled());
            QVERIFY(cfg.content.includeStructure);
            QVERIFY(cfg.content.includeData);
            QVERIFY(cfg.content.includeIndexes);
            QVERIFY(cfg.content.includeConstraints);
            QVERIFY(!cfg.content.includeTriggers);
            QVERIFY(!cfg.content.includeViews);
            QVERIFY(!cfg.content.includeRoutines);
            QVERIFY(!cfg.content.includeGrants);
        }

        // Database-level engine (SQLite / MySQL) preselects database and checks only table options.
        {
            ConnectionProfile sqlite;
            sqlite.id = QStringLiteral("sqlite-tables-dump");
            sqlite.name = QStringLiteral("sqlite");
            sqlite.driver = DatabaseKind::SQLite;
            sqlite.database = dir.filePath(QStringLiteral("demo.db"));
            CatalogNode tablesNode;
            tablesNode.kind = QStringLiteral("tables");
            tablesNode.database = QStringLiteral("main");
            tablesNode.name = QStringLiteral("表");

            DumpConfigDialog dlg(sqlite, {}, {tablesNode}, localStorePath(dir.path()), nullptr, nullptr, false);
            const auto cfg = dlg.currentConfig();
            QCOMPARE(cfg.level, DumpLevel::FullDatabase);
            QCOMPARE(cfg.targets.size(), 1);
            QVERIFY(dlg.isNextButtonEnabled());
            QVERIFY(cfg.content.includeStructure);
            QVERIFY(!cfg.content.includeData);
            QVERIFY(cfg.content.includeIndexes);
            QVERIFY(cfg.content.includeConstraints);
            QVERIFY(!cfg.content.includeTriggers);
            QVERIFY(!cfg.content.includeViews);
            QVERIFY(!cfg.content.includeRoutines);
            QVERIFY(!cfg.content.includeGrants);
        }

        // filterAndOrderDumpSql with tables-only options drops views, triggers, and routines.
        const QByteArray rawDump = QByteArrayLiteral(
            "CREATE TABLE items (id INT PRIMARY KEY, name TEXT);\n"
            "CREATE INDEX idx_items_name ON items(name);\n"
            "INSERT INTO items VALUES (1, 'a');\n"
            "CREATE VIEW v_items AS SELECT id FROM items;\n"
            "CREATE TRIGGER trg_items AFTER INSERT ON items BEGIN SELECT 1; END;\n");
        DumpContentOptions opts;
        opts.includeStructure = true;
        opts.includeData = true;
        opts.includeIndexes = true;
        opts.includeConstraints = true;
        opts.includeTriggers = false;
        opts.includeViews = false;
        opts.includeRoutines = false;
        opts.includeGrants = false;
        const auto buckets = filterAndOrderDumpSql(rawDump, sql::Dialect::SQLite, opts, {}, {});
        const QByteArray combined = buckets.combinedSql(true);
        QVERIFY(combined.contains("CREATE TABLE items"));
        QVERIFY(combined.contains("CREATE INDEX idx_items_name"));
        QVERIFY(combined.contains("INSERT INTO items"));
        QVERIFY(!combined.contains("CREATE VIEW v_items"));
        QVERIFY(!combined.contains("CREATE TRIGGER trg_items"));
    }

    void cassandraConfigurableDumpSupport() {
        const auto casCap = dumpCapabilitiesFor(DatabaseKind::Cassandra);
        const auto scyllaCap = dumpCapabilitiesFor(DatabaseKind::ScyllaDb);
        QVERIFY(casCap.supportsSchemaLevel && casCap.supportsParallel && !casCap.supportsTableParallel);
        QVERIFY(casCap.supportsNativeQueryFilter && casCap.supportsNativeCompression && !casCap.supportsNativeEncryption);
        QCOMPARE(casCap.nativeCliTool, QStringLiteral("Quesail CQL"));
        QCOMPARE(scyllaCap.nativeCliTool, QStringLiteral("Quesail CQL"));

        ConnectionProfile profile;
        profile.driver = DatabaseKind::Cassandra;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 9042;
        profile.password = QStringLiteral("SUPER_SECRET_PASSWORD");
        DumpConfig cfg;
        cfg.content.includeStructure = true;
        cfg.content.includeData = true;
        cfg.globalWhereClause = QStringLiteral("WHERE status = 'active'");
        cfg.compress = true;
        cfg.outputPath = QStringLiteral("/tmp/demo.sql.gz");
        DumpTargetItem t;
        t.schema = QStringLiteral("demo");
        t.isSchema = true;
        cfg.targets.append(t);
        const QString preview = buildDumpCliPreview(profile, cfg);
        QVERIFY(preview.contains(QStringLiteral("Quesail CQL Dump")));
        QVERIFY(preview.contains(QStringLiteral("INSERT JSON")));
        QVERIFY(preview.contains(QStringLiteral("--keyspaces=demo")));
        QVERIFY(!preview.contains(QStringLiteral("SUPER_SECRET_PASSWORD")));

        const QString insertStmt = buildCqlInsertJsonStatement(
            DatabaseKind::Cassandra, QStringLiteral("demo"), QStringLiteral("users"),
            QStringLiteral("{\"id\":\"u1\",\"name\":\"O'Brien\"}"));
        QCOMPARE(insertStmt, QStringLiteral("INSERT INTO \"demo\".\"users\" JSON '{\"id\":\"u1\",\"name\":\"O''Brien\"}';"));

        const QByteArray rawCql = QByteArrayLiteral(
            "CREATE KEYSPACE demo WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1};\n"
            "CREATE TYPE demo.addr (city text, zip text);\n"
            "CREATE TABLE IF NOT EXISTS demo.users (id uuid PRIMARY KEY, home frozen<demo.addr>);\n"
            "CREATE MATERIALIZED VIEW demo.users_by_home AS SELECT * FROM demo.users WHERE home IS NOT NULL PRIMARY KEY (home, id);\n"
            "CREATE FUNCTION demo.fn_noop(x int) RETURNS NULL ON NULL INPUT RETURNS int LANGUAGE java AS 'return x;';\n"
            "CREATE AGGREGATE demo.agg_noop(int) SFUNC fn_noop STYPE int;\n"
            "CREATE INDEX idx_users_home ON demo.users (home);\n"
            "INSERT INTO \"demo\".\"users\" JSON '{\"id\":\"1\"}';\n"
            "CREATE TRIGGER trg_users ON demo.users USING 'org.example.Noop';\n");

        DumpContentOptions fullOpts;
        fullOpts.includeStructure = true;
        fullOpts.includeData = true;
        fullOpts.includeIndexes = true;
        fullOpts.includeConstraints = true;
        fullOpts.includeTriggers = true;
        fullOpts.includeViews = true;
        fullOpts.includeRoutines = true;
        fullOpts.includeGrants = false;
        fullOpts.cycleFreeOrder = true;
        fullOpts.omitSchemaQualifier = false;
        const QByteArray ordered = filterAndOrderDumpSql(
            rawCql, sql::Dialect::Cassandra, fullOpts, {}, {}, QStringLiteral("demo")).combinedSql(true);
        const auto pos = [&](const char* needle) { return ordered.indexOf(needle); };
        QVERIFY(pos("CREATE KEYSPACE") >= 0);
        QVERIFY(pos("CREATE TYPE") > pos("CREATE KEYSPACE"));
        QVERIFY(pos("CREATE TABLE") > pos("CREATE TYPE"));
        QVERIFY(pos("CREATE MATERIALIZED VIEW") > pos("CREATE TABLE"));
        QVERIFY(pos("CREATE FUNCTION") > pos("CREATE MATERIALIZED VIEW"));
        QVERIFY(pos("CREATE AGGREGATE") > pos("CREATE FUNCTION"));
        QVERIFY(pos("CREATE INDEX") > pos("CREATE AGGREGATE"));
        QVERIFY(pos("INSERT INTO") > pos("CREATE INDEX"));
        QVERIFY(pos("CREATE TRIGGER") > pos("INSERT INTO"));

        DumpContentOptions schemaOnlyOpts = fullOpts;
        schemaOnlyOpts.includeData = false;
        schemaOnlyOpts.omitSchemaQualifier = true;
        const QByteArray rewritten = filterAndOrderDumpSql(
            rawCql, sql::Dialect::Cassandra, schemaOnlyOpts, {}, {}, QStringLiteral("demo")).combinedSql(true);
        QVERIFY(!rewritten.contains("CREATE KEYSPACE"));
        QVERIFY(!rewritten.contains("INSERT INTO"));
        QVERIFY(!rewritten.contains("demo.users"));
        QVERIFY(rewritten.contains("CREATE TABLE IF NOT EXISTS users"));
    }

    void postgresqlExportAllowsStandardDriverAndFiltersSystemDbs() {
        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("navidog_probe");
        dbNode.name = QStringLiteral("navidog_probe");

        CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.database = QStringLiteral("navidog_probe");
        schemaNode.schema = QStringLiteral("public");
        schemaNode.name = QStringLiteral("public");

        CatalogNode tableNode;
        tableNode.kind = QStringLiteral("table");
        tableNode.database = QStringLiteral("navidog_probe");
        tableNode.schema = QStringLiteral("public");
        tableNode.object = tableNode.name = QStringLiteral("orders");

        CatalogNode template1Node;
        template1Node.kind = QStringLiteral("database");
        template1Node.database = QStringLiteral("template1");
        template1Node.name = QStringLiteral("template1");

        QCOMPARE(pgwireDumpArguments(DatabaseKind::PostgreSQL, dbNode, true), QStringList{QStringLiteral("--create")});
        QCOMPARE(pgwireDumpArguments(DatabaseKind::PostgreSQL, dbNode, false),
                 (QStringList{QStringLiteral("--create"), QStringLiteral("--schema-only")}));
        QCOMPARE(pgwireDumpArguments(DatabaseKind::PostgreSQL, schemaNode, true),
                 (QStringList{QStringLiteral("--strict-names"), QStringLiteral("--schema"), QStringLiteral("\"public\"")}));
        QCOMPARE(pgwireDumpArguments(DatabaseKind::PostgreSQL, tableNode, false),
                 (QStringList{QStringLiteral("--strict-names"), QStringLiteral("--table"),
                              QStringLiteral("\"public\".\"orders\""), QStringLiteral("--schema-only")}));

        bool template1Rejected = false;
        try {
            (void)pgwireDumpArguments(DatabaseKind::PostgreSQL, template1Node, true);
        } catch (const std::exception& ex) {
            template1Rejected = QString::fromUtf8(ex.what()) == QStringLiteral("请选择用户对象。");
        }
        QVERIFY(template1Rejected);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString existingFile = dir.filePath(QStringLiteral("existing.sql"));
        {
            QFile f(existingFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("-- exists\n");
        }
        const QString missingFile = dir.filePath(QStringLiteral("pg_dump_out.sql"));
        const QString guardMsg = QStringLiteral("请选择用户对象及尚未存在的输出文件。");
        const TaskContext task{cancellation(), {}};

        for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::CustomPostgres}) {
            ConnectionProfile p;
            p.id = QStringLiteral("pg-reg");
            p.name = QStringLiteral("pg-wire");
            p.driver = kind;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 1;
            p.user = QStringLiteral("navidog_probe");
            p.database = QStringLiteral("navidog_probe");
            p.tls = false;
            p.advanced.connectTimeout = 1;

            QCOMPARE(exportPgwireSql(p, dbNode, QString{}, task, true), guardMsg);
            QCOMPARE(exportPgwireSql(p, dbNode, existingFile, task, true), guardMsg);

            const QString connectErr = exportPgwireSql(p, dbNode, missingFile, task, true);
            QVERIFY2(!connectErr.isEmpty(), "Expected connection failure against closed port 1");
            QVERIFY2(connectErr != guardMsg, qPrintable(connectErr));
        }

        ConnectionProfile pgProfile;
        pgProfile.id = QStringLiteral("pg-ui");
        pgProfile.name = QStringLiteral("pg-wire");
        pgProfile.driver = DatabaseKind::PostgreSQL;
        pgProfile.host = QStringLiteral("127.0.0.1");
        pgProfile.port = 5432;
        pgProfile.user = QStringLiteral("navidog_probe");

        CatalogNode postgresDb;
        postgresDb.kind = QStringLiteral("database");
        postgresDb.database = postgresDb.name = QStringLiteral("postgres");

        CatalogNode template0Db;
        template0Db.kind = QStringLiteral("database");
        template0Db.database = template0Db.name = QStringLiteral("template0");

        CatalogNode pgCatalogSchema;
        pgCatalogSchema.kind = QStringLiteral("schema");
        pgCatalogSchema.database = QStringLiteral("navidog_probe");
        pgCatalogSchema.schema = pgCatalogSchema.name = QStringLiteral("pg_catalog");

        DumpConfigDialog dlg(
            pgProfile, {dbNode, postgresDb, template1Node, template0Db, pgCatalogSchema},
            {dbNode, template1Node}, localStorePath(dir.path()), nullptr, nullptr, true);
        auto* tree = dlg.findChild<QTreeWidget*>(QStringLiteral("dumpObjectTree"));
        QVERIFY(tree != nullptr);
        QStringList topNames;
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            topNames << tree->topLevelItem(i)->text(0);
        QCOMPARE(topNames, (QStringList{QStringLiteral("navidog_probe"), QStringLiteral("postgres")}));
        QCOMPARE(tree->topLevelItem(0)->childCount(), 0);
    }

    void sqlServerSpecialTablesExport() {
        using namespace quesail;
        struct SpecialCatalog final : Database {
            bool singleTableMode = false;
            bool sawSnapshotRead = false;

            QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
                return executeBound(sql, {}, limits, cancel);
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>& params, QueryLimits,
                                     const Cancellation&) override {
                auto rows = [](std::initializer_list<QVector<QVariant>> list) {
                    QueryResult r;
                    for (const auto& row : list) r.rows.push_back(row);
                    return r;
                };
                if (sql.startsWith(QStringLiteral("SELECT DB_NAME(),CONVERT(int,SERVERPROPERTY")))
                    return rows({{QStringLiteral("hrdb"), 16, 3, 1}});
                if (sql.contains(QStringLiteral("snapshot_isolation_state")))
                    return rows({{1}});
                if (sql.startsWith(QStringLiteral("SET ")) || sql == QLatin1String("BEGIN TRANSACTION;") ||
                    sql == QLatin1String("ROLLBACK TRANSACTION;") ||
                    sql == QLatin1String("IF @@TRANCOUNT > 0 ROLLBACK TRANSACTION;"))
                    return {};
                if (sql.startsWith(QStringLiteral("SELECT name FROM sys.schemas")))
                    return rows({{QStringLiteral("hr")}});
                if (sql.startsWith(QStringLiteral("SELECT o.object_id,o.parent_object_id"))) {
                    if (singleTableMode)
                        return rows({{10, 0, QStringLiteral("hr"), QStringLiteral("employee_salaries"), QStringLiteral("U"), QStringLiteral("2026-01-01")}});
                    return rows({
                        {10, 0, QStringLiteral("hr"), QStringLiteral("employee_salaries"), QStringLiteral("U"), QStringLiteral("2026-01-01")},
                        {11, 0, QStringLiteral("hr"), QStringLiteral("employee_salaries_history"), QStringLiteral("U"), QStringLiteral("2026-01-01")},
                        {12, 0, QStringLiteral("hr"), QStringLiteral("session_cache"), QStringLiteral("U"), QStringLiteral("2026-01-01")},
                        {13, 0, QStringLiteral("hr"), QStringLiteral("hr_docs"), QStringLiteral("U"), QStringLiteral("2026-01-01")}
                    });
                }
                if (sql.startsWith(QStringLiteral("SELECT DISTINCT CASE WHEN o.type='D'")))
                    return {};
                if (sql.startsWith(QStringLiteral("SELECT temporal_type,is_memory_optimized"))) {
                    const int oid = params.value(0).toInt();
                    if (oid == 10)
                        return rows({{2, 0, 0, singleTableMode ? QStringLiteral("audit") : QStringLiteral("hr"), QStringLiteral("employee_salaries_history"), QStringLiteral("SCHEMA_AND_DATA")}});
                    if (oid == 11)
                        return rows({{1, 0, 0, QVariant{}, QVariant{}, QStringLiteral("SCHEMA_AND_DATA")}});
                    if (oid == 12)
                        return rows({{0, 1, 0, QVariant{}, QVariant{}, QStringLiteral("SCHEMA_AND_DATA")}});
                    if (oid == 13)
                        return rows({{0, 0, 1, QVariant{}, QVariant{}, QStringLiteral("SCHEMA_AND_DATA")}});
                }
                if (sql.startsWith(QStringLiteral("SELECT directory_name,filename_collation_name FROM sys.filetables")))
                    return rows({{QStringLiteral("hr_docs_dir"), QStringLiteral("SQL_Latin1_General_CP1_CI_AS")}});
                auto mkCol = [](const QString& name, const QString& typeName, int maxLen, int prec, int scale,
                                int nullable, int isHidden, int genType) {
                    return QVector<QVariant>{
                        name, typeName, maxLen, prec, scale, nullable, QVariant{}, 0, QVariant{}, 0,
                        QVariant{}, QVariant{}, QVariant{}, QVariant{}, 0, 0, 0,
                        0, isHidden, genType, 0, 0, 0, 0, 0, 0, 0,
                        QStringLiteral("sys"), 0, 0, typeName, maxLen, prec, scale, nullable,
                        QVariant{}, QVariant{}, QVariant{}, QVariant{}, QVariant{}, QVariant{}, 0
                    };
                };
                if (sql.startsWith(QStringLiteral("SELECT c.name,t.name,c.max_length"))) {
                    const int oid = params.value(0).toInt();
                    QueryResult r;
                    if (oid == 10) {
                        r.rows.push_back(mkCol(QStringLiteral("emp_id"), QStringLiteral("int"), 4, 10, 0, 0, 0, 0));
                        r.rows.push_back(mkCol(QStringLiteral("salary"), QStringLiteral("decimal"), 9, 12, 2, 0, 0, 0));
                        r.rows.push_back(mkCol(QStringLiteral("valid_from"), QStringLiteral("datetime2"), 8, 27, 7, 0, 0, 1));
                        r.rows.push_back(mkCol(QStringLiteral("valid_to"), QStringLiteral("datetime2"), 8, 27, 7, 0, 1, 2));
                    } else if (oid == 11) {
                        r.rows.push_back(mkCol(QStringLiteral("emp_id"), QStringLiteral("int"), 4, 10, 0, 0, 0, 0));
                        r.rows.push_back(mkCol(QStringLiteral("salary"), QStringLiteral("decimal"), 9, 12, 2, 0, 0, 0));
                        r.rows.push_back(mkCol(QStringLiteral("valid_from"), QStringLiteral("datetime2"), 8, 27, 7, 0, 0, 0));
                        r.rows.push_back(mkCol(QStringLiteral("valid_to"), QStringLiteral("datetime2"), 8, 27, 7, 0, 0, 0));
                    } else if (oid == 12) {
                        r.rows.push_back(mkCol(QStringLiteral("k"), QStringLiteral("int"), 4, 10, 0, 0, 0, 0));
                        r.rows.push_back(mkCol(QStringLiteral("v"), QStringLiteral("nvarchar"), 100, 0, 0, 1, 0, 0));
                    }
                    return r;
                }
                if (sql.startsWith(QStringLiteral("SELECT i.index_id,i.name,i.type,i.is_unique,i.is_primary_key,i.is_unique_constraint,hi.bucket_count"))) {
                    if (params.value(0).toInt() == 12)
                        return rows({{1, QStringLiteral("PK_session_cache"), 7, 1, 1, 0, 1024, 1, 0, QStringLiteral("k")}});
                    return {};
                }
                if (sql.startsWith(QStringLiteral("SELECT i.index_id,i.name,i.type,i.is_unique,i.is_primary_key,i.is_unique_constraint,i.has_filter"))) {
                    const int oid = params.value(0).toInt();
                    if (oid == 10)
                        return rows({
                            {1, QStringLiteral("PK_emp_sal"), 1, 1, 1, 0, 0, QVariant{}, 0, 0, 0, 1, 0, 0, QStringLiteral("emp_id"), 0, 1, 1},
                            {2, QStringLiteral("NCCI_emp_sal"), 6, 0, 0, 0, 0, QVariant{}, 0, 0, 0, 0, 0, 1, QStringLiteral("salary"), 0, 1, 1}
                        });
                    if (oid == 11)
                        return rows({{1, QStringLiteral("IX_emp_sal_hist"), 5, 0, 0, 0, 0, QVariant{}, 0, 0, 0, 0, 0, 0, QVariant{}, 0, 1, 1}});
                    return {};
                }
                if (sql.startsWith(QStringLiteral("SELECT c.name,t.name,c.is_identity"))) {
                    const int oid = params.value(0).toInt();
                    if (oid == 10)
                        return rows({
                            {QStringLiteral("emp_id"), QStringLiteral("int"), 0, 0, 0, 0, 1, QStringLiteral("int"), 0, 0},
                            {QStringLiteral("salary"), QStringLiteral("decimal"), 0, 0, 0, 0, 0, QStringLiteral("decimal"), 0, 0},
                            {QStringLiteral("valid_from"), QStringLiteral("datetime2"), 0, 0, 1, 0, 0, QStringLiteral("datetime2"), 0, 0},
                            {QStringLiteral("valid_to"), QStringLiteral("datetime2"), 0, 0, 2, 1, 0, QStringLiteral("datetime2"), 0, 0}
                        });
                    if (oid == 11)
                        return rows({
                            {QStringLiteral("emp_id"), QStringLiteral("int"), 0, 0, 0, 0, 0, QStringLiteral("int"), 0, 0},
                            {QStringLiteral("salary"), QStringLiteral("decimal"), 0, 0, 0, 0, 0, QStringLiteral("decimal"), 0, 0},
                            {QStringLiteral("valid_from"), QStringLiteral("datetime2"), 0, 0, 0, 0, 0, QStringLiteral("datetime2"), 0, 0},
                            {QStringLiteral("valid_to"), QStringLiteral("datetime2"), 0, 0, 0, 0, 0, QStringLiteral("datetime2"), 0, 0}
                        });
                    if (oid == 12)
                        return rows({
                            {QStringLiteral("k"), QStringLiteral("int"), 0, 0, 0, 0, 1, QStringLiteral("int"), 0, 0},
                            {QStringLiteral("v"), QStringLiteral("nvarchar"), 0, 0, 0, 0, 0, QStringLiteral("nvarchar"), 0, 0}
                        });
                    return {};
                }
                if (sql.contains(QStringLiteral("FROM sys.security_predicates")) ||
                    sql.startsWith(QStringLiteral("SELECT name,definition,is_disabled")) ||
                    sql.startsWith(QStringLiteral("SELECT f.object_id,f.name,OBJECT_SCHEMA_NAME")) ||
                    sql.startsWith(QStringLiteral("SELECT c.name,CONVERT(nvarchar(4000),ep.value)")))
                    return {};
                if (sql.startsWith(QStringLiteral("SELECT [emp_id], [salary] FROM [hr].[employee_salaries]"))) {
                    QueryResult r;
                    r.columns = QStringList{QStringLiteral("emp_id"), QStringLiteral("salary")};
                    r.rows = {{1, QStringLiteral("1000.00")}};
                    return r;
                }
                if (sql.startsWith(QStringLiteral("SELECT [emp_id], [salary], [valid_from], [valid_to] FROM [hr].[employee_salaries_history]"))) {
                    QueryResult r;
                    r.columns = QStringList{QStringLiteral("emp_id"), QStringLiteral("salary"), QStringLiteral("valid_from"), QStringLiteral("valid_to")};
                    r.rows = {{1, QStringLiteral("900.00"), QStringLiteral("2025-01-01 00:00:00.0000000"), QStringLiteral("2026-01-01 00:00:00.0000000")}};
                    return r;
                }
                if (sql.startsWith(QStringLiteral("SELECT [k], [v] FROM [hr].[session_cache] WITH (SNAPSHOT)"))) {
                    sawSnapshotRead = true;
                    QueryResult r;
                    r.columns = QStringList{QStringLiteral("k"), QStringLiteral("v")};
                    r.rows = {{42, QStringLiteral("abc")}};
                    return r;
                }
                throw std::runtime_error(("Unexpected SQL in SpecialCatalog: " + sql).toStdString());
            }
            QueryResult transaction(TransactionAction, const Cancellation&) override { return {}; }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("16.00.1000"); }
        };

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.database = QStringLiteral("hrdb");

        // 1) Schema export with temporal + history + memory-optimized + FileTable + columnstore indexes
        {
            SpecialCatalog db;
            CatalogNode scope{QStringLiteral("schema"), QStringLiteral("hr"), QStringLiteral("hrdb"), QStringLiteral("hr")};
            QBuffer buf;
            QVERIFY(buf.open(QIODevice::WriteOnly));
            writeSqlServerSchemaSql(db, profile, scope, buf, {cancellation(), {}}, true);
            const QString sql = QString::fromUtf8(buf.data());

            QVERIFY(sql.contains(QStringLiteral("GENERATED ALWAYS AS ROW START")));
            QVERIFY(sql.contains(QStringLiteral("GENERATED ALWAYS AS ROW END HIDDEN")));
            QVERIFY(sql.contains(QStringLiteral("PERIOD FOR SYSTEM_TIME ([valid_from], [valid_to])")));
            QVERIFY(sql.contains(QStringLiteral("CREATE CLUSTERED COLUMNSTORE INDEX [IX_emp_sal_hist] ON [hr].[employee_salaries_history];")));
            QVERIFY(sql.contains(QStringLiteral("CREATE NONCLUSTERED COLUMNSTORE INDEX [NCCI_emp_sal] ON [hr].[employee_salaries] ([salary]);")));
            QVERIFY(sql.contains(QStringLiteral("CONSTRAINT [PK_session_cache] PRIMARY KEY NONCLUSTERED HASH ([k]) WITH (BUCKET_COUNT = 1024)")));
            QVERIFY(sql.contains(QStringLiteral("WITH (MEMORY_OPTIMIZED = ON, DURABILITY = SCHEMA_AND_DATA);")));
            QVERIFY(db.sawSnapshotRead);
            QVERIFY(sql.contains(QStringLiteral("CREATE TABLE [hr].[hr_docs] AS FILETABLE WITH (FILETABLE_DIRECTORY = N'hr_docs_dir', FILETABLE_COLLATE_FILENAME = SQL_Latin1_General_CP1_CI_AS);")));
            QVERIFY(sql.contains(QStringLiteral("-- FileTable [hr].[hr_docs]")));
            const QString sysVer = QStringLiteral(
                "ALTER TABLE [hr].[employee_salaries] SET (SYSTEM_VERSIONING = ON (HISTORY_TABLE = [hr].[employee_salaries_history], DATA_CONSISTENCY_CHECK = OFF));");
            QVERIFY2(sql.contains(sysVer), qPrintable(sql));
            QVERIFY(sql.indexOf(QStringLiteral("CREATE NONCLUSTERED COLUMNSTORE INDEX [NCCI_emp_sal]")) < sql.indexOf(sysVer));
            QVERIFY(sql.indexOf(QStringLiteral("INSERT INTO [hr].[employee_salaries_history]")) < sql.indexOf(sysVer));
        }

        // 2) Single-table temporal export creates missing history schema and omits DATA_CONSISTENCY_CHECK = OFF
        {
            SpecialCatalog db;
            db.singleTableMode = true;
            CatalogNode scope{QStringLiteral("table"), QStringLiteral("employee_salaries"), QStringLiteral("hrdb"), QStringLiteral("hr"), QStringLiteral("employee_salaries")};
            QBuffer buf;
            QVERIFY(buf.open(QIODevice::WriteOnly));
            writeSqlServerSchemaSql(db, profile, scope, buf, {cancellation(), {}}, false);
            const QString sql = QString::fromUtf8(buf.data());
            QVERIFY(sql.contains(QStringLiteral("CREATE SCHEMA [audit] AUTHORIZATION [dbo]")));
            QVERIFY(sql.contains(QStringLiteral(
                "ALTER TABLE [hr].[employee_salaries] SET (SYSTEM_VERSIONING = ON (HISTORY_TABLE = [audit].[employee_salaries_history]));")));
        }
    }

    void pgwirePureSqlFallbackDecision() {
        QString reason;
        ConnectionProfile og;
        og.driver = DatabaseKind::OpenGauss;
        QVERIFY(shouldFallbackToPgwirePureSql(og, QString{}, QString{}, &reason));
        QVERIFY(!reason.isEmpty());
        QVERIFY(!shouldFallbackToPgwirePureSql(og, QStringLiteral("/usr/bin/gs_dump"), QString{}, &reason));
        QVERIFY(!shouldFallbackToPgwirePureSql(og, QString{}, QStringLiteral("/bad/gs_dump"), &reason));
        og.ssh.enabled = true;
        QVERIFY(shouldFallbackToPgwirePureSql(og, QStringLiteral("/usr/bin/gs_dump"), QString{}, &reason));

        for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::MogDb, DatabaseKind::GaussDb,
                                  DatabaseKind::Kingbase, DatabaseKind::UxDb, DatabaseKind::Vastbase,
                                  DatabaseKind::HighGo, DatabaseKind::GBase8c}) {
            ConnectionProfile p;
            p.driver = kind;
            QVERIFY(shouldFallbackToPgwirePureSql(p, QString{}, QString{}, &reason));
        }
        QCOMPARE(normalizePgGetTabledefDdl(QStringLiteral("  CREATE TABLE t (id int)\r\n")),
                 QStringLiteral("CREATE TABLE t (id int);"));
    }

    void pgwirePureSqlExportOpenGaussAndPostgres() {
        struct MockPgDb final : Database {
            bool isOpenGauss = false;
            QString serverVersion() override { return isOpenGauss ? QStringLiteral("openGauss 6.0.0") : QStringLiteral("16.2"); }
            QStringList tables() override { return {QStringLiteral("orders")}; }
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                QueryResult r;
                if (sql.contains(QLatin1String("pg_get_tabledef"))) {
                    if (isOpenGauss) {
                        r.columns = QStringList{QStringLiteral("pg_get_tabledef")};
                        r.rows.push_back({QStringLiteral("CREATE TABLE public.orders (id bigint PRIMARY KEY, note text)")});
                    } else {
                        r.error = QStringLiteral("function pg_get_tabledef does not exist");
                    }
                    return r;
                }
                if (sql.contains(QLatin1String("FROM pg_catalog.pg_namespace"))) {
                    r.columns = QStringList{QStringLiteral("nspname")};
                    r.rows.push_back({QStringLiteral("public")});
                    r.rows.push_back({QStringLiteral("pg_catalog")});
                    return r;
                }
                if (sql.contains(QLatin1String("relkind IN ('r','p')"))) {
                    r.columns = QStringList{QStringLiteral("relname")};
                    r.rows.push_back({QStringLiteral("orders")});
                    return r;
                }
                if (sql.contains(QLatin1String("obj_description"))) {
                    r.columns = QStringList{QStringLiteral("desc")};
                    r.rows.push_back({QStringLiteral("orders table")});
                    return r;
                }
                if (sql.contains(QLatin1String("col_description"))) {
                    r.columns = QStringList{QStringLiteral("attname"), QStringLiteral("desc")};
                    r.rows.push_back({QStringLiteral("note"), QStringLiteral("order note")});
                    return r;
                }
                if (sql.contains(QLatin1String("pg_get_triggerdef"))) {
                    r.columns = QStringList{QStringLiteral("def")};
                    r.rows.push_back({QStringLiteral("CREATE TRIGGER trg_orders AFTER INSERT ON public.orders FOR EACH ROW EXECUTE PROCEDURE fn_audit()")});
                    return r;
                }
                if (sql.contains(QLatin1String("pg_attribute")) && sql.contains(QLatin1String("format_type"))) {
                    r.columns = QStringList{QStringLiteral("attname"), QStringLiteral("type"), QStringLiteral("notnull"), QStringLiteral("def"), QStringLiteral("pk"), QStringLiteral("identity"), QStringLiteral("generated")};
                    r.rows.push_back({QStringLiteral("id"), QStringLiteral("bigint"), 1, QVariant{}, 1, QString{}, QString{}});
                    r.rows.push_back({QStringLiteral("note"), QStringLiteral("text"), 0, QVariant{}, 0, QString{}, QString{}});
                    return r;
                }
                if (sql.contains(QLatin1String("pg_constraint"))) {
                    r.columns = QStringList{QStringLiteral("conname"), QStringLiteral("contype"), QStringLiteral("condef")};
                    r.rows.push_back({QStringLiteral("orders_pkey"), QStringLiteral("p"), QStringLiteral("PRIMARY KEY (id)")});
                    return r;
                }
                if (sql.contains(QLatin1String("pg_index"))) {
                    r.columns = QStringList{QStringLiteral("attname")};
                    r.rows.push_back({QStringLiteral("id")});
                    return r;
                }
                if (sql.contains(QLatin1String("relkind='S'"))) {
                    r.columns = QStringList{QStringLiteral("relname")};
                    r.rows.push_back({QStringLiteral("orders_id_seq")});
                    return r;
                }
                if (sql.contains(QLatin1String("pg_get_viewdef"))) {
                    r.columns = QStringList{QStringLiteral("relname"), QStringLiteral("relkind"), QStringLiteral("def")};
                    r.rows.push_back({QStringLiteral("v_orders"), QStringLiteral("v"), QStringLiteral("SELECT id, note FROM public.orders")});
                    return r;
                }
                if (sql.contains(QLatin1String("FROM pg_catalog.pg_proc"))) {
                    r.columns = QStringList{QStringLiteral("oid")};
                    r.rows.push_back({QStringLiteral("12345")});
                    return r;
                }
                if (sql.contains(QLatin1String("pg_get_functiondef"))) {
                    r.columns = QStringList{QStringLiteral("def")};
                    r.rows.push_back({QStringLiteral("CREATE OR REPLACE FUNCTION public.fn_audit() RETURNS void LANGUAGE plpgsql AS $$ BEGIN END; $$")});
                    return r;
                }
                if (sql.contains(QLatin1String("SELECT * FROM"))) {
                    r.columns = QStringList{QStringLiteral("id"), QStringLiteral("note")};
                    r.rows.push_back({1, QStringLiteral("alpha")});
                    r.rows.push_back({2, QStringLiteral("beta")});
                    return r;
                }
                return r;
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits limits, const Cancellation& c) override {
                return execute(sql, limits, c);
            }
        };

        // 1) openGauss uses pg_get_tabledef + comments + triggers + INSERT rows
        {
            MockPgDb db;
            db.isOpenGauss = true;
            ConnectionProfile og;
            og.driver = DatabaseKind::OpenGauss;
            og.database = QStringLiteral("postgres");
            CatalogNode scope;
            scope.kind = QStringLiteral("table");
            scope.database = QStringLiteral("postgres");
            scope.schema = QStringLiteral("public");
            scope.object = scope.name = QStringLiteral("orders");
            QBuffer buf;
            QVERIFY(buf.open(QIODevice::WriteOnly));
            const QString err = exportPgwirePureSql(db, og, scope, buf, {cancellation(), {}}, true, QStringLiteral("no gs_dump"));
            QVERIFY2(err.isEmpty(), qPrintable(err));
            const QString sql = QString::fromUtf8(buf.data());
            QVERIFY(sql.contains(QStringLiteral("-- Fallback: no gs_dump")));
            QVERIFY(sql.contains(QStringLiteral("CREATE TABLE public.orders (id bigint PRIMARY KEY, note text);")));
            QVERIFY(sql.contains(QStringLiteral("COMMENT ON TABLE")));
            QVERIFY(sql.contains(QStringLiteral("CREATE TRIGGER trg_orders")));
            QVERIFY(sql.contains(QStringLiteral("INSERT INTO")));
            QVERIFY(sql.contains(QStringLiteral("alpha")));
        }

        // 2) PostgreSQL schema dump falls back to catalog DDL + sequences + views + routines + data
        {
            MockPgDb db;
            db.isOpenGauss = false;
            ConnectionProfile pg;
            pg.driver = DatabaseKind::PostgreSQL;
            pg.database = QStringLiteral("postgres");
            CatalogNode scope;
            scope.kind = QStringLiteral("schema");
            scope.database = QStringLiteral("postgres");
            scope.schema = scope.name = QStringLiteral("public");
            QBuffer buf;
            QVERIFY(buf.open(QIODevice::WriteOnly));
            const QString err = exportPgwirePureSql(db, pg, scope, buf, {cancellation(), {}}, true);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            const QString sql = QString::fromUtf8(buf.data());
            QVERIFY(sql.contains(QStringLiteral("CREATE TABLE")));
            QVERIFY(sql.contains(QStringLiteral("orders_id_seq")));
            QVERIFY(sql.contains(QStringLiteral("CREATE OR REPLACE VIEW")));
            QVERIFY(sql.contains(QStringLiteral("fn_audit")));
            QVERIFY(sql.contains(QStringLiteral("INSERT INTO")));
        }
    }

    void sqliteDumpExecutorWorksWithoutSqlite3Cli() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("no_cli.sqlite"));
        {
            QFile seed(dbPath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }
        ConnectionProfile p;
        p.id = QStringLiteral("sq-pure");
        p.name = QStringLiteral("SQLite Pure");
        p.driver = DatabaseKind::SQLite;
        p.database = dbPath;
        auto db = connectDatabase(p);
        QVERIFY(db);
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT);"), {}, cancellation()).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("INSERT INTO items VALUES (1, 'hello');"), {}, cancellation()).error.isEmpty());
        db.reset();

        DumpConfig cfg;
        cfg.outputPath = dir.filePath(QStringLiteral("out.sql"));
        DumpTargetItem t;
        t.database = dbPath;
        cfg.targets.push_back(t);
        const auto res = executeConfigurableDump(p, cfg, {0}, {cancellation(), {}});
        QVERIFY2(res.allSucceeded, qPrintable(res.targetResults.value(0).error));
        QFile out(res.allOutputFiles.value(0));
        QVERIFY(out.open(QIODevice::ReadOnly));
        const QString sql = QString::fromUtf8(out.readAll());
        QVERIFY(sql.contains(QStringLiteral("CREATE TABLE")));
        QVERIFY(sql.contains(QStringLiteral("INSERT INTO")));
        QVERIFY(sql.contains(QStringLiteral("hello")));
    }
};

QTEST_MAIN(DumpConfigTest)
#include "dump_config_test.moc"
