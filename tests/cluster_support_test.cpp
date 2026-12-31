// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "batch_compile_controls.hpp"
#include "batch_compile_pane.hpp"
#include "cluster_broadcast_page.hpp"
#include "cluster_monitor_page.hpp"
#include "cluster_probe_dialog.hpp"
#include "compile_error_locator.hpp"
#include "connection_options_editor.hpp"
#include "data_generator_multi_table.hpp"
#include "data_generator_pane.hpp"
#include "dba_cluster_attach.hpp"
#include "dba_tools_dialogs.hpp"
#include "editor.hpp"
#include "editor_hover_preview.hpp"
#include "main_window.hpp"
#include "mariadb_tools_dialog.hpp"
#include "message_dialog.hpp"
#include "navigation_locate.hpp"
#include "query_pane_cluster_bar.hpp"
#include "source_pane.hpp"
#include "trigger_header_bar.hpp"
#include "quesail/cluster_broadcast.hpp"
#include "quesail/cluster_drift.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/cluster_monitors.hpp"
#include "quesail/cluster_probe.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/connection_uri_format.hpp"
#include "quesail/database.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/object_management.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/types.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QGridLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>
#include <stdexcept>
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
        p.id = QStringLiteral("cluster-pg");
        p.driver = DatabaseKind::PostgreSQL;
        p.host = QStringLiteral("pg1:5432,pg2:5432");
        p.port = 5432;
        ClusterProbeDialog dlg(p);
        QVERIFY(dlg.findChild<QWidget *>(QStringLiteral("clusterProbeTable")) != nullptr);

        QWidget host;
        auto *root = new QVBoxLayout(&host);
        auto *toolbar = new QWidget(&host);
        toolbar->setObjectName(QStringLiteral("queryToolbar"));
        auto *tlay = new QHBoxLayout(toolbar);
        auto *envBadge = new QLabel(QStringLiteral("开发"), toolbar);
        envBadge->setObjectName(QStringLiteral("queryEnvironmentBadge"));
        tlay->addWidget(envBadge);
        auto *conn = new QWidget(toolbar);
        conn->setObjectName(QStringLiteral("activeConnection"));
        tlay->addWidget(conn);
        root->addWidget(toolbar);

        bool reconnected = false;
        attachQueryPaneClusterBar(&host, [&reconnected] { reconnected = true; });
        syncQueryPaneClusterBar(&host, &p);
        auto *bar = host.findChild<QFrame *>(QStringLiteral("queryPaneClusterBar"));
        auto *inlineBadge = host.findChild<QLabel *>(QStringLiteral("queryPaneClusterInlineBadge"));
        QVERIFY(bar != nullptr && inlineBadge != nullptr);
        QVERIFY(tlay->indexOf(envBadge) < tlay->indexOf(inlineBadge));
        QVERIFY(tlay->indexOf(inlineBadge) < tlay->indexOf(conn));
        QVERIFY(bar->isHidden());
        QVERIFY(!inlineBadge->isHidden());
        QCOMPARE(inlineBadge->text(), QStringLiteral("集群 · 2 节点"));

        syncQueryPaneClusterBar(&host, &p, QStringLiteral("ERROR: cannot execute UPDATE in a read-only transaction"));
        QVERIFY(isQueryPaneClusterAlertVisible(&host));
        auto *reconnBtn = host.findChild<QPushButton *>(QStringLiteral("queryPaneClusterReconnectBtn"));
        QVERIFY(reconnBtn != nullptr);
        reconnBtn->click();
        QVERIFY(reconnected);
        QVERIFY(!isQueryPaneClusterAlertVisible(&host));
        QVERIFY(!inlineBadge->isHidden());

        syncQueryPaneClusterBar(&host, &p, QStringLiteral("ERROR: cannot execute UPDATE in a read-only transaction"));
        QVERIFY(isQueryPaneClusterAlertVisible(&host));
        ConnectionProfile pSingle;
        pSingle.id = QStringLiteral("single");
        pSingle.driver = DatabaseKind::PostgreSQL;
        pSingle.host = QStringLiteral("127.0.0.1");
        pSingle.port = 5432;
        syncQueryPaneClusterBar(&host, &pSingle);
        QVERIFY(inlineBadge->isHidden());
        QVERIFY(!isQueryPaneClusterAlertVisible(&host));
    }

    void triggerHeaderBarBalancedGridLayout() {
        auto posOf = [](QGridLayout *grid, QWidget *w) -> QPair<int, int> {
            const int idx = grid ? grid->indexOf(w) : -1;
            if (idx < 0)
                return {-1, -1};
            int r = -1, c = -1, rs = 0, cs = 0;
            grid->getItemPosition(idx, &r, &c, &rs, &cs);
            return {r, c};
        };

        TriggerHeaderBar pgBar;
        ConnectionProfile og;
        og.driver = DatabaseKind::OpenGauss;
        SourceDefinition def;
        def.node.kind = QStringLiteral("trigger");
        def.node.schema = QStringLiteral("public");
        def.node.object = QStringLiteral("trg_audit_customers");
        def.node.key = QStringLiteral("customers");
        def.sql = QStringLiteral("CREATE TRIGGER trg_audit_customers AFTER INSERT OR UPDATE OR DELETE ON public.customers FOR EACH ROW EXECUTE PROCEDURE audit_customers_trigger();");
        pgBar.setContext(og, def, true);

        auto *form = pgBar.findChild<QWidget *>(QStringLiteral("triggerHeaderForm"));
        QVERIFY(form != nullptr);
        auto *grid = form->findChild<QGridLayout *>();
        QVERIFY(grid != nullptr);
        QCOMPARE(posOf(grid, pgBar.findChild<QWidget *>(QStringLiteral("triggerTableInput"))), qMakePair(0, 1));
        QCOMPARE(posOf(grid, pgBar.findChild<QWidget *>(QStringLiteral("triggerTimingSelect"))), qMakePair(0, 4));
        QCOMPARE(posOf(grid, pgBar.findChild<QWidget *>(QStringLiteral("triggerOrientationSelect"))), qMakePair(0, 7));
        QWidget *evWrap = nullptr;
        for (auto *cb : pgBar.findChildren<QCheckBox *>()) {
            if (cb->text() == QLatin1String("INSERT")) {
                evWrap = cb->parentWidget();
                break;
            }
        }
        QVERIFY(evWrap != nullptr);
        QCOMPARE(posOf(grid, evWrap), qMakePair(1, 1));
        QCOMPARE(posOf(grid, pgBar.findChild<QWidget *>(QStringLiteral("triggerStateSelect"))), qMakePair(1, 7));
        QCOMPARE(posOf(grid, pgBar.findChild<QWidget *>(QStringLiteral("triggerCommentInput"))), qMakePair(2, 1));
        QCOMPARE(grid->indexOf(pgBar.findChild<QWidget *>(QStringLiteral("triggerScopeSelect"))), -1);
        QCOMPARE(grid->indexOf(pgBar.findChild<QWidget *>(QStringLiteral("triggerPositionSpin"))), -1);
        QCOMPARE(grid->indexOf(pgBar.findChild<QWidget *>(QStringLiteral("triggerSecuritySelect"))), -1);

        TriggerHeaderBar myBar;
        ConnectionProfile my;
        my.driver = DatabaseKind::MySQL;
        SourceDefinition myDef;
        myDef.node.kind = QStringLiteral("trigger");
        myDef.node.schema = QStringLiteral("app");
        myDef.node.object = QStringLiteral("trg_my");
        myDef.node.key = QStringLiteral("orders");
        myDef.sql = QStringLiteral("CREATE TRIGGER trg_my BEFORE INSERT ON orders FOR EACH ROW SET NEW.id = 1;");
        myBar.setContext(my, myDef, true);
        auto *myGrid = myBar.findChild<QWidget *>(QStringLiteral("triggerHeaderForm"))->findChild<QGridLayout *>();
        QVERIFY(myGrid != nullptr);
        QCOMPARE(posOf(myGrid, myBar.findChild<QWidget *>(QStringLiteral("triggerTableInput"))), qMakePair(0, 1));
        QCOMPARE(posOf(myGrid, myBar.findChild<QWidget *>(QStringLiteral("triggerTimingSelect"))), qMakePair(0, 4));
        QCOMPARE(myGrid->columnStretch(7), 0);
    }

    void triggerEditorResolvesRoutineHoverAndNavigation() {
        auto snap = std::make_shared<MetadataSnapshot>();
        snap->profileId = QStringLiteral("og-1");
        snap->driver = DatabaseKind::OpenGauss;
        snap->database = QStringLiteral("test");
        snap->schema = QStringLiteral("public");
        snap->searchPath = QStringList{QStringLiteral("public")};
        snap->verified = true;
        snap->refreshedMs = 1;

        MetadataObject tbl;
        tbl.database = QStringLiteral("test");
        tbl.schema = QStringLiteral("public");
        tbl.name = QStringLiteral("customers");
        tbl.kind = QStringLiteral("table");
        tbl.key = QStringLiteral("table:public:customers");
        snap->objects.append(tbl);

        MetadataObject trigFn;
        trigFn.database = QStringLiteral("test");
        trigFn.schema = QStringLiteral("public");
        trigFn.name = QStringLiteral("audit_customers_trigger");
        trigFn.kind = QStringLiteral("function");
        trigFn.type = QStringLiteral("trigger");
        trigFn.minArgs = 0;
        trigFn.maxArgs = 0;
        trigFn.key = QStringLiteral("fn:public:16384");
        snap->objects.append(trigFn);

        MetadataObject sysFn;
        sysFn.database = QStringLiteral("test");
        sysFn.schema = QStringLiteral("pg_catalog");
        sysFn.name = QStringLiteral("now");
        sysFn.kind = QStringLiteral("function");
        sysFn.type = QStringLiteral("timestamp with time zone");
        snap->objects.append(sysFn);

        // Unqualified lookup finds user trigger function and skips pg_catalog built-in.
        const auto hit = quesail::ui::findCachedRoutineOrSourceObject(
            snap, {}, QStringLiteral("public"), {}, QStringLiteral("audit_customers_trigger"), false);
        QVERIFY(hit.has_value());
        QCOMPARE(hit->schema, QStringLiteral("public"));
        QCOMPARE(hit->name, QStringLiteral("audit_customers_trigger"));
        QCOMPARE(hit->kind, QStringLiteral("function"));

        const auto sysSkip = quesail::ui::findCachedRoutineOrSourceObject(
            snap, {}, QStringLiteral("public"), {}, QStringLiteral("now"), false);
        QVERIFY(!sysSkip.has_value());

        const auto qualHit = quesail::ui::findCachedRoutineOrSourceObject(
            snap, {}, QStringLiteral("public"), QStringLiteral("public"),
            QStringLiteral("audit_customers_trigger"), false);
        QVERIFY(qualHit.has_value());
        QCOMPARE(qualHit->name, QStringLiteral("audit_customers_trigger"));

        const auto preview = quesail::ui::buildMetadataObjectHoverPreview(*hit);
        QCOMPARE(preview.title, QStringLiteral("public.audit_customers_trigger (函数)"));
        QVERIFY(preview.body.contains(QStringLiteral("返回类型: trigger")));
        QCOMPARE(preview.footer, QStringLiteral("Ctrl/Cmd+点击 打开定义"));

        // SqlEditor resolves both table and trigger function inside CREATE TRIGGER DDL.
        SqlEditor editor;
        ConnectionProfile og;
        og.id = QStringLiteral("og-1");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("test");
        editor.setDatabaseContext(og, QStringLiteral("test"), QStringLiteral("public"));
        editor.setMetadataSnapshot(snap);
        const QString ddl = QStringLiteral(
            "CREATE TRIGGER trg_audit_customers\n"
            "    AFTER INSERT OR DELETE OR UPDATE ON customers\n"
            "    FOR EACH ROW\n"
            "    EXECUTE PROCEDURE audit_customers_trigger()");
        editor.setPlainText(ddl);

        QString s, o, k;
        const int fnPos = ddl.indexOf(QStringLiteral("audit_customers_trigger")) + 5;
        QVERIFY(editor.resolveNavigationTarget(fnPos, s, o, &k));
        QCOMPARE(s, QStringLiteral("public"));
        QCOMPARE(o, QStringLiteral("audit_customers_trigger"));
        QCOMPARE(k, QStringLiteral("function"));

        const int tblPos = ddl.indexOf(QStringLiteral("ON customers")) + 6;
        QVERIFY(editor.resolveNavigationTarget(tblPos, s, o, &k));
        QCOMPARE(s, QStringLiteral("public"));
        QCOMPARE(o, QStringLiteral("customers"));
        QCOMPARE(k, QStringLiteral("table"));
    }

    void sqlEditorContextMenuAndCtrlClickForRoutines() {
        auto snap = std::make_shared<MetadataSnapshot>();
        snap->profileId = QStringLiteral("og-1");
        snap->driver = DatabaseKind::OpenGauss;
        snap->database = QStringLiteral("test");
        snap->schema = QStringLiteral("public");
        snap->searchPath = QStringList{QStringLiteral("public")};
        snap->verified = true;
        snap->refreshedMs = 1;

        MetadataObject tbl;
        tbl.database = QStringLiteral("test");
        tbl.schema = QStringLiteral("public");
        tbl.name = QStringLiteral("customers");
        tbl.kind = QStringLiteral("table");
        tbl.key = QStringLiteral("table:public:customers");
        snap->objects.append(tbl);

        MetadataObject trigFn;
        trigFn.database = QStringLiteral("test");
        trigFn.schema = QStringLiteral("public");
        trigFn.name = QStringLiteral("audit_customers_trigger");
        trigFn.kind = QStringLiteral("function");
        trigFn.type = QStringLiteral("trigger");
        trigFn.minArgs = 0;
        trigFn.maxArgs = 0;
        trigFn.key = QStringLiteral("fn:public:16384");
        snap->objects.append(trigFn);

        SqlEditor editor;
        ConnectionProfile og;
        og.id = QStringLiteral("og-1");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("test");
        editor.setDatabaseContext(og, QStringLiteral("test"), QStringLiteral("public"));
        editor.setMetadataSnapshot(snap);
        const QString ddl = QStringLiteral(
            "CREATE TRIGGER trg_audit_customers\n"
            "    AFTER INSERT ON customers\n"
            "    FOR EACH ROW\n"
            "    EXECUTE PROCEDURE audit_customers_trigger()");
        editor.setPlainText(ddl);
        editor.resize(640, 240);
        editor.show();
        QApplication::processEvents();

        struct NavEvent { QString schema, object, kind; bool openDesign; };
        QVector<NavEvent> events;
        connect(&editor, &SqlEditor::objectNavigationRequested, this,
                [&](const QString &s, const QString &o, bool openDesign, const QString &k) {
                    events.append(NavEvent{s, o, k, openDesign});
                });

        auto centerAt = [&](int pos) {
            QTextCursor c = editor.textCursor();
            c.setPosition(pos);
            return editor.cursorRect(c).center();
        };

        const int fnPos = ddl.indexOf(QStringLiteral("audit_customers_trigger")) + 5;
        QTest::mousePress(editor.viewport(), Qt::LeftButton, Qt::ControlModifier, centerAt(fnPos));
        QCOMPARE(int(events.size()), 1);
        QCOMPARE(events.last().schema, QStringLiteral("public"));
        QCOMPARE(events.last().object, QStringLiteral("audit_customers_trigger"));
        QCOMPARE(events.last().kind, QStringLiteral("function"));
        QCOMPARE(events.last().openDesign, true);

        const int tblPos = ddl.indexOf(QStringLiteral("ON customers")) + 6;
        QTest::mousePress(editor.viewport(), Qt::LeftButton, Qt::ControlModifier, centerAt(tblPos));
        QCOMPARE(int(events.size()), 2);
        QCOMPARE(events.last().object, QStringLiteral("customers"));
        QCOMPARE(events.last().kind, QStringLiteral("table"));
        QCOMPARE(events.last().openDesign, false);

        QTest::mousePress(editor.viewport(), Qt::LeftButton, Qt::ControlModifier | Qt::ShiftModifier, centerAt(tblPos));
        QCOMPARE(int(events.size()), 3);
        QCOMPARE(events.last().object, QStringLiteral("customers"));
        QCOMPARE(events.last().kind, QStringLiteral("table"));
        QCOMPARE(events.last().openDesign, true);

        // Context menu on trigger function: only 查看定义 (F12), no 浏览表数据 / 导入数据.
        QTextCursor cur = editor.textCursor();
        cur.setPosition(fnPos);
        editor.setTextCursor(cur);
        bool sawInspect = false, sawBrowse = false, sawImport = false;
        QString inspectText;
        QTimer menuTimer;
        menuTimer.setSingleShot(true);
        connect(&menuTimer, &QTimer::timeout, &editor, [&] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                for (auto *act : menu->actions()) {
                    const QString obj = act->objectName();
                    if (obj == QLatin1String("editorInspectTableStructure")) {
                        sawInspect = true;
                        inspectText = act->text();
                    } else if (obj == QLatin1String("editorBrowseTableData")) {
                        sawBrowse = true;
                    } else if (obj == QLatin1String("editorImportTableData")) {
                        sawImport = true;
                    }
                }
                menu->close();
            }
        });
        menuTimer.start(0);
        QContextMenuEvent ev(QContextMenuEvent::Keyboard, centerAt(fnPos),
                             editor.viewport()->mapToGlobal(centerAt(fnPos)));
        QApplication::sendEvent(&editor, &ev);
        QVERIFY(sawInspect);
        QCOMPARE(inspectText, QStringLiteral("查看定义"));
        QVERIFY(!sawBrowse);
        QVERIFY(!sawImport);
    }

    void triggerHeaderBarFirebirdOracleAndCollapse() {
        auto posOf = [](QGridLayout *grid, QWidget *w) -> QPair<int, int> {
            const int idx = grid ? grid->indexOf(w) : -1;
            if (idx < 0)
                return {-1, -1};
            int r = -1, c = -1, rs = 0, cs = 0;
            grid->getItemPosition(idx, &r, &c, &rs, &cs);
            return {r, c};
        };

        // 1. Firebird 4 table vs database scope switch.
        TriggerHeaderBar fbBar;
        ConnectionProfile fb;
        fb.driver = DatabaseKind::Firebird;
        fb.serverVersion = QStringLiteral("4.0");
        SourceDefinition fbDef;
        fbDef.node.kind = QStringLiteral("trigger");
        fbDef.node.object = QStringLiteral("TRG_FB");
        fbDef.node.key = QStringLiteral("ORDERS");
        fbDef.sql = QStringLiteral("CREATE TRIGGER TRG_FB FOR ORDERS ACTIVE BEFORE INSERT POSITION 1 AS BEGIN END");
        fbBar.setContext(fb, fbDef, true);
        auto *fbForm = fbBar.findChild<QWidget *>(QStringLiteral("triggerHeaderForm"));
        auto *fbGrid = fbForm->findChild<QGridLayout *>();
        QVERIFY(fbGrid != nullptr);
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerScopeSelect"))), qMakePair(0, 1));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerTableInput"))), qMakePair(0, 4));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerTimingSelect"))), qMakePair(0, 7));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerStateSelect"))), qMakePair(1, 7));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerPositionSpin"))), qMakePair(2, 1));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerSecuritySelect"))), qMakePair(2, 4));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerCommentInput"))), qMakePair(3, 1));

        // Switch scope to database (new trigger so scope combo is enabled).
        fbBar.setContext(fb, fbDef, false);
        auto *scopeCombo = fbBar.findChild<QComboBox *>(QStringLiteral("triggerScopeSelect"));
        QVERIFY(scopeCombo != nullptr);
        const int dbIdx = scopeCombo->findData(QStringLiteral("database"));
        QVERIFY(dbIdx >= 0);
        scopeCombo->setCurrentIndex(dbIdx);
        QCOMPARE(fbGrid->indexOf(fbBar.findChild<QWidget *>(QStringLiteral("triggerTableInput"))), -1);
        QCOMPARE(fbGrid->indexOf(fbBar.findChild<QWidget *>(QStringLiteral("triggerTimingSelect"))), -1);
        QCOMPARE(posOf(fbGrid, scopeCombo), qMakePair(0, 1));
        auto *dbEvWrap = fbBar.findChild<QWidget *>(QStringLiteral("triggerDbEventSelect"))->parentWidget();
        QCOMPARE(posOf(fbGrid, dbEvWrap), qMakePair(0, 4));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerStateSelect"))), qMakePair(0, 7));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerPositionSpin"))), qMakePair(1, 1));
        QCOMPARE(posOf(fbGrid, fbBar.findChild<QWidget *>(QStringLiteral("triggerSecuritySelect"))), qMakePair(1, 4));

        // 2. Oracle (no state field) expands tableEventWrap_ across all 3 logical slots (colSpan == 7).
        TriggerHeaderBar oraBar;
        ConnectionProfile ora;
        ora.driver = DatabaseKind::Oracle;
        SourceDefinition oraDef;
        oraDef.node.kind = QStringLiteral("trigger");
        oraDef.node.schema = QStringLiteral("HR");
        oraDef.node.object = QStringLiteral("TRG_EMP");
        oraDef.node.key = QStringLiteral("EMPLOYEES");
        oraDef.sql = QStringLiteral("CREATE TRIGGER HR.TRG_EMP AFTER INSERT ON HR.EMPLOYEES FOR EACH ROW BEGIN NULL; END;");
        oraBar.setContext(ora, oraDef, true);
        auto *oraGrid = oraBar.findChild<QWidget *>(QStringLiteral("triggerHeaderForm"))->findChild<QGridLayout *>();
        QWidget *oraEvWrap = nullptr;
        for (auto *cb : oraBar.findChildren<QCheckBox *>()) {
            if (cb->text() == QLatin1String("INSERT")) {
                oraEvWrap = cb->parentWidget();
                break;
            }
        }
        QVERIFY(oraEvWrap != nullptr);
        int er = -1, ec = -1, ers = 0, ecs = 0;
        oraGrid->getItemPosition(oraGrid->indexOf(oraEvWrap), &er, &ec, &ers, &ecs);
        QCOMPARE(er, 1);
        QCOMPARE(ec, 1);
        QCOMPARE(ecs, 7);

        // 3. Collapse / expand toggle updates indicator arrow and form visibility.
        auto *collapseBtn = oraBar.findChild<QAbstractButton *>(QStringLiteral("triggerHeaderCollapse"));
        auto *oraForm = oraBar.findChild<QWidget *>(QStringLiteral("triggerHeaderForm"));
        QVERIFY(collapseBtn != nullptr && oraForm != nullptr);
        QVERIFY(!oraForm->isHidden());
        QVERIFY(collapseBtn->text().startsWith(QStringLiteral("▾")));
        collapseBtn->click();
        QVERIFY(oraForm->isHidden());
        QVERIFY(collapseBtn->text().startsWith(QStringLiteral("▸")));
        collapseBtn->click();
        QVERIFY(!oraForm->isHidden());
        QVERIFY(collapseBtn->text().startsWith(QStringLiteral("▾")));
    }

    void sourcePaneWiringAndFindSourceEditorRoutineReuse() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow win(dir.path(), nullptr, nullptr, false);

        ConnectionProfile og;
        og.id = QStringLiteral("og-reuse-test");
        og.name = QStringLiteral("OG Reuse");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("test");
        win.profiles_.append(og);

        CatalogNode fnWithOid;
        fnWithOid.kind = QStringLiteral("function");
        fnWithOid.database = QStringLiteral("test");
        fnWithOid.schema = QStringLiteral("public");
        fnWithOid.object = fnWithOid.name = QStringLiteral("audit_customers_trigger");
        fnWithOid.key = QStringLiteral("16455");

        auto *pane = win.createSourcePane(og, fnWithOid, true);
        QVERIFY(pane != nullptr);
        pane->baseline.exists = true;

        CatalogNode fnWithoutOid = fnWithOid;
        fnWithoutOid.key.clear();
        QCOMPARE(win.findSourceEditor(og.id, fnWithoutOid, false), pane);

        CatalogNode otherFn = fnWithoutOid;
        otherFn.object = otherFn.name = QStringLiteral("other_fn");
        QVERIFY(win.findSourceEditor(og.id, otherFn, false) == nullptr);

        CatalogNode tableSameName = fnWithoutOid;
        tableSameName.kind = QStringLiteral("table");
        QVERIFY(win.findSourceEditor(og.id, tableSameName, false) == nullptr);
    }

    void dataGeneratorErrorDialogPlPgSqlButtonAndCallback() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile og;
        og.id = QStringLiteral("og-dg-err");
        og.name = QStringLiteral("OG");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("test");
        QVector<ConnectionProfile> profiles{og};
        QueryService service;
        DataGeneratorPane pane(&profiles, {}, service, dir.path(), {}, {}, {});

        QString capturedProfileId;
        CatalogNode capturedRef, capturedTable;
        pane.setOpenObjectDefinitionHandler(
            [&](const QString &pid, const CatalogNode &refNode, const CatalogNode &tblNode) {
                capturedProfileId = pid;
                capturedRef = refNode;
                capturedTable = tblNode;
            });

        CatalogNode failedTable;
        failedTable.kind = QStringLiteral("table");
        failedTable.database = QStringLiteral("test");
        failedTable.schema = QStringLiteral("public");
        failedTable.object = failedTable.name = QStringLiteral("customers");

        const QString errText = QStringLiteral(
            "表 customers 生成失败：[*.*.0.1:58863/*.*.0.1:25432] ERROR: column \"new_data\" is of type jsonb but expression is of type json\n"
            "  建议：You will need to rewrite or cast the expression.\n"
            "  在位置：referenced column: new_data\n"
            "PL/pgSQL function audit_customers_trigger() line 4 at SQL statement");

        QString refBtnText, tblBtnText;
        QTimer timer;
        connect(&timer, &QTimer::timeout, &pane, [&] {
            if (auto *dlg = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
                auto *refBtn = dlg->findChild<QPushButton *>(QStringLiteral("dgOpenErrorObjectBtn"));
                auto *tblBtn = dlg->findChild<QPushButton *>(QStringLiteral("dgOpenErrorTableBtn"));
                refBtnText = refBtn ? refBtn->text() : QString{};
                tblBtnText = tblBtn ? tblBtn->text() : QString{};
                timer.stop();
                if (refBtn)
                    refBtn->click();
                else
                    dlg->accept();
            }
        });
        timer.start(10);
        pane.showGenerationErrorDialog(
            QStringLiteral("多表数据生成失败"), errText, og.id, failedTable, std::nullopt);
        timer.stop();

        QCOMPARE(refBtnText, QStringLiteral("查看对象定义：audit_customers_trigger"));
        QCOMPARE(tblBtnText, QStringLiteral("打开表设计：customers"));
        QCOMPARE(capturedProfileId, og.id);
        QCOMPARE(capturedRef.kind, QStringLiteral("function"));
        QCOMPARE(capturedRef.schema, QStringLiteral("public"));
        QCOMPARE(capturedRef.object, QStringLiteral("audit_customers_trigger"));
        QVERIFY(capturedRef.key.isEmpty());
        QCOMPARE(capturedTable.object, QStringLiteral("customers"));
    }

    void autoFitTableColumnsFitsHeadersAndContentWithoutResizeToContents() {
        QTableWidget table(2, 3);
        table.setHorizontalHeaderLabels(QStringList{
            QStringLiteral("节点"),
            QStringLiteral("耗时(ms) 较长表头"),
            QStringLiteral("摘要/错误"),
        });
        const QString longNode = QStringLiteral("WalSender to Standby[dn_6002]");
        table.setItem(0, 0, new QTableWidgetItem(longNode));
        table.setItem(0, 1, new QTableWidgetItem(QStringLiteral("15")));
        table.setItem(0, 2, new QTableWidgetItem(QStringLiteral("x").repeated(200)));
        table.setColumnWidth(0, 60);
        table.setColumnWidth(1, 50);

        quesail::ui::autoFitTableColumns(&table, 56, 360);

        QCOMPARE(table.horizontalHeader()->sectionResizeMode(0), QHeaderView::Interactive);
        const int neededNodeW = table.fontMetrics().horizontalAdvance(longNode) + 24;
        QVERIFY2(table.columnWidth(0) >= neededNodeW,
                 qPrintable(QStringLiteral("col0=%1 needed=%2").arg(table.columnWidth(0)).arg(neededNodeW)));
        const int neededHeaderW = QFontMetrics(table.horizontalHeader()->font())
                                      .horizontalAdvance(QStringLiteral("耗时(ms) 较长表头")) + 28;
        QVERIFY2(table.columnWidth(1) >= neededHeaderW,
                 qPrintable(QStringLiteral("col1=%1 needed=%2").arg(table.columnWidth(1)).arg(neededHeaderW)));
        QVERIFY2(table.columnWidth(2) <= 360,
                 qPrintable(QStringLiteral("col2=%1 exceeded max 360").arg(table.columnWidth(2))));
    }

    void sourcePaneIgnoresCatalogRefreshAndDisabledBadgeWorks() {
        // 1. SourcePane::updateWorkspaceActivity ignores non-exclusive catalog refreshes.
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-trg-1");
        pg.name = QStringLiteral("PG");
        pg.driver = DatabaseKind::OpenGauss;
        pg.database = QStringLiteral("test");

        CatalogNode trgNode;
        trgNode.kind = QStringLiteral("trigger");
        trgNode.database = QStringLiteral("test");
        trgNode.schema = QStringLiteral("public");
        trgNode.object = trgNode.name = QStringLiteral("trg_audit");
        trgNode.key = QStringLiteral("customers");

        SourceDefinition def;
        def.node = trgNode;
        def.exists = true;
        def.sql = QStringLiteral("CREATE TRIGGER trg_audit AFTER INSERT ON public.customers FOR EACH ROW EXECUTE PROCEDURE fn();");
        def.creationContext = QJsonObject{{QStringLiteral("table"), QStringLiteral("customers")},
                                          {QStringLiteral("tableSchema"), QStringLiteral("public")},
                                          {QStringLiteral("enabled"), true}};

        SourcePane pane(pg, trgNode, true);
        pane.acceptDefinition(def);
        auto *enableBtn = pane.findChild<QToolButton *>(QStringLiteral("enableTrigger"));
        auto *disableBtn = pane.findChild<QToolButton *>(QStringLiteral("disableTrigger"));
        QVERIFY(enableBtn && disableBtn);
        QVERIFY(enableBtn->isEnabled());
        QVERIFY(disableBtn->isEnabled());

        // Background catalog refresh must NOT disable right-pane controls (no flicker).
        pane.updateWorkspaceActivity({true, false});
        QVERIFY(enableBtn->isEnabled());
        QVERIFY(disableBtn->isEnabled());

        // Exclusive operation MUST disable them.
        pane.updateWorkspaceActivity({true, true});
        QVERIFY(!enableBtn->isEnabled());
        QVERIFY(!disableBtn->isEnabled());
        pane.updateWorkspaceActivity({false, false});
        QVERIFY(enableBtn->isEnabled());

        // 2. catalogObjectDisabled detects all toggleable disabled objects without false positives.
        CatalogNode nTrg;
        nTrg.kind = QStringLiteral("trigger");
        nTrg.name = QStringLiteral("t1");
        nTrg.detail = QStringLiteral("customers · 已禁用");
        QVERIFY(catalogObjectDisabled(nTrg));

        CatalogNode nTrgProp;
        nTrgProp.kind = QStringLiteral("trigger");
        nTrgProp.name = QStringLiteral("t2");
        nTrgProp.tableProperties.insert(QStringLiteral("triggerStatus"), QStringLiteral("DISABLED"));
        QVERIFY(catalogObjectDisabled(nTrgProp));

        CatalogNode nDdlTrg;
        nDdlTrg.kind = QStringLiteral("ddlTrigger");
        nDdlTrg.detail = QStringLiteral("已禁用");
        QVERIFY(catalogObjectDisabled(nDdlTrg));

        CatalogNode nEvtTrg;
        nEvtTrg.kind = QStringLiteral("eventTrigger");
        nEvtTrg.detail = QStringLiteral("ddl_command_end · 已禁用");
        QVERIFY(catalogObjectDisabled(nEvtTrg));

        for (const QString &st : {QStringLiteral("DISABLED"), QStringLiteral("SLAVESIDE_DISABLED"), QStringLiteral("D")}) {
            CatalogNode nEvt;
            nEvt.kind = QStringLiteral("event");
            nEvt.detail = st + QStringLiteral(" · RECURRING");
            QVERIFY2(catalogObjectDisabled(nEvt), qPrintable(st));
        }

        CatalogNode nSub;
        nSub.kind = QStringLiteral("subscription");
        nSub.detail = QStringLiteral("停用");
        QVERIFY(catalogObjectDisabled(nSub));

        for (const QString &k : {QStringLiteral("index"), QStringLiteral("foreignKey"),
                                 QStringLiteral("check"), QStringLiteral("trigger")}) {
            CatalogNode child;
            child.kind = k;
            child.tableProperties.insert(QStringLiteral("objectEnabled"), false);
            QVERIFY2(catalogObjectDisabled(child), qPrintable(k));
        }

        CatalogNode nJob;
        nJob.kind = QStringLiteral("scheduledJob");
        nJob.detail = QStringLiteral("PAUSED");
        QVERIFY(catalogObjectDisabled(nJob));

        CatalogNode nEnabled;
        nEnabled.kind = QStringLiteral("trigger");
        nEnabled.detail = QStringLiteral("customers · 已启用");
        QVERIFY(!catalogObjectDisabled(nEnabled));

        CatalogNode nFolder;
        nFolder.kind = QStringLiteral("triggers");
        nFolder.expandable = true;
        nFolder.detail = QStringLiteral("已禁用");
        QVERIFY(!catalogObjectDisabled(nFolder));

        CatalogNode nTable;
        nTable.kind = QStringLiteral("table");
        nTable.detail = QStringLiteral("disabled");
        QVERIFY(!catalogObjectDisabled(nTable));

        // 3. Disabled badge renders distinctly across all 4 themes; Invalid takes precedence.
        const QIcon base = quesail::ui::objectIcon(QStringLiteral("trigger"));
        const QImage baseImg = base.pixmap(32, 32).toImage();
        for (const QString &tid : {QStringLiteral("light"), QStringLiteral("dark"),
                                   QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            const auto spec = quesail::themeSpecById(tid);
            const QIcon disIcon = quesail::ui::decorateIconWithStatusBadge(
                base, CatalogObjectHealth::Normal, true, spec);
            const QImage disImg = disIcon.pixmap(32, 32).toImage();
            QVERIFY(!disImg.isNull());
            QVERIFY2(disImg != baseImg, qPrintable(tid));

            const QIcon invIcon = quesail::ui::decorateIconWithStatusBadge(
                base, CatalogObjectHealth::Invalid, true, spec);
            const QIcon invOnly = quesail::ui::decorateIconWithHealthBadge(
                base, CatalogObjectHealth::Invalid, spec);
            QCOMPARE(invIcon.pixmap(32, 32).toImage(), invOnly.pixmap(32, 32).toImage());
        }
    }

    void triggerFunctionNodeAndDefinitionSqlAcrossPostgresFamily() {
        SourceDefinition def;
        def.node.kind = QStringLiteral("trigger");
        def.node.database = QStringLiteral("test");
        def.node.schema = QStringLiteral("app");
        def.node.object = def.node.name = QStringLiteral("trg_audit");
        def.node.detail = QStringLiteral("AFTER INSERT");
        def.node.comment = QStringLiteral("audit trigger");
        def.creationContext.insert(QStringLiteral("functionOid"), QStringLiteral("16395"));
        def.creationContext.insert(QStringLiteral("functionSchema"), QStringLiteral("audit"));
        def.creationContext.insert(QStringLiteral("functionName"), QStringLiteral("fn_audit"));

        CatalogNode fallback;
        fallback.database = QStringLiteral("fallback_db");
        fallback.schema = QStringLiteral("public");

        const CatalogNode fnNode = triggerFunctionNode(def, fallback);
        QCOMPARE(fnNode.kind, QStringLiteral("function"));
        QCOMPARE(fnNode.database, QStringLiteral("test"));
        QCOMPARE(fnNode.schema, QStringLiteral("audit"));
        QCOMPARE(fnNode.object, QStringLiteral("fn_audit"));
        QCOMPARE(fnNode.name, QStringLiteral("fn_audit"));
        QCOMPARE(fnNode.key, QStringLiteral("16395"));
        QVERIFY(fnNode.detail.isEmpty());
        QVERIFY(fnNode.comment.isEmpty());

        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                                DatabaseKind::Vastbase, DatabaseKind::GBase8c, DatabaseKind::MogDb}) {
            ConnectionProfile p;
            p.driver = kind;
            const QString sql = definitionSql(p, fnNode);
            QVERIFY2(sql.contains(QStringLiteral("SELECT definition FROM pg_get_functiondef(16395)")),
                     qPrintable(sql));
            QVERIFY2(!sql.contains(QStringLiteral("SELECT pg_get_functiondef(16395::oid)")),
                     qPrintable(sql));
        }
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            const QString sql = definitionSql(p, fnNode);
            QVERIFY2(sql.contains(QStringLiteral("pg_get_functiondef(p.oid) AS definition")),
                     qPrintable(sql));
        }
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Kingbase;
            const QString sql = definitionSql(p, fnNode);
            QVERIFY2(sql.contains(QStringLiteral("sys_get_functiondef")), qPrintable(sql));
        }
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::CockroachDb;
            const QString sql = definitionSql(p, fnNode);
            QVERIFY2(sql.contains(QStringLiteral("crdb_internal.create_function_statements")),
                     qPrintable(sql));
        }

        // Invalid OID or missing functionName throws.
        for (const QString &badOid : {QString{}, QStringLiteral("0"), QStringLiteral("abc"), QStringLiteral("12; DROP")}) {
            SourceDefinition bad = def;
            bad.creationContext.insert(QStringLiteral("functionOid"), badOid);
            bool threw = false;
            try {
                (void)triggerFunctionNode(bad, fallback);
            } catch (const std::runtime_error &) {
                threw = true;
            }
            QVERIFY2(threw, qPrintable(badOid));
        }
        {
            SourceDefinition bad = def;
            bad.creationContext.insert(QStringLiteral("functionName"), QString{});
            bool threw = false;
            try {
                (void)triggerFunctionNode(bad, fallback);
            } catch (const std::runtime_error &) {
                threw = true;
            }
            QVERIFY(threw);
        }
    }

    void parseCompileErrorLocationsAndJumpSourcePane() {
        // 1. Dameng Chinese error message
        const QString dmErr = QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]");
        const auto dmLocs = quesail::ui::parseCompileErrorLocations(dmErr);
        QCOMPARE(dmLocs.size(), 1);
        QCOMPARE(dmLocs.first().line, 23);
        QCOMPARE(dmLocs.first().column, 0);
        QCOMPARE(dmLocs.first().blockIndex, 0);

        // 2. Oracle / YashanDB line:col format
        const QString oraErr = QStringLiteral("12:8 PLS-00103: Encountered the symbol");
        const auto oraLocs = quesail::ui::parseCompileErrorLocations(oraErr);
        QCOMPARE(oraLocs.size(), 1);
        QCOMPARE(oraLocs.first().line, 12);
        QCOMPARE(oraLocs.first().column, 8);

        // 3. PostgreSQL / openGauss LINE format
        const QString pgErr = QStringLiteral("ERROR: relation does not exist\nLINE 7: SELECT * FROM nope;");
        const auto pgLocs = quesail::ui::parseCompileErrorLocations(pgErr);
        QCOMPARE(pgLocs.size(), 1);
        QCOMPARE(pgLocs.first().line, 7);
        QCOMPARE(pgLocs.first().blockIndex, 1);

        // 4. DatabaseErrorDialog line-based jump + stale link reset
        int jumpedLine = -1;
        int jumpedCol = -1;
        quesail::ui::DatabaseErrorDialog dlg(nullptr);
        auto targets = quesail::ui::buildCompileErrorJumpTargets(
            dmErr, [&](int line, int col) { jumpedLine = line; jumpedCol = col; });
        QCOMPARE(targets.size(), 1);
        QCOMPARE(targets.first().lineNumber, 23);
        dlg.setError(QStringLiteral("编译失败"), dmErr, targets);
        auto *details = dlg.findChild<QPlainTextEdit *>(QStringLiteral("databaseErrorDetails"));
        QVERIFY(details);
        QTextCursor firstLineCur(details->document()->begin());
        QVERIFY(firstLineCur.charFormat().fontUnderline());
        auto *locateBtn = dlg.findChild<QPushButton *>(QStringLiteral("databaseErrorLocate"));
        if (!locateBtn) {
            for (auto *btn : dlg.findChildren<QPushButton *>()) {
                if (btn->text() == QStringLiteral("打开并定位")) {
                    locateBtn = btn;
                    break;
                }
            }
        }
        QVERIFY(locateBtn);
        QVERIFY(!locateBtn->isHidden());
        locateBtn->click();
        QCOMPARE(jumpedLine, 23);
        QCOMPARE(jumpedCol, 0);

        // Reusing dialog with non-jump error clears stale underline format
        dlg.setError(QStringLiteral("普通错误"), QStringLiteral("连接已断开"));
        QTextCursor plainCur(details->document()->begin());
        plainCur.movePosition(QTextCursor::EndOfBlock);
        QVERIFY(!plainCur.charFormat().fontUnderline());

        // 5. SourcePane deferred jump on acceptDefinition and immediate jump when loaded
        ConnectionProfile dm;
        dm.id = QStringLiteral("dm-jump-1");
        dm.name = QStringLiteral("DM");
        dm.driver = DatabaseKind::Dameng;
        dm.user = QStringLiteral("DEMO001");
        CatalogNode fn;
        fn.kind = QStringLiteral("function");
        fn.schema = QStringLiteral("DEMO001");
        fn.object = fn.name = QStringLiteral("F_BROKEN");

        SourcePane pane(dm, fn, true);
        QVERIFY(!pane.loaded);
        quesail::ui::scheduleSourcePaneLocationJump(&pane, 23, 3);
        SourceDefinition def;
        def.node = fn;
        def.exists = true;
        QStringList sqlLines;
        for (int i = 1; i <= 30; ++i)
            sqlLines << QStringLiteral("-- line %1").arg(i);
        def.sql = sqlLines.join(QLatin1Char('\n'));
        pane.acceptDefinition(def);
        QTRY_COMPARE_WITH_TIMEOUT(pane.editor->textCursor().blockNumber() + 1, 23, 1000);
        QCOMPARE(pane.editor->textCursor().positionInBlock() + 1, 3);

        quesail::ui::scheduleSourcePaneLocationJump(&pane, 5, 1);
        QCOMPARE(pane.editor->textCursor().blockNumber() + 1, 5);
    }

    void batchCompileMultiSelectClearableAndPreserveScope() {
        // 1. MultiSelectComboBox multi-select, inline clear button, and preserveSelection
        quesail::ui::MultiSelectComboBox combo;
        combo.resize(220, 32);
        combo.setPlaceholderLabel(QStringLiteral("全部 Schema"));
        combo.setOptions(QStringList{QStringLiteral("APP"), QStringLiteral("DEMO001"), QStringLiteral("REPORT")}, false);
        QVERIFY(combo.selectedValues().isEmpty());
        QVERIFY(!combo.clearButtonRect().isValid());

        combo.setSelectedValues(QStringList{QStringLiteral("APP"), QStringLiteral("DEMO001")});
        QCOMPARE(combo.selectedValues(), (QStringList{QStringLiteral("APP"), QStringLiteral("DEMO001")}));
        QVERIFY(combo.clearButtonRect().isValid());

        // preserveSelection retains valid selections
        combo.setOptions(QStringList{QStringLiteral("DEMO001"), QStringLiteral("REPORT"), QStringLiteral("NEW_SCH")}, true);
        QCOMPARE(combo.selectedValues(), (QStringList{QStringLiteral("DEMO001")}));

        // Clicking inline clear button empties selection
        combo.show();
        QCoreApplication::processEvents();
        QTest::mouseClick(&combo, Qt::LeftButton, Qt::NoModifier, combo.clearButtonRect().center());
        QCoreApplication::processEvents();
        QVERIFY(combo.selectedValues().isEmpty());

        // preserveSelection keeps empty selection empty
        combo.setOptions(QStringList{QStringLiteral("APP"), QStringLiteral("DEMO001")}, true);
        QVERIFY(combo.selectedValues().isEmpty());

        // Clicking either the checkbox indicator or the item label toggles exactly once
        combo.showPopup();
        QCoreApplication::processEvents();
        auto *list = combo.findChild<QListWidget *>(QStringLiteral("multiSelectList"));
        QVERIFY(list && list->count() == 2);
        QListWidgetItem *first = list->item(0);
        const QRect vr = list->visualItemRect(first);
        QStyleOptionViewItem opt;
        opt.rect = vr;
        opt.features |= QStyleOptionViewItem::HasCheckIndicator;
        const QRect checkRect = list->style()->subElementRect(QStyle::SE_ItemViewItemCheckIndicator, &opt, list);
        const QPoint checkCenter = checkRect.isValid() ? checkRect.center() : QPoint(vr.left() + 12, vr.center().y());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, checkCenter);
        QCoreApplication::processEvents();
        QCOMPARE(first->checkState(), Qt::Checked);
        QCOMPARE(combo.selectedValues(), QStringList{QStringLiteral("APP")});
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, checkCenter);
        QCoreApplication::processEvents();
        QCOMPARE(first->checkState(), Qt::Unchecked);
        QVERIFY(combo.selectedValues().isEmpty());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, vr.center());
        QCoreApplication::processEvents();
        QCOMPARE(first->checkState(), Qt::Checked);
        QCOMPARE(combo.selectedValues(), QStringList{QStringLiteral("APP")});
        combo.hidePopup();

        // 2. BatchCompilePane clearable Database, multi-select Schema, and error location jump
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-bc-1");
        pg.name = QStringLiteral("PG");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("appdb");
        QVector<ConnectionProfile> profiles{pg};

        int locatedLine = -1;
        int locatedCol = -1;
        CatalogNode locatedNode;
        BatchCompilePane pane(
            &profiles,
            [&](const QString &) -> std::optional<ConnectionProfile> { return pg; },
            {},
            {},
            {},
            {},
            [&](const QString &) {
                QVector<CatalogNode> ns;
                CatalogNode db;
                db.kind = QStringLiteral("database");
                db.name = db.database = QStringLiteral("appdb");
                ns.push_back(db);
                for (const QString &s : {QStringLiteral("public"), QStringLiteral("demo001")}) {
                    CatalogNode sch;
                    sch.kind = QStringLiteral("schema");
                    sch.database = QStringLiteral("appdb");
                    sch.name = sch.schema = s;
                    ns.push_back(sch);
                }
                return ns;
            });
        pane.setOpenObjectAtLocation([&](const QString &, const CatalogNode &n, int line, int col, const QString &) {
            locatedNode = n;
            locatedLine = line;
            locatedCol = col;
        });

        auto *dbSelect = pane.findChild<QComboBox *>(QStringLiteral("batchCompileDatabase"));
        auto *clearDbBtn = pane.findChild<QToolButton *>(QStringLiteral("batchCompileClearDatabase"));
        auto *schemaSelect = pane.findChild<quesail::ui::MultiSelectComboBox *>(QStringLiteral("batchCompileSchema"));
        auto *locateBtn = pane.findChild<QToolButton *>(QStringLiteral("batchCompileLocateError"));
        auto *table = pane.findChild<QTableView *>(QStringLiteral("batchCompileTable"));
        auto *diagText = pane.findChild<QPlainTextEdit *>(QStringLiteral("batchCompileDiagnostics"));
        QVERIFY(dbSelect && clearDbBtn && schemaSelect && locateBtn && table && diagText);
        QCOMPARE(dbSelect->itemData(0).toString(), QString{});

        // Clear database resets to index 0 ("全部数据库")
        dbSelect->setCurrentIndex(dbSelect->findData(QStringLiteral("appdb")));
        QVERIFY(clearDbBtn->isEnabled());
        clearDbBtn->click();
        QCOMPARE(dbSelect->currentIndex(), 0);
        QVERIFY(dbSelect->currentData().toString().isEmpty());

        // Multi-select schema and clear
        schemaSelect->setSelectedValues(QStringList{QStringLiteral("public"), QStringLiteral("demo001")});
        QCOMPARE(schemaSelect->selectedValues().size(), 2);
        schemaSelect->clearSelection();
        QVERIFY(schemaSelect->selectedValues().isEmpty());

        // Load a row, simulate compile error in detail, double-click & locate button
        CatalogNode fn;
        fn.kind = QStringLiteral("function");
        fn.database = QStringLiteral("appdb");
        fn.schema = QStringLiteral("demo001");
        fn.object = fn.name = QStringLiteral("f_broken");
        fn.tableProperties.insert(QStringLiteral("objectStatus"), QStringLiteral("INVALID"));
        pane.setLoadedObjects(pg.id, {{fn, QStringLiteral("INVALID"), QStringLiteral("FUNCTION")}});
        table->setCurrentIndex(table->model()->index(0, 0));
        QCoreApplication::processEvents();
        QVERIFY(locateBtn->isEnabled());
        locateBtn->click();
        QCOMPARE(locatedNode.object, QStringLiteral("f_broken"));
        QCOMPARE(locatedLine, 0);
        QCOMPARE(locatedCol, 0);

        // Two-line Dameng error: both header and immediate continuation line are clickable links.
        locatedLine = -1;
        locatedCol = -1;
        diagText->setPlainText(QStringLiteral(
            "[错误信息]\n第22 行附近出现错误:\n无效的变量名[SYNC_FLAG]\n\n[编译器诊断]\n无"));
        quesail::ui::refreshClickableCompileErrorLinks(diagText);
        pane.resize(800, 600);
        pane.show();
        QCoreApplication::processEvents();
        const QTextBlock hdrBlock = diagText->document()->findBlockByNumber(1);
        const QTextBlock contBlock = diagText->document()->findBlockByNumber(2);
        const QTextBlock sectionBlock = diagText->document()->findBlockByNumber(4);
        QVERIFY(hdrBlock.isValid() && contBlock.isValid() && sectionBlock.isValid());
        QTextCursor c1(hdrBlock);
        c1.movePosition(QTextCursor::EndOfBlock);
        QVERIFY(c1.charFormat().fontUnderline());
        QTextCursor c2(contBlock);
        c2.movePosition(QTextCursor::EndOfBlock);
        QVERIFY(c2.charFormat().fontUnderline());
        QTextCursor c3(sectionBlock);
        c3.movePosition(QTextCursor::EndOfBlock);
        QVERIFY(!c3.charFormat().fontUnderline());

        // Clicking continuation line triggers openObjectAtLocation(line=22, col=0).
        const QRect contRect = diagText->cursorRect(QTextCursor(contBlock));
        QTest::mouseClick(diagText->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(contRect.left() + 8, contRect.center().y()));
        QCoreApplication::processEvents();
        QCOMPARE(locatedLine, 22);
        QCOMPARE(locatedCol, 0);
    }

    void connectionContextMenuFullDatabaseCompile() {
        CatalogNode connNode;
        connNode.kind = QStringLiteral("connection");
        connNode.name = QStringLiteral("srv");
        for (const auto k : {DatabaseKind::Dameng, DatabaseKind::Oracle, DatabaseKind::PostgreSQL,
                             DatabaseKind::OpenGauss, DatabaseKind::SQLServer, DatabaseKind::Db2}) {
            QVERIFY2(quesail::nodeActions(connNode, true, k).contains(NodeAction::BatchCompileInvalid),
                     qPrintable(quesail::databaseKindName(k)));
        }
        for (const auto k : {DatabaseKind::SQLite, DatabaseKind::Redis, DatabaseKind::MongoDb}) {
            QVERIFY2(!quesail::nodeActions(connNode, true, k).contains(NodeAction::BatchCompileInvalid),
                     qPrintable(quesail::databaseKindName(k)));
        }

        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-full-compile");
        pg.name = QStringLiteral("PG Full");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("appdb");
        QVector<ConnectionProfile> profiles{pg};
        BatchCompilePane pane(
            &profiles,
            [&](const QString &) -> std::optional<ConnectionProfile> { return pg; },
            {}, {}, {}, {},
            [&](const QString &) {
                QVector<CatalogNode> ns;
                CatalogNode db;
                db.kind = QStringLiteral("database");
                db.name = db.database = QStringLiteral("appdb");
                ns.push_back(db);
                CatalogNode sch;
                sch.kind = QStringLiteral("schema");
                sch.database = QStringLiteral("appdb");
                sch.name = sch.schema = QStringLiteral("public");
                ns.push_back(sch);
                return ns;
            });

        auto *dbSelect = pane.findChild<QComboBox *>(QStringLiteral("batchCompileDatabase"));
        auto *schemaSelect = pane.findChild<quesail::ui::MultiSelectComboBox *>(QStringLiteral("batchCompileSchema"));
        auto *includeSys = pane.findChild<QCheckBox *>(QStringLiteral("batchCompileIncludeSystem"));
        auto *statusFilter = pane.findChild<QComboBox *>(QStringLiteral("batchCompileStatusFilter"));
        auto *typeFilter = pane.findChild<QComboBox *>(QStringLiteral("batchCompileTypeFilter"));
        QVERIFY(dbSelect && schemaSelect && includeSys && statusFilter && typeFilter);

        includeSys->setChecked(true);
        statusFilter->setCurrentIndex(1);
        typeFilter->setCurrentIndex(1);
        pane.configureScope(pg.id, connNode, false);

        QCOMPARE(dbSelect->currentIndex(), 0);
        QVERIFY(dbSelect->currentData().toString().isEmpty());
        QVERIFY(schemaSelect->selectedValues().isEmpty());
        QVERIFY(!includeSys->isChecked());
        QCOMPARE(statusFilter->currentIndex(), 0);
        QVERIFY(typeFilter->currentData().toString().isEmpty());
    }

    void batchCompileTopologicalOrderChain() {
        auto mk = [](const QString &kind, const QString &schema, const QString &name) {
            CatalogNode n;
            n.kind = kind;
            n.schema = schema;
            n.object = name;
            n.name = name;
            return n;
        };
        QVector<CatalogNode> nodes{
            mk(QStringLiteral("trigger"), QStringLiteral("demo"), QStringLiteral("TRG_D")),
            mk(QStringLiteral("procedure"), QStringLiteral("demo"), QStringLiteral("SP_C")),
            mk(QStringLiteral("function"), QStringLiteral("demo"), QStringLiteral("FN_B")),
            mk(QStringLiteral("view"), QStringLiteral("demo"), QStringLiteral("V_A")),
            mk(QStringLiteral("view"), QStringLiteral("demo"), QStringLiteral("V_Z_BASE")),
            mk(QStringLiteral("view"), QStringLiteral("demo"), QStringLiteral("V_M_MID")),
            mk(QStringLiteral("view"), QStringLiteral("demo"), QStringLiteral("V_B_TOP")),
        };
        auto edge = [](const QString &dSch, const QString &dName, const QString &dKind,
                       const QString &rSch, const QString &rName, const QString &rKind) {
            BatchCompileDependencyEdge e;
            e.dependentSchema = dSch;
            e.dependentName = dName;
            e.dependentKind = dKind;
            e.referencedSchema = rSch;
            e.referencedName = rName;
            e.referencedKind = rKind;
            return e;
        };
        QVector<BatchCompileDependencyEdge> edges{
            // Reverse-alphabetical 4-level view chain: V_B_TOP -> V_M_MID -> V_A -> V_Z_BASE
            edge(QStringLiteral("demo"), QStringLiteral("V_A"), QStringLiteral("view"),
                 QStringLiteral("demo"), QStringLiteral("V_Z_BASE"), QStringLiteral("view")),
            edge(QStringLiteral("demo"), QStringLiteral("V_M_MID"), QStringLiteral("view"),
                 QStringLiteral("demo"), QStringLiteral("V_A"), QStringLiteral("view")),
            edge(QStringLiteral("demo"), QStringLiteral("V_B_TOP"), QStringLiteral("view"),
                 QStringLiteral("demo"), QStringLiteral("V_M_MID"), QStringLiteral("view")),
            // Cross-kind chain: TRG_D -> SP_C -> FN_B -> V_B_TOP
            edge(QStringLiteral("demo"), QStringLiteral("FN_B"), QStringLiteral("function"),
                 QStringLiteral("demo"), QStringLiteral("V_B_TOP"), QStringLiteral("view")),
            edge(QStringLiteral("demo"), QStringLiteral("SP_C"), QStringLiteral("procedure"),
                 QStringLiteral("demo"), QStringLiteral("FN_B"), QStringLiteral("function")),
            edge(QStringLiteral("demo"), QStringLiteral("TRG_D"), QStringLiteral("trigger"),
                 QStringLiteral("demo"), QStringLiteral("SP_C"), QStringLiteral("procedure")),
        };

        const auto plan = planBatchCompileOrder(nodes, edges);
        QVERIFY(plan.cyclePeers.isEmpty());
        QCOMPARE(int(plan.orderedIndices.size()), int(nodes.size()));
        QStringList orderedNames;
        for (int idx : plan.orderedIndices)
            orderedNames.push_back(nodes.at(idx).object);
        const QStringList expected{
            QStringLiteral("V_Z_BASE"),
            QStringLiteral("V_A"),
            QStringLiteral("V_M_MID"),
            QStringLiteral("V_B_TOP"),
            QStringLiteral("FN_B"),
            QStringLiteral("SP_C"),
            QStringLiteral("TRG_D"),
        };
        QCOMPARE(orderedNames, expected);
    }

    void batchCompileCycleDetectionAndDownstream() {
        auto mk = [](const QString &kind, const QString &name) {
            CatalogNode n;
            n.kind = kind;
            n.schema = QStringLiteral("app");
            n.object = name;
            n.name = name;
            return n;
        };
        QVector<CatalogNode> nodes{
            mk(QStringLiteral("function"), QStringLiteral("F_A")),
            mk(QStringLiteral("function"), QStringLiteral("F_B")),
            mk(QStringLiteral("view"), QStringLiteral("V_BASE")),
            mk(QStringLiteral("procedure"), QStringLiteral("P_AFTER")),
        };
        auto edge = [](const QString &dName, const QString &dKind,
                       const QString &rName, const QString &rKind) {
            BatchCompileDependencyEdge e;
            e.dependentSchema = QStringLiteral("app");
            e.dependentName = dName;
            e.dependentKind = dKind;
            e.referencedSchema = QStringLiteral("app");
            e.referencedName = rName;
            e.referencedKind = rKind;
            return e;
        };
        QVector<BatchCompileDependencyEdge> edges{
            edge(QStringLiteral("F_A"), QStringLiteral("function"), QStringLiteral("V_BASE"), QStringLiteral("view")),
            edge(QStringLiteral("F_A"), QStringLiteral("function"), QStringLiteral("F_B"), QStringLiteral("function")),
            edge(QStringLiteral("F_B"), QStringLiteral("function"), QStringLiteral("F_A"), QStringLiteral("function")),
            edge(QStringLiteral("P_AFTER"), QStringLiteral("procedure"), QStringLiteral("F_B"), QStringLiteral("function")),
        };

        const auto plan = planBatchCompileOrder(nodes, edges);
        QCOMPARE(int(plan.orderedIndices.size()), 4);
        const int posBase = plan.orderedIndices.indexOf(2);
        const int posFA = plan.orderedIndices.indexOf(0);
        const int posFB = plan.orderedIndices.indexOf(1);
        const int posAfter = plan.orderedIndices.indexOf(3);
        QVERIFY(posBase < posFA && posBase < posFB);
        QVERIFY(posFA < posAfter && posFB < posAfter);
        QVERIFY(plan.cyclePeers.contains(0));
        QVERIFY(plan.cyclePeers.contains(1));
        QCOMPARE(plan.cyclePeers.value(0), QStringList{QStringLiteral("F_B")});
        QCOMPARE(plan.cyclePeers.value(1), QStringList{QStringLiteral("F_A")});
        QVERIFY(!plan.cyclePeers.contains(2));
        QVERIFY(!plan.cyclePeers.contains(3));
    }

    void batchCompilePackageSpecBreaksMutualBodyCycle() {
        auto mk = [](const QString &kind, const QString &name) {
            CatalogNode n;
            n.kind = kind;
            n.schema = QStringLiteral("APP");
            n.object = name;
            n.name = kind == QLatin1String("packageBody") ? name + QStringLiteral(" (BODY)") : name;
            return n;
        };
        QVector<CatalogNode> nodes{
            mk(QStringLiteral("packageBody"), QStringLiteral("PKG_A")),
            mk(QStringLiteral("packageBody"), QStringLiteral("PKG_B")),
            mk(QStringLiteral("package"), QStringLiteral("PKG_A")),
            mk(QStringLiteral("package"), QStringLiteral("PKG_B")),
        };
        auto edge = [](const QString &dName, const QString &dKind,
                       const QString &rName, const QString &rKind) {
            BatchCompileDependencyEdge e;
            e.dependentSchema = QStringLiteral("APP");
            e.dependentName = dName;
            e.dependentKind = dKind;
            e.referencedSchema = QStringLiteral("APP");
            e.referencedName = rName;
            e.referencedKind = rKind;
            return e;
        };
        QVector<BatchCompileDependencyEdge> edges{
            edge(QStringLiteral("PKG_A"), QStringLiteral("packageBody"), QStringLiteral("PKG_B"), QStringLiteral("package")),
            edge(QStringLiteral("PKG_B"), QStringLiteral("packageBody"), QStringLiteral("PKG_A"), QStringLiteral("package")),
        };

        const auto plan = planBatchCompileOrder(nodes, edges);
        QVERIFY(plan.cyclePeers.isEmpty());
        QCOMPARE(int(plan.orderedIndices.size()), 4);
        const int posBodyA = plan.orderedIndices.indexOf(0);
        const int posBodyB = plan.orderedIndices.indexOf(1);
        const int posSpecA = plan.orderedIndices.indexOf(2);
        const int posSpecB = plan.orderedIndices.indexOf(3);
        QVERIFY(posSpecA < posBodyA && posSpecA < posBodyB);
        QVERIFY(posSpecB < posBodyA && posSpecB < posBodyB);
    }

    void batchCompileFixedPointConvergence() {
        // Reverse-order 3-level chain (2 -> 1 -> 0) converging in exactly 3 passes.
        QVector<bool> compiled(3, false);
        const int passes3 = runBatchCompileFixedPoint(
            3, 6,
            [&](const QVector<int> &indices, int) -> QVector<int> {
                QVector<int> failed;
                for (int idx : indices) {
                    if (idx == 2 || (idx == 1 && compiled[2]) || (idx == 0 && compiled[1]))
                        compiled[idx] = true;
                    else
                        failed.push_back(idx);
                }
                return failed;
            });
        QCOMPARE(passes3, 3);
        QVERIFY(compiled[0] && compiled[1] && compiled[2]);

        // Unresolvable failure stops immediately on zero-progress pass (pass 2).
        int calls = 0;
        const int passesStop = runBatchCompileFixedPoint(
            3, 6,
            [&](const QVector<int> &indices, int pass) -> QVector<int> {
                ++calls;
                QVector<int> failed;
                for (int idx : indices) {
                    if (pass == 0 && idx == 0)
                        continue;
                    failed.push_back(idx);
                }
                return failed;
            });
        QCOMPARE(passesStop, 2);
        QCOMPARE(calls, 2);

        // Cancellation stops immediately.
        auto cancel = cancellation();
        int cancelCalls = 0;
        const int passesCancel = runBatchCompileFixedPoint(
            2, 6,
            [&](const QVector<int> &indices, int) -> QVector<int> {
                ++cancelCalls;
                cancel->store(true);
                return indices;
            },
            cancel);
        QCOMPARE(passesCancel, 1);
        QCOMPARE(cancelCalls, 1);
    }

    void sqlServerCompileUsesRefreshSqlModuleAndSupportsView() {
        ConnectionProfile ss;
        ss.driver = DatabaseKind::SQLServer;
        ss.database = QStringLiteral("sales");
        for (const QString &kind : {QStringLiteral("view"), QStringLiteral("function"),
                                    QStringLiteral("procedure"), QStringLiteral("trigger")}) {
            QVERIFY2(supportsObjectCompile(ss.driver, kind), qPrintable(kind));
            CatalogNode node;
            node.kind = kind;
            node.database = QStringLiteral("sales");
            node.schema = QStringLiteral("dbo");
            node.object = QStringLiteral("obj_") + kind;
            node.name = node.object;
            const QString sql = catalogObjectChangeSql(ss, node, CatalogObjectChange::Compile);
            const QString expected = QStringLiteral("EXEC sys.sp_refreshsqlmodule @name=N'[dbo].[obj_%1]'").arg(kind);
            QCOMPARE(sql, expected);
        }
    }

    void sourcePaneResolveActiveSearchEditorIgnoresHiddenDebugEditor() {
        ConnectionProfile dm;
        dm.id = QStringLiteral("dm-find-test");
        dm.name = QStringLiteral("DM");
        dm.driver = DatabaseKind::Dameng;
        CatalogNode fn;
        fn.kind = QStringLiteral("function");
        fn.schema = QStringLiteral("demo001");
        fn.object = fn.name = QStringLiteral("fn_calc");
        SourcePane pane(dm, fn, true);
        pane.resize(800, 600);
        pane.show();
        QCoreApplication::processEvents();
        QVERIFY(pane.debugger != nullptr);
        QCOMPARE(resolveActiveSearchEditor(&pane), pane.editor);
        pane.editor->showFind();
        QCoreApplication::processEvents();
        auto *findBar = pane.editor->findChild<QWidget *>(QStringLiteral("sqlFindBar"));
        QVERIFY(findBar && findBar->isVisible());

        CatalogNode pkgSpec;
        pkgSpec.kind = QStringLiteral("package");
        pkgSpec.schema = QStringLiteral("demo001");
        pkgSpec.object = pkgSpec.name = QStringLiteral("pkg_demo");
        CatalogNode pkgBody = pkgSpec;
        pkgBody.kind = QStringLiteral("packageBody");
        pkgBody.name = QStringLiteral("pkg_demo (BODY)");
        auto *sp = new SourcePane(dm, pkgSpec, true);
        auto *bd = new SourcePane(dm, pkgBody, true);
        PackageSplitPane split(sp, bd);
        split.resize(1000, 600);
        split.show();
        QCoreApplication::processEvents();
        split.selectEditor(bd);
        QCOMPARE(resolveActiveSearchEditor(&split), bd->editor);
        split.selectEditor(sp);
        QCOMPARE(resolveActiveSearchEditor(&split), sp->editor);
    }

    void damengRoutineDetectsUndeclaredBaseClassType() {
        using namespace quesail::sql::compiler;
        MemoryCatalog catalog;
        catalog.objects.push_back({CatalogObjectKind::Type, "dm", "demo001", "T_VALID_IDS", {}, {}});
        LanguageOptions opts;
        opts.extension = SqlExtension::Dameng;
        NameResolutionContext ctx;
        ctx.database = "dm";
        ctx.schema = "demo001";
        ctx.dialect = Dialect::Oracle;
        const std::string sql =
            "CREATE OR REPLACE PROCEDURE demo001.p_test AS\n"
            "  v_ok T_VALID_IDS;\n"
            "  v_num INTEGER;\n"
            "  v_bad T_EMP_IDS;\n"
            "  v_str VARCHAR2(100);\n"
            "BEGIN\n"
            "  NULL;\n"
            "END;";

        const auto compiled = compileRoutine(Dialect::Oracle, sql, opts, &catalog, ctx);
        bool sawBad = false;
        bool sawValid = false;
        for (const auto &d : compiled.diagnostics) {
            if (d.message.find("T_EMP_IDS") != std::string::npos)
                sawBad = true;
            if (d.message.find("T_VALID_IDS") != std::string::npos ||
                d.message.find("INTEGER") != std::string::npos ||
                d.message.find("VARCHAR2") != std::string::npos)
                sawValid = true;
        }
        QVERIFY2(sawBad, "Expected diagnostic for undeclared Dameng type T_EMP_IDS");
        QVERIFY2(!sawValid, "Built-in and catalog Dameng types must not produce false diagnostics");

        // Offline / no catalog must not emit false positives.
        const auto offline = compileRoutine(Dialect::Oracle, sql, opts, nullptr, ctx);
        for (const auto &d : offline.diagnostics)
            QVERIFY2(d.message.find("T_EMP_IDS") == std::string::npos, d.message.c_str());
    }

    void batchCompileSummaryToggleClickableJumpAndColumnSorting() {
        ConnectionProfile dm;
        dm.id = QStringLiteral("dm-batch-ui");
        dm.name = QStringLiteral("DM");
        dm.driver = DatabaseKind::Dameng;
        QVector<ConnectionProfile> profiles{dm};
        BatchCompilePane pane(
            &profiles,
            [&](const QString &) -> std::optional<ConnectionProfile> { return dm; },
            {}, {}, {}, {}, {});

        QString jumpedObj;
        int jumpedLine = 0;
        int jumpedCol = 0;
        pane.setOpenObjectAtLocation([&](const QString &, const CatalogNode &n, int line, int col, const QString &) {
            jumpedObj = n.object;
            jumpedLine = line;
            jumpedCol = col;
        });

        CatalogNode n1; n1.kind = QStringLiteral("procedure"); n1.schema = QStringLiteral("demo001"); n1.object = n1.name = QStringLiteral("P_ALPHA");
        CatalogNode n2; n2.kind = QStringLiteral("function"); n2.schema = QStringLiteral("demo001"); n2.object = n2.name = QStringLiteral("F_ZETA");
        CatalogNode n3; n3.kind = QStringLiteral("view"); n3.schema = QStringLiteral("demo001"); n3.object = n3.name = QStringLiteral("V_BETA");

        QVector<quesail::ui::BatchCompileSummaryEntry> failedEntries{
            {n1, QStringLiteral("demo001.P_ALPHA"), QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]")},
            {n2, QStringLiteral("demo001.F_ZETA"), QStringLiteral("第11 行附近出现错误:\n无效的变量名[X_FLAG]")},
        };
        const auto doc = quesail::ui::buildBatchCompileSummaryDocument(3, 1, 2, false, failedEntries);
        QVERIFY(doc.text.contains(QStringLiteral("T_EMP_IDS")));
        QVERIFY(doc.text.contains(QStringLiteral("X_FLAG")));
        QVERIFY(!doc.blockTargets.isEmpty());

        auto *diagText = pane.findChild<QPlainTextEdit *>(QStringLiteral("batchCompileDiagnostics"));
        QVERIFY(diagText != nullptr);
        diagText->setPlainText(doc.text);
        QHash<int, QPair<int, int>> blockLocs;
        for (auto it = doc.blockTargets.cbegin(); it != doc.blockTargets.cend(); ++it)
            blockLocs.insert(it.key(), qMakePair(it.value().line, it.value().column));
        quesail::ui::setCustomCompileErrorBlockLinks(diagText, blockLocs, [&](int blockNum, int line, int col) {
            const auto it = doc.blockTargets.constFind(blockNum);
            if (it != doc.blockTargets.cend()) {
                jumpedObj = failedEntries.at(it.value().entryIndex).node.object;
                jumpedLine = line;
                jumpedCol = col;
            }
        });
        pane.resize(900, 600);
        pane.show();
        QCoreApplication::processEvents();
        // Single-line summary per failed object: block 1 is P_ALPHA, block 2 is F_ZETA.
        QCOMPARE(doc.text.split(QLatin1Char('\n')).size(), 3);
        const QTextBlock b1 = diagText->document()->findBlockByNumber(1);
        const QRect r1 = diagText->cursorRect(QTextCursor(b1));
        QTest::mouseClick(diagText->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(r1.left() + 8, r1.center().y()));
        QCoreApplication::processEvents();
        QCOMPARE(jumpedObj, QStringLiteral("P_ALPHA"));
        QCOMPARE(jumpedLine, 23);
        const QTextBlock b2 = diagText->document()->findBlockByNumber(2);
        const QRect r2 = diagText->cursorRect(QTextCursor(b2));
        QTest::mouseClick(diagText->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(r2.left() + 8, r2.center().y()));
        QCoreApplication::processEvents();
        QCOMPARE(jumpedObj, QStringLiteral("F_ZETA"));
        QCOMPARE(jumpedLine, 11);

        // Column sorting verification (name asc/desc + numeric elapsed time).
        pane.setLoadedObjects(dm.id, {
            {n2, QStringLiteral("VALID"), QStringLiteral("FUNCTION")},
            {n1, QStringLiteral("INVALID"), QStringLiteral("PROCEDURE")},
            {n3, QStringLiteral("VALID"), QStringLiteral("VIEW")},
        });
        auto *table = pane.findChild<QTableView *>(QStringLiteral("batchCompileTable"));
        QVERIFY(table && table->isSortingEnabled() && table->model());
        table->sortByColumn(0, Qt::AscendingOrder);
        QCOMPARE(table->model()->index(0, 0).data().toString(), QStringLiteral("F_ZETA"));
        QCOMPARE(table->model()->index(1, 0).data().toString(), QStringLiteral("P_ALPHA"));
        QCOMPARE(table->model()->index(2, 0).data().toString(), QStringLiteral("V_BETA"));
        table->sortByColumn(0, Qt::DescendingOrder);
        QCOMPARE(table->model()->index(0, 0).data().toString(), QStringLiteral("V_BETA"));
        QCOMPARE(table->model()->index(2, 0).data().toString(), QStringLiteral("F_ZETA"));

        // Numeric elapsed-time sorting helper (20 ms < 100 ms; unset always last).
        QVector<quesail::ui::BatchCompileRow> rows(3);
        rows[0].node = n1; rows[0].elapsedMs = 100;
        rows[1].node = n2; rows[1].elapsedMs = -1;
        rows[2].node = n3; rows[2].elapsedMs = 20;
        QVector<int> vis{0, 1, 2};
        quesail::ui::sortBatchCompileVisibleIndices(rows, vis, 3, 5, Qt::AscendingOrder);
        QCOMPARE(vis, (QVector<int>{2, 0, 1}));
        quesail::ui::sortBatchCompileVisibleIndices(rows, vis, 3, 5, Qt::DescendingOrder);
        QCOMPARE(vis, (QVector<int>{0, 2, 1}));
    }

    void dataGeneratorMultiTablePerRowAndNavContext() {
        using namespace quesail;
        QVERIFY(ui::driverHasDatabaseAndSchema(DatabaseKind::PostgreSQL));
        QVERIFY(ui::driverHasDatabaseAndSchema(DatabaseKind::OpenGauss));
        QVERIFY(ui::driverHasDatabaseAndSchema(DatabaseKind::SQLServer));
        QVERIFY(!ui::driverHasDatabaseAndSchema(DatabaseKind::MySQL));
        QVERIFY(ui::driverIsSchemaOnlyScope(DatabaseKind::Dameng));
        QVERIFY(ui::driverIsSchemaOnlyScope(DatabaseKind::Oracle));
        CatalogNode n; n.database = QStringLiteral("appdb"); n.schema = QStringLiteral("public"); n.object = QStringLiteral("orders");
        QVERIFY(ui::formatDataGeneratorTabTitle(false, 0, n, {}, {}).contains(QStringLiteral("public.orders")));
        QVERIFY(ui::formatDataGeneratorTabTitle(true, 3, n, {}, {}).contains(QStringLiteral("3")));
        ConnectionProfile pg; pg.id = QStringLiteral("pg1"); pg.name = QStringLiteral("PG"); pg.driver = DatabaseKind::PostgreSQL;
        QVector<ConnectionProfile> profiles{pg};
        QTreeWidget tree;
        auto *connItem = new QTreeWidgetItem(&tree); connItem->setData(0, Qt::UserRole, pg.id);
        CatalogNode cn; cn.kind = QStringLiteral("connection"); connItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(cn));
        auto *dbItem = new QTreeWidgetItem(connItem);
        CatalogNode dbn; dbn.kind = QStringLiteral("database"); dbn.database = QStringLiteral("appdb"); dbItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(dbn));
        auto *schItem = new QTreeWidgetItem(dbItem);
        CatalogNode schn; schn.kind = QStringLiteral("schema"); schn.database = QStringLiteral("appdb"); schn.schema = QStringLiteral("sales"); schItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(schn));
        auto *tblItem = new QTreeWidgetItem(schItem);
        CatalogNode tbn; tbn.kind = QStringLiteral("table"); tbn.database = QStringLiteral("appdb"); tbn.schema = QStringLiteral("sales"); tbn.object = QStringLiteral("orders"); tblItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(tbn));
        auto *colItem = new QTreeWidgetItem(tblItem);
        CatalogNode coln; coln.kind = QStringLiteral("column"); coln.database = QStringLiteral("appdb"); coln.schema = QStringLiteral("sales"); coln.object = QStringLiteral("id"); colItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(coln));
        const auto ctxFromCol = ui::resolveNavigationGeneratorContext(colItem, profiles);
        QCOMPARE(ctxFromCol.profileId, pg.id);
        QCOMPARE(ctxFromCol.node.database, QStringLiteral("appdb"));
        QCOMPARE(ctxFromCol.node.schema, QStringLiteral("sales"));
        QCOMPARE(ctxFromCol.node.object, QStringLiteral("orders"));
        const auto ctxFromSch = ui::resolveNavigationGeneratorContext(schItem, profiles);
        QCOMPARE(ctxFromSch.node.schema, QStringLiteral("sales"));
        QVERIFY(ctxFromSch.node.object.isEmpty());
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QueryService service;
        DataGeneratorPane pane(&profiles, {}, service, dir.path(), {}, {}, {});
        TableDefinition t1; t1.node.database = QStringLiteral("appdb"); t1.node.schema = QStringLiteral("public"); t1.node.object = QStringLiteral("users");
        TableColumn uName; uName.name = QStringLiteral("username"); uName.type = QStringLiteral("VARCHAR(64)"); t1.columns = {uName};
        TableDefinition t2; t2.node.database = QStringLiteral("appdb"); t2.node.schema = QStringLiteral("public"); t2.node.object = QStringLiteral("items");
        TableColumn iCode; iCode.name = QStringLiteral("sku"); iCode.type = QStringLiteral("VARCHAR(32)"); t2.columns = {iCode};
        pane.relAvailableTables_ = {t1.node, t2.node};
        pane.relCachedTableDefs_.insert(QStringLiteral("public.users"), t1);
        pane.relCachedTableDefs_.insert(QStringLiteral("public.items"), t2);
        pane.syncMultiTableListFromAvailable();
        const int multiIdx = pane.relGenMode_->findData(QStringLiteral("multi")); QVERIFY(multiIdx >= 0);
        pane.relGenMode_->setCurrentIndex(multiIdx);
        pane.relMultiTableList_->selectRow(0); pane.onMultiTableRowSelectionChanged();
        QCOMPARE(pane.editingMultiTableKey_, QStringLiteral("public.users"));
        QVERIFY(pane.fieldsTable_->isEnabled());
        pane.fieldsTable_->item(0, 3)->setText(QStringLiteral("usr_custom_")); pane.saveActiveMultiTableRules();
        pane.relMultiTableList_->selectRow(1); pane.onMultiTableRowSelectionChanged();
        QCOMPARE(pane.editingMultiTableKey_, QStringLiteral("public.items"));
        QCOMPARE(pane.fieldsTable_->item(0, 0)->text(), QStringLiteral("sku"));
        pane.fieldsTable_->item(0, 3)->setText(QStringLiteral("sku_custom_")); pane.saveActiveMultiTableRules();
        pane.relMultiTableList_->selectRow(0); pane.onMultiTableRowSelectionChanged();
        QCOMPARE(pane.fieldsTable_->item(0, 3)->text(), QStringLiteral("usr_custom_"));
        QCOMPARE(pane.relMultiTableList_->item(0, 4)->text(), trText(QStringLiteral("已自定义")));
        QCOMPARE(pane.relMultiTableList_->item(1, 4)->text(), trText(QStringLiteral("已自定义")));
    }
};

QTEST_MAIN(ClusterSupportTest)
#include "cluster_support_test.moc"
