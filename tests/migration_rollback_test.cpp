// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_rollback.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/migration_runtime.hpp"

#include <QTemporaryDir>
#include <QTest>
#include <sqlite3.h>

using namespace quesail;

namespace {

QString createTempSqlite(const QString &path, const char *sql = nullptr) {
    sqlite3 *h = nullptr;
    if (sqlite3_open(path.toUtf8().constData(), &h) != SQLITE_OK || !h) {
        if (h) sqlite3_close(h);
        return {};
    }
    if (sql && sqlite3_exec(h, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(h);
        return {};
    }
    sqlite3_close(h);
    return path;
}

} // namespace

class MigrationRollbackTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        installMigrationRuntimeHooks();
    }

    void reverseDependencyOrderAndDialectSql() {
        ConnectionProfile target;
        target.driver = DatabaseKind::Oracle;

        MigrationTaskPlan plan;
        plan.targetSchema = QStringLiteral("APP");

        MigrationObjectPlan dept;
        dept.objectKey = QStringLiteral("t:dept");
        dept.name = dept.targetName = QStringLiteral("DEPT");
        dept.kind = MigrationObjectKind::Table;
        plan.objects.append(dept);

        MigrationObjectPlan emp;
        emp.objectKey = QStringLiteral("t:emp");
        emp.name = emp.targetName = QStringLiteral("EMP");
        emp.kind = MigrationObjectKind::Table;
        emp.dependsOn = QStringList{QStringLiteral("DEPT")};
        plan.objects.append(emp);

        MigrationTaskReport report;
        auto addObj = [&](const QString &key, const QString &name, MigrationObjectKind kind) {
            MigrationObjectResult r;
            r.objectKey = key;
            r.objectName = r.targetName = name;
            r.kind = kind;
            r.schemaApplied = true;
            r.status = QStringLiteral("success");
            report.objects.append(r);
        };
        addObj(QStringLiteral("s:seq"), QStringLiteral("SEQ_EMP"), MigrationObjectKind::Sequence);
        addObj(QStringLiteral("t:dept"), QStringLiteral("DEPT"), MigrationObjectKind::Table);
        addObj(QStringLiteral("t:emp"), QStringLiteral("EMP"), MigrationObjectKind::Table);
        addObj(QStringLiteral("v:stats"), QStringLiteral("V_STATS"), MigrationObjectKind::View);
        addObj(QStringLiteral("tr:aud"), QStringLiteral("TRG_EMP"), MigrationObjectKind::Trigger);
        addObj(QStringLiteral("p:sp"), QStringLiteral("SP_RUN"), MigrationObjectKind::Procedure);

        const auto rb = buildMigrationRollbackPlan(target, plan, report, false);
        QStringList order;
        for (int i = 0; i < int(rb.items.size()); ++i)
            order.append(rb.items.at(i).objectName);

        QCOMPARE(order, (QStringList{
            QStringLiteral("TRG_EMP"),
            QStringLiteral("V_STATS"),
            QStringLiteral("SP_RUN"),
            QStringLiteral("EMP"),
            QStringLiteral("DEPT"),
            QStringLiteral("SEQ_EMP"),
        }));

        const QString oracleDrop = buildMigrationObjectDropSql(DatabaseKind::Oracle, QStringLiteral("APP"), QStringLiteral("EMP"), MigrationObjectKind::Table);
        QVERIFY2(oracleDrop.contains(QStringLiteral("CASCADE CONSTRAINTS PURGE")), qPrintable(oracleDrop));
        const QString pgDrop = buildMigrationObjectDropSql(DatabaseKind::OpenGauss, QStringLiteral("public"), QStringLiteral("emp"), MigrationObjectKind::Table);
        QVERIFY2(pgDrop.contains(QStringLiteral("DROP TABLE IF EXISTS")) && pgDrop.contains(QStringLiteral("CASCADE")), qPrintable(pgDrop));
        const QString myDrop = buildMigrationObjectDropSql(DatabaseKind::OceanBase, QStringLiteral("test"), QStringLiteral("emp"), MigrationObjectKind::Table);
        QVERIFY2(myDrop.contains(QStringLiteral("DROP TABLE IF EXISTS")), qPrintable(myDrop));
    }

    void liveSqliteMigrateAndOneClickRollback() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString srcPath = createTempSqlite(
            dir.filePath(QStringLiteral("src.db")),
            "CREATE TABLE dept(id INTEGER PRIMARY KEY, name TEXT);"
            "INSERT INTO dept VALUES (1, 'Eng');"
            "CREATE TABLE emp(id INTEGER PRIMARY KEY, dept_id INTEGER REFERENCES dept(id), name TEXT);"
            "INSERT INTO emp VALUES (10, 1, '张三');");
        const QString dstPath = createTempSqlite(dir.filePath(QStringLiteral("dst.db")));
        QVERIFY(!srcPath.isEmpty() && !dstPath.isEmpty());

        ConnectionProfile src;
        src.id = QStringLiteral("rb-src");
        src.driver = DatabaseKind::SQLite;
        src.database = srcPath;
        src.credentialSource = CredentialSource::Passwordless;

        ConnectionProfile dst;
        dst.id = QStringLiteral("rb-dst");
        dst.driver = DatabaseKind::SQLite;
        dst.database = dstPath;
        dst.credentialSource = CredentialSource::Passwordless;

        const auto cancel = cancellation();
        auto plan = planMigrationTask(src, QStringList{QStringLiteral("main")},
                                      dst, QStringLiteral("main"),
                                      ObjectSelectionMode::AllLive,
                                      ObjectConflictPolicy::Overwrite,
                                      DataConflictPolicy::TruncateAndInsert,
                                      cancel);
        QVERIFY(!plan.objects.isEmpty());

        MigrationExecutionOptions opts;
        opts.workerThreads = 1;
        opts.batchSize = 50;
        const auto migReport = runMigrationTask(src, dst, plan, opts, nullptr, cancel);
        QVERIFY(migReport.totalMigratedRows >= 2);

        auto rbPlan = buildMigrationRollbackPlan(dst, plan, migReport, false);
        QVERIFY(int(rbPlan.items.size()) >= 2);
        const QString script = exportMigrationRollbackSql(rbPlan);
        QVERIFY(script.contains(QStringLiteral("DROP TABLE"), Qt::CaseInsensitive));

        const auto rbReport = executeMigrationRollback(dst, rbPlan, cancel);
        QString diag = rbReport.summary;
        for (int i = 0; i < int(rbReport.items.size()); ++i) {
            if (!rbReport.items.at(i).error.isEmpty())
                diag += QStringLiteral("\n  %1: %2 | SQL: %3").arg(rbReport.items.at(i).objectName, rbReport.items.at(i).error, rbReport.items.at(i).dropSql);
        }
        QVERIFY2(rbReport.succeeded, qPrintable(diag));
        QCOMPARE(rbReport.failedCount, 0);

        auto db = connectDatabase(dst);
        QVERIFY(db && db->healthy());
        const auto check = db->execute(
            QStringLiteral("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name IN ('dept','emp')"),
            {10, 4096, 1024}, cancel);
        QVERIFY(check.error.isEmpty());
        QCOMPARE(check.rows.at(0).value(0).toInt(), 0);
    }
};

QTEST_GUILESS_MAIN(MigrationRollbackTest)
#include "migration_rollback_test.moc"
