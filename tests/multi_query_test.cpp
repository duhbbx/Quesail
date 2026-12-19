#include "components.hpp"
#include "editor.hpp"
#include "main_window.hpp"
#include "multi_query_pane.hpp"
#include "quesail/database.hpp"
#include "quesail/multi_query.hpp"
#include "quesail/query_context.hpp"
#include "quesail/xlsx_codec.hpp"
#include "result_model.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <atomic>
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

    void targetIdDisplayNameAndWildcardMatching() {
        QCOMPARE(makeMultiQueryTargetId(QStringLiteral("p1")), QStringLiteral("p1"));
        QCOMPARE(makeMultiQueryTargetId(QStringLiteral("p1"), QStringLiteral("tenant_01")),
                 QStringLiteral("p1::tenant_01::"));
        QCOMPARE(makeMultiQueryTargetId(QStringLiteral("p1"), QStringLiteral("app"), QStringLiteral("public")),
                 QStringLiteral("p1::app::public"));

        QCOMPARE(multiQueryTargetNamespaceLabel(QStringLiteral("app"), QStringLiteral("public")),
                 QStringLiteral("app.public"));
        QCOMPARE(multiQueryTargetNamespaceLabel(QStringLiteral("tenant_01"), QString()),
                 QStringLiteral("tenant_01"));
        QCOMPARE(multiQueryTargetDisplayName(QStringLiteral("ClusterA"), QStringLiteral("app"), QStringLiteral("public")),
                 QStringLiteral("ClusterA · app.public"));
        QCOMPARE(multiQueryTargetDisplayName(QStringLiteral("ClusterA"), QString(), QString()),
                 QStringLiteral("ClusterA"));

        QVERIFY(matchesMultiQueryNamespacePattern(QStringLiteral("tenant_01"), QString()));
        QVERIFY(matchesMultiQueryNamespacePattern(QStringLiteral("tenant_01"), QStringLiteral("tenant_*")));
        QVERIFY(matchesMultiQueryNamespacePattern(QStringLiteral("TENANT_99"), QStringLiteral("tenant_*")));
        QVERIFY(!matchesMultiQueryNamespacePattern(QStringLiteral("analytics_01"), QStringLiteral("tenant_*")));
        QVERIFY(matchesMultiQueryNamespacePattern(QStringLiteral("shard_03"), QStringLiteral("shard_0?")));
        QVERIFY(!matchesMultiQueryNamespacePattern(QStringLiteral("shard_12"), QStringLiteral("shard_0?")));
        QVERIFY(matchesMultiQueryNamespacePattern(QStringLiteral("billing_db"), QStringLiteral("tenant_*, billing")));
        QVERIFY(matchesMultiQueryNamespacePattern(QStringLiteral("order_core"), QStringLiteral("CORE")));

        QVERIFY(supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind::MySQL));
        QVERIFY(supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind::SQLServer));
        QVERIFY(supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind::ClickHouse));
        QVERIFY(!supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind::PostgreSQL));
        QVERIFY(!supportsMultiQueryInSessionDatabaseSwitch(DatabaseKind::Oracle));

        MultiQueryOptions opts;
        opts.reuseSessionPerConnection = true;

        ConnectionProfile pg;
        pg.id = QStringLiteral("pg1");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("db1");
        MultiQueryPreparedTarget pgA;
        pgA.database = QStringLiteral("db1");
        pgA.schema = QStringLiteral("s1");
        MultiQueryPreparedTarget pgB = pgA;
        pgB.schema = QStringLiteral("s2");
        MultiQueryPreparedTarget pgOtherDb = pgA;
        pgOtherDb.database = QStringLiteral("db2");
        QCOMPARE(multiQuerySessionReuseKey(pg, pgA, opts), multiQuerySessionReuseKey(pg, pgB, opts));
        QVERIFY(multiQuerySessionReuseKey(pg, pgA, opts) != multiQuerySessionReuseKey(pg, pgOtherDb, opts));

        ConnectionProfile my;
        my.id = QStringLiteral("my1");
        my.driver = DatabaseKind::MySQL;
        MultiQueryPreparedTarget myA;
        myA.database = QStringLiteral("t1");
        MultiQueryPreparedTarget myB;
        myB.database = QStringLiteral("t2");
        QCOMPARE(multiQuerySessionReuseKey(my, myA, opts), multiQuerySessionReuseKey(my, myB, opts));

        ConnectionProfile ora;
        ora.id = QStringLiteral("ora1");
        ora.driver = DatabaseKind::Oracle;
        MultiQueryPreparedTarget oraA;
        oraA.schema = QStringLiteral("APP_A");
        MultiQueryPreparedTarget oraB;
        oraB.schema = QStringLiteral("APP_B");
        QCOMPARE(multiQuerySessionReuseKey(ora, oraA, opts), multiQuerySessionReuseKey(ora, oraB, opts));

        opts.reuseSessionPerConnection = false;
        QVERIFY(multiQuerySessionReuseKey(my, myA, opts).isEmpty());

        QVector<CatalogNode> catalog;
        CatalogNode d1;
        d1.kind = QStringLiteral("database");
        d1.database = QStringLiteral("tenant_01");
        CatalogNode s1;
        s1.kind = QStringLiteral("schema");
        s1.database = QStringLiteral("tenant_01");
        s1.schema = QStringLiteral("public");
        catalog << d1 << s1 << d1;
        const auto dbs = extractMultiQueryNamespacesFromCatalog(DatabaseKind::PostgreSQL, catalog, {}, false);
        QCOMPARE(dbs.size(), 1);
        QCOMPARE(dbs[0].database, QStringLiteral("tenant_01"));
        const auto schemas = extractMultiQueryNamespacesFromCatalog(
            DatabaseKind::PostgreSQL, catalog, QStringLiteral("tenant_01"), true);
        QCOMPARE(schemas.size(), 1);
        QCOMPARE(schemas[0].schema, QStringLiteral("public"));
    }

    void sameConnectionMultiScopeThrottlingAndReuse() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto prof = sqliteProfile(QStringLiteral("sq1"), QStringLiteral("SharedSQLite"),
                                        dir.filePath(QStringLiteral("shared.sqlite")));
        execSqliteSetup(prof, {
            QStringLiteral("CREATE TABLE items (id INT PRIMARY KEY, label TEXT);"),
            QStringLiteral("INSERT INTO items VALUES (1, 'alpha'), (2, 'beta');"),
        });

        QVector<MultiQueryTargetSpec> specs;
        for (int i = 1; i <= 6; ++i) {
            MultiQueryTargetSpec s;
            const QString dbTag = QStringLiteral("tenant_0%1").arg(i);
            s.targetId = makeMultiQueryTargetId(prof.id, dbTag);
            s.profileId = prof.id;
            s.profileName = prof.name;
            s.driver = prof.driver;
            s.database = dbTag;
            s.enabled = true;
            specs.push_back(s);
        }

        for (int cap : {1, 2}) {
            MultiQueryOptions opts;
            opts.sourceDialect = DatabaseKind::SQLite;
            opts.maxConcurrency = 4;
            opts.maxConcurrencyPerConnection = cap;
            opts.reuseSessionPerConnection = true;

            const auto plan = prepareMultiQueryPlan(
                QStringLiteral("SELECT id, label FROM items ORDER BY id;"), specs, opts);
            QCOMPARE(plan.runnableCount, 6);

            std::atomic<int> active{0};
            std::atomic<int> maxObserved{0};
            const auto outcomes = executeMultiQueryBatch(
                {prof}, plan, opts, cancellation(),
                [&](const QString &, MultiQueryTargetState st) {
                    if (st == MultiQueryTargetState::Running) {
                        const int cur = active.fetch_add(1) + 1;
                        int prev = maxObserved.load();
                        while (cur > prev && !maxObserved.compare_exchange_weak(prev, cur)) {}
                    } else if (st == MultiQueryTargetState::Succeeded ||
                               st == MultiQueryTargetState::Failed ||
                               st == MultiQueryTargetState::Cancelled ||
                               st == MultiQueryTargetState::Skipped) {
                        active.fetch_sub(1);
                    }
                });
            QCOMPARE(outcomes.size(), 6);
            QVERIFY2(maxObserved.load() <= cap,
                     qPrintable(QStringLiteral("Observed %1 concurrent > cap %2").arg(maxObserved.load()).arg(cap)));
            for (const auto &o : outcomes)
                QCOMPARE(o.state, MultiQueryTargetState::Succeeded);

            const auto unified = buildUnifiedMultiQueryResult(outcomes);
            QCOMPARE(unified.rows.size(), 12);
            QCOMPARE(unified.rows[0][2].toString(), QStringLiteral("tenant_01"));
            QCOMPARE(unified.rows[10][2].toString(), QStringLiteral("tenant_06"));

            const auto diff = buildMultiQueryDiff(outcomes);
            QVERIFY(diff.valid);
            QCOMPARE(diff.baselineName, QStringLiteral("SharedSQLite · tenant_01"));
            QCOMPARE(diff.matchingTargets, 6);

            const auto sheets = buildMultiQueryXlsxSheets(outcomes, unified, diff);
            // 1 summary + 1 unified + 1 diff + 6 per-target sheets
            QCOMPARE(sheets.size(), 9);
            QSet<QString> names;
            for (const auto &sh : sheets)
                names.insert(sh.name);
            QCOMPARE(names.size(), 9);
        }
    }

    void presetAndPaneMultiScopeExpandDuplicateCollapse() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString presetPath = dir.filePath(QStringLiteral("multi_scope_presets.json"));

        ConnectionProfile myProf;
        myProf.id = QStringLiteral("my-cluster");
        myProf.name = QStringLiteral("MySQL-A");
        myProf.driver = DatabaseKind::MySQL;
        myProf.database = QStringLiteral("default_db");
        myProf.environment = ConnectionEnvironment::Development;

        ConnectionProfile pgProf;
        pgProf.id = QStringLiteral("pg-cluster");
        pgProf.name = QStringLiteral("PG-A");
        pgProf.driver = DatabaseKind::PostgreSQL;
        pgProf.database = QStringLiteral("app");
        pgProf.environment = ConnectionEnvironment::Testing;

        // Preset serialization round-trip with multiple targets on one profileId
        MultiQueryPreset preset;
        preset.id = QStringLiteral("p-scope");
        preset.name = QStringLiteral("Multi-Tenant Check");
        preset.masterSql = QStringLiteral("SELECT 1;");
        preset.options.maxConcurrency = 6;
        preset.options.maxConcurrencyPerConnection = 3;
        preset.options.reuseSessionPerConnection = false;
        for (const QString &db : {QStringLiteral("tenant_1"), QStringLiteral("tenant_2"), QStringLiteral("tenant_3")}) {
            MultiQueryTargetSpec s;
            s.targetId = makeMultiQueryTargetId(myProf.id, db);
            s.profileId = myProf.id;
            s.profileName = myProf.name;
            s.driver = myProf.driver;
            s.database = db;
            s.enabled = true;
            preset.targets.push_back(s);
        }
        QVERIFY(saveMultiQueryPresetsFile(presetPath, {preset}));
        const auto loaded = loadMultiQueryPresetsFile(presetPath);
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded[0].options.maxConcurrencyPerConnection, 3);
        QCOMPARE(loaded[0].options.reuseSessionPerConnection, false);
        QCOMPARE(loaded[0].targets.size(), 3);
        QCOMPARE(loaded[0].targets[0].database, QStringLiteral("tenant_1"));
        QCOMPARE(loaded[0].targets[2].database, QStringLiteral("tenant_3"));

        QVector<ConnectionProfile> profiles{myProf, pgProf};
        MultiQueryPane pane(
            &profiles,
            nullptr, nullptr,
            [](const QString &) { return QVector<CatalogNode>{}; },
            presetPath);
        pane.resize(1100, 720);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        QCOMPARE(pane.targetModel()->rows().size(), 2);

        pane.applyExpandedScopesForProfile(
            myProf.id,
            {{QStringLiteral("tenant_1"), {}}, {QStringLiteral("tenant_2"), {}}, {QStringLiteral("tenant_3"), {}}},
            true);
        QCOMPARE(pane.targetModel()->rows().size(), 4);
        QSet<QString> tids;
        for (const auto &r : pane.targetModel()->rows())
            tids.insert(r.spec.targetId);
        QCOMPARE(tids.size(), 4);

        // refreshConnections must preserve expanded rows and update live profile metadata
        profiles[0].name = QStringLiteral("MySQL-A-Renamed");
        pane.refreshConnections();
        QCOMPARE(pane.targetModel()->rows().size(), 4);
        QCOMPARE(pane.targetModel()->rows()[0].spec.profileName, QStringLiteral("MySQL-A-Renamed"));
        QCOMPARE(pane.targetModel()->rows()[2].spec.database, QStringLiteral("tenant_3"));

        // duplicate -> remove -> collapse
        const QString dupId = pane.duplicateTargetRow(pane.targetModel()->rows()[0].spec.targetId);
        QVERIFY(!dupId.isEmpty());
        QCOMPARE(pane.targetModel()->rows().size(), 5);
        pane.removeTargetRow(dupId);
        QCOMPARE(pane.targetModel()->rows().size(), 4);
        pane.collapseExpandedTargets(myProf.id);
        QCOMPARE(pane.targetModel()->rows().size(), 2);
        QCOMPARE(pane.targetModel()->rows()[0].spec.targetId, myProf.id);

        // Applying saved preset restores all 3 expanded rows and throttling options
        auto *presetCombo = pane.findChild<QComboBox *>(QStringLiteral("multiQueryPresetSelect"));
        QVERIFY(presetCombo);
        const int pIdx = presetCombo->findData(QStringLiteral("p-scope"));
        QVERIFY(pIdx >= 0);
        presetCombo->setCurrentIndex(pIdx);
        emit presetCombo->activated(pIdx);
        QCOMPARE(pane.targetModel()->rows().size(), 4);
        QCOMPARE(pane.currentOptions().maxConcurrencyPerConnection, 3);
        QCOMPARE(pane.currentOptions().reuseSessionPerConnection, false);
    }

    void perTargetErrorPanelAndSummaryCellDetailCopy() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("err_test.sqlite"));
        QVector<ConnectionProfile> profiles{sqliteProfile(QStringLiteral("s1"), QStringLiteral("SQLite-Err"), dbPath)};
        execSqliteSetup(profiles[0], {QStringLiteral("CREATE TABLE real_t (id INT);")});

        MultiQueryPane pane(
            &profiles,
            [&profiles](const QString &id) -> std::optional<ConnectionProfile> {
                for (const auto &p : profiles) {
                    if (p.id == id)
                        return p;
                }
                return std::nullopt;
            },
            nullptr, nullptr, dir.filePath(QStringLiteral("presets.json")));
        pane.resize(1100, 720);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));

        auto *sourceCombo = pane.findChild<QComboBox *>(QStringLiteral("multiQuerySourceDialectSelect"));
        if (sourceCombo) {
            const int sqIdx = sourceCombo->findData(static_cast<int>(DatabaseKind::SQLite));
            if (sqIdx >= 0)
                sourceCombo->setCurrentIndex(sqIdx);
        }
        pane.targetModel()->mutableRows()[0].spec.enabled = true;
        pane.targetModel()->notifyTargetChanged(0);

        auto *editor = pane.findChild<SqlEditor *>(QStringLiteral("multiQueryMasterEditor"));
        QVERIFY(editor);
        editor->setPlainText(QStringLiteral("SELECT * FROM nonexistent_table_xyz;"));
        pane.executeAll();
        QTRY_VERIFY_WITH_TIMEOUT(
            pane.summaryModel()->outcomes().size() == 1 &&
                pane.summaryModel()->outcomes().at(0).state == MultiQueryTargetState::Failed,
            5000);
        const auto &failOutcome = pane.summaryModel()->outcomes().at(0);
        QCOMPARE(failOutcome.state, MultiQueryTargetState::Failed);
        QVERIFY(!failOutcome.error.isEmpty());

        auto *summaryTable = pane.findChild<QTableView *>(QStringLiteral("multiQuerySummaryTable"));
        QVERIFY(summaryTable);
        emit summaryTable->clicked(pane.summaryModel()->index(0, MultiQuerySummaryModel::ColMessage));
        QCoreApplication::processEvents();

        auto *detailDlg = pane.findChild<QDialog *>(QStringLiteral("multiQueryMessageDetailDialog"));
        QVERIFY(detailDlg && detailDlg->isVisible());
        auto *detailView = detailDlg->findChild<QPlainTextEdit *>(QStringLiteral("multiQueryMessageDetailView"));
        QVERIFY(detailView);
        QVERIFY(detailView->toPlainText().contains(QStringLiteral("nonexistent_table_xyz")));
        auto *detailCopyBtn = detailDlg->findChild<QPushButton *>(QStringLiteral("multiQueryCopyDetailBtn"));
        QVERIFY(detailCopyBtn);
        if (auto *cb = QApplication::clipboard())
            cb->clear();
        QTest::mouseClick(detailCopyBtn, Qt::LeftButton);
        if (auto *cb = QApplication::clipboard())
            QVERIFY(cb->text().contains(QStringLiteral("nonexistent_table_xyz")));

        auto *switchBtn = detailDlg->findChild<QPushButton *>(QStringLiteral("multiQuerySwitchToPerTargetBtn"));
        QVERIFY(switchBtn);
        QTest::mouseClick(switchBtn, Qt::LeftButton);
        QCoreApplication::processEvents();

        auto *outputTabs = pane.findChild<QTabWidget *>(QStringLiteral("multiQueryOutputTabs"));
        QVERIFY(outputTabs);
        QCOMPARE(outputTabs->currentIndex(), 1);
        auto *stack = pane.findChild<QStackedWidget *>(QStringLiteral("multiQueryPerTargetStack"));
        auto *errPage = pane.findChild<QWidget *>(QStringLiteral("multiQueryPerTargetErrorPage"));
        auto *errView = pane.findChild<QPlainTextEdit *>(QStringLiteral("multiQueryPerTargetErrorView"));
        auto *errCopyBtn = pane.findChild<QToolButton *>(QStringLiteral("multiQueryCopyPerTargetError"));
        QVERIFY(stack && errPage && errView && errCopyBtn);
        QCOMPARE(stack->currentWidget(), errPage);
        QVERIFY(errView->toPlainText().contains(QStringLiteral("nonexistent_table_xyz")));
        if (auto *cb = QApplication::clipboard())
            cb->clear();
        QTest::mouseClick(errCopyBtn, Qt::LeftButton);
        if (auto *cb = QApplication::clipboard())
            QVERIFY(cb->text().contains(QStringLiteral("nonexistent_table_xyz")));

        // Running valid SQL switches the lower area back to the result grid.
        editor->setPlainText(QStringLiteral("SELECT 1 AS ok;"));
        pane.executeAll();
        QTRY_VERIFY_WITH_TIMEOUT(
            pane.summaryModel()->outcomes().size() == 1 &&
                pane.summaryModel()->outcomes().at(0).state == MultiQueryTargetState::Succeeded,
            5000);
        auto *grid = pane.findChild<QWidget *>(QStringLiteral("multiQueryPerTargetGrid"));
        QVERIFY(grid);
        QCOMPARE(stack->currentWidget(), grid);
        QCOMPARE(pane.perTargetResultModel()->rowCount(), 1);
    }

    void damengDualConversionAndSchemaSwitch() {
        MultiQueryTargetSpec dmTarget;
        dmTarget.targetId = QStringLiteral("dm1");
        dmTarget.profileId = QStringLiteral("dm1");
        dmTarget.profileName = QStringLiteral("skylerx-dm8");
        dmTarget.driver = DatabaseKind::Dameng;
        dmTarget.schema = QStringLiteral("SYSDBA");
        dmTarget.enabled = true;
        dmTarget.sqlMode = MultiQuerySqlMode::AutoConvert;

        // 1. MySQL SELECT without FROM -> Dameng must emit unqualified DUAL (never SYS.DUAL).
        {
            MultiQueryOptions opts;
            opts.sourceDialect = DatabaseKind::MySQL;
            opts.autoConvertHeterogeneous = true;
            const auto plan = prepareMultiQueryPlan(QStringLiteral("SELECT 1 AS ping;"), {dmTarget}, opts);
            QCOMPARE(plan.targets.size(), 1);
            const auto &t = plan.targets.at(0);
            QCOMPARE(t.conversionStatus, MultiQueryConversionStatus::Equivalent);
            QVERIFY(!t.blocked);
            QVERIFY(t.resolvedSql.contains(QStringLiteral("DUAL"), Qt::CaseInsensitive));
            QVERIFY(!t.resolvedSql.contains(QStringLiteral("SYS.DUAL"), Qt::CaseInsensitive));
            QVERIFY(!t.resolvedSql.contains(QStringLiteral("\"SYS\".\"DUAL\""), Qt::CaseInsensitive));
        }

        // 2. Oracle SELECT ... FROM SYS.DUAL -> Dameng must rewrite SYS.DUAL to unqualified DUAL.
        {
            MultiQueryOptions opts;
            opts.sourceDialect = DatabaseKind::Oracle;
            opts.autoConvertHeterogeneous = true;
            const auto plan = prepareMultiQueryPlan(QStringLiteral("SELECT 1 AS ping FROM SYS.DUAL;"), {dmTarget}, opts);
            QCOMPARE(plan.targets.size(), 1);
            const auto &t = plan.targets.at(0);
            QCOMPARE(t.conversionStatus, MultiQueryConversionStatus::Equivalent);
            QVERIFY(!t.blocked);
            QVERIFY(t.resolvedSql.contains(QStringLiteral("DUAL"), Qt::CaseInsensitive));
            QVERIFY(!t.resolvedSql.contains(QStringLiteral("SYS.DUAL"), Qt::CaseInsensitive));
            QVERIFY(!t.resolvedSql.contains(QStringLiteral("\"SYS\".\"DUAL\""), Qt::CaseInsensitive));
        }

        // 3. applyQuerySchema on Dameng must execute SET SCHEMA "SYSDBA" instead of raw JDBC setQuerySchema.
        {
            class FakeDamengDatabase final : public Database {
            public:
                QStringList executedSql;
                bool setQuerySchemaCalled = false;
                QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                    executedSql << sql;
                    return {};
                }
                QueryResult executeBound(const QString &sql, const QVector<QVariant> &, QueryLimits,
                                         const Cancellation &) override {
                    executedSql << sql;
                    return {};
                }
                void setQuerySchema(const QString &, const Cancellation &) override {
                    setQuerySchemaCalled = true;
                }
                QStringList tables() override { return {}; }
                QString serverVersion() override { return QStringLiteral("8.1.3.162"); }
            };

            FakeDamengDatabase fakeDb;
            ConnectionProfile dmProfile;
            dmProfile.id = QStringLiteral("dm1");
            dmProfile.name = QStringLiteral("skylerx-dm8");
            dmProfile.driver = DatabaseKind::Dameng;
            applyQuerySchema(fakeDb, dmProfile, QStringLiteral("SYSDBA"), cancellation());
            QVERIFY(!fakeDb.setQuerySchemaCalled);
            QCOMPARE(fakeDb.executedSql, QStringList{QStringLiteral("SET SCHEMA \"SYSDBA\"")});
        }
    }
};

QTEST_MAIN(MultiQueryTest)
#include "multi_query_test.moc"
