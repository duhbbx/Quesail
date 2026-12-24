// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/risingwave_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "risingwave_tools_dialog.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class RisingWaveDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void catalogQueriesForRisingWaveAndMaterialize() {
        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::Sources).contains(QStringLiteral("rw_catalog.rw_sources")));
        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::MaterializedViews).contains(QStringLiteral("rw_catalog.rw_materialized_views")));
        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::Sinks).contains(QStringLiteral("rw_catalog.rw_sinks")));
        const QString relSql = risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::Relations, false, QStringLiteral("public"));
        QVERIFY(relSql.contains(QStringLiteral("rw_catalog.rw_relations")));
        QVERIFY(relSql.contains(QStringLiteral("s.name = 'public'")));

        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::Sources, true).contains(QStringLiteral("mz_catalog.mz_sources")));
        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::MaterializedViews, true).contains(QStringLiteral("mz_catalog.mz_materialized_views")));
        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::Sinks, true).contains(QStringLiteral("mz_catalog.mz_sinks")));
        QVERIFY(risingWaveDbaBuildCatalogQuery(RisingWaveCatalogKind::Relations, true).contains(QStringLiteral("mz_catalog.mz_sources")));

        QueryResult catRes;
        catRes.columns = QStringList{QStringLiteral("id"), QStringLiteral("schema_name"), QStringLiteral("name"),
                                     QStringLiteral("relation_type"), QStringLiteral("owner"), QStringLiteral("connector"),
                                     QStringLiteral("format"), QStringLiteral("definition")};
        catRes.rows.append(QVector<QVariant>{QStringLiteral("101"), QStringLiteral("public"), QStringLiteral("src_orders"),
                                             QStringLiteral("source"), QStringLiteral("1"), QStringLiteral("kafka"),
                                             QStringLiteral("PLAIN"), QStringLiteral("CREATE SOURCE src_orders ...")});
        const auto items = risingWaveDbaParseCatalogEntries(catRes);
        QCOMPARE(int(items.size()), 1);
        QCOMPARE(items.at(0).id, qint64(101));
        QCOMPARE(items.at(0).name, QStringLiteral("src_orders"));
        QCOMPARE(items.at(0).connector, QStringLiteral("kafka"));
    }

    void lineageDagTopologyAndMermaid() {
        const QString sql = risingWaveDbaBuildLineageQuery(QStringLiteral("public"));
        QVERIFY(sql.contains(QStringLiteral("rw_catalog.rw_depend")));
        QVERIFY(sql.contains(QStringLiteral("us.name = 'public'")));

        QueryResult depRes;
        depRes.columns = QStringList{
            QStringLiteral("upstream_id"), QStringLiteral("upstream_schema"), QStringLiteral("upstream_name"), QStringLiteral("upstream_type"),
            QStringLiteral("downstream_id"), QStringLiteral("downstream_schema"), QStringLiteral("downstream_name"), QStringLiteral("downstream_type")
        };
        depRes.rows.append(QVector<QVariant>{1, QStringLiteral("public"), QStringLiteral("src_orders"), QStringLiteral("source"),
                                             2, QStringLiteral("public"), QStringLiteral("mv_orders_agg"), QStringLiteral("materialized view")});
        depRes.rows.append(QVector<QVariant>{2, QStringLiteral("public"), QStringLiteral("mv_orders_agg"), QStringLiteral("materialized view"),
                                             3, QStringLiteral("public"), QStringLiteral("sink_clickhouse"), QStringLiteral("sink")});
        depRes.rows.append(QVector<QVariant>{2, QStringLiteral("public"), QStringLiteral("mv_orders_agg"), QStringLiteral("materialized view"),
                                             4, QStringLiteral("public"), QStringLiteral("mv_daily_kpi"), QStringLiteral("materialized view")});

        const RisingWaveLineageGraph graph = parseRisingWaveLineage(depRes, QStringLiteral("public.mv_orders_agg"));
        QCOMPARE(int(graph.nodes.size()), 4);
        QCOMPARE(int(graph.edges.size()), 3);
        QVERIFY(!graph.hasCycle);
        QCOMPARE(graph.roots, QStringList{QStringLiteral("public.src_orders")});
        QCOMPARE(graph.leaves, (QStringList{QStringLiteral("public.mv_daily_kpi"), QStringLiteral("public.sink_clickhouse")}));
        QCOMPARE(graph.upstreamOfFocus, QStringList{QStringLiteral("public.src_orders")});
        QCOMPARE(graph.downstreamOfFocus, (QStringList{QStringLiteral("public.mv_daily_kpi"), QStringLiteral("public.sink_clickhouse")}));

        const QString mermaid = buildRisingWaveLineageMermaid(graph, QStringLiteral("mv_orders_agg"));
        QVERIFY(mermaid.startsWith(QStringLiteral("flowchart LR")));
        QVERIFY(mermaid.contains(QStringLiteral("public.src_orders")));
        QVERIFY(mermaid.contains(QStringLiteral("public.mv_orders_agg")));
        QVERIFY(mermaid.contains(QStringLiteral("-->")));
        QVERIFY(mermaid.contains(QStringLiteral("classDef rwFocus")));
    }

    void sourceSinkAndMvWizards() {
        const QStringList srcConns = risingWaveDbaSupportedSourceConnectors();
        for (const QString &conn : QStringList{QStringLiteral("kafka"), QStringLiteral("postgres-cdc"),
                                               QStringLiteral("mysql-cdc"), QStringLiteral("s3"),
                                               QStringLiteral("kinesis"), QStringLiteral("pulsar")}) {
            QVERIFY(srcConns.contains(conn));
            RisingWaveSourceOptions opts;
            opts.schema = QStringLiteral("public");
            opts.name = QStringLiteral("src_test");
            opts.connector = conn;
            opts.format = QStringLiteral("PLAIN");
            opts.encode = QStringLiteral("JSON");
            opts.columnsSpec = QStringLiteral("id INT, event_time TIMESTAMPTZ");
            opts.watermarkColumn = QStringLiteral("event_time");
            opts.watermarkDelay = QStringLiteral("5 seconds");
            const QString sql = risingWaveDbaBuildCreateSourceSql(opts);
            QVERIFY(sql.contains(QStringLiteral("CREATE SOURCE IF NOT EXISTS \"public\".\"src_test\"")));
            QVERIFY(sql.contains(QStringLiteral("connector = '%1'").arg(conn)));
            QVERIFY(sql.contains(QStringLiteral("FORMAT PLAIN ENCODE JSON")));
            QVERIFY(sql.contains(QStringLiteral("WATERMARK FOR \"event_time\" AS \"event_time\" - INTERVAL '5 seconds'")));
        }

        const QStringList sinkConns = risingWaveDbaSupportedSinkConnectors();
        for (const QString &conn : QStringList{QStringLiteral("kafka"), QStringLiteral("jdbc"),
                                               QStringLiteral("iceberg"), QStringLiteral("clickhouse"),
                                               QStringLiteral("elasticsearch"), QStringLiteral("starrocks"),
                                               QStringLiteral("blackhole")}) {
            QVERIFY(sinkConns.contains(conn));
            RisingWaveSinkOptions opts;
            opts.schema = QStringLiteral("public");
            opts.name = QStringLiteral("sink_test");
            opts.fromObject = QStringLiteral("public.mv_orders");
            opts.connector = conn;
            opts.sinkType = QStringLiteral("upsert");
            opts.primaryKey = QStringLiteral("id,tenant_id");
            const QString sql = risingWaveDbaBuildCreateSinkSql(opts);
            QVERIFY(sql.contains(QStringLiteral("CREATE SINK IF NOT EXISTS \"public\".\"sink_test\"")));
            QVERIFY(sql.contains(QStringLiteral("type = 'upsert'")));
            QVERIFY(sql.contains(QStringLiteral("primary_key = 'id,tenant_id'")));
        }

        RisingWaveSinkOptions invalidUpsert;
        invalidUpsert.name = QStringLiteral("bad_sink");
        invalidUpsert.fromObject = QStringLiteral("mv_a");
        invalidUpsert.connector = QStringLiteral("kafka");
        invalidUpsert.sinkType = QStringLiteral("upsert");
        QVERIFY_EXCEPTION_THROWN(risingWaveDbaBuildCreateSinkSql(invalidUpsert), std::runtime_error);

        RisingWaveMvOptions tumble;
        tumble.schema = QStringLiteral("public");
        tumble.name = QStringLiteral("mv_tumble");
        tumble.sourceObject = QStringLiteral("public.src_events");
        tumble.timeColumn = QStringLiteral("event_time");
        tumble.windowKind = RisingWaveWindowKind::Tumble;
        tumble.windowSize = QStringLiteral("1 minute");
        tumble.groupByColumns = QStringLiteral("region");
        tumble.aggregations = QStringLiteral("COUNT(*) AS cnt");
        const QString tumbleSql = risingWaveDbaBuildCreateMvSql(tumble);
        QVERIFY(tumbleSql.contains(QStringLiteral("TUMBLE(\"public\".\"src_events\", \"event_time\", INTERVAL '1 minute')")));
        QVERIFY(tumbleSql.contains(QStringLiteral("GROUP BY window_start, window_end, \"region\"")));

        RisingWaveMvOptions hop = tumble;
        hop.name = QStringLiteral("mv_hop");
        hop.windowKind = RisingWaveWindowKind::Hop;
        hop.slideInterval = QStringLiteral("10 seconds");
        const QString hopSql = risingWaveDbaBuildCreateMvSql(hop);
        QVERIFY(hopSql.contains(QStringLiteral("HOP(\"public\".\"src_events\", \"event_time\", INTERVAL '10 seconds', INTERVAL '1 minute')")));
    }

    void dbaQueriesAndParallelismValidation() {
        QCOMPARE(risingWaveDbaBuildShowJobsSql(), QStringLiteral("SHOW JOBS;"));
        QVERIFY(risingWaveDbaBuildDdlProgressQuery().contains(QStringLiteral("rw_catalog.rw_ddl_progress")));
        QCOMPARE(risingWaveDbaBuildCancelJobsSql(42), QStringLiteral("CANCEL JOBS 42;"));
        QVERIFY_EXCEPTION_THROWN(risingWaveDbaBuildCancelJobsSql(0), std::runtime_error);

        QVERIFY(risingWaveDbaBuildFragmentsQuery(QStringLiteral("orders")).contains(QStringLiteral("rw_catalog.rw_fragments")));
        QVERIFY(risingWaveDbaBuildActorsQuery(12, 50).contains(QStringLiteral("rw_catalog.rw_actors")));
        QCOMPARE(risingWaveDbaBuildSetParallelismSql(QStringLiteral("MATERIALIZED VIEW"), QStringLiteral("public"),
                                                     QStringLiteral("mv_orders"), QStringLiteral("FIXED"), 8),
                 QStringLiteral("ALTER MATERIALIZED VIEW \"public\".\"mv_orders\" SET PARALLELISM = FIXED(8);"));
        QCOMPARE(risingWaveDbaBuildSetParallelismSql(QStringLiteral("SOURCE"), QStringLiteral("public"),
                                                     QStringLiteral("src_a"), QStringLiteral("ADAPTIVE")),
                 QStringLiteral("ALTER SOURCE \"public\".\"src_a\" SET PARALLELISM = ADAPTIVE;"));
        QVERIFY_EXCEPTION_THROWN(risingWaveDbaBuildSetParallelismSql(QStringLiteral("SOURCE"), QStringLiteral("public"),
                                                                     QStringLiteral("src_a"), QStringLiteral("FIXED"), 0),
                                 std::runtime_error);

        QVERIFY(risingWaveDbaBuildWorkerNodesQuery().contains(QStringLiteral("rw_catalog.rw_worker_nodes")));
        QVERIFY(risingWaveDbaBuildInternalTablesQuery().contains(QStringLiteral("rw_catalog.rw_internal_tables")));
        QCOMPARE(risingWaveDbaBuildShowParametersSql(), QStringLiteral("SHOW PARAMETERS;"));
        QCOMPARE(risingWaveDbaBuildAlterSystemSetSql(QStringLiteral("barrier_interval_ms"), QStringLiteral("2000")),
                 QStringLiteral("ALTER SYSTEM SET barrier_interval_ms = 2000;"));
        QCOMPARE(risingWaveDbaBuildFlushSql(), QStringLiteral("FLUSH;"));
        QCOMPARE(risingWaveDbaBuildRecoverSql(), QStringLiteral("RECOVER;"));
        QVERIFY(risingWaveDbaBuildSessionsQuery(true, 50).contains(QStringLiteral("pg_stat_activity")));

        // Materialize queries
        QVERIFY(materializeDbaBuildClustersQuery().contains(QStringLiteral("mz_catalog.mz_clusters")));
        QVERIFY(materializeDbaBuildClusterReplicasQuery().contains(QStringLiteral("mz_catalog.mz_cluster_replicas")));
        QVERIFY(materializeDbaBuildSourceStatusesQuery().contains(QStringLiteral("mz_introspection.mz_source_statuses")));
    }

    void dialogSmokeAndThemeRefresh() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::RisingWave;
        profile.name = QStringLiteral("rw-local");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 4566;
        profile.database = QStringLiteral("dev");
        profile.user = QStringLiteral("root");

        QPointer<ui::RisingWaveToolsDialog> dlg(new ui::RisingWaveToolsDialog(profile, nullptr, 0, QStringLiteral("public.mv_orders")));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("rwDbaPages"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("rwDbaEngineBadge"));
        QVERIFY(pages != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(engineBadge->text(), QStringLiteral("RisingWave"));

        for (int i = 0; i < 4; ++i) {
            dlg->switchToPage(i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        dlg->switchToPage(1);
        dlg->setSourceFormValues(QStringLiteral("public"), QStringLiteral("src_kafka"), QStringLiteral("kafka"),
                                 QStringLiteral("PLAIN"), QStringLiteral("JSON"), QStringLiteral("broker:9092"),
                                 QStringLiteral("clicks"), QStringLiteral("event_time"), QStringLiteral("5 seconds"));
        dlg->previewSourceSql();
        dlg->setSinkFormValues(QStringLiteral("public"), QStringLiteral("sink_ch"), QStringLiteral("public.mv_orders"),
                               QStringLiteral("clickhouse"), QStringLiteral("upsert"), QStringLiteral("id"));
        dlg->previewSinkSql();
        dlg->setMvFormValues(QStringLiteral("public"), QStringLiteral("mv_win"), QStringLiteral("public.src_kafka"),
                             QStringLiteral("event_time"), RisingWaveWindowKind::Hop,
                             QStringLiteral("5 minutes"), QStringLiteral("1 minute"), QStringLiteral("user_id"),
                             QStringLiteral("COUNT(*) AS cnt"));
        dlg->previewMvSql();

        dlg->switchToPage(2);
        dlg->setParallelismFormValues(QStringLiteral("MATERIALIZED VIEW"), QStringLiteral("public"),
                                      QStringLiteral("mv_orders"), QStringLiteral("FIXED"), 12);
        dlg->previewParallelismSql();

        const QString text = dlg->consoleText();
        QVERIFY(text.contains(QStringLiteral("CREATE SOURCE IF NOT EXISTS")));
        QVERIFY(text.contains(QStringLiteral("CREATE SINK IF NOT EXISTS")));
        QVERIFY(text.contains(QStringLiteral("HOP(\"public\".\"src_kafka\"")));
        QVERIFY(text.contains(QStringLiteral("SET PARALLELISM = FIXED(12)")));

        // 4-theme refresh
        const QString originalTheme = currentThemeId();
        for (const QString &theme : QStringList{QStringLiteral("light"), QStringLiteral("dark"),
                                                QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            setCurrentThemeId(theme);
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());

        // Materialize variant
        ConnectionProfile mzProfile = profile;
        mzProfile.driver = DatabaseKind::Materialize;
        mzProfile.port = 6875;
        QPointer<ui::RisingWaveToolsDialog> mzDlg(new ui::RisingWaveToolsDialog(mzProfile));
        auto *mzBadge = mzDlg->findChild<QLabel *>(QStringLiteral("rwDbaEngineBadge"));
        QVERIFY(mzBadge != nullptr);
        QCOMPARE(mzBadge->text(), QStringLiteral("Materialize"));
        mzDlg->previewWorkersSql();
        QVERIFY(mzDlg->consoleText().contains(QStringLiteral("mz_catalog.mz_clusters")));
        mzDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(mzDlg.isNull());
    }
};

QTEST_MAIN(RisingWaveDbaTest)
#include "risingwave_dba_test.moc"
