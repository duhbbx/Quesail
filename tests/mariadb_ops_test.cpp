// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/estimated_plan.hpp"
#include "quesail/mariadb_ops.hpp"
#include "quesail/mysql_fast_dump.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/server_dashboard.hpp"

#include <QBuffer>
#include <QHash>
#include <QTest>
#include <QVariant>
#include <stdexcept>

using namespace quesail;

namespace {

class MockMariaDbDatabase final : public Database {
public:
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("11.4.4-MariaDB"); }

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executedQueries << sql;
        QueryResult r;
        if (sql.contains(QLatin1String("information_schema.TABLES"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("TABLE_TYPE")};
            r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("SYSTEM VERSIONED")});
            r.rows.append(QVector<QVariant>{QStringLiteral("seq_order"), QStringLiteral("SEQUENCE")});
            r.rows.append(QVector<QVariant>{QStringLiteral("v_orders"), QStringLiteral("VIEW")});
            return r;
        }
        if (sql.contains(QLatin1String("information_schema.COLUMNS"), Qt::CaseInsensitive)) {
            r.columns = QStringList{
                QStringLiteral("TABLE_NAME"), QStringLiteral("COLUMN_NAME"),
                QStringLiteral("DATA_TYPE"), QStringLiteral("EXTRA"),
                QStringLiteral("COLUMN_KEY"), QStringLiteral("ORDINAL_POSITION")};
            r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("id"), QStringLiteral("bigint"), QStringLiteral(""), QStringLiteral("PRI"), 1});
            r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("emb"), QStringLiteral("vector"), QStringLiteral(""), QStringLiteral(""), 2});
            r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("row_start"), QStringLiteral("timestamp"), QStringLiteral("ROW START INVISIBLE"), QStringLiteral(""), 3});
            r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("row_end"), QStringLiteral("timestamp"), QStringLiteral("ROW END INVISIBLE"), QStringLiteral(""), 4});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE TABLE"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("orders"),
                QStringLiteral("CREATE TABLE `orders` (`id` bigint PRIMARY KEY, `emb` vector(2)) WITH SYSTEM VERSIONING")});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE SEQUENCE"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("seq_order"),
                QStringLiteral("CREATE SEQUENCE `seq_order` start with 1 minvalue 1 maxvalue 99999 increment by 1 cache 1000 nocycle ENGINE=InnoDB")});
            return r;
        }
        if (sql.contains(QLatin1String("SELECT next_not_cached_value"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("next_not_cached_value")};
            r.rows.append(QVector<QVariant>{42});
            return r;
        }
        if (sql.contains(QLatin1String("FROM `app`.`orders`"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("id"), QStringLiteral("emb")};
            r.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("VECTOR")};
            if (!dataReturned_) {
                dataReturned_ = true;
                r.rows.append(QVector<QVariant>{1, QByteArray::fromHex("01020304")});
            }
            return r;
        }
        if (sql.contains(QLatin1String("information_schema.ROUTINES"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("ROUTINE_NAME"), QStringLiteral("ROUTINE_TYPE")};
            r.rows.append(QVector<QVariant>{QStringLiteral("pkg_math"), QStringLiteral("PACKAGE BODY")});
            r.rows.append(QVector<QVariant>{QStringLiteral("pkg_math"), QStringLiteral("PACKAGE")});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE PACKAGE BODY"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("Package body"), QStringLiteral("sql_mode"), QStringLiteral("Create Package Body")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("pkg_math"),
                QStringLiteral("ORACLE,STRICT_TRANS_TABLES"),
                QStringLiteral("CREATE PACKAGE BODY `pkg_math` AS FUNCTION f1 RETURN INT AS BEGIN RETURN 1; END; END")});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE PACKAGE "), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("Package"), QStringLiteral("sql_mode"), QStringLiteral("Create Package")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("pkg_math"),
                QStringLiteral("ORACLE,STRICT_TRANS_TABLES"),
                QStringLiteral("CREATE PACKAGE `pkg_math` AS FUNCTION f1 RETURN INT; END")});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE VIEW"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("View"), QStringLiteral("Create View")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("v_orders"),
                QStringLiteral("CREATE VIEW `v_orders` AS select `orders`.`id` AS `id` from `orders`")});
            return r;
        }
        return r;
    }

    QStringList executedQueries;

private:
    bool dataReturned_ = false;
};

} // namespace

class MariaDbOpsTest final : public QObject {
    Q_OBJECT

private slots:
    void galeraAndReplicaParsers() {
        QHash<QString, QString> wsrep;
        wsrep.insert(QStringLiteral("wsrep_on"), QStringLiteral("ON"));
        wsrep.insert(QStringLiteral("wsrep_cluster_name"), QStringLiteral("prod_galera"));
        wsrep.insert(QStringLiteral("wsrep_cluster_size"), QStringLiteral("3"));
        wsrep.insert(QStringLiteral("wsrep_cluster_status"), QStringLiteral("Primary"));
        wsrep.insert(QStringLiteral("wsrep_local_state"), QStringLiteral("4"));
        wsrep.insert(QStringLiteral("wsrep_local_state_comment"), QStringLiteral("Synced"));
        wsrep.insert(QStringLiteral("wsrep_ready"), QStringLiteral("ON"));
        wsrep.insert(QStringLiteral("wsrep_connected"), QStringLiteral("ON"));
        wsrep.insert(QStringLiteral("wsrep_flow_control_paused"), QStringLiteral("0.0125"));
        const MariaDbGaleraStatus g = parseMariaDbGaleraStatus(wsrep);
        QVERIFY(g.enabled);
        QCOMPARE(g.clusterName, QStringLiteral("prod_galera"));
        QCOMPARE(g.clusterSize, 3);
        QCOMPARE(g.localStateComment, QStringLiteral("Synced"));
        QVERIFY(g.ready && g.connected);

        const QStringList cols{
            QStringLiteral("Connection_name"), QStringLiteral("Master_Host"), QStringLiteral("Master_Port"),
            QStringLiteral("Slave_IO_Running"), QStringLiteral("Slave_SQL_Running"),
            QStringLiteral("Seconds_Behind_Master"), QStringLiteral("Gtid_IO_Pos"), QStringLiteral("Last_SQL_Error")};
        const QVector<QVariant> row{
            QStringLiteral("east"), QStringLiteral("10.0.0.12"), 3306,
            QStringLiteral("Yes"), QStringLiteral("Yes"), QStringLiteral("0"),
            QStringLiteral("0-1-99"), QStringLiteral("")};
        const MariaDbReplicaChannel ch = parseMariaDbReplicaRow(cols, row);
        QCOMPARE(ch.connectionName, QStringLiteral("east"));
        QCOMPARE(ch.masterHost, QStringLiteral("10.0.0.12"));
        QCOMPARE(ch.masterPort, 3306);
        QCOMPARE(ch.slaveIoRunning, QStringLiteral("Yes"));
        QCOMPARE(ch.gtidIoPos, QStringLiteral("0-1-99"));
    }

    void sqlBuildersAndValidation() {
        QCOMPARE(buildMariaDbTimeTravelQuerySql(QStringLiteral("app"), QStringLiteral("orders"),
                                                MariaDbTimeTravelMode::AsOf, QStringLiteral("2026-01-01 00:00:00")),
                 QStringLiteral("SELECT * FROM `app`.`orders` FOR SYSTEM_TIME AS OF TIMESTAMP '2026-01-01 00:00:00';"));
        QCOMPARE(buildMariaDbTimeTravelQuerySql(QStringLiteral("app"), QStringLiteral("orders"),
                                                MariaDbTimeTravelMode::Between,
                                                QStringLiteral("2026-01-01"), QStringLiteral("2026-02-01")),
                 QStringLiteral("SELECT * FROM `app`.`orders` FOR SYSTEM_TIME BETWEEN TIMESTAMP '2026-01-01' AND TIMESTAMP '2026-02-01';"));
        QCOMPARE(buildMariaDbTimeTravelQuerySql(QStringLiteral("app"), QStringLiteral("orders"),
                                                MariaDbTimeTravelMode::All),
                 QStringLiteral("SELECT * FROM `app`.`orders` FOR SYSTEM_TIME ALL;"));
        QCOMPARE(buildMariaDbEnableSystemVersioningSql(QStringLiteral("app"), QStringLiteral("orders")),
                 QStringLiteral("ALTER TABLE `app`.`orders` ADD SYSTEM VERSIONING;"));
        QCOMPARE(buildMariaDbDeleteHistorySql(QStringLiteral("app"), QStringLiteral("orders"),
                                              QStringLiteral("2026-01-01 00:00:00")),
                 QStringLiteral("DELETE HISTORY FROM `app`.`orders` BEFORE SYSTEM_TIME TIMESTAMP '2026-01-01 00:00:00';"));
        QCOMPARE(buildMariaDbMaintenanceSql(MariaDbEitsMaintenanceOp::AnalyzePersistentAll,
                                            QStringLiteral("app"), QStringLiteral("orders")),
                 QStringLiteral("ANALYZE TABLE `app`.`orders` PERSISTENT FOR ALL;"));
        QCOMPARE(buildMariaDbShowExplainSql(1234), QStringLiteral("SHOW EXPLAIN FOR 1234;"));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, buildMariaDbShowExplainSql(0));
    }

    void fastDumpHandlesMariaDbObjects() {
        QVERIFY(isMysqlGeneratedColumnExtra(QStringLiteral("ROW START INVISIBLE")));
        QVERIFY(isMysqlGeneratedColumnExtra(QStringLiteral("ROW END INVISIBLE")));
        QVERIFY(isMysqlBinaryDataType(QStringLiteral("vector(1536)")));

        MockMariaDbDatabase db;
        QBuffer out;
        out.open(QIODevice::WriteOnly);
        TaskContext task;
        task.cancel = cancellation();
        MysqlFastDumpOptions opts;
        opts.addDropStatements = true;
        opts.parallelism = 1;
        writeMysqlFastDumpSql(db, QStringLiteral("app"), out, task, opts);

        const QString sql = QString::fromUtf8(out.data());
        QVERIFY(sql.contains(QStringLiteral("DROP SEQUENCE IF EXISTS `seq_order`;")));
        QVERIFY(sql.contains(QStringLiteral("CREATE SEQUENCE `seq_order`")));
        QVERIFY(sql.contains(QStringLiteral("SELECT SETVAL(`seq_order`, 42, 0);")));
        QVERIFY(!sql.contains(QStringLiteral("SHOW CREATE TABLE `app`.`seq_order`")));
        QVERIFY(sql.contains(QStringLiteral("INSERT INTO `orders` (`id`, `emb`) VALUES")));
        QVERIFY(!sql.contains(QStringLiteral("`row_start`")));
        QVERIFY(!sql.contains(QStringLiteral("`row_end`")));
        QVERIFY(sql.contains(QStringLiteral("0x01020304")));
        const int specPos = sql.indexOf(QStringLiteral("-- Routine PACKAGE `pkg_math`"));
        const int bodyPos = sql.indexOf(QStringLiteral("-- Routine PACKAGE BODY `pkg_math`"));
        QVERIFY(specPos >= 0 && bodyPos > specPos);
        QVERIFY(sql.contains(QStringLiteral("SET SQL_MODE=CONCAT_WS(',', @@SQL_MODE, 'ORACLE');")));
    }

    void explainAndDashboardSupportMariaDb() {
        QCOMPARE(buildDialectExplainSql(DatabaseKind::MariaDB, QStringLiteral("SELECT 1"), true),
                 QStringLiteral("ANALYZE FORMAT=JSON SELECT 1"));
        QCOMPARE(buildDialectExplainSql(DatabaseKind::MariaDB, QStringLiteral("SELECT 1"), false),
                 QStringLiteral("EXPLAIN FORMAT=JSON SELECT 1"));

        QueryResult qr;
        qr.columns = QStringList{QStringLiteral("ANALYZE")};
        qr.rows.append(QVector<QVariant>{QStringLiteral(
            R"({"query_block":{"select_id":1,"table":{"table_name":"orders","access_type":"ALL","rows":100,"r_rows":84,"r_loops":1,"r_total_time_ms":1.25,"r_filtered":100}}})")});
        const EstimatedPlan plan = decodeEstimatedPlan(DatabaseKind::MariaDB, qr);
        QVERIFY(plan.complete);
        QCOMPARE(plan.format, QStringLiteral("mariadb-analyze-json"));
        bool foundActual = false;
        for (const auto &node : plan.nodes) {
            if (node.object == QLatin1String("orders")) {
                QCOMPARE(node.properties.value(QStringLiteral("actual_rows")), QStringLiteral("84"));
                QCOMPARE(node.properties.value(QStringLiteral("actual_time_ms")), QStringLiteral("1.25"));
                foundActual = true;
            }
        }
        QVERIFY(foundActual);

        QHash<QString, QString> statusVars;
        statusVars.insert(QStringLiteral("wsrep_on"), QStringLiteral("ON"));
        statusVars.insert(QStringLiteral("wsrep_cluster_size"), QStringLiteral("3"));
        statusVars.insert(QStringLiteral("wsrep_local_state_comment"), QStringLiteral("Synced"));
        statusVars.insert(QStringLiteral("Aria_pagecache_reads"), QStringLiteral("5"));
        statusVars.insert(QStringLiteral("Aria_pagecache_read_requests"), QStringLiteral("100"));
        statusVars.insert(QStringLiteral("Threadpool_threads"), QStringLiteral("16"));
        statusVars.insert(QStringLiteral("Threadpool_idle_threads"), QStringLiteral("12"));
        const ServerDashboardSnapshot snap = buildMySqlDashboardSnapshot(
            statusVars, {}, {}, 1000, QStringLiteral("11.4.4-MariaDB"), 2.0);
        bool hasGalera = false, hasAria = false, hasPool = false;
        for (const auto &card : snap.kpiCards) {
            if (card.id == QLatin1String("galera")) hasGalera = true;
            if (card.id == QLatin1String("aria_hit")) hasAria = true;
            if (card.id == QLatin1String("threadpool")) hasPool = true;
        }
        QVERIFY(hasGalera && hasAria && hasPool);
    }
};

QTEST_MAIN(MariaDbOpsTest)
#include "mariadb_ops_test.moc"
