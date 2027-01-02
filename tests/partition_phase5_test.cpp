// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_pane_partition_bar.hpp"
#include "navigation_partition_actions.hpp"
#include "partition_ops_pane.hpp"
#include "quesail/partition_spec.hpp"

#include <QApplication>
#include <QSignalSpy>
#include <QtTest>

using namespace quesail;

namespace {

TablePartitionItem makePart(const QString& name,
                            int ord,
                            PartitionBoundKind bk,
                            const QString& upper = {},
                            const QString& listVals = {},
                            qint64 rows = -1,
                            qint64 bytes = -1) {
    TablePartitionItem item;
    item.name = item.originalName = name;
    item.ordinalPosition = ord;
    item.boundKind = bk;
    item.upperBound = upper;
    item.listValues = listVals;
    item.estimatedRows = rows;
    item.dataBytes = bytes;
    return item;
}

} // namespace

class PartitionPhase5Test final : public QObject {
    Q_OBJECT

private slots:
    void mysqlSmartMergeSplitMaxValueAndBatchOps() {
        const auto mysqlCaps = partitionCapabilitiesFor(DatabaseKind::MySQL);
        QVERIFY(mysqlCaps.supportsMultiPartitionQuery);
        QVERIFY(mysqlCaps.supportsBatchDrop);
        QVERIFY(mysqlCaps.supportsSubpartitionQuery);
        QVERIFY(mysqlCaps.supportedOps.contains(PartitionOpKind::Merge));
        QVERIFY(mysqlCaps.supportedOps.contains(PartitionOpKind::Split));
        QVERIFY(mysqlCaps.supportedOps.contains(PartitionOpKind::Check));
        QVERIFY(mysqlCaps.supportedOps.contains(PartitionOpKind::Repair));
        QVERIFY(mysqlCaps.supportedOps.contains(PartitionOpKind::RemovePartitioning));

        const auto tidbCaps = partitionCapabilitiesFor(DatabaseKind::TiDB);
        QVERIFY(!tidbCaps.supportedOps.contains(PartitionOpKind::Optimize));
        QVERIFY(!tidbCaps.supportedOps.contains(PartitionOpKind::Repair));

        // Smart merge adjacent RANGE partitions
        PartitionOpRequest mergeReq;
        mergeReq.op = PartitionOpKind::Merge;
        mergeReq.schema = QStringLiteral("app");
        mergeReq.tableName = QStringLiteral("orders");
        mergeReq.partitionNames = QStringList{QStringLiteral("p202501"), QStringLiteral("p202502")};
        mergeReq.targetTableName = QStringLiteral("p2025_q1");
        mergeReq.currentPartitions = QVector<TablePartitionItem>{
            makePart(QStringLiteral("p202501"), 1, PartitionBoundKind::LessThan, QStringLiteral("'2025-02-01'")),
            makePart(QStringLiteral("p202502"), 2, PartitionBoundKind::LessThan, QStringLiteral("'2025-03-01'")),
            makePart(QStringLiteral("p_max"), 3, PartitionBoundKind::LessThan, QStringLiteral("MAXVALUE"))
        };
        QString err;
        const auto mergeSql = buildSmartMySqlMergeSql(DatabaseKind::MySQL, mergeReq, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(mergeSql.size()), 1);
        QVERIFY(mergeSql.first().contains(QStringLiteral("REORGANIZE PARTITION `p202501`, `p202502` INTO (PARTITION `p2025_q1` VALUES LESS THAN ('2025-03-01'))")));

        // Smart merge LIST partitions
        PartitionOpRequest listMerge;
        listMerge.schema = QStringLiteral("app");
        listMerge.tableName = QStringLiteral("region_sales");
        listMerge.partitionNames = QStringList{QStringLiteral("p_cn"), QStringLiteral("p_jp")};
        listMerge.targetTableName = QStringLiteral("p_apac");
        listMerge.currentPartitions = QVector<TablePartitionItem>{
            makePart(QStringLiteral("p_cn"), 1, PartitionBoundKind::ListValues, {}, QStringLiteral("'CN'")),
            makePart(QStringLiteral("p_jp"), 2, PartitionBoundKind::ListValues, {}, QStringLiteral("'JP'"))
        };
        const auto listMergeSql = buildSmartMySqlMergeSql(DatabaseKind::MySQL, listMerge, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(listMergeSql.first().contains(QStringLiteral("VALUES IN ('CN', 'JP')")));

        // Smart split MAXVALUE catch-all
        PartitionOpRequest splitReq;
        splitReq.op = PartitionOpKind::Split;
        splitReq.schema = QStringLiteral("app");
        splitReq.tableName = QStringLiteral("orders");
        splitReq.partitionName = QStringLiteral("p_max");
        splitReq.upperBound = QStringLiteral("'2026-08-01'");
        splitReq.targetTableName = QStringLiteral("p202607");
        splitReq.secondPartitionName = QStringLiteral("p_max");
        splitReq.currentPartitions = mergeReq.currentPartitions;
        const auto splitSql = buildSmartMySqlSplitSql(DatabaseKind::MySQL, splitReq, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(splitSql.first().contains(QStringLiteral("REORGANIZE PARTITION `p_max` INTO (PARTITION `p202607` VALUES LESS THAN ('2026-08-01'), PARTITION `p_max` VALUES LESS THAN MAXVALUE)")));

        // Smart add before MAXVALUE
        const auto addMaxSql = buildSmartMySqlAddBeforeMaxValueSql(
            DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("orders"),
            mergeReq.currentPartitions.last(),
            QVector<TablePartitionItem>{
                makePart(QStringLiteral("p202601"), 1, PartitionBoundKind::LessThan, QStringLiteral("'2026-02-01'")),
                makePart(QStringLiteral("p202602"), 2, PartitionBoundKind::LessThan, QStringLiteral("'2026-03-01'"))
            }, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(addMaxSql.first().contains(QStringLiteral("REORGANIZE PARTITION `p_max` INTO (PARTITION `p202601` VALUES LESS THAN ('2026-02-01'), PARTITION `p202602` VALUES LESS THAN ('2026-03-01'), PARTITION `p_max` VALUES LESS THAN MAXVALUE)")));

        // Batch Drop, Check, Repair, RemovePartitioning
        PartitionOpRequest batchDrop;
        batchDrop.op = PartitionOpKind::Drop;
        batchDrop.schema = QStringLiteral("app");
        batchDrop.tableName = QStringLiteral("orders");
        batchDrop.partitionNames = QStringList{QStringLiteral("p1"), QStringLiteral("p2"), QStringLiteral("p3")};
        const auto dropSql = buildBatchPartitionOpSql(DatabaseKind::MySQL, batchDrop, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(dropSql.first(), QStringLiteral("ALTER TABLE `app`.`orders` DROP PARTITION `p1`, `p2`, `p3`;"));

        PartitionOpRequest rmReq;
        rmReq.op = PartitionOpKind::RemovePartitioning;
        rmReq.schema = QStringLiteral("app");
        rmReq.tableName = QStringLiteral("orders");
        QCOMPARE(buildPartitionOpSql(DatabaseKind::MySQL, rmReq).first(),
                 QStringLiteral("ALTER TABLE `app`.`orders` REMOVE PARTITIONING;"));

        rmReq.op = PartitionOpKind::Check;
        rmReq.partitionName = QStringLiteral("p1");
        QCOMPARE(buildPartitionOpSql(DatabaseKind::MySQL, rmReq).first(),
                 QStringLiteral("ALTER TABLE `app`.`orders` CHECK PARTITION `p1`;"));

        rmReq.op = PartitionOpKind::Repair;
        QCOMPARE(buildPartitionOpSql(DatabaseKind::MySQL, rmReq).first(),
                 QStringLiteral("ALTER TABLE `app`.`orders` REPAIR PARTITION `p1`;"));
    }

    void relationalSubpartitionAndPg17AndSqlServerPreview() {
        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("app");
        tbl.schema = QStringLiteral("HR");
        tbl.object = QStringLiteral("EMP");

        // Oracle, Dameng, YashanDB, openGauss subpartition queries
        for (DatabaseKind k : {DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::YashanDb, DatabaseKind::OpenGauss}) {
            const QString sql = buildPartitionDataPreviewSql(k, tbl, QStringLiteral("sp_2025_cn"), {}, {}, {}, 0, 50, true);
            QVERIFY2(sql.contains(QStringLiteral("SUBPARTITION")), qPrintable(sql));
        }

        // MySQL multi-partition query
        tbl.schema.clear();
        const QString multiSql = buildPartitionDataPreviewSql(
            DatabaseKind::MySQL, tbl, QStringLiteral("p1"), {}, {}, {}, 0, 100, false,
            QStringList{QStringLiteral("p1"), QStringLiteral("p2")});
        QVERIFY(multiSql.contains(QStringLiteral("PARTITION (`p1`, `p2`)")));

        // PG 17+ native SPLIT/MERGE vs PG 16 script
        PartitionOpRequest pg17;
        pg17.op = PartitionOpKind::Split;
        pg17.schema = QStringLiteral("public");
        pg17.tableName = QStringLiteral("events");
        pg17.partitionName = QStringLiteral("events_2026");
        pg17.upperBound = QStringLiteral("'2026-07-01'");
        pg17.targetTableName = QStringLiteral("events_2026_h1");
        pg17.secondPartitionName = QStringLiteral("events_2026_h2");
        pg17.serverVersion = QStringLiteral("17.2");
        QString err;
        const auto pg17Sql = buildPgSplitOrMergeSql(DatabaseKind::PostgreSQL, pg17, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(pg17Sql.first().contains(QStringLiteral("SPLIT PARTITION")));

        pg17.serverVersion = QStringLiteral("16.4");
        const auto pg16Sql = buildPgSplitOrMergeSql(DatabaseKind::PostgreSQL, pg17, &err);
        QVERIFY(pg16Sql.join(QLatin1Char('\n')).contains(QStringLiteral("DETACH PARTITION")));

        // SQL Server buildPartitionPreviewTableNode preserves pf/key/number
        CatalogNode ssNode;
        ssNode.kind = QStringLiteral("partition");
        ssNode.database = QStringLiteral("sales");
        ssNode.schema = QStringLiteral("dbo");
        ssNode.name = QStringLiteral("p3");
        ssNode.object = QStringLiteral("orders");
        ssNode.tableProperties.insert(QStringLiteral("parentTable"), QStringLiteral("orders"));
        ssNode.tableProperties.insert(QStringLiteral("partitionName"), QStringLiteral("p3"));
        ssNode.tableProperties.insert(QStringLiteral("sqlServerPartitionFunction"), QStringLiteral("pf_orders"));
        ssNode.tableProperties.insert(QStringLiteral("sqlServerPartitionKey"), QStringLiteral("created_at"));
        ssNode.tableProperties.insert(QStringLiteral("partitionNumber"), 3);
        const CatalogNode preview = quesail::ui::buildPartitionPreviewTableNode(DatabaseKind::SQLServer, ssNode);
        QCOMPARE(preview.tableProperties.value(QStringLiteral("sqlServerPartitionFunction")).toString(), QStringLiteral("pf_orders"));
        QCOMPARE(preview.tableProperties.value(QStringLiteral("sqlServerPartitionKey")).toString(), QStringLiteral("created_at"));
        QCOMPARE(preview.tableProperties.value(QStringLiteral("partitionNumber")).toInt(), 3);
    }

    void olapLakehousePartitionCapabilitiesSqlAndPreview() {
        // ClickHouse
        const auto chCaps = partitionCapabilitiesFor(DatabaseKind::ClickHouse);
        QVERIFY(chCaps.isOlapPartitionEngine);
        QVERIFY(chCaps.usesPartitionIdFilter);
        QVERIFY(chCaps.supportedOps.contains(PartitionOpKind::Freeze));
        QVERIFY(chCaps.supportedOps.contains(PartitionOpKind::ModifyStorage));

        PartitionOpRequest chReq;
        chReq.schema = QStringLiteral("analytics");
        chReq.tableName = QStringLiteral("events");
        chReq.partitionName = QStringLiteral("202601");
        chReq.op = PartitionOpKind::Freeze;
        QVERIFY(buildPartitionOpSql(DatabaseKind::ClickHouse, chReq).first().contains(QStringLiteral("FREEZE PARTITION ID '202601'")));
        chReq.op = PartitionOpKind::Optimize;
        QVERIFY(buildPartitionOpSql(DatabaseKind::ClickHouse, chReq).first().contains(QStringLiteral("OPTIMIZE TABLE")));
        chReq.op = PartitionOpKind::ModifyStorage;
        chReq.storageTarget = QStringLiteral("cold_disk");
        QVERIFY(buildPartitionOpSql(DatabaseKind::ClickHouse, chReq).first().contains(QStringLiteral("MOVE PARTITION ID '202601' TO DISK 'cold_disk'")));

        CatalogNode chTbl;
        chTbl.database = QStringLiteral("analytics");
        chTbl.object = QStringLiteral("events");
        QVERIFY(buildPartitionDataPreviewSql(DatabaseKind::ClickHouse, chTbl, QStringLiteral("202601"))
                    .contains(QStringLiteral("_partition_id = '202601'")));

        // Doris & StarRocks
        const auto dorisCaps = partitionCapabilitiesFor(DatabaseKind::Doris);
        QVERIFY(dorisCaps.supportsMultiPartitionQuery);
        PartitionOpRequest dorisReq;
        dorisReq.schema = QStringLiteral("dw");
        dorisReq.tableName = QStringLiteral("sales");
        dorisReq.partitionName = QStringLiteral("p202601");
        dorisReq.op = PartitionOpKind::ModifyStorage;
        QVERIFY(buildPartitionOpSql(DatabaseKind::Doris, dorisReq).first().contains(QStringLiteral("MODIFY PARTITION")));
        QVERIFY(buildPartitionDataPreviewSql(DatabaseKind::StarRocks, chTbl, QStringLiteral("p1"), {}, {}, {}, 0, 100, false,
                                             QStringList{QStringLiteral("p1"), QStringLiteral("p2")})
                    .contains(QStringLiteral("PARTITION (`p1`, `p2`)")));

        // Hive / Spark / Trino
        QCOMPARE(parseHivePartitionSpecToWhere(DatabaseKind::Hive, QStringLiteral("dt=2026-01-01/region=cn")),
                 QStringLiteral("`dt` = '2026-01-01' AND `region` = 'cn'"));
        PartitionOpRequest hiveReq;
        hiveReq.schema = QStringLiteral("dw");
        hiveReq.tableName = QStringLiteral("logs");
        hiveReq.op = PartitionOpKind::Repair;
        QCOMPARE(buildPartitionOpSql(DatabaseKind::Hive, hiveReq).first(),
                 QStringLiteral("MSCK REPAIR TABLE `dw`.`logs`;"));
    }

    void dataPanePartitionPreviewSqlAndBar() {
        CatalogNode node;
        node.database = QStringLiteral("app");
        node.object = QStringLiteral("orders");
        DataPageRequest req;
        req.partitionNames = QStringList{QStringLiteral("p1"), QStringLiteral("p2")};
        req.partitionName = QStringLiteral("p1");
        const QString sql = quesail::ui::buildPartitionAwarePreviewSql(
            DatabaseKind::MySQL, node, req, QStringLiteral("SELECT * FROM `app`.`orders` LIMIT 100"));
        QVERIFY(sql.contains(QStringLiteral("PARTITION (`p1`, `p2`)")));
        QCOMPARE(quesail::ui::formatPartitionTabTitleSuffix(req), QStringLiteral(" [p1, p2]"));

        DataPageRequest chReq;
        chReq.partitionName = QStringLiteral("202601");
        const QString chSql = quesail::ui::buildPartitionAwarePreviewSql(
            DatabaseKind::ClickHouse, node, chReq, QStringLiteral("SELECT * FROM `app`.`orders` LIMIT 100"));
        QVERIFY(chSql.contains(QStringLiteral("WHERE _partition_id = '202601'")));
    }

    void partitionOpsPaneWorkspaceUiOffscreen() {
        ConnectionProfile p;
        p.id = QStringLiteral("m1");
        p.name = QStringLiteral("LocalMySQL");
        p.driver = DatabaseKind::MySQL;
        p.database = QStringLiteral("shop");
        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("shop");
        tbl.object = tbl.name = QStringLiteral("orders");

        quesail::ui::PartitionOpsPane pane(p, tbl, PartitionOpKind::Add, {}, {});
        TablePartitionSpec spec;
        spec.enabled = true;
        spec.strategy = PartitionStrategy::Range;
        spec.keyExpression = QStringLiteral("created_at");
        spec.partitions = QVector<TablePartitionItem>{
            makePart(QStringLiteral("p202501"), 1, PartitionBoundKind::LessThan, QStringLiteral("'2025-02-01'"), {}, 800, 10240),
            makePart(QStringLiteral("p202502"), 2, PartitionBoundKind::LessThan, QStringLiteral("'2025-03-01'"), {}, 200, 2048),
            makePart(QStringLiteral("p_empty"), 3, PartitionBoundKind::LessThan, QStringLiteral("'2025-04-01'"), {}, 0, 0),
            makePart(QStringLiteral("p_max"), 4, PartitionBoundKind::LessThan, QStringLiteral("MAXVALUE"), {}, 0, 0)
        };
        pane.applyPartitionSpecForTest(spec);
        QCOMPARE(pane.partitionRowCount(), 4);
        QVERIFY(pane.skewSummaryText().contains(QStringLiteral("80.0%")));
        QVERIFY(pane.skewSummaryText().contains(QStringLiteral("2")));

        // Check two partitions -> batch Drop SQL preview
        pane.setPartitionChecked(0, true);
        pane.setPartitionChecked(1, true);
        pane.selectOperation(PartitionOpKind::Drop);
        QVERIFY(pane.currentSqlPreview().contains(QStringLiteral("DROP PARTITION `p202501`, `p202502`")));

        // Emit openPartitionDataRequested & openPartitionQueryRequested
        QSignalSpy dataSpy(&pane, &quesail::ui::PartitionOpsPane::openPartitionDataRequested);
        QSignalSpy querySpy(&pane, &quesail::ui::PartitionOpsPane::openPartitionQueryRequested);
        pane.triggerViewSelectedData();
        pane.triggerNewSelectedQuery();
        QCOMPARE(dataSpy.count(), 1);
        QCOMPARE(querySpy.count(), 1);
    }
};

QTEST_MAIN(PartitionPhase5Test)
#include "partition_phase5_test.moc"
