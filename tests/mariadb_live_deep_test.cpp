// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/mariadb_backup.hpp"
#include "quesail/mariadb_ops.hpp"
#include "quesail/mariadb_rbac.hpp"
#include "quesail/mariadb_table_features.hpp"
#include "quesail/mysql_fast_dump.hpp"
#include "quesail/planner_statistics.hpp"
#include "quesail/query_plan.hpp"
#include "mariadb_schema_compare.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <QVersionNumber>

using namespace quesail;

class MariaDbLiveDeepTest final : public QObject {
    Q_OBJECT

public:
    ~MariaDbLiveDeepTest() override {
        if (!container_.isEmpty()) {
            QProcess::execute(QStringLiteral("docker"),
                              QStringList{QStringLiteral("rm"), QStringLiteral("-f"), container_});
            container_.clear();
        }
    }

private:
    QTemporaryDir dir_;
    QProcess server_;
    ConnectionProfile p_;
    QString container_;
    QVersionNumber version_;

private slots:
    void initTestCase() {
        const auto image = qEnvironmentVariable("QUESAIL_TEST_MARIADB_IMAGE");
        if (image.isEmpty() || !availableDrivers().contains(DatabaseKind::MariaDB))
            QSKIP("Set QUESAIL_TEST_MARIADB_IMAGE to a disposable official MariaDB 11.4+/11.8 image");

        QVERIFY(dir_.isValid());
        container_ = QStringLiteral("quesail-owned-mariadb-deep-") + QUuid::createUuid().toString(QUuid::Id128).left(12);
        p_.id = container_;
        p_.driver = DatabaseKind::MariaDB;
        p_.host = QStringLiteral("127.0.0.1");
        p_.user = QStringLiteral("root");
        p_.tls = false;
        p_.password = QStringLiteral("M9_") + QUuid::createUuid().toString(QUuid::Id128);
        p_.advanced.connectTimeout = 2;

        QTcpServer reserve;
        QVERIFY(reserve.listen(QHostAddress::LocalHost, 0));
        p_.port = reserve.serverPort();
        reserve.close();

        server_.start(QStringLiteral("docker"),
                      QStringList{QStringLiteral("run"), QStringLiteral("--rm"), QStringLiteral("-i"),
                                  QStringLiteral("--name"), container_,
                                  QStringLiteral("--label"), QStringLiteral("app.quesail.test=true"),
                                  QStringLiteral("--memory=1g"), QStringLiteral("--cpus=2"),
                                  QStringLiteral("-p"), QStringLiteral("127.0.0.1:%1:3306").arg(p_.port),
                                  QStringLiteral("--entrypoint"), QStringLiteral("/bin/bash"), image,
                                  QStringLiteral("-c"),
                                  QStringLiteral("IFS= read -r MARIADB_ROOT_PASSWORD; export MARIADB_ROOT_PASSWORD; "
                                                 "export MARIADB_ROOT_HOST=%; exec docker-entrypoint.sh mariadbd "
                                                 "--innodb-buffer-pool-size=32M --skip-log-bin")});
        QVERIFY(server_.waitForStarted(5000));
        server_.write(p_.password.toUtf8() + "\n");
        server_.closeWriteChannel();

        QElapsedTimer elapsed;
        elapsed.start();
        bool ready = false;
        QString error;
        while (elapsed.elapsed() < 90000 && server_.state() != QProcess::NotRunning) {
            try {
                auto db = connectDatabase(p_);
                const auto res = db->execute(QStringLiteral("CREATE DATABASE q_src CHARACTER SET utf8mb4"),
                                             {}, cancellation());
                if (res.error.isEmpty()) {
                    version_ = QVersionNumber::fromString(db->serverVersion().split(QLatin1Char('-')).first());
                    ready = true;
                    break;
                }
                error = res.error;
            } catch (const std::exception &e) {
                error = QString::fromUtf8(e.what());
            }
            QTest::qWait(200);
        }
        QVERIFY2(ready, qPrintable(error));
        p_.database = QStringLiteral("q_src");
    }

    void cleanupTestCase() {
        if (!container_.isEmpty()) {
            QProcess::execute(QStringLiteral("docker"), QStringList{QStringLiteral("rm"), QStringLiteral("-f"), container_});
            container_.clear();
        }
        if (server_.state() != QProcess::NotRunning)
            server_.waitForFinished(5000);
    }

    void sequencesPackagesAndSchemaCompare() {
        const auto c = cancellation();
        auto db = connectDatabase(p_);
        QVERIFY(db->execute(QStringLiteral("CREATE DATABASE q_dst CHARACTER SET utf8mb4"), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE SEQUENCE q_src.seq_inv START WITH 10 INCREMENT BY 5"), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("SET SQL_MODE='ORACLE'"), {}, c).error.isEmpty());
        const auto pkgRes = db->executeDefinition(
            QStringLiteral("CREATE PACKAGE q_src.pkg_calc AS FUNCTION add_one(v INT) RETURN INT; END"), {}, c);
        QVERIFY2(pkgRes.error.isEmpty(), qPrintable(pkgRes.error));
        const auto bodyRes = db->executeDefinition(
            QStringLiteral("CREATE PACKAGE BODY q_src.pkg_calc AS FUNCTION add_one(v INT) RETURN INT IS BEGIN RETURN v + 1; END; END"), {}, c);
        QVERIFY2(bodyRes.error.isEmpty(), qPrintable(bodyRes.error));

        auto dstDb = connectDatabase(p_);
        SchemaCompareOptions opts;
        SchemaCompareResult cmp;
        cmp.sourceSchema = QStringLiteral("q_src");
        cmp.targetSchema = QStringLiteral("q_dst");
        appendMariaDbExtendedSchemaDiffs(*db, *dstDb, opts, c, cmp);
        QVERIFY(int(cmp.diffs.size()) >= 3);
        const QStringList sync = generateMariaDbExtendedSyncSql(cmp, {});
        QVERIFY(sync.join(QLatin1Char('\n')).contains(QStringLiteral("seq_inv")));
        QVERIFY(sync.join(QLatin1Char('\n')).contains(QStringLiteral("pkg_calc")));
    }

    void systemVersioningAndAnalyzeJson() {
        const auto c = cancellation();
        auto db = connectDatabase(p_);
        QVERIFY(db->execute(
                    QStringLiteral("CREATE TABLE q_src.orders_sv (id INT PRIMARY KEY, amt INT) WITH SYSTEM VERSIONING"),
                    {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("INSERT INTO q_src.orders_sv VALUES (1, 100)"), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("UPDATE q_src.orders_sv SET amt = 200 WHERE id = 1"), {}, c).error.isEmpty());
        const QString ttSql = buildMariaDbTimeTravelQuerySql(
            QStringLiteral("q_src"), QStringLiteral("orders_sv"), MariaDbTimeTravelMode::All, {}, {});
        const auto res = db->execute(ttSql, {}, c);
        QVERIFY(res.error.isEmpty());
        QVERIFY(int(res.rows.size()) >= 2);

        const QString planText = runMariaDbAnalyzeJson(
            p_, QStringLiteral("q_src"), QStringLiteral("SELECT * FROM orders_sv WHERE id = 1"), c);
        QVERIFY(!planText.isEmpty());
    }

    void diagnosticsRbacAndOptionalVector() {
        const auto c = cancellation();
        auto db = connectDatabase(p_);
        QVERIFY(db->execute(QStringLiteral("ANALYZE TABLE q_src.orders_sv PERSISTENT FOR ALL"), {}, c).error.isEmpty());
        (void)inspectMariaDbGaleraDiagnostics(p_, c);
        (void)inspectMariaDbLatestDeadlock(p_, c);

        QVERIFY(db->execute(buildMariaDbRoleCreateSql(QStringLiteral("q_ro")), {}, c).error.isEmpty());
        const auto roles = inspectMariaDbRoles(p_, c);
        QVERIFY(!roles.isEmpty());
        const auto privs = inspectMariaDbGlobalPrivAccounts(p_, c);
        QVERIFY(!privs.isEmpty());

        if (version_ >= QVersionNumber(11, 7)) {
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE q_src.vec_t (id INT PRIMARY KEY, emb VECTOR(4) NOT NULL, VECTOR INDEX(emb)) ENGINE=InnoDB"), {}, c).error.isEmpty());
            const QString vecSearch = buildMariaDbVectorSearchSql(
                QStringLiteral("q_src"), QStringLiteral("vec_t"), QStringLiteral("emb"),
                QStringLiteral("[1,0,0,0]"), QStringLiteral("cosine"), 3);
            QVERIFY(db->execute(vecSearch, {}, c).error.isEmpty());
        }

        // Verify EITS planner statistics read cleanly after ANALYZE TABLE ... PERSISTENT FOR ALL
        const auto stats = collectPlannerStatistics(*db, p_, QStringLiteral("q_src"), c);
        QVERIFY(!stats.tables.empty());

        // Verify userstat detects an unused secondary index on real MariaDB
        QVERIFY(db->execute(QStringLiteral("SET GLOBAL userstat = 1"), {}, c).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE q_src.idx_probe (id INT PRIMARY KEY, unused_col VARCHAR(32), KEY idx_never_used(unused_col)) ENGINE=InnoDB"), {}, c).error.isEmpty());
        const auto uRep = inspectMariaDbUserStats(p_, c);
        QVERIFY(uRep.userstatEnabled);
        bool sawUnused = false;
        for (const auto &idx : uRep.unusedIndexes) {
            if (idx.indexName == QLatin1String("idx_never_used"))
                sawUnused = true;
        }
        QVERIFY2(sawUnused, "Expected userstat to report idx_never_used");

        // Verify fast dump exports SEQUENCE + PACKAGE + SYSTEM VERSIONING + VECTOR
        const QString dumpPath = dir_.filePath(QStringLiteral("q_src_dump.sql"));
        MysqlFastDumpOptions dumpOpts;
        dumpOpts.includeStructure = true;
        dumpOpts.includeData = true;
        dumpOpts.includeRoutines = true;
        TaskContext task{c, {}};
        const QString exported = exportMysqlFastDumpSql(p_, QStringLiteral("q_src"), dumpPath, task, dumpOpts, true);
        QVERIFY2(exported.isEmpty(), qPrintable(exported));
        QFile f(dumpPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString dumped = QString::fromUtf8(f.readAll());
        QVERIFY(dumped.contains(QStringLiteral("seq_inv")));
        QVERIFY(dumped.contains(QStringLiteral("pkg_calc")));
        QVERIFY(dumped.contains(QStringLiteral("orders_sv")));
        if (version_ >= QVersionNumber(11, 7))
            QVERIFY(dumped.contains(QStringLiteral("vec_t")));
    }
};

QTEST_MAIN(MariaDbLiveDeepTest)
#include "mariadb_live_deep_test.moc"
