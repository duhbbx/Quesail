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
    {4,  DatabaseKind::Oracle,     "Oracle",     "oracle",     "QUESAIL_LIVE_ORACLE",     nullptr,                 "enterprise", 1521,  15211, "system",  "FREEPDB1", "",       false, true,  false, true,  true,  true},
    {5,  DatabaseKind::SQLServer,  "SQLServer",  "sqlserver",  "QUESAIL_LIVE_SQLSERVER",  "QUESAIL_LIVE_MSSQL",    "enterprise", 1433,  14433, "sa",      "master",   "dbo",    false, true,  true,  true,  true,  true},
    {6,  DatabaseKind::Dameng,     "Dameng",     "dameng",     "QUESAIL_LIVE_DAMENG",     nullptr,                 "domestic",   5236,  0,     "SYSDBA",  "",         "SYSDBA", false, true,  false, true,  true,  true},
    {7,  DatabaseKind::OpenGauss,  "OpenGauss",  "opengauss",  "QUESAIL_LIVE_OPENGAUSS",  nullptr,                 "enterprise", 5432,  55432, "gaussdb", "test",     "public", false, true,  true,  true,  true,  true},
    {8,  DatabaseKind::Kingbase,   "Kingbase",   "kingbase",   "QUESAIL_LIVE_KINGBASE",   nullptr,                 "domestic",   54321, 0,     "system",  "test",     "public", false, true,  true,  true,  true,  true},
    {9,  DatabaseKind::OceanBase,  "OceanBase",  "oceanbase",  "QUESAIL_LIVE_OB",         "QUESAIL_LIVE_OCEANBASE","enterprise", 2881,  28811, "root",    "test",     "",       false, true,  true,  true,  true,  true},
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
};

QTEST_GUILESS_MAIN(Top10GoldenLiveTest)
#include "top10_golden_live_test.moc"
