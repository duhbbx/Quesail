// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cn_pg_tools_dialog.hpp"
#include "connection_options_editor.hpp"
#include "dba_tools_launcher.hpp"
#include "quesail/catalog.hpp"
#include "quesail/catalog_session_helpers.hpp"
#include "quesail/database.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/opengauss_cluster.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/sftp_sync_ops.hpp"

#include <QAction>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QSpinBox>
#include <QtTest>

using namespace quesail;

class OpenGaussClusterTest final : public QObject {
    Q_OBJECT

private slots:
    void readOnlyDemotionAndCatalogRetry() {
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("ERROR: cannot execute CREATE TABLE in a read-only transaction")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("cannot set transaction read-write mode during recovery")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("FATAL: recovery is in progress")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("MySQL server is running with the --read-only option")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("ORA-16000: database open for read-only access")));
        QVERIFY(!isReadOnlyDemotionError(QStringLiteral("ERROR: syntax error at or near SELECT")));
        QVERIFY(!isReadOnlyDemotionError(QStringLiteral("permission denied for table orders")));

        QVERIFY(shouldRetryCatalogDisconnect(true, false, true,
            QStringLiteral("ERROR: cannot execute SET in a read-only transaction")));
        QVERIFY(!shouldRetryCatalogDisconnect(false, false, true,
            QStringLiteral("ERROR: cannot execute SET in a read-only transaction")));
        QVERIFY(!shouldRetryCatalogDisconnect(true, true, true,
            QStringLiteral("ERROR: cannot execute SET in a read-only transaction")));
        QVERIFY(!shouldRetryCatalogDisconnect(true, false, true,
            QStringLiteral("ERROR: relation does not exist")));
    }

    void connectionOptionsRoundTripsGaussClusterFields() {
        QWidget host;
        ConnectionOptionsEditor editor(&host);
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = QStringLiteral("n1:5432,n2:5432");
        p.advanced.extraOptions = QStringLiteral(
            "targetServerType=master\nautoBalance=leastconn\nhostRecheckSeconds=2\nApplicationName=demo");
        editor.setProfile(p);

        auto *roleSel = editor.advancedPage->findChild<QComboBox *>(QStringLiteral("connection_gaussTargetServerType"));
        auto *balSel = editor.advancedPage->findChild<QComboBox *>(QStringLiteral("connection_gaussAutoBalance"));
        auto *recheck = editor.advancedPage->findChild<QSpinBox *>(QStringLiteral("connection_gaussHostRecheckSeconds"));
        QVERIFY(roleSel && balSel && recheck);
        QCOMPARE(roleSel->currentData().toString(), QStringLiteral("master"));
        QCOMPARE(balSel->currentData().toString(), QStringLiteral("leastconn"));
        QCOMPARE(recheck->value(), 2);

        roleSel->setCurrentIndex(roleSel->findData(QStringLiteral("preferSlave")));
        balSel->setCurrentIndex(0); // clear autoBalance
        recheck->setValue(5);

        ConnectionProfile out;
        editor.apply(out);
        QVERIFY(out.advanced.extraOptions.contains(QStringLiteral("targetServerType=preferSlave")));
        QVERIFY(!out.advanced.extraOptions.contains(QStringLiteral("autoBalance")));
        QVERIFY(out.advanced.extraOptions.contains(QStringLiteral("hostRecheckSeconds=5")));
        QVERIFY(out.advanced.extraOptions.contains(QStringLiteral("ApplicationName=demo")));
    }

    void parsesNodeRoleTopologyOsIoStorageAndPartitions() {
        QueryResult roleRes;
        roleRes.columns = QStringList{QStringLiteral("in_recovery"), QStringLiteral("current_db"),
                                      QStringLiteral("sql_compatibility"), QStringLiteral("server_addr"),
                                      QStringLiteral("server_port"), QStringLiteral("node_name")};
        roleRes.rows = {{false, QStringLiteral("biz_db"), QStringLiteral("A"),
                         QStringLiteral("10.0.0.1"), 5432, QStringLiteral("dn_6001")}};
        const auto role = parseOpenGaussNodeRole(roleRes);
        QCOMPARE(role.role, QStringLiteral("DataNode"));
        QVERIFY(role.isDistributed);
        QCOMPARE(role.sqlCompatibility, QStringLiteral("A"));
        QCOMPARE(role.serverPort, 5432);

        QueryResult standbyRes = roleRes;
        standbyRes.rows = {{true, QStringLiteral("biz_db"), QStringLiteral("B"),
                            QStringLiteral("10.0.0.2"), 5432, QStringLiteral("standby_1")}};
        const auto standbyRole = parseOpenGaussNodeRole(standbyRes);
        QCOMPARE(standbyRole.role, QStringLiteral("Standby"));
        QVERIFY(standbyRole.inRecovery);

        QueryResult topoRes;
        topoRes.columns = QStringList{QStringLiteral("local_role"), QStringLiteral("db_state"),
                                      QStringLiteral("sync_state"), QStringLiteral("local_addr"),
                                      QStringLiteral("peer_addr"), QStringLiteral("sender_lsn"),
                                      QStringLiteral("replay_lsn")};
        topoRes.rows = {{QStringLiteral("Primary"), QStringLiteral("Normal"), QStringLiteral("Sync"),
                         QStringLiteral("10.0.0.1:5432"), QStringLiteral("10.0.0.2:5432"),
                         QStringLiteral("0/3000000"), QStringLiteral("0/2FFFF00")}};
        const auto members = parseOpenGaussClusterMembers(topoRes);
        QCOMPARE(members.size(), 1);
        QCOMPARE(members.first().role, QStringLiteral("Primary"));
        QCOMPARE(members.first().peerAddr, QStringLiteral("10.0.0.2:5432"));

        QueryResult osRes;
        osRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("value"), QStringLiteral("comments")};
        osRes.rows = {
            {QStringLiteral("NUM_CPUS"), QStringLiteral("8"), QStringLiteral("CPUs")},
            {QStringLiteral("LOAD"), QStringLiteral("1.75"), QStringLiteral("Load")},
            {QStringLiteral("USER_TIME"), QStringLiteral("300"), QStringLiteral("User")},
            {QStringLiteral("SYS_TIME"), QStringLiteral("100"), QStringLiteral("Sys")},
            {QStringLiteral("IOWAIT_TIME"), QStringLiteral("50"), QStringLiteral("IO")},
            {QStringLiteral("IDLE_TIME"), QStringLiteral("550"), QStringLiteral("Idle")},
            {QStringLiteral("PHYSICAL_MEMORY_BYTES"), QString::number(16LL * 1024 * 1024 * 1024), QStringLiteral("RAM")},
        };
        const auto os = parseOpenGaussOsRuntime(osRes);
        QCOMPARE(os.cpuCount, 8);
        QVERIFY(qAbs(os.cpuBusyPct - 45.0) < 0.01);
        QVERIFY(qAbs(os.ioWaitPct - 5.0) < 0.01);
        QVERIFY(qAbs(os.loadAvg - 1.75) < 0.01);
        QVERIFY(qAbs(os.physicalMemGb - 16.0) < 0.01);

        QueryResult ioRes;
        ioRes.columns = QStringList{QStringLiteral("file_name"), QStringLiteral("phyrds"),
                                    QStringLiteral("phywrts"), QStringLiteral("read_time_ms"),
                                    QStringLiteral("write_time_ms"), QStringLiteral("read_bytes"),
                                    QStringLiteral("write_bytes")};
        ioRes.rows = {{QStringLiteral("base/16384/24576"), 100, 50, 250.0, 150.0, 819200, 409600}};
        const auto io = parseOpenGaussFileIoStats(ioRes);
        QCOMPARE(io.size(), 1);
        QVERIFY(qAbs(io.first().avgReadMs - 2.5) < 0.001);
        QVERIFY(qAbs(io.first().avgWriteMs - 3.0) < 0.001);

        QueryResult stRes;
        stRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("kind"),
                                    QStringLiteral("location"), QStringLiteral("size_bytes"),
                                    QStringLiteral("size_pretty")};
        stRes.rows = {{QStringLiteral("biz_db"), QStringLiteral("Database"), QString{}, 1048576, QStringLiteral("1024 kB")}};
        const auto storage = parseOpenGaussStorageUsage(stRes);
        QCOMPARE(storage.size(), 1);
        QCOMPARE(storage.first().sizePretty, QStringLiteral("1024 kB"));

        QueryResult partSumRes;
        partSumRes.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("table_name"),
                                         QStringLiteral("strategy"), QStringLiteral("partition_count"),
                                         QStringLiteral("size_pretty")};
        partSumRes.rows = {{QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("r"), 12, QStringLiteral("128 MB")}};
        const auto partSum = parseOpenGaussPartitionSummary(partSumRes);
        QCOMPARE(partSum.size(), 1);
        QCOMPARE(partSum.first().strategy, QStringLiteral("RANGE"));
        QCOMPARE(partSum.first().partitionCount, 12);
    }

    void resolvesClusterTargetsAndFormatsBroadcastExports() {
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.port = 5432;
        p.database = QStringLiteral("biz_db");
        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:opengauss://n1.local:5432,n2.local:5433/biz_db?targetServerType=master&autoBalance=roundrobin");
        p.advanced.extraOptions = QStringLiteral("targetServerType=master\nconnectTimeout=5");

        OpenGaussClusterMember m;
        m.nodeName = QStringLiteral("dn_3");
        m.role = QStringLiteral("Standby");
        m.peerAddr = QStringLiteral("n3.local:5432");
        m.localAddr = QStringLiteral("n1.local:5432"); // duplicate of URL host

        const auto targets = resolveClusterTargetsFromProfile(p, {m});
        QCOMPARE(targets.size(), 3);
        QVERIFY(!targets[0].profile.jdbcConnectionUrl.contains(QStringLiteral("targetServerType")));
        QVERIFY(!targets[0].profile.jdbcConnectionUrl.contains(QStringLiteral("autoBalance")));
        QVERIFY(!targets[0].profile.advanced.extraOptions.contains(QStringLiteral("targetServerType")));
        QVERIFY(targets[0].profile.advanced.extraOptions.contains(QStringLiteral("connectTimeout=5")));
        QCOMPARE(targets[1].port, 5433);
        QCOMPARE(targets[2].label, QStringLiteral("dn_3"));

        ClusterSqlBroadcastResult br;
        br.sql = QStringLiteral("SELECT 1 AS ok");
        br.succeededCount = 1;
        br.failedCount = 1;
        br.totalDurationMs = 42;
        ClusterSqlNodeOutcome okOut;
        okOut.targetLabel = QStringLiteral("n1");
        okOut.endpoint = QStringLiteral("n1.local:5432");
        okOut.role = QStringLiteral("Primary");
        okOut.succeeded = true;
        okOut.durationMs = 12;
        okOut.columns = QStringList{QStringLiteral("ok")};
        okOut.rows = {{1}};
        ClusterSqlNodeOutcome errOut;
        errOut.targetLabel = QStringLiteral("n2");
        errOut.endpoint = QStringLiteral("n2.local:5433");
        errOut.role = QStringLiteral("Standby");
        errOut.succeeded = false;
        errOut.durationMs = 30;
        errOut.error = QStringLiteral("timeout");
        br.outcomes = {okOut, errOut};

        const QString csv = formatClusterBroadcastCsv(br);
        QVERIFY(csv.contains(QStringLiteral("_node,_endpoint,_role,_status,_duration_ms,_error,ok")));
        QVERIFY(csv.contains(QStringLiteral("n1,n1.local:5432,Primary,OK,12,,1")));
        QVERIFY(csv.contains(QStringLiteral("n2,n2.local:5433,Standby,ERROR,30,timeout,")));

        const QJsonDocument doc = QJsonDocument::fromJson(formatClusterBroadcastJson(br).toUtf8());
        QVERIFY(doc.isObject());
        QCOMPARE(doc.object().value(QStringLiteral("succeededCount")).toInt(), 1);
        QCOMPARE(doc.object().value(QStringLiteral("failedCount")).toInt(), 1);
    }

    void sshTelemetryParsesDiskStatsAndMultiMounts() {
        const QString sample1 = QStringLiteral(
            "===DF===\n"
            "Filesystem 1024-blocks Used Available Capacity Mounted on\n"
            "/dev/sda1 104857600 41943040 62914560 40% /\n"
            "/dev/nvme0n1p1 209715200 104857600 104857600 50% /data\n"
            "tmpfs 8388608 1024 8387584 1% /dev/shm\n"
            "===DISKSTATS===\n"
            "   8       0 sda 1000 0 8000 0 500 0 4000 0 0 0 0\n"
            "   8       1 sda1 999 0 7999 0 499 0 3999 0 0 0 0\n"
            " 259       0 nvme0n1 2000 0 16000 0 1000 0 8000 0 0 0 0\n"
            " 259       1 nvme0n1p1 2000 0 16000 0 1000 0 8000 0 0 0 0\n");
        const auto s1 = parseLinuxTelemetryOutput(sample1);
        QVERIFY(s1.valid);
        QCOMPARE(s1.diskMounts.size(), 2); // tmpfs skipped
        QCOMPARE(s1.diskMounts[0].mountPoint, QStringLiteral("/"));
        QCOMPARE(s1.diskMounts[1].mountPoint, QStringLiteral("/data"));
        QCOMPARE(s1.rawDiskReads, quint64(3000));   // whole disks sda + nvme0n1 only
        QCOMPARE(s1.rawDiskWrites, quint64(1500));

        const QString sample2 = QStringLiteral(
            "===DISKSTATS===\n"
            "   8       0 sda 1100 0 8800 0 550 0 4400 0 0 0 0\n"
            " 259       0 nvme0n1 2150 0 17200 0 1050 0 8400 0 0 0 0\n");
        const auto s2 = parseLinuxTelemetryOutput(sample2, &s1, 2.0);
        // Delta reads = 250, delta writes = 100 -> total 350 / 2s = 175 IOPS
        QVERIFY(qAbs(s2.diskIops - 175.0) < 0.01);
        // Delta read sectors = 2000 -> 2000 * 512 / 2s = 512000 B/s
        QVERIFY(qAbs(s2.diskReadBytesPerSec - 512000.0) < 0.1);
        QVERIFY(qAbs(s2.diskWriteBytesPerSec - 204800.0) < 0.1);
    }

    void nativeOpenGaussPartitionDdlAndPgPartitionMetadata() {
        PartitionOpRequest req;
        req.schema = QStringLiteral("sales");
        req.tableName = QStringLiteral("orders");
        req.partitionName = QStringLiteral("p_2026_01");
        req.boundKind = PartitionBoundKind::LessThan;
        req.upperBound = QStringLiteral("'2026-02-01'");
        req.tablespace = QStringLiteral("ts_hot");
        req.updateGlobalIndexes = true;

        QString err;
        req.op = PartitionOpKind::Add;
        const auto addSql = buildPartitionOpSql(DatabaseKind::OpenGauss, req, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(addSql.first(),
                 QStringLiteral("ALTER TABLE \"sales\".\"orders\" ADD PARTITION \"p_2026_01\" VALUES LESS THAN ('2026-02-01') TABLESPACE \"ts_hot\";"));

        req.op = PartitionOpKind::Drop;
        QCOMPARE(buildPartitionOpSql(DatabaseKind::OpenGauss, req, &err).first(),
                 QStringLiteral("ALTER TABLE \"sales\".\"orders\" DROP PARTITION \"p_2026_01\" UPDATE GLOBAL INDEX;"));

        req.op = PartitionOpKind::Split;
        req.upperBound = QStringLiteral("'2026-01-15'");
        req.targetTableName = QStringLiteral("p_2026_01a");
        req.secondPartitionName = QStringLiteral("p_2026_01b");
        QCOMPARE(buildPartitionOpSql(DatabaseKind::OpenGauss, req, &err).first(),
                 QStringLiteral("ALTER TABLE \"sales\".\"orders\" SPLIT PARTITION \"p_2026_01\" AT ('2026-01-15') INTO (PARTITION \"p_2026_01a\", PARTITION \"p_2026_01b\") UPDATE GLOBAL INDEX;"));

        req.op = PartitionOpKind::Merge;
        req.partitionName = QStringLiteral("p_2026_01a");
        req.secondPartitionName = QStringLiteral("p_2026_01b");
        req.targetTableName = QStringLiteral("p_2026_01");
        QCOMPARE(buildPartitionOpSql(DatabaseKind::OpenGauss, req, &err).first(),
                 QStringLiteral("ALTER TABLE \"sales\".\"orders\" MERGE PARTITIONS \"p_2026_01a\", \"p_2026_01b\" INTO PARTITION \"p_2026_01\" UPDATE GLOBAL INDEX;"));

        req.op = PartitionOpKind::Exchange;
        req.partitionName = QStringLiteral("p_2026_01");
        req.targetSchema = QStringLiteral("sales");
        req.targetTableName = QStringLiteral("orders_stage");
        req.withoutValidation = true;
        QCOMPARE(buildPartitionOpSql(DatabaseKind::OpenGauss, req, &err).first(),
                 QStringLiteral("ALTER TABLE \"sales\".\"orders\" EXCHANGE PARTITION (\"p_2026_01\") WITH TABLE \"sales\".\"orders_stage\" WITHOUT VALIDATION UPDATE GLOBAL INDEX;"));

        req.op = PartitionOpKind::Analyze;
        QCOMPARE(buildPartitionOpSql(DatabaseKind::OpenGauss, req, &err).first(),
                 QStringLiteral("ANALYZE \"sales\".\"orders\" PARTITION (\"p_2026_01\");"));

        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.schema = QStringLiteral("sales");
        tbl.object = QStringLiteral("orders");
        QCOMPARE(buildPartitionDataPreviewSql(DatabaseKind::OpenGauss, tbl, QStringLiteral("p_2026_01"), {}, {}, {}, 0, 50),
                 QStringLiteral("SELECT * FROM \"sales\".\"orders\" PARTITION (\"p_2026_01\") LIMIT 50"));

        class Fixture final : public Database {
        public:
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                QueryResult res;
                if (sql.contains(QStringLiteral("c.parttype"))) {
                    res.rows = {{QStringLiteral("16384"), QStringLiteral("p"), QStringLiteral("r")}};
                } else if (sql.contains(QStringLiteral("pg_attribute"))) {
                    res.rows = {{1, QStringLiteral("order_id")}, {2, QStringLiteral("created_at")}};
                } else if (sql.contains(QStringLiteral("pgxc_class"))) {
                    res.rows = {{QStringLiteral("H"), QStringLiteral("1")}};
                } else if (sql.contains(QStringLiteral("partstrategy"))) {
                    res.rows = {{QStringLiteral("r"), QString{}, QStringLiteral("2")}};
                } else if (sql.contains(QStringLiteral("parttype = 'p'")) && sql.contains(QStringLiteral("pg_partition_size"))) {
                    res.rows = {
                        {QStringLiteral("p_2026_01"), QStringLiteral("{'2026-02-01'}"), QStringLiteral("ts_hot"), 1200, 65536, 1},
                        {QStringLiteral("p_max"), QStringLiteral("{MAXVALUE}"), QString{}, 50, 8192, 0},
                    };
                } else if (sql.contains(QStringLiteral("AND p.relname ="))) {
                    res.rows = {{QStringLiteral("20001")}};
                } else if (sql.contains(QStringLiteral("parttype = 's'"))) {
                    res.rows = {{QStringLiteral("p_2026_01_s0"), QStringLiteral("{0}"), QString{}, 600, 32768, 0}};
                }
                return res;
            }
            QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &, QueryLimits,
                                     const Cancellation &) override { return {}; }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("openGauss 6.0.0"); }
        } db;

        ConnectionProfile prof;
        prof.driver = DatabaseKind::OpenGauss;
        const auto spec = readTablePartitionSpec(db, prof, tbl, cancellation());
        QVERIFY(spec.enabled);
        QCOMPARE(spec.strategy, PartitionStrategy::Range);
        QCOMPARE(spec.keyColumns, QStringList{QStringLiteral("created_at")});
        QCOMPARE(spec.rawPartitionClause, QStringLiteral("DISTRIBUTE BY HASH(\"order_id\")"));
        QCOMPARE(spec.partitions.size(), 2);
        QVERIFY(spec.partitions[0].isSubpartitioned);
        QCOMPARE(spec.partitions[0].upperBound, QStringLiteral("'2026-02-01'"));

        CatalogNode partsFolder = tbl;
        partsFolder.kind = QStringLiteral("partitions");
        const auto partNodes = loadCatalog(db, prof, partsFolder, cancellation());
        QVERIFY2(partNodes.error.isEmpty(), qPrintable(partNodes.error));
        QCOMPARE(partNodes.nodes.size(), 2);
        QCOMPARE(partNodes.nodes[0].kind, QStringLiteral("partition"));

        CatalogNode subsFolder = partNodes.nodes[0];
        subsFolder.kind = QStringLiteral("subpartitions");
        subsFolder.tableProperties.insert(QStringLiteral("parentTable"), QStringLiteral("orders"));
        subsFolder.tableProperties.insert(QStringLiteral("partitionName"), QStringLiteral("p_2026_01"));
        const auto subNodes = loadCatalog(db, prof, subsFolder, cancellation());
        QVERIFY2(subNodes.error.isEmpty(), qPrintable(subNodes.error));
        QCOMPARE(subNodes.nodes.size(), 1);
        QCOMPARE(subNodes.nodes[0].kind, QStringLiteral("subpartition"));
    }

    void cnPgToolsDialogExposesClusterPagesForOpenGauss() {
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 5432;
        p.database = QStringLiteral("postgres");
        ui::CnPgToolsDialog dialog(p);
        dialog.switchToPage(4);
        QCOMPARE(dialog.currentPageIndex(), 4);
        dialog.switchToPage(5);
        QCOMPARE(dialog.currentPageIndex(), 5);
    }

    void connectionLevelNewSchemaMatchesNamespaceSupportAcrossAllDrivers() {
        // Option A: OpenGauss matches PostgreSQL/GaussDB/Kingbase (NewDatabase on connection, NewSchema on database/schema).
        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::PostgreSQL,
                                DatabaseKind::GaussDb, DatabaseKind::Kingbase}) {
            QVERIFY2(!supportsConnectionLevelNewSchema(kind), qPrintable(databaseKindKey(kind)));
            QVERIFY2(!nodeActions(QStringLiteral("connection"), true, kind).contains(NodeAction::NewSchema),
                     qPrintable(databaseKindKey(kind)));
            QVERIFY2(nodeActions(QStringLiteral("database"), true, kind).contains(NodeAction::NewSchema),
                     qPrintable(databaseKindKey(kind)));
            QVERIFY2(nodeActions(QStringLiteral("schema"), true, kind).contains(NodeAction::NewSchema),
                     qPrintable(databaseKindKey(kind)));
        }

        // Connection-level schema drivers must agree in both node actions and namespace support.
        for (const auto kind : {DatabaseKind::Inceptor, DatabaseKind::ArgoDb, DatabaseKind::Phoenix,
                                DatabaseKind::Vertica, DatabaseKind::Exasol, DatabaseKind::Oracle,
                                DatabaseKind::Dameng, DatabaseKind::DuckDb, DatabaseKind::Cassandra,
                                DatabaseKind::BigQuery, DatabaseKind::SapHana, DatabaseKind::Ignite3}) {
            QVERIFY2(supportsConnectionLevelNewSchema(kind), qPrintable(databaseKindKey(kind)));
            QVERIFY2(supportsNamespace(kind, NamespaceKind::Schema), qPrintable(databaseKindKey(kind)));
        }

        // Exhaustive invariant across the entire driver registry.
        for (const auto &driver : driverRegistry()) {
            if (nodeActions(QStringLiteral("connection"), true, driver.id).contains(NodeAction::NewSchema)) {
                QVERIFY2(supportsConnectionLevelNewSchema(driver.id), qPrintable(driver.name));
                QVERIFY2(supportsNamespace(driver.id, NamespaceKind::Schema), qPrintable(driver.name));
            }
        }
    }

    void connectionContextMenuExposesDbaToolsAndAvoidsDuplicateNewDatabase() {
        QVERIFY(nodeActions(QStringLiteral("connection"), true, DatabaseKind::OpenGauss)
                    .contains(NodeAction::DbaTools));
        QCOMPARE(nodeActions(QStringLiteral("connection"), true, DatabaseKind::IoTDb)
                     .count(NodeAction::NewDatabase),
                 1);
        QCOMPARE(nodeActions(QStringLiteral("connection"), true, DatabaseKind::CnosDb)
                     .count(NodeAction::NewDatabase),
                 1);

        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 5432;
        p.database = QStringLiteral("postgres");

        QMenu root;
        QWidget host;
        QVERIFY(ui::attachDbaToolsSubmenu(&root, p, &host));
        auto *submenu = root.findChild<QMenu *>(QStringLiteral("contextDbaToolsMenu"));
        QVERIFY(submenu != nullptr);
        QVERIFY(submenu->findChild<QAction *>(QStringLiteral("cnPgToolsAction")) != nullptr);
        QVERIFY(submenu->findChild<QAction *>(QStringLiteral("openGaussClusterMonitorAction")) != nullptr);
        QVERIFY(submenu->findChild<QAction *>(QStringLiteral("openGaussClusterBroadcastAction")) != nullptr);
        QVERIFY(submenu->findChild<QAction *>(QStringLiteral("dbaLiveMonitorAction")) != nullptr);
        QVERIFY(submenu->findChild<QAction *>(QStringLiteral("dbaHealthReportAction")) != nullptr);
    }

    void loopbackClusterSkipsUnreachableContainerReplicationIps() {
        ConnectionProfile p;
        p.driver = DatabaseKind::OpenGauss;
        p.host = QStringLiteral("127.0.0.1:25434,127.0.0.1:25435,127.0.0.1:25436");
        p.port = 25434;
        p.database = QStringLiteral("postgres");

        OpenGaussClusterMember m1;
        m1.nodeName = QStringLiteral("WalSender to Standby1");
        m1.role = QStringLiteral("Standby");
        m1.peerAddr = QStringLiteral("172.29.0.11:25432");

        OpenGaussClusterMember m2;
        m2.nodeName = QStringLiteral("WalSender to Standby2");
        m2.role = QStringLiteral("Standby");
        m2.peerAddr = QStringLiteral("172.29.0.12:25432");

        OpenGaussClusterMember mLocal;
        mLocal.nodeName = QStringLiteral("dn_local_extra");
        mLocal.role = QStringLiteral("Standby");
        mLocal.peerAddr = QStringLiteral("127.0.0.1:25437");

        const auto targets = resolveClusterTargetsFromProfile(p, {m1, m2, mLocal});
        QCOMPARE(int(targets.size()), 4);
        for (const auto &t : targets) {
            QVERIFY2(t.host == QLatin1String("127.0.0.1"),
                     qPrintable(QStringLiteral("Unexpected non-loopback endpoint: %1").arg(t.host)));
        }
        QCOMPARE(targets.at(3).port, 25437);
        QCOMPARE(targets.at(3).label, QStringLiteral("dn_local_extra"));
    }
};

QTEST_MAIN(OpenGaussClusterTest)
#include "opengauss_cluster_test.moc"
