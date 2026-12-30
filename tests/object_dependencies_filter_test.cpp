// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dependency_graph_view.hpp"
#include "object_dialogs.hpp"
#include "quick_action_icons.hpp"
#include "quesail/object_dependencies.hpp"
#include <QImage>
#include <QLabel>
#include <QTabWidget>
#include <QToolButton>
#include <QtTest>

class ObjectDependenciesFilterTest final : public QObject {
    Q_OBJECT
private slots:
    void filtersSystemSchemasAcrossDrivers() {
        using namespace quesail;
        // openGauss / GaussDB / MogDB / Vastbase
        for (const auto drv : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                               DatabaseKind::MogDb, DatabaseKind::Vastbase}) {
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("dbe_perf")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("DBE_PLDEVELOPER")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("cstore")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("snapshot")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("db4ai")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("gs_package")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("pg_temp_1")));
            QVERIFY(isDependencySystemSchema(drv, QStringLiteral("pg_toast")));
            QVERIFY(!isDependencySystemSchema(drv, QStringLiteral("public")));
            QVERIFY(!isDependencySystemSchema(drv, QStringLiteral("biz_app")));
        }

        // PG derivatives
        QVERIFY(isDependencySystemSchema(DatabaseKind::Kingbase, QStringLiteral("sys_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Kingbase, QStringLiteral("sys_toast")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::HighGo, QStringLiteral("hg_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::PolarDbPostgres, QStringLiteral("polar_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::CockroachDb, QStringLiteral("crdb_internal")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Cloudberry, QStringLiteral("gp_toolkit")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::TimescaleDb, QStringLiteral("_timescaledb_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Hologres, QStringLiteral("hologres_statistic")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Materialize, QStringLiteral("mz_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::RisingWave, QStringLiteral("rw_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::UxDb, QStringLiteral("ux_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::KwDb, QStringLiteral("kwdb_internal")));

        // Oracle 19c/23ai, Dameng, HANA, Db2, Derby, Databend, Vertica, Exasol, Teradata, CQL, MSSQL, MySQL
        QVERIFY(isDependencySystemSchema(DatabaseKind::Oracle, QStringLiteral("GSMADMIN_INTERNAL")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Oracle, QStringLiteral("APEX_240100")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Oracle, QStringLiteral("ORDS_METADATA")));
        QVERIFY(!isDependencySystemSchema(DatabaseKind::Oracle, QStringLiteral("HR")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Dameng, QStringLiteral("SYSDBA")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Dameng, QStringLiteral("CTISYS")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::SapHana, QStringLiteral("_SYS_BIC")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::SapHana, QStringLiteral("SYS")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Db2, QStringLiteral("SYSCAT")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Derby, QStringLiteral("SYSTOOLS")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Databend, QStringLiteral("system")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Vertica, QStringLiteral("v_catalog")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Exasol, QStringLiteral("EXA_STATISTICS")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Teradata, QStringLiteral("DBC")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::Cassandra, QStringLiteral("system_schema")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::SQLServer, QStringLiteral("sys")));
        QVERIFY(isDependencySystemSchema(DatabaseKind::MySQL, QStringLiteral("performance_schema")));
        QVERIFY(!isDependencySystemSchema(DatabaseKind::MySQL, QStringLiteral("orders_db")));
    }

    void filtersSystemObjectsAndGeneratesSqlPredicates() {
        using namespace quesail;
        CatalogDependencyObject fbSys{QStringLiteral("table"), {}, {}, QStringLiteral("RDB$RELATIONS"), {}, {}};
        CatalogDependencyObject fbUser{QStringLiteral("table"), {}, {}, QStringLiteral("CUSTOMERS"), {}, {}};
        QVERIFY(isDependencySystemObject(DatabaseKind::Firebird, fbSys));
        QVERIFY(!isDependencySystemObject(DatabaseKind::Firebird, fbUser));

        CatalogDependencyObject ifxSys{QStringLiteral("table"), {}, QStringLiteral("informix"), QStringLiteral("systables"), {}, {}};
        CatalogDependencyObject ifxUser{QStringLiteral("table"), {}, QStringLiteral("informix"), QStringLiteral("orders"), {}, {}};
        QVERIFY(isDependencySystemObject(DatabaseKind::Informix, ifxSys));
        QVERIFY(!isDependencySystemObject(DatabaseKind::Informix, ifxUser));

        CatalogDependencyObject dmMtab{QStringLiteral("table"), {}, QStringLiteral("APP"), QStringLiteral("MTAB$_TEMP"), {}, {}};
        QVERIFY(isDependencySystemObject(DatabaseKind::Dameng, dmMtab));

        CatalogDependencyObject ogPerf{QStringLiteral("view"), QStringLiteral("postgres"), QStringLiteral("dbe_perf"), QStringLiteral("statio_user_tables"), {}, {}};
        QVERIFY(isDependencySystemObject(DatabaseKind::OpenGauss, ogPerf));

        CatalogDependencyObject mysqlSys{QStringLiteral("table"), QStringLiteral("mysql"), {}, QStringLiteral("user"), {}, {}};
        QVERIFY(isDependencySystemObject(DatabaseKind::MySQL, mysqlSys));

        const QString ogSql = dependencyPostgresSystemSchemaSql(DatabaseKind::OpenGauss, QStringLiteral("n.nspname"));
        QVERIFY(ogSql.contains(QStringLiteral("'cstore'")));
        QVERIFY(ogSql.contains(QStringLiteral("NOT LIKE 'dbe_%'")));
        QVERIFY(ogSql.contains(QStringLiteral("NOT LIKE 'gs_%'")));

        const QString oraSql = dependencyOracleSystemOwnerSql(DatabaseKind::Oracle, QStringLiteral("OWNER"));
        QVERIFY(oraSql.contains(QStringLiteral("'GSMADMIN_INTERNAL'")));
        QVERIFY(oraSql.contains(QStringLiteral("NOT LIKE 'APEX_%'")));
        QVERIFY(oraSql.contains(QStringLiteral("NOT LIKE 'ORDS_%'")));

        const QString dmSql = dependencyOracleSystemOwnerSql(DatabaseKind::Dameng, QStringLiteral("OWNER"));
        QVERIFY(dmSql.contains(QStringLiteral("'SYSDBA'")));
        QVERIFY(dmSql.contains(QStringLiteral("'CTISYS'")));
    }

    void fullGraphOnlyShowsFocusConnectedComponent() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OpenGauss;
        profile.database = QStringLiteral("opengauss");

        // Isolated table receives unrelated edges from full database query.
        CatalogNode isolatedNode;
        isolatedNode.kind = QStringLiteral("table");
        isolatedNode.database = QStringLiteral("opengauss");
        isolatedNode.schema = QStringLiteral("public");
        isolatedNode.object = isolatedNode.name = QStringLiteral("standalone_tbl");

        ui::ObjectDetailsDialog isolatedDlg(profile, isolatedNode, nullptr, QStringLiteral("graph"));
        isolatedDlg.requestDependencies = [](bool, const QString &) { return true; };
        isolatedDlg.show();
        CatalogObjectDetails details;
        details.sql = QStringLiteral("CREATE TABLE public.standalone_tbl (id int);");
        isolatedDlg.showDetails(details);

        CatalogDependencyObject otherA{QStringLiteral("view"), QStringLiteral("opengauss"), QStringLiteral("public"), QStringLiteral("v_other_a"), {}, {}};
        CatalogDependencyObject otherB{QStringLiteral("table"), QStringLiteral("opengauss"), QStringLiteral("public"), QStringLiteral("t_other_b"), {}, {}};
        CatalogDependencyResult localEmpty;
        localEmpty.metadata = true;
        isolatedDlg.showDependencies(localEmpty);

        auto *fullBtn = isolatedDlg.findChild<QToolButton *>(QStringLiteral("dependencyGraphFull"));
        auto *graph = isolatedDlg.findChild<ui::DependencyGraphView *>(QStringLiteral("dependencyGraphView"));
        auto *status = isolatedDlg.findChild<QLabel *>(QStringLiteral("dependencyGraphStatus"));
        QVERIFY(fullBtn && graph && status);
        fullBtn->click();

        CatalogDependencyResult fullWithUnrelated;
        fullWithUnrelated.metadata = true;
        fullWithUnrelated.edges = {{otherA, otherB}};
        isolatedDlg.showDependencies(fullWithUnrelated);
        QCOMPARE(graph->nodeCount(), 1);
        QCOMPARE(graph->edgeCount(), 0);
        QVERIFY(status->text().contains(QStringLiteral("未发现与当前对象直接或间接相关的依赖关系")));

        // Connected table includes 2-hop transitive neighbor and excludes unrelated component.
        CatalogNode rootNode;
        rootNode.kind = QStringLiteral("table");
        rootNode.database = QStringLiteral("opengauss");
        rootNode.schema = QStringLiteral("public");
        rootNode.object = rootNode.name = QStringLiteral("base_tbl");

        ui::ObjectDetailsDialog connectedDlg(profile, rootNode, nullptr, QStringLiteral("graph"));
        connectedDlg.requestDependencies = [](bool, const QString &) { return true; };
        connectedDlg.show();
        connectedDlg.showDetails(details);
        connectedDlg.showDependencies(localEmpty);

        auto *connFullBtn = connectedDlg.findChild<QToolButton *>(QStringLiteral("dependencyGraphFull"));
        auto *connGraph = connectedDlg.findChild<ui::DependencyGraphView *>(QStringLiteral("dependencyGraphView"));
        QVERIFY(connFullBtn && connGraph);
        connFullBtn->click();

        CatalogDependencyObject baseObj{QStringLiteral("table"), QStringLiteral("opengauss"), QStringLiteral("public"), QStringLiteral("base_tbl"), {}, {}};
        CatalogDependencyObject view1{QStringLiteral("view"), QStringLiteral("opengauss"), QStringLiteral("public"), QStringLiteral("v1"), {}, {}};
        CatalogDependencyObject view2{QStringLiteral("view"), QStringLiteral("opengauss"), QStringLiteral("public"), QStringLiteral("v2"), {}, {}};
        CatalogDependencyResult mixedFull;
        mixedFull.metadata = true;
        mixedFull.edges = {{view1, baseObj}, {view2, view1}, {otherA, otherB}};
        connectedDlg.showDependencies(mixedFull);
        QCOMPARE(connGraph->nodeCount(), 3);
        QCOMPARE(connGraph->edgeCount(), 2);
    }

    void zoomOutButtonUsesDistinctMinusIcon() {
        using namespace quesail;
        const QIcon minusIcon = ui::quickActionIcon(ui::QuickActionIcon::Minus, false);
        const QIcon removeIcon = ui::quickActionIcon(ui::QuickActionIcon::Remove, false);
        QVERIFY(!minusIcon.isNull());
        QVERIFY(!removeIcon.isNull());
        const QImage minusImg = minusIcon.pixmap(32, 32).toImage();
        const QImage removeImg = removeIcon.pixmap(32, 32).toImage();
        QVERIFY(minusImg != removeImg);

        ConnectionProfile profile;
        profile.driver = DatabaseKind::OpenGauss;
        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.object = node.name = QStringLiteral("t");
        ui::ObjectDetailsDialog dlg(profile, node, nullptr, QStringLiteral("graph"));
        auto *zoomOut = dlg.findChild<QToolButton *>(QStringLiteral("dependencyGraphZoomOut"));
        QVERIFY(zoomOut);
        QVERIFY(!zoomOut->icon().isNull());
    }
};

QTEST_MAIN(ObjectDependenciesFilterTest)
#include "object_dependencies_filter_test.moc"
