// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/namespace_rename.hpp"

#include <QDateTime>
#include <QtTest>

using namespace quesail;

namespace {

ConnectionProfile liveProfile(DatabaseKind kind, const char *prefix, const QString &defaultUser) {
    ConnectionProfile p;
    p.port = 0;
    bool ok = false;
    const QByteArray portVar = QByteArray(prefix) + "_PORT";
    const int port = qEnvironmentVariableIntValue(portVar.constData(), &ok);
    if (!ok || port <= 0)
        return p;
    p.id = QStringLiteral("live-%1").arg(QString::fromLatin1(prefix).toLower());
    p.name = p.id;
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = port;
    p.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    p.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    p.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData());
    p.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    return p;
}

} // namespace

class NamespaceRenameLiveTest : public QObject {
    Q_OBJECT

private slots:
    void postgresNativeSchemaRename() {
        const auto p = liveProfile(DatabaseKind::PostgreSQL, "QUESAIL_LIVE_PG", QStringLiteral("postgres"));
        if (p.port <= 0)
            QSKIP("QUESAIL_LIVE_PG_PORT not set");
        if (!availableDrivers().contains(DatabaseKind::PostgreSQL))
            QSKIP("PostgreSQL driver not compiled in this build");

        const QString stamp = QString::number(QDateTime::currentMSecsSinceEpoch());
        const QString oldSchema = QStringLiteral("qs_ren_old_%1").arg(stamp);
        const QString newSchema = QStringLiteral("qs_ren_new_%1").arg(stamp);
        auto db = connectDatabase(p);
        const auto c = cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE SCHEMA \"%1\";").arg(oldSchema), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE \"%1\".t1 (id INT PRIMARY KEY);").arg(oldSchema), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("INSERT INTO \"%1\".t1 VALUES (1);").arg(oldSchema), {}, c).error.isEmpty());

        auto cleanup = qScopeGuard([&] {
            db->execute(QStringLiteral("DROP SCHEMA IF EXISTS \"%1\" CASCADE;").arg(oldSchema), {}, c);
            db->execute(QStringLiteral("DROP SCHEMA IF EXISTS \"%1\" CASCADE;").arg(newSchema), {}, c);
        });

        NamespaceRenameRequest req;
        req.profile = p;
        req.kind = NamespaceKind::Schema;
        req.oldName = oldSchema;
        req.newName = newSchema;
        req.strategy = NamespaceRenameStrategy::NativeDdl;
        TaskContext task;
        task.cancel = c;
        const auto report = executeNamespaceRename(req, task);
        QVERIFY2(report.succeeded, qPrintable(report.summary));
        const auto cnt = db->execute(QStringLiteral("SELECT COUNT(*) FROM \"%1\".t1;").arg(newSchema), {}, c);
        QVERIFY(cnt.error.isEmpty());
        QCOMPARE(cnt.rows.front().value(0).toInt(), 1);
    }

    void mysqlFastMoveDatabaseRename() {
        const auto p = liveProfile(DatabaseKind::MySQL, "QUESAIL_LIVE_MYSQL", QStringLiteral("root"));
        if (p.port <= 0)
            QSKIP("QUESAIL_LIVE_MYSQL_PORT not set");
        if (!availableDrivers().contains(DatabaseKind::MySQL))
            QSKIP("MySQL driver not compiled in this build");

        const QString stamp = QString::number(QDateTime::currentMSecsSinceEpoch());
        const QString oldDb = QStringLiteral("qs_ren_old_%1").arg(stamp);
        const QString newDb = QStringLiteral("qs_ren_new_%1").arg(stamp);
        auto db = connectDatabase(p);
        const auto c = cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE DATABASE `%1`;").arg(oldDb), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE `%1`.t1 (id INT PRIMARY KEY);").arg(oldDb), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("INSERT INTO `%1`.t1 VALUES (42);").arg(oldDb), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE VIEW `%1`.v1 AS SELECT id FROM `%1`.t1;").arg(oldDb), {}, c).error.isEmpty());

        auto cleanup = qScopeGuard([&] {
            db->execute(QStringLiteral("DROP DATABASE IF EXISTS `%1`;").arg(oldDb), {}, c);
            db->execute(QStringLiteral("DROP DATABASE IF EXISTS `%1`;").arg(newDb), {}, c);
        });

        NamespaceRenameRequest req;
        req.profile = p;
        req.kind = NamespaceKind::Database;
        req.oldName = oldDb;
        req.newName = newDb;
        req.strategy = NamespaceRenameStrategy::MysqlFastMove;
        req.rewriteReferences = true;
        req.stripDefiner = true;
        req.dropOldAfterVerify = true;
        TaskContext task;
        task.cancel = c;
        const auto report = executeNamespaceRename(req, task);
        QVERIFY2(report.succeeded, qPrintable(report.summary));
        QVERIFY(report.oldNamespaceDropped);
        const auto cnt = db->execute(QStringLiteral("SELECT id FROM `%1`.v1;").arg(newDb), {}, c);
        QVERIFY(cnt.error.isEmpty());
        QCOMPARE(cnt.rows.front().value(0).toInt(), 42);
    }

    void sqlServerSchemaTransferRename() {
        const auto p = liveProfile(DatabaseKind::SQLServer, "QUESAIL_LIVE_MSSQL", QStringLiteral("sa"));
        if (p.port <= 0)
            QSKIP("QUESAIL_LIVE_MSSQL_PORT not set");
        if (!availableDrivers().contains(DatabaseKind::SQLServer))
            QSKIP("SQL Server driver not compiled in this build");

        const QString stamp = QString::number(QDateTime::currentMSecsSinceEpoch());
        const QString oldSchema = QStringLiteral("qs_ren_old_%1").arg(stamp);
        const QString newSchema = QStringLiteral("qs_ren_new_%1").arg(stamp);
        auto db = connectDatabase(p);
        const auto c = cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE SCHEMA [%1];").arg(oldSchema), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE [%1].t1 (id INT PRIMARY KEY);").arg(oldSchema), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("INSERT INTO [%1].t1 VALUES (7);").arg(oldSchema), {}, c).error.isEmpty());

        auto cleanup = qScopeGuard([&] {
            db->execute(QStringLiteral("DROP TABLE IF EXISTS [%1].t1;").arg(oldSchema), {}, c);
            db->execute(QStringLiteral("DROP TABLE IF EXISTS [%1].t1;").arg(newSchema), {}, c);
            db->execute(QStringLiteral("DROP SCHEMA IF EXISTS [%1];").arg(oldSchema), {}, c);
            db->execute(QStringLiteral("DROP SCHEMA IF EXISTS [%1];").arg(newSchema), {}, c);
        });

        NamespaceRenameRequest req;
        req.profile = p;
        req.kind = NamespaceKind::Schema;
        req.oldName = oldSchema;
        req.newName = newSchema;
        req.strategy = NamespaceRenameStrategy::SqlServerSchemaTransfer;
        req.dropOldAfterVerify = true;
        TaskContext task;
        task.cancel = c;
        const auto report = executeNamespaceRename(req, task);
        QVERIFY2(report.succeeded, qPrintable(report.summary));
        QVERIFY(report.oldNamespaceDropped);
        const auto cnt = db->execute(QStringLiteral("SELECT id FROM [%1].t1;").arg(newSchema), {}, c);
        QVERIFY(cnt.error.isEmpty());
        QCOMPARE(cnt.rows.front().value(0).toInt(), 7);
    }
};

QTEST_MAIN(NamespaceRenameLiveTest)
#include "namespace_rename_live_test.moc"
