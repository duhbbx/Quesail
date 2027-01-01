// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/compare_runtime.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/migration_runtime.hpp"
#include "top10_golden_live_helpers.hpp"

#include <QSet>
#include <QTemporaryDir>
#include <QTest>

using namespace quesail;
using namespace quesail::test::golden;

namespace {

constexpr GoldenEngineSpec kTop10GoldenSpecs[] = {
    {1,  DatabaseKind::SQLite,     "SQLite",     "sqlite",     "QUESAIL_LIVE_SQLITE",     nullptr,                 "embedded",   0,     0,     "",        "",         "main",   false, true,  false, true,  true,  true},
    {2,  DatabaseKind::MySQL,      "MySQL",      "mysql",      "QUESAIL_LIVE_MYSQL",      nullptr,                 "core",       3306,  33106, "root",    "quesail",  "",       false, true,  true,  true,  true,  true},
    {3,  DatabaseKind::PostgreSQL, "PostgreSQL", "postgres",   "QUESAIL_LIVE_PG",         nullptr,                 "core",       5432,  54432, "postgres","postgres", "public", false, true,  true,  true,  true,  true},
    {4,  DatabaseKind::Oracle,     "Oracle",     "oracle",     "QUESAIL_LIVE_ORACLE",     nullptr,                 "enterprise", 1521,  15211, "quesail",   "FREEPDB1", "",       false, true,  false, true,  true,  true},
    {5,  DatabaseKind::SQLServer,  "SQLServer",  "sqlserver",  "QUESAIL_LIVE_SQLSERVER",  "QUESAIL_LIVE_MSSQL",    "enterprise", 1433,  14433, "sa",      "master",   "dbo",    false, true,  true,  true,  true,  true},
    {6,  DatabaseKind::Dameng,     "Dameng",     "dameng",     "QUESAIL_LIVE_DAMENG",     nullptr,                 "domestic",   5236,  0,     "SYSDBA",  "",         "SYSDBA", false, true,  false, true,  true,  true},
    {7,  DatabaseKind::OpenGauss,  "OpenGauss",  "opengauss",  "QUESAIL_LIVE_OPENGAUSS",  nullptr,                 "enterprise", 5432,  55432, "gaussdb", "test",     "public", false, true,  true,  true,  true,  true},
    {8,  DatabaseKind::Kingbase,   "Kingbase",   "kingbase",   "QUESAIL_LIVE_KINGBASE",   nullptr,                 "domestic",   54321, 0,     "system",  "test",     "public", false, true,  true,  true,  true,  true},
    {9,  DatabaseKind::OceanBase,  "OceanBase",  "oceanbase",  "QUESAIL_LIVE_OB",         "QUESAIL_LIVE_OCEANBASE","enterprise", 2881,  28811, "root@test", "test",     "",       false, true,  true,  true,  true,  true},
    {10, DatabaseKind::ClickHouse, "ClickHouse", "clickhouse", "QUESAIL_LIVE_CLICKHOUSE", nullptr,                 "core",       8123,  18123, "default", "default",  "",       false, true,  false, true,  false, false},
    {11, DatabaseKind::Doris,      "Doris",      "doris",      "QUESAIL_LIVE_DORIS",      nullptr,                 "olap",       9030,  39030, "root",    "",         "",       false, true,  true,  true,  false, false},
    {12, DatabaseKind::Redis,      "Redis",      "redis",      "QUESAIL_LIVE_REDIS",      nullptr,                 "core",       6379,  16379, "",        "",         "",       true,  false, false, false, false, false},
};

constexpr int kTop10GoldenCount = int(sizeof(kTop10GoldenSpecs) / sizeof(kTop10GoldenSpecs[0]));

const GoldenEngineSpec* findGoldenSpec(DatabaseKind kind) {
    for (int i = 0; i < kTop10GoldenCount; ++i) {
        if (kTop10GoldenSpecs[i].kind == kind)
            return &kTop10GoldenSpecs[i];
    }
    return nullptr;
}

} // namespace

class Top10GoldenLiveTest final : public QObject {
    Q_OBJECT

private:
    QVector<GoldenEngineReport> reports_;

    void runNetworkedEngine(DatabaseKind kind, const QString& dbOverride = {}) {
        const GoldenEngineSpec* spec = findGoldenSpec(kind);
        QVERIFY(spec != nullptr);
        GoldenReportGuard guard(*spec, &reports_);

        if (isEngineExplicitlySkipped(*spec)) {
            guard.markSkip(QStringLiteral("skipped via QUESAIL_LIVE_SKIP_ENGINES"));
            QSKIP("Engine skipped via QUESAIL_LIVE_SKIP_ENGINES");
        }

        const auto profileOpt = loadGoldenLiveProfile(*spec, dbOverride);
        if (!profileOpt.has_value()) {
            const QString msg = QStringLiteral("%1_PORT not set").arg(QString::fromLatin1(spec->envPrefix));
            guard.markSkip(msg);
            QSKIP(qPrintable(msg));
        }

        const ConnectionProfile profile = *profileOpt;
        if (!availableDrivers().contains(profile.driver)) {
            const QString msg = QStringLiteral("%1 driver not compiled/available in this build")
                                    .arg(QString::fromLatin1(spec->name));
            guard.markSkip(msg);
            QSKIP(qPrintable(msg));
        }

        std::unique_ptr<Database> db;
        try {
            db = connectDatabase(profile);
        } catch (const std::exception& ex) {
            const QString msg = QStringLiteral("connect failed: %1").arg(QString::fromUtf8(ex.what()));
            guard.markFail(msg);
            QFAIL(qPrintable(msg));
        }
        if (!db || !db->healthy()) {
            const QString msg = QStringLiteral("driver returned unhealthy connection");
            guard.markFail(msg);
            QFAIL(qPrintable(msg));
        }

        if (spec->isRedis)
            verifyRedisGoldenJourneys(*db, profile, guard);
        else
            verifySqlGoldenJourneys(*db, *spec, profile, {}, guard);

        const QString err = guard.report.firstFailure();
        if (!err.isEmpty()) {
            guard.markFail(err);
            QFAIL(qPrintable(err));
        }
        guard.markPass();
    }

private slots:
    void initTestCase() {
        installMigrationRuntimeHooks();
        installCompareRuntimeHooks();
        installDatagenRuntimeHooks();
    }

    void cleanupTestCase() {
        writeGoldenReportJsonIfRequested(reports_);
    }

    void contractCatalogCoversTop10Engines() {
        QSet<QString> keys;
        for (int i = 0; i < kTop10GoldenCount; ++i) {
            const QString k = QString::fromLatin1(kTop10GoldenSpecs[i].kindKey);
            QVERIFY2(!keys.contains(k), qPrintable(QStringLiteral("Duplicate kindKey: ") + k));
            keys.insert(k);
        }
        QVERIFY(keys.contains(QStringLiteral("sqlite")));
        QVERIFY(keys.contains(QStringLiteral("mysql")));
        QVERIFY(keys.contains(QStringLiteral("postgres")));
        QVERIFY(keys.contains(QStringLiteral("oracle")));
        QVERIFY(keys.contains(QStringLiteral("sqlserver")));
        QVERIFY(keys.contains(QStringLiteral("dameng")));
        QVERIFY(keys.contains(QStringLiteral("opengauss")));
        QVERIFY(keys.contains(QStringLiteral("kingbase")));
        QVERIFY(keys.contains(QStringLiteral("oceanbase")));
        QVERIFY(keys.contains(QStringLiteral("clickhouse")));
        QVERIFY(keys.contains(QStringLiteral("doris")));
        QVERIFY(keys.contains(QStringLiteral("redis")));
    }

    void golden01SQLite() {
        const GoldenEngineSpec* spec = findGoldenSpec(DatabaseKind::SQLite);
        QVERIFY(spec != nullptr);
        GoldenReportGuard guard(*spec, &reports_);

        QTemporaryDir dir;
        if (!dir.isValid()) {
            guard.markFail(QStringLiteral("QTemporaryDir failed"));
            QFAIL("QTemporaryDir failed");
        }
        const QString dbPath = dir.filePath(QStringLiteral("golden_sqlite.db"));
        {
            sqlite3* handle = nullptr;
            if (sqlite3_open(dbPath.toUtf8().constData(), &handle) != SQLITE_OK || !handle) {
                if (handle) sqlite3_close(handle);
                guard.markFail(QStringLiteral("failed to initialize temp SQLite file"));
                QFAIL("failed to initialize temp SQLite file");
            }
            sqlite3_close(handle);
        }
        ConnectionProfile p;
        p.id = QStringLiteral("g10-sqlite");
        p.name = QStringLiteral("Golden10 SQLite");
        p.driver = DatabaseKind::SQLite;
        p.database = dbPath;
        p.credentialSource = CredentialSource::Passwordless;

        auto db = connectDatabase(p);
        if (!db || !db->healthy()) {
            guard.markFail(QStringLiteral("SQLite unhealthy"));
            QFAIL("SQLite unhealthy");
        }

        verifySqlGoldenJourneys(*db, *spec, p, QStringLiteral("main"), guard);
        const QString err = guard.report.firstFailure();
        if (!err.isEmpty()) {
            guard.markFail(err);
            QFAIL(qPrintable(err));
        }
        guard.markPass(QStringLiteral("embedded temp file"));
    }

    void golden02MySQL()      { runNetworkedEngine(DatabaseKind::MySQL); }
    void golden03PostgreSQL() { runNetworkedEngine(DatabaseKind::PostgreSQL); }
    void golden04Oracle()     { runNetworkedEngine(DatabaseKind::Oracle); }
    void golden05SQLServer()  { runNetworkedEngine(DatabaseKind::SQLServer); }
    void golden06Dameng()     { runNetworkedEngine(DatabaseKind::Dameng); }

    void golden07OpenGauss() {
        runNetworkedEngine(DatabaseKind::OpenGauss);
        const QString oraDb = qEnvironmentVariable("QUESAIL_LIVE_OPENGAUSS_ORACLE_DB").trimmed();
        if (!oraDb.isEmpty()) {
            const GoldenEngineSpec* spec = findGoldenSpec(DatabaseKind::OpenGauss);
            if (spec && !isEngineExplicitlySkipped(*spec)) {
                const auto pOpt = loadGoldenLiveProfile(*spec, oraDb);
                if (pOpt.has_value() && availableDrivers().contains(DatabaseKind::OpenGauss)) {
                    auto db = connectDatabase(*pOpt);
                    QVERIFY2(db && db->healthy(), "OpenGauss Oracle-compat DB connection failed");
                    GoldenEngineSpec oraSpec = *spec;
                    oraSpec.name = "OpenGauss-Ora";
                    oraSpec.kindKey = "opengauss_ora";
                    GoldenReportGuard oraGuard(oraSpec, &reports_);
                    verifySqlGoldenJourneys(*db, oraSpec, *pOpt, QStringLiteral("public"), oraGuard);
                    const QString err = oraGuard.report.firstFailure();
                    if (!err.isEmpty()) {
                        oraGuard.markFail(err);
                        QFAIL(qPrintable(err));
                    }
                    oraGuard.markPass(QStringLiteral("Oracle-compat db=") + oraDb);
                }
            }
        }
    }

    void golden08Kingbase()   { runNetworkedEngine(DatabaseKind::Kingbase); }
    void golden09OceanBase()  { runNetworkedEngine(DatabaseKind::OceanBase); }
    void golden10ClickHouse() { runNetworkedEngine(DatabaseKind::ClickHouse); }
    void golden11Doris()      { runNetworkedEngine(DatabaseKind::Doris); }
    void golden12Redis()      { runNetworkedEngine(DatabaseKind::Redis); }

    void golden13CrossDialectMySqlToPostgres() {
        const GoldenEngineSpec* mySpec = findGoldenSpec(DatabaseKind::MySQL);
        const GoldenEngineSpec* pgSpec = findGoldenSpec(DatabaseKind::PostgreSQL);
        QVERIFY(mySpec != nullptr && pgSpec != nullptr);
        if (isEngineExplicitlySkipped(*mySpec) || isEngineExplicitlySkipped(*pgSpec))
            QSKIP("MySQL or PostgreSQL skipped");
        const auto myOpt = loadGoldenLiveProfile(*mySpec);
        const auto pgOpt = loadGoldenLiveProfile(*pgSpec);
        if (!myOpt.has_value() || !pgOpt.has_value())
            QSKIP("QUESAIL_LIVE_MYSQL_PORT or QUESAIL_LIVE_PG_PORT not set");
        if (!availableDrivers().contains(DatabaseKind::MySQL) ||
            !availableDrivers().contains(DatabaseKind::PostgreSQL)) {
            QSKIP("MySQL or PostgreSQL driver unavailable");
        }

        GoldenEngineSpec xSpec = *mySpec;
        xSpec.rank = 13;
        xSpec.name = "MySQL->PG";
        xSpec.kindKey = "cross_mysql_pg";
        xSpec.tier = "cross";
        GoldenReportGuard guard(xSpec, &reports_);
        QElapsedTimer timer;
        timer.start();

        const Cancellation cancel = cancellation();
        const QString tag = uniqueTag();
        const QString srcDbName = QStringLiteral("q_xsrc_") + tag;
        const QString dstSchema = QStringLiteral("q_xmig_") + tag;

        auto myDb = connectDatabase(*myOpt);
        auto pgDb = connectDatabase(*pgOpt);
        QVERIFY2(myDb && myDb->healthy(), "MySQL unhealthy");
        QVERIFY2(pgDb && pgDb->healthy(), "PostgreSQL unhealthy");

        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*myDb, QStringLiteral("DROP DATABASE IF EXISTS `%1`").arg(srcDbName), cancel);
            execBestEffort(*pgDb, QStringLiteral("DROP SCHEMA IF EXISTS \"%1\" CASCADE").arg(dstSchema), cancel);
        });

        auto err = myDb->execute(QStringLiteral("CREATE DATABASE `%1`").arg(srcDbName), goldenLimits(), cancel).error;
        if (err.isEmpty()) {
            err = myDb->execute(
                QStringLiteral(
                    "CREATE TABLE `%1`.`x_orders` ("
                    "  `id` INT AUTO_INCREMENT PRIMARY KEY,"
                    "  `title` VARCHAR(64) NOT NULL DEFAULT 'hello',"
                    "  `amount` DECIMAL(12,2),"
                    "  `active` BOOLEAN DEFAULT TRUE,"
                    "  INDEX `idx_x_orders_title` (`title`)"
                    ")").arg(srcDbName), goldenLimits(), cancel).error;
        }
        if (err.isEmpty()) {
            err = myDb->execute(
                QStringLiteral(
                    "INSERT INTO `%1`.`x_orders` (`title`, `amount`, `active`) VALUES"
                    " ('跨库中文', 12.34, TRUE), ('alpha', 56.78, FALSE), ('beta', 99.00, TRUE)").arg(srcDbName),
                goldenLimits(), cancel).error;
        }
        if (!err.isEmpty()) {
            guard.report.setJourney(QStringLiteral("rename_preflight_cross_mig"), QStringLiteral("fail"), timer.elapsed(), err);
            guard.markFail(err);
            QFAIL(qPrintable(err));
        }

        ConnectionProfile srcProf = *myOpt;
        srcProf.database = srcDbName;
        const ConnectionProfile dstProf = *pgOpt;

        const auto checks = runMigrationPreChecks(srcProf, QStringList{srcDbName},
                                                  dstProf, dstSchema, nullptr, true, cancel);
        for (int i = 0; i < int(checks.size()); ++i) {
            if (checks.at(i).severity == PreCheckSeverity::Blocker) {
                err = QStringLiteral("PreCheck blocker [%1]: %2").arg(checks.at(i).title, checks.at(i).summary);
                break;
            }
        }
        if (err.isEmpty()) {
            auto plan = planMigrationTask(srcProf, QStringList{srcDbName}, dstProf, dstSchema,
                                          ObjectSelectionMode::AllLive, ObjectConflictPolicy::Overwrite,
                                          DataConflictPolicy::TruncateAndInsert, cancel);
            MigrationExecutionOptions opts;
            opts.batchSize = 100;
            opts.workerThreads = 1;
            opts.autoCreateTargetSchema = true;
            opts.continueOnError = false;
            const auto report = runMigrationTask(srcProf, dstProf, plan, opts, nullptr, cancel);
            int failed = 0;
            for (int i = 0; i < int(report.objects.size()); ++i) {
                if (report.objects.at(i).status == QStringLiteral("failed")) {
                    ++failed;
                    if (err.isEmpty()) err = report.objects.at(i).errorSummary;
                }
            }
            if (failed > 0 || report.totalMigratedRows < 3)
                err = QStringLiteral("failed=%1 rows=%2 (%3)").arg(failed).arg(report.totalMigratedRows).arg(err);
            else
                (void)runPostMigrationVerification(srcProf, dstProf, plan, 10, cancel);
        }

        guard.report.setJourney(QStringLiteral("rename_preflight_cross_mig"),
                                err.isEmpty() ? QStringLiteral("pass") : QStringLiteral("fail"),
                                timer.elapsed(), err);
        if (!err.isEmpty()) {
            guard.markFail(err);
            QFAIL(qPrintable(err));
        }
        guard.markPass(QStringLiteral("MySQL->PG 3 rows migrated"));
    }
};

QTEST_GUILESS_MAIN(Top10GoldenLiveTest)
#include "top10_golden_live_test.moc"
