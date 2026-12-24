// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_backup.hpp"
#include "quesail/mariadb_migration.hpp"
#include "quesail/mariadb_rbac.hpp"

#include <QTest>
#include <stdexcept>

using namespace quesail;

class MariaDbBackupRbacTest final : public QObject {
    Q_OBJECT

private slots:
    void backupCommandBuilder() {
        MariaDbBackupSpec spec;
        spec.mode = MariaDbBackupMode::FullBackup;
        spec.targetDir = QStringLiteral("/var/backups/maria/full");
        spec.host = QStringLiteral("127.0.0.1");
        spec.port = 3306;
        spec.user = QStringLiteral("backup_user");
        spec.parallelThreads = 8;
        spec.throttleIops = 200;
        const QString fullCmd = buildMariaDbBackupCommand(spec);
        QVERIFY(fullCmd.contains(QStringLiteral("mariadb-backup --backup")));
        QVERIFY(fullCmd.contains(QStringLiteral("--target-dir=/var/backups/maria/full")));
        QVERIFY(fullCmd.contains(QStringLiteral("--parallel=8")));
        QVERIFY(fullCmd.contains(QStringLiteral("--throttle=200")));

        spec.mode = MariaDbBackupMode::IncrementalBackup;
        spec.incrementalBaseDir = QStringLiteral("/var/backups/maria/full");
        spec.targetDir = QStringLiteral("/var/backups/maria/inc1");
        spec.streamMbstream = true;
        spec.compressGzip = true;
        const QString incCmd = buildMariaDbBackupCommand(spec);
        QVERIFY(incCmd.contains(QStringLiteral("--incremental-basedir=/var/backups/maria/full")));
        QVERIFY(incCmd.contains(QStringLiteral("--stream=mbstream | gzip -c > /var/backups/maria/inc1/backup.mbstream.gz")));

        MariaDbBackupSpec prep;
        prep.mode = MariaDbBackupMode::Prepare;
        prep.targetDir = QStringLiteral("/var/backups/maria/full");
        QVERIFY(buildMariaDbBackupCommand(prep).contains(QStringLiteral("--prepare")));

        MariaDbBackupSpec cb;
        cb.mode = MariaDbBackupMode::CopyBack;
        cb.targetDir = QStringLiteral("/var/backups/maria/full");
        QVERIFY(buildMariaDbBackupCommand(cb).contains(QStringLiteral("--copy-back")));

        MariaDbBackupSpec bad;
        bad.targetDir = QStringLiteral("/tmp/x;rm -rf /");
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, buildMariaDbBackupCommand(bad));
    }

    void galeraConflictReportParser() {
        QHash<QString, QString> healthy;
        healthy.insert(QStringLiteral("wsrep_ready"), QStringLiteral("ON"));
        healthy.insert(QStringLiteral("wsrep_cluster_status"), QStringLiteral("Primary"));
        healthy.insert(QStringLiteral("wsrep_cluster_size"), QStringLiteral("3"));
        healthy.insert(QStringLiteral("wsrep_local_state_comment"), QStringLiteral("Synced"));
        const auto hRep = parseMariaDbGaleraConflictReport(healthy);
        QVERIFY(hRep.isGalera);
        QVERIFY(hRep.wsrepReady);
        QCOMPARE(hRep.clusterSize, 3);
        QVERIFY(!hRep.diagnostics.isEmpty());

        QHash<QString, QString> bad;
        bad.insert(QStringLiteral("wsrep_ready"), QStringLiteral("OFF"));
        bad.insert(QStringLiteral("wsrep_cluster_status"), QStringLiteral("non-Primary"));
        bad.insert(QStringLiteral("wsrep_local_state_comment"), QStringLiteral("Donor/Desynced"));
        bad.insert(QStringLiteral("wsrep_local_cert_failures"), QStringLiteral("12"));
        bad.insert(QStringLiteral("wsrep_local_bf_aborts"), QStringLiteral("5"));
        bad.insert(QStringLiteral("wsrep_flow_control_paused"), QStringLiteral("0.42"));
        bad.insert(QStringLiteral("wsrep_flow_control_sent"), QStringLiteral("9"));
        bad.insert(QStringLiteral("wsrep_flow_control_recv"), QStringLiteral("3"));
        const auto bRep = parseMariaDbGaleraConflictReport(bad);
        QVERIFY(bRep.isGalera);
        QVERIFY(!bRep.wsrepReady);
        QCOMPARE(bRep.localCertFailures, qint64(12));
        QCOMPARE(bRep.localBfAborts, qint64(5));
        QVERIFY(int(bRep.diagnostics.size()) >= 4);
    }

    void innoDbDeadlockParser() {
        const QString status = QStringLiteral(
            "=====================================\n"
            "2026-12-24 10:00:00 0x7f INNODB MONITOR OUTPUT\n"
            "------------------------\n"
            "LATEST DETECTED DEADLOCK\n"
            "------------------------\n"
            "2026-12-24 09:58:12 0x7f\n"
            "*** (1) TRANSACTION:\n"
            "TRANSACTION 1001, ACTIVE 2 sec starting index read\n"
            "MySQL thread id 42, OS thread handle 1400, query id 9001 localhost app updating\n"
            "UPDATE accounts SET balance = balance - 10 WHERE id = 2\n"
            "*** (1) WAITING FOR THIS LOCK TO BE GRANTED:\n"
            "RECORD LOCKS space id 5 page no 3 n bits 72 index PRIMARY of table `app`.`accounts` trx id 1001 lock_mode X waiting\n"
            "*** (2) TRANSACTION:\n"
            "TRANSACTION 1002, ACTIVE 3 sec starting index read\n"
            "MySQL thread id 43, OS thread handle 1401, query id 9002 localhost app updating\n"
            "UPDATE accounts SET balance = balance + 10 WHERE id = 1\n"
            "*** (2) HOLDS THE LOCK(S):\n"
            "RECORD LOCKS space id 5 page no 3 n bits 72 index PRIMARY of table `app`.`accounts` trx id 1002 lock_mode X\n"
            "*** (2) WAITING FOR THIS LOCK TO BE GRANTED:\n"
            "RECORD LOCKS space id 5 page no 3 n bits 72 index PRIMARY of table `app`.`accounts` trx id 1002 lock_mode X waiting\n"
            "*** WE ROLL BACK TRANSACTION (1)\n"
            "------------\n"
            "TRANSACTIONS\n");
        const auto rep = parseMariaDbInnoDbDeadlock(status);
        QVERIFY(rep.found);
        QCOMPARE(rep.timestamp, QStringLiteral("2026-12-24 09:58:12"));
        QCOMPARE(rep.victimIndex, 1);
        QCOMPARE(int(rep.transactions.size()), 2);
        QCOMPARE(rep.transactions.at(0).threadId, QStringLiteral("42"));
        QVERIFY(rep.transactions.at(0).queryText.contains(QStringLiteral("UPDATE accounts")));
        QVERIFY(rep.transactions.at(0).waitingLock.contains(QStringLiteral("accounts")));
        QVERIFY(rep.transactions.at(1).holdingLock.contains(QStringLiteral("lock_mode X")));
    }

    void rbacAndCompositeAuth() {
        const QString json = QStringLiteral(
            R"JSON({"access":0,"plugin":"unix_socket","authentication_string":"","auth_or":[{"plugin":"ed25519","authentication_string":"hash123"}],"account_locked":true,"password_lifetime":90,"max_statement_time":15.5})JSON");
        const auto info = parseMariaDbGlobalPrivJson(QStringLiteral("ops"), QStringLiteral("localhost"), json);
        QVERIFY(info.accountLocked);
        QCOMPARE(info.passwordLifetimeDays, 90);
        QCOMPARE(info.maxStatementTimeSec, 15.5);
        QCOMPARE(int(info.authBranches.size()), 2);
        QCOMPARE(info.authBranches.at(0).plugin, QStringLiteral("unix_socket"));
        QCOMPARE(info.authBranches.at(1).plugin, QStringLiteral("ed25519"));
        QVERIFY(info.authBranches.at(1).hasAuthString);

        QCOMPARE(buildMariaDbRoleCreateSql(QStringLiteral("app_ro")),
                 QStringLiteral("CREATE ROLE IF NOT EXISTS 'app_ro';"));
        QCOMPARE(buildMariaDbGrantRoleSql(QStringLiteral("app_ro"), QStringLiteral("bob"), QStringLiteral("%"), true, false),
                 QStringLiteral("GRANT 'app_ro' TO 'bob'@'%' WITH ADMIN OPTION;"));
        QCOMPARE(buildMariaDbSetDefaultRoleSql(QStringLiteral("app_ro"), QStringLiteral("bob"), QStringLiteral("%")),
                 QStringLiteral("SET DEFAULT ROLE 'app_ro' FOR 'bob'@'%';"));
        const QString authSql = buildMariaDbCompositeAuthUserSql(
            QStringLiteral("ops"), QStringLiteral("%"),
            QStringList{QStringLiteral("unix_socket"), QStringLiteral("ed25519")}, 10.0, true);
        QVERIFY(authSql.contains(QStringLiteral("IDENTIFIED VIA unix_socket OR ed25519 USING '***'")));
        QVERIFY(authSql.contains(QStringLiteral("MAX_STATEMENT_TIME 10.0")));
        QVERIFY(authSql.contains(QStringLiteral("ACCOUNT LOCK")));
    }

    void migrationTypeMappingAndRewrite() {
        QCOMPARE(mapTypeToMariaDb(DatabaseKind::PostgreSQL, QStringLiteral("uuid")).targetType,
                 QStringLiteral("UUID"));
        QCOMPARE(mapTypeToMariaDb(DatabaseKind::PostgreSQL, QStringLiteral("inet")).targetType,
                 QStringLiteral("INET6"));
        QCOMPARE(mapTypeToMariaDb(DatabaseKind::PostgreSQL, QStringLiteral("vector(1536)"), 11, 8).targetType,
                 QStringLiteral("VECTOR(1536)"));
        QVERIFY(!mapTypeToMariaDb(DatabaseKind::PostgreSQL, QStringLiteral("vector(1536)"), 11, 4).lossless);
        QCOMPARE(mapTypeToMariaDb(DatabaseKind::Oracle, QStringLiteral("VARCHAR2(64)")).targetType,
                 QStringLiteral("VARCHAR(64)"));
        QCOMPARE(mapTypeToMariaDb(DatabaseKind::Oracle, QStringLiteral("RAW(16)")).targetType,
                 QStringLiteral("UUID"));

        QCOMPARE(mapMariaDbTypeToTarget(QStringLiteral("VECTOR(768)"), DatabaseKind::PostgreSQL).targetType,
                 QStringLiteral("vector(768)"));
        QCOMPARE(mapMariaDbTypeToTarget(QStringLiteral("UUID"), DatabaseKind::Oracle).targetType,
                 QStringLiteral("RAW(16)"));

        const auto m8 = assessMySql8ToMariaDbCompatibility(
            QStringLiteral("CREATE USER u IDENTIFIED WITH caching_sha2_password;\n"
                           "CREATE INDEX idx1 ON t(a) INVISIBLE;\n"
                           "SELECT * FROM JSON_TABLE('[]', '$[*]' COLUMNS (x INT PATH '$.x')) AS jt;"));
        QVERIFY(m8.manualReviewCount >= 1);
        QVERIFY(m8.convertibleCount >= 1);
        QVERIFY(m8.nativeCount >= 1);
        QVERIFY(m8.rewrittenSql.contains(QStringLiteral("IGNORED")));

        const QString pgRewritten = rewriteSqlForMariaDbTarget(
            DatabaseKind::PostgreSQL,
            QStringLiteral("SELECT gen_random_uuid(), nextval('s_id'), emb <=> '[1,0]' FROM docs;"));
        QVERIFY(pgRewritten.contains(QStringLiteral("UUID()")));
        QVERIFY(pgRewritten.contains(QStringLiteral("NEXT VALUE FOR s_id")));
        QVERIFY(pgRewritten.contains(QStringLiteral("VEC_DISTANCE_COSINE(emb, '[1,0]')")));
    }

    void userstatArgvAndCliRunner() {
        QVector<QStringList> defs;
        defs.append(QStringList{QStringLiteral("app"), QStringLiteral("orders"), QStringLiteral("PRIMARY"), QStringLiteral("id")});
        defs.append(QStringList{QStringLiteral("app"), QStringLiteral("orders"), QStringLiteral("idx_used"), QStringLiteral("user_id")});
        defs.append(QStringList{QStringLiteral("app"), QStringLiteral("orders"), QStringLiteral("idx_dead"), QStringLiteral("note")});
        QSet<QString> used;
        used.insert(QStringLiteral("app.orders.idx_used"));
        const auto unused = parseMariaDbUnusedIndexes(defs, used);
        QCOMPARE(int(unused.size()), 1);
        QCOMPARE(unused.at(0).indexName, QStringLiteral("idx_dead"));
        QVERIFY(unused.at(0).dropSql.contains(QStringLiteral("DROP INDEX `idx_dead`")));

        MariaDbBackupSpec spec;
        spec.mode = MariaDbBackupMode::FullBackup;
        spec.targetDir = QStringLiteral("/tmp/bk");
        spec.parallelThreads = 4;
        const QStringList bkArgv = buildMariaDbBackupArgv(spec);
        QVERIFY(bkArgv.contains(QStringLiteral("--backup")));
        QVERIFY(bkArgv.contains(QStringLiteral("--target-dir=/tmp/bk")));

        const QStringList fbArgv = buildMariaDbFlashbackArgv(
            QStringList{QStringLiteral("/tmp/bin.000001")}, QStringLiteral("app"), QStringLiteral("orders"), {}, {});
        QVERIFY(fbArgv.contains(QStringLiteral("--flashback")));
        QVERIFY(fbArgv.contains(QStringLiteral("--database=app")));

        const auto missing = runMariaDbCliTool(
            QStringLiteral("definitely-nonexistent-quesail-cli-tool"), QStringList{}, cancellation());
        QVERIFY(!missing.error.isEmpty());
    }
};

QTEST_MAIN(MariaDbBackupRbacTest)
#include "mariadb_backup_rbac_test.moc"
