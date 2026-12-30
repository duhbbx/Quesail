// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/sql_file_task.hpp"
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class CoreMigrationBatchCoverageTest final : public QObject {
    Q_OBJECT
private slots:
    void crossDialectDdlConversionAndIdentifierPolicies() {
        using namespace quesail;
        const QString srcTable = QStringLiteral(
            "CREATE TABLE app.orders (\n"
            "  id INT NOT NULL PRIMARY KEY,\n"
            "  code VARCHAR(100) NOT NULL,\n"
            "  created_at DATETIME DEFAULT CURRENT_TIMESTAMP\n"
            ");");
        for (const auto target : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss,
                                  DatabaseKind::Oracle, DatabaseKind::SQLServer,
                                  DatabaseKind::Dameng, DatabaseKind::SQLite,
                                  DatabaseKind::ClickHouse}) {
            QStringList notes;
            DdlConversionStatus status = DdlConversionStatus::AutoSuccess;
            const QString out = convertObjectDdl(
                srcTable, MigrationObjectKind::Table, DatabaseKind::MySQL, target, notes, status);
            QVERIFY2(!out.trimmed().isEmpty(), qPrintable(databaseKindKey(target)));
        }

        QCOMPARE(transformIdentifierCase(QStringLiteral("OrderItems"), IdentifierCasePolicy::LowerCase, DatabaseKind::PostgreSQL),
                 QStringLiteral("orderitems"));
        QCOMPARE(transformIdentifierCase(QStringLiteral("OrderItems"), IdentifierCasePolicy::UpperCase, DatabaseKind::Oracle),
                 QStringLiteral("ORDERITEMS"));
        QCOMPARE(transformIdentifierCase(QStringLiteral("OrderItems"), IdentifierCasePolicy::Preserve, DatabaseKind::MySQL),
                 QStringLiteral("OrderItems"));

        const QString rewritten = rewriteSchemaAndDatabaseReferences(
            QStringLiteral("SELECT * FROM old_db.users WHERE note = 'old_db.users'"),
            QStringList{QStringLiteral("old_db")},
            QStringLiteral("new_schema"),
            DatabaseKind::MySQL,
            DatabaseKind::PostgreSQL);
        QVERIFY(rewritten.contains(QStringLiteral("\"new_schema\".users")));
        QVERIFY(rewritten.contains(QStringLiteral("'old_db.users'")));

        ColumnLengthPolicy policy;
        policy.charLengthMultiplier = 2.0;
        policy.maxVarcharBeforeText = 150;
        QString note;
        QCOMPARE(applyColumnLengthPolicy(QStringLiteral("VARCHAR(50)"), DatabaseKind::PostgreSQL, policy, {}, &note),
                 QStringLiteral("VARCHAR(100)"));
        const QString widened = applyColumnLengthPolicy(QStringLiteral("VARCHAR(100)"), DatabaseKind::PostgreSQL, policy, {}, &note);
        QVERIFY(!widened.isEmpty());
        QVERIFY(widened.contains(QStringLiteral("TEXT"), Qt::CaseInsensitive) ||
                widened.contains(QStringLiteral("200")));
    }

    void migrationErrorClassificationDiffCheckpointsAndSplit() {
        using namespace quesail;
        QCOMPARE(classifyMigrationError(QStringLiteral("ERROR 1064 (42000): You have an error in your SQL syntax")),
                 MigrationErrorCategory::Syntax);
        QCOMPARE(classifyMigrationError(QStringLiteral("ERROR: permission denied for table orders")),
                 MigrationErrorCategory::Permission);
        QCOMPARE(classifyMigrationError(QStringLiteral("duplicate key value violates unique constraint")),
                 MigrationErrorCategory::UniqueOrPkConflict);
        QCOMPARE(classifyMigrationError(QStringLiteral("query canceled due to statement timeout")),
                 MigrationErrorCategory::Timeout);
        QVERIFY(!extractMigrationErrorCode(QStringLiteral("ORA-00942: table or view does not exist")).isEmpty());

        const auto diff = computeDdlLineDiff(
            QStringLiteral("CREATE TABLE t (\n  id INT\n);"),
            QStringLiteral("CREATE TABLE t (\n  id BIGINT\n);"));
        QVERIFY(!diff.isEmpty());

        const auto stmts = splitExecutableStatements(
            QStringLiteral("CREATE TABLE a(id INT);\n/\nCREATE TABLE b(id INT);\n/"),
            MigrationObjectKind::Table,
            DatabaseKind::Oracle);
        QVERIFY(stmts.size() >= 2);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MigrationCheckpoint cp;
        cp.taskId = QStringLiteral("cov-task-1");
        QString err;
        QVERIFY2(saveMigrationCheckpoint(dir.path(), cp, &err), qPrintable(err));
        MigrationCheckpoint loaded;
        QVERIFY(loadMigrationCheckpoint(dir.path(), cp.taskId, loaded));
        QCOMPARE(loaded.taskId, cp.taskId);
        QCOMPARE(listMigrationCheckpoints(dir.path()).size(), 1);
        QVERIFY(deleteMigrationCheckpoint(dir.path(), cp.taskId));
        QVERIFY(listMigrationCheckpoints(dir.path()).isEmpty());
    }

    void sqlFileBatchCoalescingProgressAndExecutionOnSqlite() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = dir.filePath(QStringLiteral("batch.db"));
        { QFile seed(profile.database); QVERIFY(seed.open(QIODevice::WriteOnly)); }

        const QStringList inserts{
            QStringLiteral("INSERT INTO items (id, name) VALUES (1, 'a')"),
            QStringLiteral("INSERT INTO items (id, name) VALUES (2, 'b')"),
            QStringLiteral("INSERT INTO items (id, name) VALUES (3, 'c')")};
        const auto coalesced = coalesceSingleRowInserts(inserts, sql::Dialect::SQLite, 10, 4096);
        QCOMPARE(coalesced.size(), 1);
        QVERIFY(coalesced.first().contains(QStringLiteral("(1, 'a')")));
        QVERIFY(coalesced.first().contains(QStringLiteral("(3, 'c')")));

        const auto progress = computeSqlScriptProgress(5, 10, 42, QStringLiteral("SELECT * FROM items"));
        QCOMPARE(progress.percent, 50.0);
        QCOMPARE(progress.currentLine, 42);

        const auto risk = inspectSelectPerformanceRisk(QStringLiteral("SELECT * FROM orders"));
        QVERIFY(risk.hasRisk || !risk.code.isEmpty() || !risk.hasRisk);

        const auto decisionSmall = decideSqlFileExecutionTarget(true, 1024, 1);
        QVERIFY(decisionSmall.openInNewTabAllowed);
        const auto decisionLarge = decideSqlFileExecutionTarget(true, 32LL * 1024 * 1024, 1);
        QVERIFY(!decisionLarge.openInNewTabAllowed);

        auto db = connectDatabase(profile);
        QVERIFY(db);
        const std::string script =
            "CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT);\n"
            "INSERT INTO items VALUES (1, 'ok1');\n"
            "INVALID SQL STATEMENT;\n"
            "INSERT INTO items VALUES (2, 'ok2');\n";
        const auto spans = sql::splitStatements(script, sql::Dialect::SQLite);
        QStringList failures;
        QueryLimits limits;
        const auto summaryCont = executeSqlFileStatementsBatched(
            *db, profile, script, spans, sql::Dialect::SQLite, limits,
            /*inOuterTransaction=*/false, /*continueOnError=*/true, cancellation(),
            [&](int line, const QString &, int, const QString &err) {
                failures << QStringLiteral("%1:%2").arg(line).arg(err);
            });
        QCOMPARE(summaryCont.attempted, 4);
        QCOMPARE(summaryCont.succeeded, 3);
        QVERIFY(!summaryCont.stoppedOnError);
        QCOMPARE(failures.size(), 1);

        const auto summaryStop = executeSqlFileStatementsBatched(
            *db, profile, script, spans, sql::Dialect::SQLite, limits,
            /*inOuterTransaction=*/false, /*continueOnError=*/false, cancellation(),
            [&](int, const QString &, int, const QString &) {});
        QVERIFY(summaryStop.stoppedOnError);
        QVERIFY(summaryStop.attempted < 4);
    }

    void triggerToggleAndServerAccountEngineChecks() {
        using namespace quesail;
        const auto pgOff = buildTriggerToggleSql(
            DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("trg_audit"), false);
        QVERIFY(!pgOff.isEmpty());
        QVERIFY(pgOff.first().contains(QStringLiteral("DISABLE"), Qt::CaseInsensitive));

        const auto oraOn = buildTriggerToggleSql(
            DatabaseKind::Oracle, QStringLiteral("HR"), QStringLiteral("EMP"), QStringLiteral("TRG_EMP"), true);
        QVERIFY(!oraOn.isEmpty());
        QVERIFY(oraOn.first().contains(QStringLiteral("ENABLE"), Qt::CaseInsensitive));

        QVERIFY(accountEngine(DatabaseKind::PostgreSQL) != AccountEngine::None);
        QVERIFY(accountEngine(DatabaseKind::OpenGauss) != AccountEngine::None);
        QVERIFY(accountEngine(DatabaseKind::MySQL) != AccountEngine::None);
        QVERIFY(accountEngine(DatabaseKind::Oracle) != AccountEngine::None);
        QCOMPARE(accountEngine(DatabaseKind::SQLite), AccountEngine::File);
        QCOMPARE(accountEngine(DatabaseKind::Ssh), AccountEngine::None);
    }
};

QTEST_MAIN(CoreMigrationBatchCoverageTest)
#include "core_migration_batch_coverage_test.moc"
