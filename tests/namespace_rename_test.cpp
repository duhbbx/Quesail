// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/namespace_rename.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <sqlite3.h>

using namespace quesail;

namespace {

bool createSqliteFileWithData(const QString &path) {
    sqlite3 *raw = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &raw,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        if (raw)
            sqlite3_close(raw);
        return false;
    }
    const char *sql =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL);"
        "INSERT INTO users (id, name) VALUES (1, 'Alice'), (2, 'Bob');";
    char *err = nullptr;
    const int rc = sqlite3_exec(raw, sql, nullptr, nullptr, &err);
    if (err)
        sqlite3_free(err);
    sqlite3_close(raw);
    return rc == SQLITE_OK;
}

int querySqliteRowCount(const QString &path, const char *table) {
    sqlite3 *raw = nullptr;
    if (sqlite3_open_v2(path.toUtf8().constData(), &raw, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (raw)
            sqlite3_close(raw);
        return -1;
    }
    sqlite3_stmt *stmt = nullptr;
    const QString sql = QStringLiteral("SELECT COUNT(*) FROM %1").arg(QString::fromUtf8(table));
    int count = -1;
    if (sqlite3_prepare_v2(raw, sql.toUtf8().constData(), -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            count = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    }
    sqlite3_close(raw);
    return count;
}

} // namespace

class NamespaceRenameTest : public QObject {
    Q_OBJECT

private slots:
    void lexicalRewritePreservesQuotesAndSkipsStringsComments() {
        // MySQL backticks + string + comment
        int hits = 0;
        const QString mysqlSql = QStringLiteral(
            "/* old_db.ignored */ CREATE VIEW `old_db`.`v_users` AS "
            "SELECT * FROM `old_db`.`users` WHERE note = 'old_db.keep' -- old_db.comment\n"
            "AND ref_db.other = 1;");
        const QString mysqlOut = rewriteNamespaceQualifierInSql(
            mysqlSql, DatabaseKind::MySQL, QStringLiteral("old_db"), QStringLiteral("new_db"), &hits);
        QCOMPARE(hits, 2);
        QVERIFY(mysqlOut.contains(QStringLiteral("`new_db`.`v_users`")));
        QVERIFY(mysqlOut.contains(QStringLiteral("`new_db`.`users`")));
        QVERIFY(mysqlOut.contains(QStringLiteral("'old_db.keep'")));
        QVERIFY(mysqlOut.contains(QStringLiteral("/* old_db.ignored */")));
        QVERIFY(mysqlOut.contains(QStringLiteral("-- old_db.comment")));
        QVERIFY(mysqlOut.contains(QStringLiteral("ref_db.other")));

        // PostgreSQL double-quotes + nextval regclass literal
        int pgHits = 0;
        const QString pgSql = QStringLiteral(
            "SELECT nextval('old_schema.seq_id'::regclass), nextval('\"old_schema\".\"seq_2\"'), "
            "\"old_schema\".\"tbl\".id FROM old_schema.tbl;");
        const QString pgOut = rewriteNamespaceQualifierInSql(
            pgSql, DatabaseKind::PostgreSQL, QStringLiteral("old_schema"), QStringLiteral("new_schema"), &pgHits);
        QCOMPARE(pgHits, 4);
        QVERIFY(pgOut.contains(QStringLiteral("nextval('new_schema.seq_id'::regclass)")));
        QVERIFY(pgOut.contains(QStringLiteral("nextval('\"new_schema\".\"seq_2\"')")));
        QVERIFY(pgOut.contains(QStringLiteral("\"new_schema\".\"tbl\".id")));
        QVERIFY(pgOut.contains(QStringLiteral("FROM new_schema.tbl;")));

        // SQL Server bracket identifiers + 3-part name
        int ssHits = 0;
        const QString ssSql = QStringLiteral(
            "SELECT * FROM [mydb].[old_s].[orders] JOIN [old_s].[users] ON 1=1;");
        const QString ssOut = rewriteNamespaceQualifierInSql(
            ssSql, DatabaseKind::SQLServer, QStringLiteral("old_s"), QStringLiteral("new_s"), &ssHits);
        QCOMPARE(ssHits, 2);
        QVERIFY(ssOut.contains(QStringLiteral("[mydb].[new_s].[orders]")));
        QVERIFY(ssOut.contains(QStringLiteral("[new_s].[users]")));
    }

    void strategyRoutingAcrossRelationalFamilies() {
        // S1 Native DDL
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::PostgreSQL, NamespaceKind::Database),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::PostgreSQL, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::SQLServer, NamespaceKind::Database),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Doris, NamespaceKind::Database),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::StarRocks, NamespaceKind::Database),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Snowflake, NamespaceKind::Database),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Snowflake, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::ClickHouse, NamespaceKind::Database),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::H2, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Trino, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::NativeDdl});

        // S2 LocalFileRename
        const auto sqliteStrats = supportedNamespaceRenameStrategies(DatabaseKind::SQLite, NamespaceKind::Database);
        QVERIFY(sqliteStrats.contains(NamespaceRenameStrategy::LocalFileRename));
        QVERIFY(sqliteStrats.contains(NamespaceRenameStrategy::CloneVerifyDrop));

        // S3A MysqlFastMove + S4 fallback
        const auto mysqlStrats = supportedNamespaceRenameStrategies(DatabaseKind::MySQL, NamespaceKind::Database);
        QCOMPARE(mysqlStrats.front(), NamespaceRenameStrategy::MysqlFastMove);
        QVERIFY(mysqlStrats.contains(NamespaceRenameStrategy::CloneVerifyDrop));

        // S3B SqlServerSchemaTransfer + S4 fallback
        const auto ssSchemaStrats = supportedNamespaceRenameStrategies(DatabaseKind::SQLServer, NamespaceKind::Schema);
        QCOMPARE(ssSchemaStrats.front(), NamespaceRenameStrategy::SqlServerSchemaTransfer);
        QVERIFY(ssSchemaStrats.contains(NamespaceRenameStrategy::CloneVerifyDrop));

        // S4 CloneVerifyDrop
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Oracle, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::CloneVerifyDrop});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Dameng, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::CloneVerifyDrop});
        QCOMPARE(supportedNamespaceRenameStrategies(DatabaseKind::Db2, NamespaceKind::Schema),
                 QVector<NamespaceRenameStrategy>{NamespaceRenameStrategy::CloneVerifyDrop});
    }

    void protectedNamespacesAreBlocked() {
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::PostgreSQL, NamespaceKind::Schema, QStringLiteral("public")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::PostgreSQL, NamespaceKind::Schema, QStringLiteral("pg_catalog")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::PostgreSQL, NamespaceKind::Database, QStringLiteral("postgres")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::PostgreSQL, NamespaceKind::Database, QStringLiteral("template1")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::SQLServer, NamespaceKind::Schema, QStringLiteral("dbo")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::SQLServer, NamespaceKind::Database, QStringLiteral("master")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::MySQL, NamespaceKind::Database, QStringLiteral("mysql")));
        QVERIFY(isProtectedNamespaceForRename(DatabaseKind::Oracle, NamespaceKind::Schema, QStringLiteral("SYS")));
        QVERIFY(!isProtectedNamespaceForRename(DatabaseKind::MySQL, NamespaceKind::Database, QStringLiteral("app_prod")));
        QVERIFY(!isProtectedNamespaceForRename(DatabaseKind::PostgreSQL, NamespaceKind::Schema, QStringLiteral("billing")));
    }

    void nativeSqlGeneration() {
        const auto pgDb = buildNativeNamespaceRenameSql(
            DatabaseKind::PostgreSQL, NamespaceKind::Database,
            QStringLiteral("old_app"), QStringLiteral("new_app"), true);
        QVERIFY(pgDb.supported);
        QCOMPARE(int(pgDb.statements.size()), 2);
        QVERIFY(pgDb.statements[0].contains(QStringLiteral("pg_terminate_backend")));
        QVERIFY(pgDb.statements[1].contains(QStringLiteral("ALTER DATABASE \"old_app\" RENAME TO \"new_app\";")));

        const auto ssDb = buildNativeNamespaceRenameSql(
            DatabaseKind::SQLServer, NamespaceKind::Database,
            QStringLiteral("AppOld"), QStringLiteral("AppNew"), true);
        QVERIFY(ssDb.supported);
        QCOMPARE(int(ssDb.statements.size()), 3);
        QVERIFY(ssDb.statements[0].contains(QStringLiteral("SINGLE_USER")));
        QVERIFY(ssDb.statements[1].contains(QStringLiteral("MODIFY NAME = [AppNew]")));
        QVERIFY(ssDb.statements[2].contains(QStringLiteral("MULTI_USER")));

        const auto dorisDb = buildNativeNamespaceRenameSql(
            DatabaseKind::Doris, NamespaceKind::Database,
            QStringLiteral("d1"), QStringLiteral("d2"));
        QVERIFY(dorisDb.supported);
        QVERIFY(dorisDb.statements.front().contains(QStringLiteral("ALTER DATABASE `d1` RENAME `d2`;")));

        const auto chDb = buildNativeNamespaceRenameSql(
            DatabaseKind::ClickHouse, NamespaceKind::Database,
            QStringLiteral("c1"), QStringLiteral("c2"));
        QVERIFY(chDb.supported);
        QVERIFY(chDb.statements.front().contains(QStringLiteral("RENAME DATABASE `c1` TO `c2`;")));
    }

    void sqliteLocalFileRenameWithSidecarAndConflictProtection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString oldPath = dir.filePath(QStringLiteral("origin.db"));
        const QString newPath = dir.filePath(QStringLiteral("renamed.db"));
        const QString conflictPath = dir.filePath(QStringLiteral("existing.db"));

        QVERIFY(createSqliteFileWithData(oldPath));
        QFile walFile(oldPath + QStringLiteral("-wal"));
        QVERIFY(walFile.open(QIODevice::WriteOnly));
        walFile.write("wal");
        walFile.close();

        QFile conflictFile(conflictPath);
        QVERIFY(conflictFile.open(QIODevice::WriteOnly));
        conflictFile.write("busy");
        conflictFile.close();

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = oldPath;

        // Conflict must abort without touching origin.db
        NamespaceRenameRequest conflictReq;
        conflictReq.profile = profile;
        conflictReq.kind = NamespaceKind::Database;
        conflictReq.oldName = oldPath;
        conflictReq.newName = conflictPath;
        conflictReq.strategy = NamespaceRenameStrategy::LocalFileRename;
        TaskContext task;
        task.cancel = std::make_shared<std::atomic_bool>(false);
        const auto conflictReport = executeNamespaceRename(conflictReq, task);
        QVERIFY(!conflictReport.succeeded);
        QVERIFY(QFileInfo::exists(oldPath));

        // Happy path moves main + -wal sidecar
        NamespaceRenameRequest req;
        req.profile = profile;
        req.kind = NamespaceKind::Database;
        req.oldName = oldPath;
        req.newName = newPath;
        req.strategy = NamespaceRenameStrategy::LocalFileRename;
        const auto report = executeNamespaceRename(req, task);
        QVERIFY2(report.succeeded, qPrintable(report.summary));
        QVERIFY(!QFileInfo::exists(oldPath));
        QVERIFY(QFileInfo::exists(newPath));
        QVERIFY(!QFileInfo::exists(oldPath + QStringLiteral("-wal")));
        QVERIFY(QFileInfo::exists(newPath + QStringLiteral("-wal")));
        QCOMPARE(report.updatedProfileDatabase, newPath);
        QCOMPARE(querySqliteRowCount(newPath, "users"), 2);
    }

    void sqliteCloneVerifyDropKeepAndDropOld() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString srcPath = dir.filePath(QStringLiteral("src.db"));
        const QString keepDst = dir.filePath(QStringLiteral("dst_keep.db"));
        const QString dropDst = dir.filePath(QStringLiteral("dst_drop.db"));
        QVERIFY(createSqliteFileWithData(srcPath));

        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = srcPath;

        TaskContext task;
        task.cancel = std::make_shared<std::atomic_bool>(false);

        // Keep old
        NamespaceRenameRequest keepReq;
        keepReq.profile = profile;
        keepReq.kind = NamespaceKind::Database;
        keepReq.oldName = srcPath;
        keepReq.newName = keepDst;
        keepReq.strategy = NamespaceRenameStrategy::CloneVerifyDrop;
        keepReq.dropOldAfterVerify = false;
        const auto keepReport = executeNamespaceRename(keepReq, task);
        QString keepErr = keepReport.summary;
        for (const auto &s : keepReport.steps)
            if (!s.succeeded) keepErr += QStringLiteral("\n  [%1] %2: %3").arg(s.stage, s.objectName, s.message);
        QVERIFY2(keepReport.succeeded, qPrintable(keepErr));
        QVERIFY(QFileInfo::exists(srcPath));
        QVERIFY(QFileInfo::exists(keepDst));
        QVERIFY(!keepReport.oldNamespaceDropped);
        QCOMPARE(querySqliteRowCount(keepDst, "users"), 2);

        // Drop old after verify
        NamespaceRenameRequest dropReq = keepReq;
        dropReq.newName = dropDst;
        dropReq.dropOldAfterVerify = true;
        const auto dropReport = executeNamespaceRename(dropReq, task);
        QVERIFY2(dropReport.succeeded, qPrintable(dropReport.summary));
        QVERIFY(!QFileInfo::exists(srcPath));
        QVERIFY(QFileInfo::exists(dropDst));
        QVERIFY(dropReport.oldNamespaceDropped);
        QCOMPARE(querySqliteRowCount(dropDst, "users"), 2);
    }
};

QTEST_MAIN(NamespaceRenameTest)
#include "namespace_rename_test.moc"
