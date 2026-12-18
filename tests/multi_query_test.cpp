#include "components.hpp"
#include "editor.hpp"
#include "main_window.hpp"
#include "multi_query_pane.hpp"
#include "quesail/database.hpp"
#include "quesail/multi_query.hpp"
#include "quesail/xlsx_codec.hpp"
#include "result_model.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QPushButton>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <memory>

using namespace quesail;

namespace {

ConnectionProfile sqliteProfile(const QString &id,
                                const QString &name,
                                const QString &dbPath,
                                ConnectionEnvironment env = ConnectionEnvironment::Development,
                                bool readOnly = false) {
    ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = DatabaseKind::SQLite;
    p.database = dbPath;
    p.environment = env;
    p.readOnly = readOnly;
    return p;
}

void execSqliteSetup(const ConnectionProfile &p, const QStringList &stmts) {
    if (!QFile::exists(p.database)) {
        QFile placeholder(p.database);
        QVERIFY(placeholder.open(QIODevice::WriteOnly));
        placeholder.close();
    }
    ConnectionProfile rw = p;
    rw.readOnly = false;
    auto db = connectDatabase(rw);
    QVERIFY(db != nullptr);
    const Cancellation cancel = cancellation();
    for (const auto &sql : stmts) {
        const auto res = db->execute(sql, {100, 10000, 65536}, cancel);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
    }
}

MultiQueryTargetSpec specFromProfile(const ConnectionProfile &p,
                                     bool enabled = true,
                                     bool allowReadOnlyWrite = false) {
    MultiQueryTargetSpec s;
    s.targetId = p.id;
    s.profileId = p.id;
    s.profileName = p.name;
    s.driver = p.driver;
    s.environment = p.environment;
    s.readOnly = p.readOnly;
    s.allowReadOnlyWriteOverride = allowReadOnlyWrite;
    s.database = p.database;
    s.enabled = enabled;
    return s;
}

} // namespace

class MultiQueryTest final : public QObject {
    Q_OBJECT

private slots:
    void driverSupportAndScopeCapabilities() {
        QVERIFY(supportsMultiQuerySql(DatabaseKind::MySQL));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::Oracle));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::Dameng));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::OceanBase));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::OceanBaseOracle));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::PostgreSQL));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::SQLServer));
        QVERIFY(supportsMultiQuerySql(DatabaseKind::SQLite));

        QVERIFY(!supportsMultiQuerySql(DatabaseKind::Redis));
        QVERIFY(!supportsMultiQuerySql(DatabaseKind::MongoDb));
        QVERIFY(!supportsMultiQuerySql(DatabaseKind::Kafka));
        QVERIFY(!supportsMultiQuerySql(DatabaseKind::ZooKeeper));
        QVERIFY(!supportsMultiQuerySql(DatabaseKind::Nats));
        QVERIFY(!supportsMultiQuerySql(DatabaseKind::AmazonS3));
        QVERIFY(!supportsMultiQuerySql(DatabaseKind::Ssh));

        const auto mysqlCaps = multiQueryScopeCapabilities(DatabaseKind::MySQL);
        QVERIFY(mysqlCaps.supportsDatabase);
        QVERIFY(!mysqlCaps.supportsSchema);

        const auto obMysqlCaps = multiQueryScopeCapabilities(DatabaseKind::OceanBase);
        QVERIFY(obMysqlCaps.supportsDatabase);
        QVERIFY(!obMysqlCaps.supportsSchema);

        const auto dmCaps = multiQueryScopeCapabilities(DatabaseKind::Dameng);
        QVERIFY(dmCaps.supportsSchema);

        const auto sqliteCaps = multiQueryScopeCapabilities(DatabaseKind::SQLite);
        QVERIFY(!sqliteCaps.supportsDatabase);
        QVERIFY(!sqliteCaps.supportsSchema);
    }

    void heterogeneousPlanningAndSafetyGuards() {
        MultiQueryTargetSpec mysqlTarget;
        mysqlTarget.targetId = QStringLiteral("t-mysql");
        mysqlTarget.profileId = QStringLiteral("t-mysql");
        mysqlTarget.profileName = QStringLiteral("MySQL Dev");
        mysqlTarget.driver = DatabaseKind::MySQL;
        mysqlTarget.environment = ConnectionEnvironment::Development;

        MultiQueryTargetSpec pgTarget;
        pgTarget.targetId = QStringLiteral("t-pg");
        pgTarget.profileId = QStringLiteral("t-pg");
        pgTarget.profileName = QStringLiteral("PG Prod");
        pgTarget.driver = DatabaseKind::PostgreSQL;
        pgTarget.environment = ConnectionEnvironment::Production;

        MultiQueryTargetSpec oracleTarget;
        oracleTarget.targetId = QStringLiteral("t-oracle");
        oracleTarget.profileId = QStringLiteral("t-oracle");
        oracleTarget.profileName = QStringLiteral("Oracle RO");
        oracleTarget.driver = DatabaseKind::Oracle;
        oracleTarget.readOnly = true;

        MultiQueryTargetSpec damengTarget;
        damengTarget.targetId = QStringLiteral("t-dm");
        damengTarget.profileId = QStringLiteral("t-dm");
        damengTarget.profileName = QStringLiteral("Dameng Test");
        damengTarget.driver = DatabaseKind::Dameng;

        MultiQueryTargetSpec obOracleTarget;
        obOracleTarget.targetId = QStringLiteral("t-ob-ora");
        obOracleTarget.profileId = QStringLiteral("t-ob-ora");
        obOracleTarget.profileName = QStringLiteral("OB Oracle");
        obOracleTarget.driver = DatabaseKind::OceanBaseOracle;

        MultiQueryOptions opts;
        opts.sourceDialect = DatabaseKind::MySQL;
        opts.autoConvertHeterogeneous = true;
        opts.readOnlyGuard = true;

        const QString selectSql = QStringLiteral("SELECT id, name FROM users ORDER BY id LIMIT 5;");
        const auto selectPlan = prepareMultiQueryPlan(
            selectSql, {mysqlTarget, pgTarget, oracleTarget, damengTarget, obOracleTarget}, opts);
        QCOMPARE(selectPlan.targets.size(), 5);
        QVERIFY(selectPlan.runnableCount >= 4);
        QCOMPARE(selectPlan.productionWriteCount, 0);
        QCOMPARE(selectPlan.targets[0].conversionStatus, MultiQueryConversionStatus::Direct);
        QVERIFY(!selectPlan.targets[1].blocked);
        QVERIFY(!selectPlan.targets[1].resolvedSql.trimmed().isEmpty());

        // Custom override takes precedence even when auto-convert is active
        damengTarget.sqlMode = MultiQuerySqlMode::CustomOverride;
        damengTarget.customSql = QStringLiteral("SELECT id, name FROM SYS_USERS FETCH FIRST 5 ROWS ONLY;");
        const auto overridePlan = prepareMultiQueryPlan(selectSql, {damengTarget}, opts);
        QCOMPARE(overridePlan.targets.size(), 1);
        QCOMPARE(overridePlan.targets[0].conversionStatus, MultiQueryConversionStatus::Custom);
        QCOMPARE(overridePlan.targets[0].resolvedSql, damengTarget.customSql);
        QVERIFY(!overridePlan.targets[0].blocked);

        // Read-only guard blocks DML by default
        const QString insertSql = QStringLiteral("INSERT INTO users (id, name) VALUES (1, 'a');");
        const auto blockedWritePlan = prepareMultiQueryPlan(
            insertSql, {mysqlTarget, pgTarget, oracleTarget}, opts);
        QCOMPARE(blockedWritePlan.runnableCount, 0);
        QCOMPARE(blockedWritePlan.blockedCount, 3);

        // Turning off global readOnlyGuard allows Dev write, flags Prod confirmation, still blocks RO target
        opts.readOnlyGuard = false;
        const auto writePlan = prepareMultiQueryPlan(
            insertSql, {mysqlTarget, pgTarget, oracleTarget}, opts);
        QCOMPARE(writePlan.runnableCount, 2);
        QCOMPARE(writePlan.blockedCount, 1);
        QCOMPARE(writePlan.productionWriteCount, 1);
        QVERIFY(!writePlan.targets[0].blocked);
        QVERIFY(writePlan.targets[1].requiresProductionConfirmation);
        QVERIFY(writePlan.targets[2].blocked);

        // Manually enabling read-only write override unblocks the RO target
        oracleTarget.allowReadOnlyWriteOverride = true;
        const auto unblockedRoPlan = prepareMultiQueryPlan(insertSql, {oracleTarget}, opts);
        QCOMPARE(unblockedRoPlan.runnableCount, 1);
        QVERIFY(!unblockedRoPlan.targets[0].blocked);
    }

    void batchExecutionUnifiedDiffXlsxAndPresets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto db1 = sqliteProfile(QStringLiteral("db1"), QStringLiteral("Node-A"), dir.filePath(QStringLiteral("a.db")));
        const auto db2 = sqliteProfile(QStringLiteral("db2"), QStringLiteral("Node-B"), dir.filePath(QStringLiteral("b.db")));
        const auto db3 = sqliteProfile(QStringLiteral("db3"), QStringLiteral("Node-C"), dir.filePath(QStringLiteral("c.db")));

        execSqliteSetup(db1, {
            QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, val TEXT);"),
            QStringLiteral("INSERT INTO items VALUES (1, 'alpha'), (2, NULL);"),
        });
        execSqliteSetup(db2, {
            QStringLiteral("CREATE TABLE items (ID INTEGER PRIMARY KEY, VAL TEXT);"),
            QStringLiteral("INSERT INTO items VALUES (1, 'alpha'), (2, '');"),
        });
        execSqliteSetup(db3, {
            QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, val TEXT);"),
            QStringLiteral("INSERT INTO items VALUES (1, 'beta'), (2, NULL), (3, 'extra');"),
        });

        MultiQueryOptions opts;
        opts.sourceDialect = DatabaseKind::SQLite;
        opts.readOnlyGuard = true;
        opts.maxConcurrency = 3;
        opts.maxRowsPerTarget = 100;

        const QVector<MultiQueryTargetSpec> specs = {
            specFromProfile(db1), specFromProfile(db2), specFromProfile(db3)
        };
        const auto plan = prepareMultiQueryPlan(QStringLiteral("SELECT id, val FROM items ORDER BY id;"), specs, opts);
        QCOMPARE(plan.runnableCount, 3);

        const Cancellation globalCancel = cancellation();
        const auto outcomes = executeMultiQueryBatch({db1, db2, db3}, plan, opts, globalCancel);
        QCOMPARE(outcomes.size(), 3);
        for (const auto &o : outcomes)
            QCOMPARE(o.state, MultiQueryTargetState::Succeeded);

        // Unified result merges 'id'/'ID' & 'val'/'VAL' when caseInsensitiveColumns = true
        const auto unifiedMerged = buildUnifiedMultiQueryResult(outcomes, true);
        QCOMPARE(unifiedMerged.columns, (QStringList{
            QStringLiteral("_connection"), QStringLiteral("_driver"), QStringLiteral("_database"),
            QStringLiteral("id"), QStringLiteral("val")
        }));
        QCOMPARE(unifiedMerged.rows.size(), 7);
        QCOMPARE(unifiedMerged.rows[0][0].toString(), QStringLiteral("Node-A"));

        const auto unifiedStrict = buildUnifiedMultiQueryResult(outcomes, false);
        QCOMPARE(unifiedStrict.columns.size(), 7); // _conn,_driver,_db,id,val,ID,VAL

        // Diff summary: Node-B has NULL vs '' on row 2; Node-C has ValueDiff + RowCountDiff
        const auto diff = buildMultiQueryDiff(outcomes, QStringLiteral("db1"), true);
        QVERIFY(diff.valid);
        QCOMPARE(diff.comparedTargets, 3);
        QCOMPARE(diff.targets[0].isBaseline, true);
        QCOMPARE(diff.targets[1].nullVsEmptyCells, 1);
        QCOMPARE(diff.targets[2].targetRows, 3);
        QCOMPARE(diff.targets[2].baselineRows, 2);
        QVERIFY(diff.targets[2].differingCells >= 1);

        // XLSX multi-sheet export
        const auto sheets = buildMultiQueryXlsxSheets(outcomes, unifiedMerged, diff);
        QCOMPARE(sheets.size(), 6); // 总览 + 聚合 + 对比 + Node-A/B/C
        const QString xlsxPath = dir.filePath(QStringLiteral("multi.xlsx"));
        const TaskResult xlsxWrite = writeXlsxFile(xlsxPath, sheets);
        QVERIFY2(xlsxWrite.error.isEmpty(), qPrintable(xlsxWrite.error));
        const QStringList readSheets = readXlsxSheetNames(xlsxPath);
        QCOMPARE(readSheets.size(), 6);

        // Preset serialization & persistence (no passwords)
        MultiQueryPreset preset;
        preset.id = QStringLiteral("p1");
        preset.name = QStringLiteral("Inspect Items");
        preset.masterSql = QStringLiteral("SELECT * FROM items;");
        preset.options = opts;
        preset.targets = specs;
        const QString presetPath = dir.filePath(QStringLiteral("presets.json"));
        QVERIFY(saveMultiQueryPresetsFile(presetPath, {preset}));
        QFile presetFile(presetPath);
        QVERIFY(presetFile.open(QIODevice::ReadOnly));
        const QByteArray rawJson = presetFile.readAll();
        QVERIFY(!rawJson.contains("password"));
        const auto loadedPresets = loadMultiQueryPresetsFile(presetPath);
        QCOMPARE(loadedPresets.size(), 1);
        QCOMPARE(loadedPresets[0].name, QStringLiteral("Inspect Items"));
        QCOMPARE(loadedPresets[0].targets.size(), 3);
    }

    void failurePoliciesTransactionsAndLimits() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto dbA = sqliteProfile(QStringLiteral("a"), QStringLiteral("DB-A"), dir.filePath(QStringLiteral("tx_a.db")));
        const auto dbB = sqliteProfile(QStringLiteral("b"), QStringLiteral("DB-B"), dir.filePath(QStringLiteral("tx_b.db")));
        execSqliteSetup(dbA, {QStringLiteral("CREATE TABLE log (v INT PRIMARY KEY);")});
        execSqliteSetup(dbB, {QStringLiteral("CREATE TABLE log (v INT PRIMARY KEY);")});

        MultiQueryOptions txOpts;
        txOpts.sourceDialect = DatabaseKind::SQLite;
        txOpts.readOnlyGuard = false;
        txOpts.perTargetTransaction = true;
        txOpts.failurePolicy = MultiQueryFailurePolicy::ContinueOnError;
        txOpts.maxConcurrency = 1;

        auto specA = specFromProfile(dbA);
        specA.sqlMode = MultiQuerySqlMode::CustomOverride;
        specA.customSql = QStringLiteral("INSERT INTO log VALUES (1); INSERT INTO log VALUES (2);");

        auto specB = specFromProfile(dbB);
        specB.sqlMode = MultiQuerySqlMode::CustomOverride;
        specB.customSql = QStringLiteral("INSERT INTO log VALUES (10); INSERT INTO log VALUES (10);"); // PK violation on 2nd

        const auto txPlan = prepareMultiQueryPlan(QString(), {specA, specB}, txOpts);
        QCOMPARE(txPlan.runnableCount, 2);
        const auto txOutcomes = executeMultiQueryBatch({dbA, dbB}, txPlan, txOpts, cancellation());
        QCOMPARE(txOutcomes[0].state, MultiQueryTargetState::Succeeded);
        QCOMPARE(txOutcomes[1].state, MultiQueryTargetState::Failed);

        // Verify DB-A committed (2 rows) while DB-B rolled back (0 rows)
        auto connA = connectDatabase(dbA);
        auto connB = connectDatabase(dbB);
        QCOMPARE(connA->execute(QStringLiteral("SELECT COUNT(*) FROM log;"), {10, 5000, 1024}, cancellation()).rows[0][0].toInt(), 2);
        QCOMPARE(connB->execute(QStringLiteral("SELECT COUNT(*) FROM log;"), {10, 5000, 1024}, cancellation()).rows[0][0].toInt(), 0);

        // Verify maxRowsPerTarget & maxTotalCachedBytes limits
        for (int i = 10; i < 30; ++i)
            execSqliteSetup(dbA, {QStringLiteral("INSERT INTO log VALUES (%1);").arg(i)});

        MultiQueryOptions capOpts;
        capOpts.sourceDialect = DatabaseKind::SQLite;
        capOpts.readOnlyGuard = true;
        capOpts.maxRowsPerTarget = 5;
        const auto capPlan = prepareMultiQueryPlan(QStringLiteral("SELECT v FROM log ORDER BY v;"), {specFromProfile(dbA)}, capOpts);
        const auto capOutcomes = executeMultiQueryBatch({dbA}, capPlan, capOpts, cancellation());
        QCOMPARE(capOutcomes[0].state, MultiQueryTargetState::Succeeded);
        QCOMPARE(capOutcomes[0].totalRows, 5);
        QVERIFY(capOutcomes[0].truncatedByLimit);
    }

    void multiQueryPaneAndMainWindowUi() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto db1 = sqliteProfile(QStringLiteral("s1"), QStringLiteral("SQLite-1"), dir.filePath(QStringLiteral("ui1.db")));
        const auto db2 = sqliteProfile(QStringLiteral("s2"), QStringLiteral("SQLite-2"), dir.filePath(QStringLiteral("ui2.db")),
                                       ConnectionEnvironment::Development, true);
        ConnectionProfile redisProf;
        redisProf.id = QStringLiteral("r1");
        redisProf.name = QStringLiteral("Redis-Skip");
        redisProf.driver = DatabaseKind::Redis;

        execSqliteSetup(db1, {
            QStringLiteral("CREATE TABLE t (id INT PRIMARY KEY, name TEXT);"),
            QStringLiteral("INSERT INTO t VALUES (1, 'one'), (2, 'two');"),
        });
        execSqliteSetup(db2, {
            QStringLiteral("CREATE TABLE t (id INT PRIMARY KEY, name TEXT);"),
            QStringLiteral("INSERT INTO t VALUES (1, 'one'), (2, 'changed');"),
        });

        QVector<ConnectionProfile> profiles{db1, db2, redisProf};
        MultiQueryPane pane(
            &profiles,
            [&](const QString &id) -> std::optional<ConnectionProfile> {
                for (const auto &p : profiles) {
                    if (p.id == id)
                        return p;
                }
                return std::nullopt;
            },
            nullptr, nullptr, dir.filePath(QStringLiteral("ui_presets.json")));
        pane.resize(1100, 720);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));

        // Redis is excluded from SQL target table
        QCOMPARE(pane.targetModel()->rows().size(), 2);
        auto *roGuard = pane.findChild<QCheckBox *>(QStringLiteral("multiQueryReadOnlyGuard"));
        QVERIFY(roGuard);
        QVERIFY(roGuard->isChecked());

        // Check both targets
        QVERIFY(pane.targetModel()->setData(pane.targetModel()->index(0, MultiQueryTargetModel::ColCheck), Qt::Checked, Qt::CheckStateRole));
        QVERIFY(pane.targetModel()->setData(pane.targetModel()->index(1, MultiQueryTargetModel::ColCheck), Qt::Checked, Qt::CheckStateRole));

        auto *masterEd = pane.findChild<SqlEditor *>(QStringLiteral("multiQueryMasterEditor"));
        QVERIFY(masterEd);
        masterEd->setPlainText(QStringLiteral("INSERT INTO t VALUES (9, 'blocked');"));
        pane.previewConversion();
        QVERIFY(pane.targetModel()->rows()[0].prepared.blocked);
        QVERIFY(pane.targetModel()->rows()[1].prepared.blocked);

        // Disable global guard; RO target still blocked until ColAllowReadOnlyWrite checked
        roGuard->setChecked(false);
        pane.previewConversion();
        QVERIFY(!pane.targetModel()->rows()[0].prepared.blocked);
        QVERIFY(pane.targetModel()->rows()[1].prepared.blocked);

        QVERIFY(pane.targetModel()->setData(pane.targetModel()->index(1, MultiQueryTargetModel::ColAllowReadOnlyWrite),
                                            Qt::Checked, Qt::CheckStateRole));
        pane.previewConversion();
        QVERIFY(!pane.targetModel()->rows()[1].prepared.blocked);

        // Switch back to SELECT and execute concurrently across both targets
        roGuard->setChecked(true);
        masterEd->setPlainText(QStringLiteral("SELECT id, name FROM t ORDER BY id;"));
        auto *srcDialect = pane.findChild<QComboBox *>(QStringLiteral("multiQuerySourceDialect"));
        QVERIFY(srcDialect);
        srcDialect->setCurrentIndex(srcDialect->findData(static_cast<int>(DatabaseKind::SQLite)));

        auto *runBtn = pane.findChild<QToolButton *>(QStringLiteral("multiQueryRun"));
        QVERIFY(runBtn && runBtn->isEnabled());
        QTest::mouseClick(runBtn, Qt::LeftButton);

        QTRY_COMPARE_WITH_TIMEOUT(pane.summaryModel()->rowCount(), 2, 8000);
        QTRY_COMPARE_WITH_TIMEOUT(pane.unifiedResultModel()->rowCount(), 4, 8000);
        auto *stopBtn = pane.findChild<QToolButton *>(QStringLiteral("multiQueryStop"));
        QVERIFY(stopBtn);
        QTRY_VERIFY_WITH_TIMEOUT(!stopBtn->isEnabled(), 8000);
        QCOMPARE(pane.summaryModel()->outcomes()[0].state, MultiQueryTargetState::Succeeded);
        QCOMPARE(pane.summaryModel()->outcomes()[1].state, MultiQueryTargetState::Succeeded);
        QCOMPARE(pane.perTargetResultModel()->rowCount(), 2);
        QVERIFY(pane.diffSummaryModel()->summary().valid);
        QCOMPARE(pane.diffSummaryModel()->summary().differingTargets, 1);

        // Verify MainWindow Tools menu action & tab reuse
        QTemporaryDir winDir;
        QVERIFY(winDir.isValid());
        MainWindow window(winDir.path());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *menuAction = window.findChild<QAction *>(QStringLiteral("menuMultiQuery"));
        QVERIFY(menuAction);
        menuAction->trigger();
        QTRY_VERIFY(window.findChild<MultiQueryPane *>() != nullptr);
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);
        const int tabCountAfterOpen = tabs->count();
        menuAction->trigger();
        QCOMPARE(tabs->count(), tabCountAfterOpen);
    }
};

QTEST_MAIN(MultiQueryTest)
#include "multi_query_test.moc"
