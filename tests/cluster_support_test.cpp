// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "cluster_broadcast_page.hpp"
#include "cluster_monitor_page.hpp"
#include "cluster_probe_dialog.hpp"
#include "connection_options_editor.hpp"
#include "dba_cluster_attach.hpp"
#include "dba_tools_dialogs.hpp"
#include "mariadb_tools_dialog.hpp"
#include "query_pane_cluster_bar.hpp"
#include "quesail/cluster_broadcast.hpp"
#include "quesail/cluster_drift.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/cluster_monitors.hpp"
#include "quesail/cluster_probe.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/connection_uri_format.hpp"
#include "quesail/database.hpp"
#include "quesail/types.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>

using namespace quesail;
using namespace quesail::ui;

class ClusterSupportTest final : public QObject {
    Q_OBJECT

private slots:
    void parseAndFormatEndpoints() {
        const auto eps = parseClusterEndpoints(
            QStringLiteral("db1.local, db2.local:5433, DB1.LOCAL:5432, [::1]:5434, bad host/1, x:99999"),
            5432);
        QCOMPARE(int(eps.size()), 3);
        QCOMPARE(eps.at(0).host, QStringLiteral("db1.local"));
        QCOMPARE(eps.at(0).port, 5432);
        QCOMPARE(eps.at(1).host, QStringLiteral("db2.local"));
        QCOMPARE(eps.at(1).port, 5433);
        QCOMPARE(eps.at(2).host, QStringLiteral("::1"));
        QCOMPARE(eps.at(2).port, 5434);
        QCOMPARE(formatClusterEndpointsCsv(QStringLiteral("h1,h2:5433,[::1]:5434"), 5432),
                 QStringLiteral("h1:5432,h2:5433,[::1]:5434"));
    }

    void postgresMultiHostLibpq() {
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        p.host = QStringLiteral("pg1:5432,pg2:5433,pg3");
        p.port = 5432;
        const auto mh = resolvePostgresLibpqMultiHost(p);
        QVERIFY(mh.isMultiHost);
        QCOMPARE(mh.hostsCsv, QStringLiteral("pg1,pg2,pg3"));
        QCOMPARE(mh.portsCsv, QStringLiteral("5432,5433,5432"));

        p.host = QStringLiteral("single.pg");
        QVERIFY(!resolvePostgresLibpqMultiHost(p).isMultiHost);
    }

    void damengJdbcUrlSingleAndMulti() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Dameng;
        p.host = QStringLiteral("dm1.local");
        p.port = 5236;
        QCOMPARE(buildDamengJdbcUrl(p), QStringLiteral("jdbc:dm://dm1.local:5236"));

        p.host = QStringLiteral("dm1.local:5236, dm2.local:5237");
        QCOMPARE(buildDamengJdbcUrl(p), QStringLiteral("jdbc:dm://dm1.local:5236,dm2.local:5237"));

        p.host = QStringLiteral("::1");
        QCOMPARE(buildDamengJdbcUrl(p), QStringLiteral("jdbc:dm://[::1]:5236"));

        p.jdbcConnectionUrl = QStringLiteral("jdbc:dm://DM_GRP?loginMode=1");
        QCOMPARE(buildDamengJdbcUrl(p), QStringLiteral("jdbc:dm://DM_GRP?loginMode=1"));

        p.jdbcConnectionUrl.clear();
        p.host = QStringLiteral("invalid host!!");
        bool threw = false;
        try {
            (void)buildDamengJdbcUrl(p);
        } catch (const std::exception &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    void oracleClusterConnectDescriptor() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Oracle;
        p.host = QStringLiteral("ora1.local");
        p.port = 1521;
        p.database = QStringLiteral("ORCL");
        p.tls = false;
        p.advanced.connectTimeout = 10;
        const QString single = buildOracleClusterConnectDescriptor(p);
        QVERIFY(single.contains(QStringLiteral("(ADDRESS=(PROTOCOL=TCP)(HOST=ora1.local)(PORT=1521))")));
        QVERIFY(!single.contains(QStringLiteral("ADDRESS_LIST")));

        p.host = QStringLiteral("ora1.local:1521,ora2.local:1522");
        p.advanced.extraOptions = QStringLiteral("loadBalance=ON\nfailover=OFF");
        const QString multi = buildOracleClusterConnectDescriptor(p);
        QVERIFY(multi.contains(QStringLiteral("(ADDRESS_LIST=(LOAD_BALANCE=ON)(FAILOVER=OFF)")));
        QVERIFY(multi.contains(QStringLiteral("(HOST=ora1.local)(PORT=1521)")));
        QVERIFY(multi.contains(QStringLiteral("(HOST=ora2.local)(PORT=1522)")));

        p.tls = true;
        const QString multiTls = buildOracleClusterConnectDescriptor(p);
        QVERIFY(multiTls.contains(QStringLiteral("(PROTOCOL=TCPS)")));
        QVERIFY(multiTls.contains(QStringLiteral("(SECURITY=")));
    }

    void sqlServerHaOptionsOdbcAndJdbc() {
        ConnectionProfile p;
        p.driver = DatabaseKind::SQLServer;
        p.host = QStringLiteral("ag-listener.local");
        p.port = 1433;
        p.database = QStringLiteral("AppDb");
        p.user = QStringLiteral("sa");
        p.advanced.extraOptions = QStringLiteral("MultiSubnetFailover=Yes\nApplicationIntent=ReadOnly");
        const QString odbc = buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
        QVERIFY(odbc.contains(QStringLiteral("MultiSubnetFailover=Yes;")));
        QVERIFY(odbc.contains(QStringLiteral("ApplicationIntent=ReadOnly;")));

        QMap<QString, QString> props;
        applySqlServerHaJdbcProperties(props, p);
        QCOMPARE(props.value(QStringLiteral("multiSubnetFailover")), QStringLiteral("true"));
        QCOMPARE(props.value(QStringLiteral("applicationIntent")), QStringLiteral("ReadOnly"));
    }

    void mysqlRoutingAndSeedExpansion() {
        QCOMPARE(parseClusterRoutingMode(QStringLiteral("clusterRouting=primary")), ClusterRoutingMode::PrimaryOnly);
        QCOMPARE(parseClusterRoutingMode(QStringLiteral("clusterRouting=preferReplica")), ClusterRoutingMode::PreferReplica);
        QCOMPARE(parseClusterRoutingMode(QStringLiteral("clusterRouting=replica")), ClusterRoutingMode::ReplicaOnly);
        QCOMPARE(parseClusterRoutingMode(QStringLiteral("clusterRouting=auto")), ClusterRoutingMode::Auto);
        QVERIFY(isClientSideClusterExtraOptionKey(QStringLiteral("clusterRouting")));
        QVERIFY(isClientSideClusterExtraOptionKey(QStringLiteral("MultiSubnetFailover")));
        QVERIFY(isClientSideClusterExtraOptionKey(QStringLiteral("replicaSet")));
        QVERIFY(!isClientSideClusterExtraOptionKey(QStringLiteral("sql_mode")));

        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.host = QStringLiteral("m1:3306,m2:3307");
        p.port = 3306;
        const auto seeds = expandSeedProfiles(p, 3306);
        QCOMPARE(int(seeds.size()), 2);
        QCOMPARE(seeds.at(0).host, QStringLiteral("m1"));
        QCOMPARE(seeds.at(0).port, 3306);
        QCOMPARE(seeds.at(1).host, QStringLiteral("m2"));
        QCOMPARE(seeds.at(1).port, 3307);
    }

    void mongoClusterUri() {
        ConnectionProfile p;
        p.driver = DatabaseKind::MongoDb;
        p.host = QStringLiteral("mongo1:27017,mongo2:27018");
        p.port = 27017;
        p.advanced.extraOptions = QStringLiteral("replicaSet=rs0\nreadPreference=secondaryPreferred");
        const QString uri = buildMongoClusterUriString(p);
        QCOMPARE(uri, QStringLiteral("mongodb://mongo1:27017,mongo2:27018/?replicaSet=rs0&readPreference=secondaryPreferred"));
        const QString formatted = formatConnectionUrl(p, false);
        QVERIFY(formatted.contains(QStringLiteral("replicaSet=rs0")));
        QVERIFY(formatted.contains(QStringLiteral("readPreference=secondaryPreferred")));
    }

    void broadcastPresetsAndDestructiveDetection() {
        QVERIFY(supportsClusterBroadcast(DatabaseKind::PostgreSQL));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::Kingbase));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::Dameng));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::MySQL));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::Oracle));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::SQLServer));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::OceanBase));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::TiDB));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::Doris));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::ClickHouse));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::CockroachDb));
        QVERIFY(supportsClusterBroadcast(DatabaseKind::YashanDb));
        QVERIFY(!supportsClusterBroadcast(DatabaseKind::SQLite));

        for (DatabaseKind k : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL, DatabaseKind::Dameng,
                               DatabaseKind::Oracle, DatabaseKind::SQLServer, DatabaseKind::OceanBase,
                               DatabaseKind::TiDB, DatabaseKind::Doris, DatabaseKind::ClickHouse,
                               DatabaseKind::YashanDb}) {
            QVERIFY(!clusterBroadcastPresetsFor(k).isEmpty());
        }

        QVERIFY(!isPotentiallyDestructiveBroadcastSql(QStringLiteral("SELECT 1;")));
        QVERIFY(!isPotentiallyDestructiveBroadcastSql(QStringLiteral("-- DELETE FROM t\nSELECT 'DROP TABLE x';")));
        QVERIFY(isPotentiallyDestructiveBroadcastSql(QStringLiteral("UPDATE t SET a = 1;")));
        QVERIFY(isPotentiallyDestructiveBroadcastSql(QStringLiteral("SELECT 1; DROP TABLE foo;")));
        QVERIFY(isPotentiallyDestructiveBroadcastSql(QStringLiteral("SET GLOBAL read_only = 1;")));
    }

    void genericClusterTargetsStripRoutingKeys() {
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.host = QStringLiteral("m1:3306,m2:3307");
        p.port = 3306;
        p.advanced.extraOptions = QStringLiteral("clusterRouting=primary\nsql_mode=STRICT_TRANS_TABLES");
        const auto targets = resolveGenericClusterTargets(p, {
            ClusterMemberEndpoint{QStringLiteral("m3"), QStringLiteral("10.0.0.3"), 3306, QStringLiteral("SECONDARY")}
        });
        QCOMPARE(int(targets.size()), 3);
        QVERIFY(!targets.at(0).profile.advanced.extraOptions.contains(QStringLiteral("clusterRouting")));
        QVERIFY(targets.at(0).profile.advanced.extraOptions.contains(QStringLiteral("sql_mode")));
    }

    void clusterMonitorParsers() {
        // PG
        QueryResult pgRole, pgRepl;
        pgRole.columns = QStringList{QStringLiteral("in_recovery"), QStringLiteral("current_db"), QStringLiteral("server_addr"), QStringLiteral("server_port")};
        pgRole.rows.push_back({false, QStringLiteral("app"), QStringLiteral("10.0.0.1"), 5432});
        pgRepl.columns = QStringList{QStringLiteral("application_name"), QStringLiteral("client_addr"), QStringLiteral("state"), QStringLiteral("sync_state"), QStringLiteral("replay_lag_bytes")};
        pgRepl.rows.push_back({QStringLiteral("standby1"), QStringLiteral("10.0.0.2"), QStringLiteral("streaming"), QStringLiteral("sync"), 128});
        const auto pgSnap = parsePostgresClusterSnapshot(pgRole, pgRepl);
        QCOMPARE(pgSnap.nodeRole, QStringLiteral("Primary"));
        QCOMPARE(int(pgSnap.topologyRows.size()), 1);
        QCOMPARE(int(pgSnap.discoveredEndpoints.size()), 2);

        // MySQL MGR
        QueryResult myId, mgr;
        myId.columns = QStringList{QStringLiteral("host_name"), QStringLiteral("port"), QStringLiteral("read_only"), QStringLiteral("super_read_only"), QStringLiteral("version")};
        myId.rows.push_back({QStringLiteral("n1"), 3306, 0, 0, QStringLiteral("8.0.36")});
        mgr.columns = QStringList{QStringLiteral("MEMBER_ID"), QStringLiteral("MEMBER_HOST"), QStringLiteral("MEMBER_PORT"), QStringLiteral("MEMBER_STATE"), QStringLiteral("MEMBER_ROLE")};
        mgr.rows.push_back({QStringLiteral("id1"), QStringLiteral("n1"), 3306, QStringLiteral("ONLINE"), QStringLiteral("PRIMARY")});
        mgr.rows.push_back({QStringLiteral("id2"), QStringLiteral("n2"), 3306, QStringLiteral("ONLINE"), QStringLiteral("SECONDARY")});
        const auto mySnap = parseMySqlClusterSnapshot(myId, mgr, {}, {}, {});
        QCOMPARE(mySnap.clusterMode, QStringLiteral("MGR (Group Replication)"));
        QCOMPARE(int(mySnap.discoveredEndpoints.size()), 2);

        // Oracle RAC + DG
        QueryResult oraInst, oraDg;
        oraInst.columns = QStringList{QStringLiteral("INST_ID"), QStringLiteral("INSTANCE_NAME"), QStringLiteral("HOST_NAME"), QStringLiteral("STATUS"), QStringLiteral("INSTANCE_ROLE")};
        oraInst.rows.push_back({1, QStringLiteral("orcl1"), QStringLiteral("rac1"), QStringLiteral("OPEN"), QStringLiteral("PRIMARY_INSTANCE")});
        oraInst.rows.push_back({2, QStringLiteral("orcl2"), QStringLiteral("rac2"), QStringLiteral("OPEN"), QStringLiteral("SECONDARY_INSTANCE")});
        oraDg.columns = QStringList{QStringLiteral("NAME"), QStringLiteral("VALUE")};
        oraDg.rows.push_back({QStringLiteral("apply lag"), QStringLiteral("+00 00:00:02")});
        const auto oraSnap = parseOracleClusterSnapshot(oraInst, oraDg, {});
        QCOMPARE(oraSnap.clusterMode, QStringLiteral("Oracle RAC"));
        QCOMPARE(oraSnap.kpis.at(2).value, QStringLiteral("+00 00:00:02"));

        // Dameng
        QueryResult dmInst, dmMal;
        dmInst.columns = QStringList{QStringLiteral("MODE$"), QStringLiteral("ROLE$")};
        dmInst.rows.push_back({QStringLiteral("OPEN"), QStringLiteral("PRIMARY")});
        dmMal.columns = QStringList{QStringLiteral("MAL_INST_NAME"), QStringLiteral("MAL_HOST"), QStringLiteral("MAL_PORT"), QStringLiteral("MAL_INST_HOST"), QStringLiteral("MAL_INST_PORT")};
        dmMal.rows.push_back({QStringLiteral("DMSVR1"), QStringLiteral("10.0.0.1"), 61141, QStringLiteral("10.0.0.1"), 5236});
        dmMal.rows.push_back({QStringLiteral("DMSVR2"), QStringLiteral("10.0.0.2"), 61141, QStringLiteral("10.0.0.2"), 5236});
        const auto dmSnap = parseDamengClusterSnapshot(dmInst, dmMal, {});
        QCOMPARE(dmSnap.nodeRole, QStringLiteral("PRIMARY"));
        QCOMPARE(int(dmSnap.discoveredEndpoints.size()), 2);

        // SQL Server AG
        QueryResult ssInst, ssRep;
        ssInst.columns = QStringList{QStringLiteral("server_name"), QStringLiteral("hadr_enabled"), QStringLiteral("version")};
        ssInst.rows.push_back({QStringLiteral("SQL01"), 1, QStringLiteral("16.0")});
        ssRep.columns = QStringList{QStringLiteral("replica_server_name"), QStringLiteral("availability_mode_desc"), QStringLiteral("role_desc"), QStringLiteral("connected_state_desc"), QStringLiteral("synchronization_health_desc")};
        ssRep.rows.push_back({QStringLiteral("SQL01"), QStringLiteral("SYNCHRONOUS_COMMIT"), QStringLiteral("PRIMARY"), QStringLiteral("CONNECTED"), QStringLiteral("HEALTHY")});
        const auto ssSnap = parseSqlServerAgSnapshot(ssInst, ssRep, {});
        QCOMPARE(ssSnap.clusterMode, QStringLiteral("Always On AG"));
        QCOMPARE(ssSnap.nodeRole, QStringLiteral("PRIMARY"));
    }

    void connectionOptionsEditorClusterRoundTrip() {
        QWidget host;
        ConnectionOptionsEditor ed(&host);

        // Dameng
        ConnectionProfile dm;
        dm.driver = DatabaseKind::Dameng;
        dm.advanced.extraOptions = QStringLiteral("loginMode=4\nrwSeparate=1\nrwPercent=25\nswitchTimes=3\nswitchInterval=1000");
        ed.setProfile(dm);
        ConnectionProfile dmOut;
        dmOut.driver = DatabaseKind::Dameng;
        ed.apply(dmOut);
        QVERIFY(dmOut.advanced.extraOptions.contains(QStringLiteral("loginMode=4")));
        QVERIFY(dmOut.advanced.extraOptions.contains(QStringLiteral("rwSeparate=1")));
        QVERIFY(dmOut.advanced.extraOptions.contains(QStringLiteral("rwPercent=25")));

        // SQL Server
        ConnectionProfile ss;
        ss.driver = DatabaseKind::SQLServer;
        ss.advanced.extraOptions = QStringLiteral("MultiSubnetFailover=Yes\nApplicationIntent=ReadOnly");
        ed.setProfile(ss);
        ConnectionProfile ssOut;
        ssOut.driver = DatabaseKind::SQLServer;
        ed.apply(ssOut);
        QVERIFY(ssOut.advanced.extraOptions.contains(QStringLiteral("MultiSubnetFailover=Yes")));
        QVERIFY(ssOut.advanced.extraOptions.contains(QStringLiteral("ApplicationIntent=ReadOnly")));

        // MongoDB
        ConnectionProfile mg;
        mg.driver = DatabaseKind::MongoDb;
        mg.advanced.extraOptions = QStringLiteral("replicaSet=rs0\nreadPreference=secondaryPreferred");
        ed.setProfile(mg);
        ConnectionProfile mgOut;
        mgOut.driver = DatabaseKind::MongoDb;
        ed.apply(mgOut);
        QVERIFY(mgOut.advanced.extraOptions.contains(QStringLiteral("replicaSet=rs0")));
        QVERIFY(mgOut.advanced.extraOptions.contains(QStringLiteral("readPreference=secondaryPreferred")));
    }

    void dbaDialogsAttachClusterPages() {
        auto makeProfile = [](DatabaseKind kind) {
            ConnectionProfile p;
            p.driver = kind;
            p.host = QStringLiteral("n1,n2");
            p.port = defaultClusterPortFor(kind);
            return p;
        };
        PostgresToolsDialog pgDlg(makeProfile(DatabaseKind::PostgreSQL));
        QVERIFY(selectDbaDialogPageByObjectName(&pgDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&pgDlg, QStringLiteral("clusterSqlBroadcastPage")));

        CnPgToolsDialog kbDlg(makeProfile(DatabaseKind::Kingbase));
        QVERIFY(selectDbaDialogPageByObjectName(&kbDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&kbDlg, QStringLiteral("clusterSqlBroadcastPage")));

        DamengToolsDialog dmDlg(makeProfile(DatabaseKind::Dameng));
        QVERIFY(selectDbaDialogPageByObjectName(&dmDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&dmDlg, QStringLiteral("clusterSqlBroadcastPage")));

        MariaDbToolsDialog mariaDlg(makeProfile(DatabaseKind::MariaDB), QStringLiteral("test"));
        QVERIFY(selectDbaDialogPageByObjectName(&mariaDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&mariaDlg, QStringLiteral("clusterSqlBroadcastPage")));

        OracleToolsDialog oraDlg(makeProfile(DatabaseKind::Oracle));
        QVERIFY(selectDbaDialogPageByObjectName(&oraDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&oraDlg, QStringLiteral("clusterSqlBroadcastPage")));

        SqlServerToolsDialog ssDlg(makeProfile(DatabaseKind::SQLServer));
        QVERIFY(selectDbaDialogPageByObjectName(&ssDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&ssDlg, QStringLiteral("clusterSqlBroadcastPage")));

        ClickHouseToolsDialog chDlg(makeProfile(DatabaseKind::ClickHouse));
        QVERIFY(selectDbaDialogPageByObjectName(&chDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&chDlg, QStringLiteral("clusterSqlBroadcastPage")));

        Db2ToolsDialog db2Dlg(makeProfile(DatabaseKind::Db2));
        QVERIFY(selectDbaDialogPageByObjectName(&db2Dlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&db2Dlg, QStringLiteral("clusterSqlBroadcastPage")));

        SapHanaToolsDialog hanaDlg(makeProfile(DatabaseKind::SapHana));
        QVERIFY(selectDbaDialogPageByObjectName(&hanaDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&hanaDlg, QStringLiteral("clusterSqlBroadcastPage")));

        TdengineToolsDialog tdDlg(makeProfile(DatabaseKind::Tdengine));
        QVERIFY(selectDbaDialogPageByObjectName(&tdDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&tdDlg, QStringLiteral("clusterSqlBroadcastPage")));

        TrinoToolsDialog trinoDlg(makeProfile(DatabaseKind::Trino));
        QVERIFY(selectDbaDialogPageByObjectName(&trinoDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&trinoDlg, QStringLiteral("clusterSqlBroadcastPage")));

        RisingWaveToolsDialog rwDlg(makeProfile(DatabaseKind::RisingWave));
        QVERIFY(selectDbaDialogPageByObjectName(&rwDlg, QStringLiteral("clusterMonitorPage")));
        QVERIFY(selectDbaDialogPageByObjectName(&rwDlg, QStringLiteral("clusterSqlBroadcastPage")));
    }

    void expandedDemotionDetection() {
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("ERROR: cannot execute INSERT in a read-only transaction")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("The MySQL server is running with the --super-read-only option")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("ORA-16000: database open for read-only access")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("ORA-01033: ORACLE initialization or shutdown in progress")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("ORA-16002: standby database busy")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("Failed to update database 'App' because the database is read-only. (Error 3906)")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("The target database is participating in an availability group and is currently not accessible for queries.")));
        QVERIFY(isReadOnlyDemotionError(QStringLiteral("[-710]: 备库不允许写操作")));
        QVERIFY(!isReadOnlyDemotionError(QStringLiteral("syntax error near FROM")));
    }

    void driftDiffAndExports() {
        ClusterSqlBroadcastResult res;
        ClusterSqlNodeOutcome n1, n2;
        n1.targetLabel = QStringLiteral("node-1");
        n1.succeeded = true;
        n1.columns = QStringList{QStringLiteral("name"), QStringLiteral("setting")};
        n1.rows = {{QStringLiteral("max_connections"), QStringLiteral("500")},
                   {QStringLiteral("work_mem"), QStringLiteral("4MB")},
                   {QStringLiteral("only_on_1"), QStringLiteral("yes")}};
        n2.targetLabel = QStringLiteral("node-2");
        n2.succeeded = true;
        n2.columns = n1.columns;
        n2.rows = {{QStringLiteral("max_connections"), QStringLiteral("500")},
                   {QStringLiteral("work_mem"), QStringLiteral("16MB")}};
        res.outcomes = {n1, n2};

        const auto report = computeClusterBroadcastDrift(res, 0, -1);
        QCOMPARE(report.totalKeys, 3);
        QCOMPARE(report.consistentKeys, 1);
        QCOMPARE(report.driftedKeys, 2);
        QVERIFY(!report.rows.at(0).hasDrift);
        QVERIFY(report.rows.at(1).hasDrift);
        QVERIFY(report.rows.at(2).hasDrift);
        QCOMPARE(report.rows.at(2).nodeValues.at(1), QStringLiteral("(MISSING)"));

        const QString md = formatClusterDriftMarkdown(report, true);
        QVERIFY(md.contains(QStringLiteral("work_mem")));
        QVERIFY(!md.contains(QStringLiteral("max_connections")));
        const QString csv = formatClusterDriftCsv(report, false);
        QVERIFY(csv.contains(QStringLiteral("max_connections,OK")));
        QVERIFY(csv.contains(QStringLiteral("work_mem,DRIFT")));
    }

    void remainingSixEnginesAndRedisParser() {
        for (DatabaseKind k : {DatabaseKind::Db2, DatabaseKind::SapHana, DatabaseKind::Tdengine,
                               DatabaseKind::Trino, DatabaseKind::RisingWave, DatabaseKind::Redis}) {
            QVERIFY(supportsClusterBroadcast(k));
            QVERIFY(!clusterBroadcastPresetsFor(k).isEmpty());
            const auto fam = clusterMonitorFamilyFor(k);
            QVERIFY(fam.has_value());
            QVERIFY(!buildClusterMonitorPreviewSql(*fam, k).isEmpty());
            QVERIFY(!buildClusterNodeOpsPreviewSql(*fam, k, QStringLiteral("h1:1234")).isEmpty());
        }
        QVERIFY(isPotentiallyDestructiveBroadcastSql(QStringLiteral("FLUSHALL")));
        QVERIFY(isPotentiallyDestructiveBroadcastSql(QStringLiteral("CONFIG SET maxmemory 100mb")));

        QueryResult repl, nodes, mem;
        repl.rows.push_back({QStringLiteral("# Replication\nrole:master\n")});
        nodes.rows.push_back({QStringLiteral("abcdef1234567890 10.0.0.1:6379@16379 myself,master - 0 0 1 connected 0-5460\n"
                                             "1234567890abcdef 10.0.0.2:6379@16379 slave abcdef1234567890 0 0 1 connected")});
        mem.rows.push_back({QStringLiteral("# Memory\nused_memory_human:12.3M\n")});
        const auto snap = parseRedisClusterNodesSnapshot(repl, nodes, mem);
        QCOMPARE(snap.clusterMode, QStringLiteral("Redis Cluster"));
        QCOMPARE(snap.nodeRole, QStringLiteral("master"));
        QCOMPARE(int(snap.topologyRows.size()), 2);
        QCOMPARE(int(snap.discoveredEndpoints.size()), 2);
    }

    void seedProbeHelpersAndClusterBar() {
        QueryResult pgRes;
        pgRes.rows.push_back({true});
        QCOMPARE(parseQuickRoleProbeResult(DatabaseKind::PostgreSQL, pgRes), QStringLiteral("Standby"));

        QueryResult myRes;
        myRes.rows.push_back({1, 0});
        QCOMPARE(parseQuickRoleProbeResult(DatabaseKind::MySQL, myRes), QStringLiteral("Replica (Read-Only)"));

        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        p.host = QStringLiteral("pg1:5432,pg2:5432");
        p.port = 5432;
        ClusterProbeDialog dlg(p);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("clusterProbeTable")) != nullptr);

        QWidget host;
        new QVBoxLayout(&host);
        bool reconnected = false;
        attachQueryPaneClusterBar(&host, [&reconnected] { reconnected = true; });
        syncQueryPaneClusterBar(&host, &p, QStringLiteral("ERROR: cannot execute UPDATE in a read-only transaction"));
        QVERIFY(isQueryPaneClusterAlertVisible(&host));
        auto *reconnBtn = host.findChild<QPushButton *>(QStringLiteral("queryPaneClusterReconnectBtn"));
        QVERIFY(reconnBtn != nullptr);
        reconnBtn->click();
        QVERIFY(reconnected);
        QVERIFY(!isQueryPaneClusterAlertVisible(&host));
    }
};

QTEST_MAIN(ClusterSupportTest)
#include "cluster_support_test.moc"
