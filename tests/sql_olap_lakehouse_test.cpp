// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "olap_deep_ops_widgets.hpp"
#include "quesail/sql_olap_lakehouse_ops.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTreeWidget>
#include <QtTest/QtTest>

using namespace quesail;

class SqlOlapLakehouseTest final : public QObject {
    Q_OBJECT

private:
    static int countNodes(const QVector<DistPlanNode> &nodes) {
        int total = 0;
        for (int i = 0; i < int(nodes.size()); ++i) {
            ++total;
            total += countNodes(nodes.at(i).children);
        }
        return total;
    }

    static LakehouseTableMeta sampleMeta() {
        LakehouseTableMeta meta;
        meta.catalog = QStringLiteral("prod");
        meta.schema = QStringLiteral("analytics");
        meta.table = QStringLiteral("orders");
        meta.format = QStringLiteral("PARQUET");
        meta.location = QStringLiteral("s3://lake/analytics/orders/");
        meta.partitionKeys = QStringList{QStringLiteral("dt")};
        meta.bucketKeys = QStringList{QStringLiteral("user_id")};
        meta.buckets = 16;

        LakehouseColumnMeta c1;
        c1.name = QStringLiteral("order_id");
        c1.dataType = QStringLiteral("BIGINT");
        c1.nullable = false;
        meta.columns.append(c1);

        LakehouseColumnMeta c2;
        c2.name = QStringLiteral("user_id");
        c2.dataType = QStringLiteral("BIGINT");
        meta.columns.append(c2);

        LakehouseColumnMeta c3;
        c3.name = QStringLiteral("amount");
        c3.dataType = QStringLiteral("DECIMAL(18,2)");
        meta.columns.append(c3);

        LakehouseColumnMeta c4;
        c4.name = QStringLiteral("dt");
        c4.dataType = QStringLiteral("DATE");
        meta.columns.append(c4);

        return meta;
    }

private slots:
    void parseTrinoJsonAndTextPlans() {
        const QString trinoJson = QStringLiteral(R"({
            "0": {
                "id": "10",
                "name": "Output",
                "descriptor": {"columnNames": "user_id, cnt"},
                "estimates": [{"outputRowCount": 1200, "outputSizeInBytes": 48000}],
                "children": [{
                    "id": "11",
                    "name": "RemoteSource",
                    "descriptor": {"sourceFragmentIds": "[1]"},
                    "distribution": "GATHER"
                }]
            },
            "1": {
                "id": "20",
                "name": "Aggregate",
                "estimates": [{"outputRowCount": 50000, "outputSizeInBytes": 2048000}],
                "distribution": "HASH",
                "children": [{
                    "id": "21",
                    "name": "TableScan",
                    "descriptor": {"table": "hive.analytics.orders"},
                    "estimates": [{"outputRowCount": 1000000, "outputSizeInBytes": 104857600}]
                }]
            }
        })");

        const QVector<DistPlanNode> jsonRoots =
            parseDistributedExplainPlan(DatabaseKind::Trino, trinoJson);
        QCOMPARE(int(jsonRoots.size()), 1);
        QCOMPARE(jsonRoots.at(0).operatorName, QStringLiteral("Output"));
        QCOMPARE(jsonRoots.at(0).estimatedRows, qint64(1200));
        QCOMPARE(jsonRoots.at(0).estimatedBytes, qint64(48000));
        QCOMPARE(countNodes(jsonRoots), 4);
        const DistPlanNode &linkedFrag = jsonRoots.at(0).children.at(0).children.at(0);
        QCOMPARE(linkedFrag.operatorName, QStringLiteral("Aggregate"));
        QCOMPARE(linkedFrag.distribution, QStringLiteral("HASH"));
        QCOMPARE(linkedFrag.children.at(0).estimatedRows, qint64(1000000));

        const QString trinoText = QStringLiteral(
            "Fragment 0 [SINGLE]\n"
            "  - Output[user_id, cnt] => [user_id:bigint, cnt:bigint]\n"
            "      Estimates: {rows: 100 (10.5kB), cpu: 0, memory: 0B, network: 0B}\n"
            "    - Aggregate[FINAL]\n"
            "        Estimates: {rows: 1,000 (2MB)}\n"
            "      - RemoteSource[sourceFragmentIds = [1]]\n"
            "Fragment 1 [HASH]\n"
            "  - TableScan[hive.analytics.orders]\n"
            "      Estimates: {rows: 500K (1.5GB)}\n");
        const QVector<DistPlanNode> textRoots =
            parseDistributedExplainPlan(DatabaseKind::PrestoSql, trinoText);
        QCOMPARE(int(textRoots.size()), 2);
        QCOMPARE(textRoots.at(0).distribution, QStringLiteral("SINGLE"));
        QCOMPARE(textRoots.at(0).children.at(0).estimatedRows, qint64(100));
        QVERIFY(textRoots.at(0).children.at(0).estimatedBytes > 10000);
        QCOMPARE(textRoots.at(1).distribution, QStringLiteral("HASH"));
        QCOMPARE(textRoots.at(1).children.at(0).estimatedRows, qint64(500000));
    }

    void parseSparkHiveAndCloudDwPlans() {
        const QString sparkPlan = QStringLiteral(
            "== Logical Plan ==\n"
            "Aggregate [user_id], [count(1)]\n"
            "== Physical Plan ==\n"
            "*(2) HashAggregate(keys=[user_id#1], functions=[count(1)])\n"
            "+- Exchange hashpartitioning(user_id#1, 200)\n"
            "   +- *(1) BroadcastHashJoin [user_id#1], [id#2]\n"
            "      +- FileScan parquet analytics.orders[user_id#1]\n");
        const QVector<DistPlanNode> sparkRoots =
            parseDistributedExplainPlan(DatabaseKind::SparkSql, sparkPlan);
        QCOMPARE(int(sparkRoots.size()), 1);
        QCOMPARE(sparkRoots.at(0).operatorName, QStringLiteral("HashAggregate"));
        QVERIFY(countNodes(sparkRoots) >= 3);
        QCOMPARE(sparkRoots.at(0).children.at(0).distribution, QStringLiteral("HASH"));

        const QString hivePlan = QStringLiteral(
            "STAGE PLANS:\n"
            "  Stage: Stage-1\n"
            "    Map Operator Tree:\n"
            "      TableScan\n"
            "        Statistics: Num rows: 12000 Data size: 960000 Basic stats: COMPLETE\n"
            "        Filter Operator\n"
            "          Reduce Output Operator\n"
            "            Statistics: Num rows: 3000 Data size: 240000\n");
        const QVector<DistPlanNode> hiveRoots =
            parseDistributedExplainPlan(DatabaseKind::Hive, hivePlan);
        QCOMPARE(int(hiveRoots.size()), 1);
        QVERIFY(countNodes(hiveRoots) >= 3);
        QCOMPARE(hiveRoots.at(0).children.at(0).estimatedRows, qint64(12000));
        QCOMPARE(hiveRoots.at(0).children.at(0).estimatedBytes, qint64(960000));

        const QString redshiftPlan = QStringLiteral(
            "XN HashAggregate  (cost=10.00..15.00 rows=500 width=32)\n"
            "  ->  XN Hash Join DS_BCAST_INNER  (cost=5.00..9.00 rows=1000 width=64)\n"
            "        ->  XN Seq Scan on orders  (cost=0.00..4.00 rows=10000 width=16)\n");
        const QVector<DistPlanNode> rsRoots =
            parseDistributedExplainPlan(DatabaseKind::Redshift, redshiftPlan);
        QCOMPARE(int(rsRoots.size()), 1);
        QCOMPARE(rsRoots.at(0).estimatedRows, qint64(500));
        QCOMPARE(rsRoots.at(0).estimatedBytes, qint64(16000));
        QCOMPARE(rsRoots.at(0).children.at(0).distribution, QStringLiteral("BROADCAST"));

        const QString snowflakeTabular = QStringLiteral(
            "step | id | parent | operation | objects\n"
            "1 | | GlobalStats | |\n"
            "2 | 1 | Result | | 4096\n"
            "3 | 2 | TableScan | ANALYTICS.ORDERS | 1048576\n");
        const QVector<DistPlanNode> sfRoots =
            parseDistributedExplainPlan(DatabaseKind::Snowflake, snowflakeTabular);
        QVERIFY(!sfRoots.isEmpty());

        const QString bqJson = QStringLiteral(R"({
            "queryPlan": [
                {"id": "0", "name": "S00: Input", "recordsRead": 50000, "shuffleOutputBytes": 1200000, "parallelInputs": 4,
                 "steps": [{"kind": "READ"}, {"kind": "FILTER"}]}
            ]
        })");
        const QVector<DistPlanNode> bqRoots =
            parseDistributedExplainPlan(DatabaseKind::BigQuery, bqJson);
        QCOMPARE(int(bqRoots.size()), 1);
        QCOMPARE(bqRoots.at(0).estimatedRows, qint64(50000));
        QCOMPARE(bqRoots.at(0).distribution, QStringLiteral("SHUFFLE"));

        const QString db2Plan = QStringLiteral(
            "Access Plan:\n"
            "  RETURN\n"
            "    DTQ\n"
            "      TBSCAN (ORDERS)\n");
        const QVector<DistPlanNode> db2Roots =
            parseDistributedExplainPlan(DatabaseKind::Db2, db2Plan);
        QVERIFY(!db2Roots.isEmpty());
        QCOMPARE(db2Roots.at(0).children.at(0).distribution, QStringLiteral("HASH"));

        const QString hanaPlan = QStringLiteral(
            "COLUMN SEARCH (rows=2500 size=4MB)\n"
            "  AGGREGATION (rows=250)\n");
        const QVector<DistPlanNode> hanaRoots =
            parseDistributedExplainPlan(DatabaseKind::SapHana, hanaPlan);
        QCOMPARE(int(hanaRoots.size()), 1);
        QCOMPARE(hanaRoots.at(0).estimatedRows, qint64(2500));
    }

    void decompileAllLakehouseAndCloudDwDialects() {
        LakehouseTableMeta meta = sampleMeta();

        // Trino Iceberg
        meta.format = QStringLiteral("ICEBERG");
        const QString trinoIceberg = decompileLakehouseTableDdl(DatabaseKind::Trino, meta);
        QVERIFY(trinoIceberg.contains(QStringLiteral("\"prod\".\"analytics\".\"orders\"")));
        QVERIFY(trinoIceberg.contains(QStringLiteral("partitioning = ARRAY['dt']")));
        QVERIFY(trinoIceberg.contains(QStringLiteral("location = 's3://lake/analytics/orders/'")));
        QVERIFY(trinoIceberg.contains(QStringLiteral("bucket_count = 16")));

        // Presto Hive
        meta.format = QStringLiteral("PARQUET");
        const QString prestoHive = decompileLakehouseTableDdl(DatabaseKind::PrestoSql, meta);
        QVERIFY(prestoHive.contains(QStringLiteral("partitioned_by = ARRAY['dt']")));
        QVERIFY(prestoHive.contains(QStringLiteral("external_location = 's3://lake/analytics/orders/'")));

        // Hive / SparkSQL / Impala
        const QString hiveDdl = decompileLakehouseTableDdl(DatabaseKind::Hive, meta);
        QVERIFY(hiveDdl.contains(QStringLiteral("STORED AS PARQUET")));
        QVERIFY(hiveDdl.contains(QStringLiteral("PARTITIONED BY (`dt` DATE)")));
        QVERIFY(hiveDdl.contains(QStringLiteral("CLUSTERED BY (`user_id`) INTO 16 BUCKETS")));

        const QString sparkDdl = decompileLakehouseTableDdl(DatabaseKind::SparkSql, meta);
        QVERIFY(sparkDdl.contains(QStringLiteral("STORED AS PARQUET")));
        QVERIFY(sparkDdl.contains(QStringLiteral("PARTITIONED BY (`dt` DATE)")));

        const QString impalaDdl = decompileLakehouseTableDdl(DatabaseKind::Impala, meta);
        QVERIFY(impalaDdl.contains(QStringLiteral("STORED AS PARQUET")));
        QVERIFY(!impalaDdl.contains(QStringLiteral("CLUSTERED BY")));

        // Snowflake
        const QString sfDdl = decompileLakehouseTableDdl(DatabaseKind::Snowflake, meta);
        QVERIFY(sfDdl.contains(QStringLiteral("CLUSTER BY (\"dt\", \"user_id\")")));

        // BigQuery
        const QString bqDdl = decompileLakehouseTableDdl(DatabaseKind::BigQuery, meta);
        QVERIFY(bqDdl.contains(QStringLiteral("PARTITION BY DATE(`dt`)")));
        QVERIFY(bqDdl.contains(QStringLiteral("CLUSTER BY `user_id`")));

        // Redshift
        const QString rsDdl = decompileLakehouseTableDdl(DatabaseKind::Redshift, meta);
        QVERIFY(rsDdl.contains(QStringLiteral("DISTKEY (\"user_id\")")));
        QVERIFY(rsDdl.contains(QStringLiteral("SORTKEY (\"dt\")")));

        // SAP HANA
        const QString hanaDdl = decompileLakehouseTableDdl(DatabaseKind::SapHana, meta);
        QVERIFY(hanaDdl.contains(QStringLiteral("CREATE COLUMN TABLE")));
        QVERIFY(hanaDdl.contains(QStringLiteral("PARTITION BY HASH (\"user_id\") PARTITIONS 16")));

        // DB2
        const QString db2Ddl = decompileLakehouseTableDdl(DatabaseKind::Db2, meta);
        QVERIFY(db2Ddl.contains(QStringLiteral("ORGANIZE BY (\"dt\")")));
        QVERIFY(db2Ddl.contains(QStringLiteral("DISTRIBUTE BY HASH (\"user_id\")")));
    }

    void analyzeSkewMathAndThresholds() {
        QVector<OlapPartitionHealth> raw;
        OlapPartitionHealth p1;
        p1.table = QStringLiteral("events");
        p1.partition = QStringLiteral("202601");
        p1.rows = 1000;
        p1.bytes = 100;
        p1.partsOrTablets = 10;
        p1.compactionScore = 10.0;
        raw.append(p1);

        OlapPartitionHealth p2 = p1;
        p2.partition = QStringLiteral("202602");
        p2.bytes = 100;
        p2.partsOrTablets = 200; // Warn threshold >= 150
        raw.append(p2);

        OlapPartitionHealth p3 = p1;
        p3.partition = QStringLiteral("202603");
        p3.bytes = 100;
        p3.compactionScore = 85.0; // Critical threshold >= 80
        raw.append(p3);

        OlapPartitionHealth p4 = p1;
        p4.partition = QStringLiteral("202604");
        p4.bytes = 1700; // avg = (100+100+100+1700)/4 = 500 -> ratio = 3.4 (Critical >= 3.0)
        raw.append(p4);

        const QVector<OlapPartitionHealth> analyzed = analyzeOlapPartitionSkew(raw);
        QCOMPARE(int(analyzed.size()), 4);
        QVERIFY(qAbs(analyzed.at(0).skewRatio - 0.2) < 0.001);
        QCOMPARE(analyzed.at(0).warningLevel, OlapHealthLevel::Ok);
        QCOMPARE(analyzed.at(1).warningLevel, OlapHealthLevel::Warn);
        QCOMPARE(analyzed.at(2).warningLevel, OlapHealthLevel::Critical);
        QVERIFY(qAbs(analyzed.at(3).skewRatio - 3.4) < 0.001);
        QCOMPARE(analyzed.at(3).warningLevel, OlapHealthLevel::Critical);
        QVERIFY(!analyzed.at(3).recommendation.isEmpty());

        // Fallback to rows when bytes == 0
        QVector<OlapPartitionHealth> rowsOnly;
        OlapPartitionHealth r1;
        r1.rows = 100;
        rowsOnly.append(r1);
        OlapPartitionHealth r2;
        r2.rows = 300; // avg = 200 -> ratio = 1.5 (Ok)
        rowsOnly.append(r2);
        const QVector<OlapPartitionHealth> resRows = analyzeOlapPartitionSkew(rowsOnly);
        QVERIFY(qAbs(resRows.at(1).skewRatio - 1.5) < 0.001);
        QCOMPARE(resRows.at(1).warningLevel, OlapHealthLevel::Ok);
    }

    void parseOlapLoadJobsMultiEngine() {
        // Doris SHOW LOAD
        const QVector<QString> dorisCols = QVector<QString>{
            QStringLiteral("JobId"), QStringLiteral("Label"), QStringLiteral("State"),
            QStringLiteral("Progress"), QStringLiteral("ErrorMsg"), QStringLiteral("URL"),
            QStringLiteral("CreateTime"), QStringLiteral("JobDetails")
        };
        const QVector<QVector<QString>> dorisRows = QVector<QVector<QString>>{
            QVector<QString>{QStringLiteral("101"), QStringLiteral("lbl_ok"), QStringLiteral("FINISHED"),
                             QStringLiteral("ETL:100%; LOAD:100%"), QStringLiteral(""), QStringLiteral("N/A"),
                             QStringLiteral("2026-12-01 10:00:00"), QStringLiteral("{\"ScannedRows\": 42000}")},
            QVector<QString>{QStringLiteral("102"), QStringLiteral("lbl_fail"), QStringLiteral("CANCELLED"),
                             QStringLiteral("ETL:100%; LOAD:45%"), QStringLiteral("too many filtered rows"),
                             QStringLiteral("http://be:8040/err?id=102"), QStringLiteral("2026-12-01 10:05:00"), QStringLiteral("{}")}
        };
        const QVector<OlapLoadJobEntry> dorisJobs =
            parseOlapLoadJobs(DatabaseKind::Doris, dorisCols, dorisRows);
        QCOMPARE(int(dorisJobs.size()), 2);
        QCOMPARE(dorisJobs.at(0).loadedRows, qint64(42000));
        QCOMPARE(dorisJobs.at(0).progress, 100.0);
        QCOMPARE(normalizeOlapJobState(dorisJobs.at(1).state), QStringLiteral("FAILED"));
        QVERIFY(qAbs(dorisJobs.at(1).progress - 45.0) < 0.01);
        QVERIFY(dorisJobs.at(1).errorMsg.contains(QStringLiteral("http://be:8040/err?id=102")));

        // ClickHouse system.merges
        const QVector<QString> chMergeCols = QVector<QString>{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("result_part_name"),
            QStringLiteral("merge_type"), QStringLiteral("progress"), QStringLiteral("rows_read")
        };
        const QVector<QVector<QString>> chMergeRows = QVector<QVector<QString>>{
            QVector<QString>{QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("202601_1_10_2"),
                             QStringLiteral("Regular"), QStringLiteral("0.65"), QStringLiteral("150000")}
        };
        const QVector<OlapLoadJobEntry> chMerges =
            parseOlapLoadJobs(DatabaseKind::ClickHouse, chMergeCols, chMergeRows);
        QCOMPARE(int(chMerges.size()), 1);
        QCOMPARE(chMerges.at(0).table, QStringLiteral("analytics.events"));
        QCOMPARE(chMerges.at(0).state, QStringLiteral("RUNNING"));
        QVERIFY(qAbs(chMerges.at(0).progress - 65.0) < 0.01);

        // ClickHouse system.mutations
        const QVector<QString> chMutCols = QVector<QString>{
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("mutation_id"),
            QStringLiteral("command"), QStringLiteral("is_done"), QStringLiteral("parts_to_do"),
            QStringLiteral("latest_fail_reason"), QStringLiteral("create_time")
        };
        const QVector<QVector<QString>> chMutRows = QVector<QVector<QString>>{
            QVector<QString>{QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("mutation_7.txt"),
                             QStringLiteral("DELETE WHERE id = 1"), QStringLiteral("0"), QStringLiteral("3"),
                             QStringLiteral("disk full"), QStringLiteral("2026-12-01 11:00:00")}
        };
        const QVector<OlapLoadJobEntry> chMuts =
            parseOlapLoadJobs(DatabaseKind::ClickHouse, chMutCols, chMutRows);
        QCOMPARE(int(chMuts.size()), 1);
        QCOMPARE(chMuts.at(0).state, QStringLiteral("FAILED"));
        QCOMPARE(chMuts.at(0).errorMsg, QStringLiteral("disk full"));
    }

    void diagnosticSqlBuilders() {
        QVERIFY(buildClickHousePartsHealthSql().contains(QStringLiteral("system.parts")));
        QVERIFY(buildClickHouseMutationsSql().contains(QStringLiteral("system.mutations")));
        QVERIFY(buildDorisPartitionsHealthSql(QStringLiteral("ods")).contains(QStringLiteral("ods")));
        QVERIFY(buildDorisLoadJobsSql(QStringLiteral("ods")).contains(QStringLiteral("SHOW LOAD FROM `ods`")));

        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::Trino, QStringLiteral("s"), QStringLiteral("t"))
                    .contains(QStringLiteral("$partitions")));
        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::Snowflake, QStringLiteral("s"), QStringLiteral("t"))
                    .contains(QStringLiteral("SYSTEM$CLUSTERING_INFORMATION")));
        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::BigQuery, QStringLiteral("ds"), QStringLiteral("t"))
                    .contains(QStringLiteral("INFORMATION_SCHEMA.PARTITIONS")));
        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::Redshift, QStringLiteral("s"), QStringLiteral("t"))
                    .contains(QStringLiteral("SVV_TABLE_INFO")));
        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::SapHana, QStringLiteral("s"), QStringLiteral("t"))
                    .contains(QStringLiteral("M_CS_PARTITIONS")));
        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::Db2, QStringLiteral("s"), QStringLiteral("t"))
                    .contains(QStringLiteral("SYSCAT.DATAPARTITIONS")));
        QVERIFY(buildLakehousePartitionsSql(DatabaseKind::Hive, QStringLiteral("s"), QStringLiteral("t"))
                    .contains(QStringLiteral("SHOW PARTITIONS `s`.`t`;")));
    }

    void widgetsOffscreenSmokeTest() {
        const QString origTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"), QStringLiteral("dark"),
            QStringLiteral("light-yellow"), QStringLiteral("light-green")
        };

        // 1. OlapPartitionSkewWidget
        ui::OlapPartitionSkewWidget skew(DatabaseKind::ClickHouse);
        QVector<OlapPartitionHealth> raw;
        OlapPartitionHealth a;
        a.table = QStringLiteral("events");
        a.partition = QStringLiteral("p1");
        a.rows = 100;
        a.bytes = 1024;
        raw.append(a);
        OlapPartitionHealth b = a;
        b.partition = QStringLiteral("p2");
        b.bytes = 102400;
        raw.append(b);
        skew.setPartitionData(raw);
        QCOMPARE(skew.totalPartitionCount(), 2);
        QCOMPARE(skew.visibleRowCount(), 2);
        // With 1024 and 102400, avg=51712, maxRatio=1.98 (>= 1.8 Warn)
        QCOMPARE(skew.warningPartitionCount(), 1);
        skew.setOnlyAnomalies(true);
        QCOMPARE(skew.visibleRowCount(), 1);

        // 2. OlapLoadJobMonitorWidget
        ui::OlapLoadJobMonitorWidget monitor(DatabaseKind::Doris);
        QVector<OlapLoadJobEntry> jobs;
        OlapLoadJobEntry j1;
        j1.jobId = QStringLiteral("1");
        j1.label = QStringLiteral("job_a");
        j1.state = QStringLiteral("RUNNING");
        j1.progress = 50.0;
        jobs.append(j1);
        OlapLoadJobEntry j2;
        j2.jobId = QStringLiteral("2");
        j2.label = QStringLiteral("job_b");
        j2.state = QStringLiteral("FAILED");
        j2.errorMsg = QStringLiteral("err_detail");
        jobs.append(j2);
        monitor.setJobs(jobs);
        QCOMPARE(monitor.visibleRowCount(), 2);
        monitor.setAutoRefreshEnabled(true, 5);
        QVERIFY(monitor.isAutoRefreshEnabled());
        monitor.setAutoRefreshEnabled(false);

        // 3. DistributedPlanViewerWidget
        ui::DistributedPlanViewerWidget viewer(DatabaseKind::SparkSql);
        viewer.setRawPlan(QStringLiteral(
            "== Physical Plan ==\n"
            "*(2) HashAggregate(keys=[id])\n"
            "+- Exchange hashpartitioning(id, 8)\n"));
        viewer.parseCurrentPlan();
        QVERIFY(viewer.parsedNodeCount() >= 2);

        // 4. LakehouseDdlDecompilerWidget
        ui::LakehouseDdlDecompilerWidget decompiler(DatabaseKind::Snowflake);
        decompiler.setTableMeta(DatabaseKind::BigQuery, sampleMeta());
        QVERIFY(decompiler.generatedDdl().contains(QStringLiteral("PARTITION BY DATE(`dt`)")));

        // 4-theme refresh smoke
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            skew.applyTheme();
            monitor.applyTheme();
            viewer.applyTheme();
            decompiler.applyTheme();
        }
        setCurrentThemeId(origTheme);
    }
};

QTEST_MAIN(SqlOlapLakehouseTest)
#include "sql_olap_lakehouse_test.moc"
