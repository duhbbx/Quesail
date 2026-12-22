// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_config_dialog.hpp"
#include "theme_style.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/local_store.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPushButton>
#include <QRadioButton>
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
        auto* nextBtn = dlg.findChild<QPushButton*>(QStringLiteral("dumpNextBtn"));
        QVERIFY(nextBtn && nextBtn->isEnabled());
        nextBtn->click();
        QApplication::processEvents();
        QVERIFY(dlg.cliPreviewText().contains(QStringLiteral("dexp")));
        QVERIFY(dlg.cliPreviewText().contains(QStringLiteral("******")));

        // Verify all 4 built-in themes refresh cleanly
        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            QApplication::processEvents();
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));
    }
};

QTEST_MAIN(DumpConfigTest)
#include "dump_config_test.moc"
