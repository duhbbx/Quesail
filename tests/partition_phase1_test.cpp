// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "partition_ops_dialog.hpp"
#include "navigation_partition_actions.hpp"
#include "theme_style.hpp"
#include "quesail/database.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QBuffer>
#include <QDate>
#include <QMenu>
#include <QSet>
#include <QTest>

using namespace quesail;
using namespace quesail::ui;

class PartitionPhase1Test final : public QObject {
    Q_OBJECT

private slots:
    void capabilitiesMatrixCoversTier1AndTier2() {
        for (DatabaseKind k : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB,
                               DatabaseKind::OceanBase, DatabaseKind::PolarDbMySql, DatabaseKind::GoldenDb}) {
            const auto caps = partitionCapabilitiesFor(k);
            QVERIFY2(caps.supportsPartitions, qPrintable(databaseKindName(k)));
            QVERIFY(caps.supportsSubpartitions);
            QVERIFY(caps.requiresPartitionKeyInUniqueIndexes);
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Reorganize));
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Coalesce));
        }

        for (DatabaseKind k : {DatabaseKind::PostgreSQL, DatabaseKind::CustomPostgres,
                               DatabaseKind::PolarDbPostgres, DatabaseKind::IvorySql,
                               DatabaseKind::Kingbase, DatabaseKind::HighGo,
                               DatabaseKind::OpenGauss, DatabaseKind::GaussDb, DatabaseKind::Vastbase}) {
            const auto caps = partitionCapabilitiesFor(k);
            QVERIFY2(caps.supportsPartitions, qPrintable(databaseKindName(k)));
            QVERIFY(caps.usesChildTablePartitions);
            QVERIFY(caps.supportsDefaultPartition);
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Attach));
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Detach));
        }
        QVERIFY(partitionCapabilitiesFor(DatabaseKind::PostgreSQL).supportsDetachConcurrently);

        for (DatabaseKind k : {DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle, DatabaseKind::Dameng}) {
            const auto caps = partitionCapabilitiesFor(k);
            QVERIFY(caps.supportsPartitions);
            QVERIFY(caps.supportsInterval);
            QVERIFY(caps.supportsUpdateGlobalIndexes);
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Split));
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Merge));
        }

        const auto mssql = partitionCapabilitiesFor(DatabaseKind::SQLServer);
        QVERIFY(mssql.supportsPartitions);
        QVERIFY(mssql.supportsStandalonePartitionObjects);

        QVERIFY(!partitionCapabilitiesFor(DatabaseKind::SQLite).supportsPartitions);
        QVERIFY(!partitionCapabilitiesFor(DatabaseKind::DuckDb).supportsPartitions);
    }

    void batchTimePartitionGenerationAcrossEngines() {
        TimePartitionBatchSpec spec;
        spec.prefix = QStringLiteral("p_");
        spec.granularity = TimePartitionGranularity::Monthly;
        spec.dateFormat = QStringLiteral("YYYY-MM-DD");
        spec.startDate = QDate(2026, 1, 15);
        spec.count = 3;
        spec.includeCatchAll = true;

        const auto pg = generateTimePartitionItems(DatabaseKind::PostgreSQL, spec);
        QCOMPARE(int(pg.size()), 4);
        QCOMPARE(pg[0].name, QStringLiteral("p_202601"));
        QCOMPARE(pg[0].boundKind, PartitionBoundKind::RangeFromTo);
        QCOMPARE(pg[0].lowerBound, QStringLiteral("'2026-01-01'"));
        QCOMPARE(pg[0].upperBound, QStringLiteral("'2026-02-01'"));
        QCOMPARE(pg[3].boundKind, PartitionBoundKind::Default);

        const auto my = generateTimePartitionItems(DatabaseKind::MySQL, spec);
        QCOMPARE(int(my.size()), 4);
        QCOMPARE(my[0].boundKind, PartitionBoundKind::LessThan);
        QCOMPARE(my[0].upperBound, QStringLiteral("'2026-02-01'"));
        QCOMPARE(my[3].upperBound, QStringLiteral("MAXVALUE"));

        spec.dateFormat = QStringLiteral("DATE");
        const auto ora = generateTimePartitionItems(DatabaseKind::Oracle, spec);
        QCOMPARE(ora[0].upperBound, QStringLiteral("DATE '2026-02-01'"));

        spec.granularity = TimePartitionGranularity::Yearly;
        spec.includeCatchAll = false;
        spec.count = 2;
        const auto ss = generateTimePartitionItems(DatabaseKind::SQLServer, spec);
        QCOMPARE(int(ss.size()), 2);
        QCOMPARE(ss[0].name, QStringLiteral("p_2026"));
        QCOMPARE(ss[1].name, QStringLiteral("p_2027"));
    }

    void buildPartitionOpSqlAllDialectsAndValidation() {
        QString err;

        // MySQL
        {
            PartitionOpRequest r;
            r.schema = QStringLiteral("shop");
            r.tableName = QStringLiteral("orders");
            r.partitionName = QStringLiteral("p202601");
            r.boundKind = PartitionBoundKind::LessThan;
            r.upperBound = QStringLiteral("'2026-02-01'");
            r.op = PartitionOpKind::Add;
            const auto add = buildPartitionOpSql(DatabaseKind::MySQL, r, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(add.first(), QStringLiteral("ALTER TABLE `shop`.`orders` ADD PARTITION (PARTITION `p202601` VALUES LESS THAN ('2026-02-01'));"));

            r.op = PartitionOpKind::Drop;
            QCOMPARE(buildPartitionOpSql(DatabaseKind::MySQL, r, &err).first(),
                     QStringLiteral("ALTER TABLE `shop`.`orders` DROP PARTITION `p202601`;"));
            r.op = PartitionOpKind::Truncate;
            QCOMPARE(buildPartitionOpSql(DatabaseKind::MySQL, r, &err).first(),
                     QStringLiteral("ALTER TABLE `shop`.`orders` TRUNCATE PARTITION `p202601`;"));
            r.op = PartitionOpKind::Coalesce;
            r.hashCount = 2;
            QCOMPARE(buildPartitionOpSql(DatabaseKind::MySQL, r, &err).first(),
                     QStringLiteral("ALTER TABLE `shop`.`orders` COALESCE PARTITION 2;"));
            r.op = PartitionOpKind::Exchange;
            r.targetTableName = QStringLiteral("orders_stage");
            r.withoutValidation = true;
            QVERIFY(buildPartitionOpSql(DatabaseKind::MySQL, r, &err).first().contains(QStringLiteral("WITHOUT VALIDATION")));
        }

        // PostgreSQL
        {
            PartitionOpRequest r;
            r.schema = QStringLiteral("public");
            r.tableName = QStringLiteral("orders");
            r.partitionName = QStringLiteral("orders_202601");
            r.boundKind = PartitionBoundKind::RangeFromTo;
            r.lowerBound = QStringLiteral("'2026-01-01'");
            r.upperBound = QStringLiteral("'2026-02-01'");
            r.op = PartitionOpKind::Add;
            QCOMPARE(buildPartitionOpSql(DatabaseKind::PostgreSQL, r, &err).first(),
                     QStringLiteral("CREATE TABLE \"public\".\"orders_202601\" PARTITION OF \"public\".\"orders\" FOR VALUES FROM ('2026-01-01') TO ('2026-02-01');"));

            r.op = PartitionOpKind::Detach;
            r.detachConcurrently = true;
            QCOMPARE(buildPartitionOpSql(DatabaseKind::PostgreSQL, r, &err).first(),
                     QStringLiteral("ALTER TABLE \"public\".\"orders\" DETACH PARTITION \"public\".\"orders_202601\" CONCURRENTLY;"));

            r.op = PartitionOpKind::Attach;
            r.targetTableName = QStringLiteral("orders_202601_bak");
            QVERIFY(buildPartitionOpSql(DatabaseKind::PostgreSQL, r, &err).first().contains(QStringLiteral("ATTACH PARTITION")));
        }

        // Oracle & Dameng
        {
            PartitionOpRequest r;
            r.schema = QStringLiteral("APP");
            r.tableName = QStringLiteral("ORDERS");
            r.partitionName = QStringLiteral("P_OLD");
            r.secondPartitionName = QStringLiteral("P_NEW_HI");
            r.targetTableName = QStringLiteral("P_NEW_LO");
            r.upperBound = QStringLiteral("DATE '2026-06-01'");
            r.updateGlobalIndexes = true;
            r.op = PartitionOpKind::Split;
            const auto split = buildPartitionOpSql(DatabaseKind::Oracle, r, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QVERIFY(split.first().contains(QStringLiteral("SPLIT PARTITION \"P_OLD\"")));
            QVERIFY(split.first().contains(QStringLiteral("UPDATE GLOBAL INDEXES")));

            r.op = PartitionOpKind::Merge;
            QVERIFY(buildPartitionOpSql(DatabaseKind::Dameng, r, &err).first().contains(QStringLiteral("MERGE PARTITIONS")));
        }

        // SQL Server
        {
            PartitionOpRequest r;
            r.schema = QStringLiteral("dbo");
            r.tableName = QStringLiteral("Orders");
            r.sqlServerFunctionName = QStringLiteral("pf_OrderDate");
            r.sqlServerSchemeName = QStringLiteral("ps_OrderDate");
            r.sqlServerFilegroup = QStringLiteral("FG2026");
            r.upperBound = QStringLiteral("'2026-02-01'");
            r.op = PartitionOpKind::Split;
            const auto stmts = buildPartitionOpSql(DatabaseKind::SQLServer, r, &err);
            QCOMPARE(int(stmts.size()), 2);
            QVERIFY(stmts[0].contains(QStringLiteral("NEXT USED")));
            QVERIFY(stmts[1].contains(QStringLiteral("SPLIT RANGE")));

            r.op = PartitionOpKind::Truncate;
            r.partitionName = QStringLiteral("3");
            QCOMPARE(buildPartitionOpSql(DatabaseKind::SQLServer, r, &err).first(),
                     QStringLiteral("TRUNCATE TABLE [dbo].[Orders] WITH (PARTITIONS (3));"));
        }

        // Validation rejects unsupported engine & empty partition name
        {
            PartitionOpRequest bad;
            bad.tableName = QStringLiteral("t");
            QVERIFY(buildPartitionOpSql(DatabaseKind::SQLite, bad, &err).isEmpty());
            QVERIFY(!err.isEmpty());
            QVERIFY(buildPartitionOpSql(DatabaseKind::MySQL, bad, &err).isEmpty());
            QVERIFY(!err.isEmpty());
        }
    }

    void specJsonRoundTripAndDataPageScope() {
        TablePartitionSpec spec;
        spec.enabled = true;
        spec.strategy = PartitionStrategy::Range;
        spec.keyColumns = QStringList{QStringLiteral("created_at")};
        spec.keyExpression = QStringLiteral("created_at");
        TablePartitionItem p;
        p.name = p.originalName = QStringLiteral("p202601");
        p.schema = QStringLiteral("public");
        p.boundKind = PartitionBoundKind::RangeFromTo;
        p.lowerBound = QStringLiteral("'2026-01-01'");
        p.upperBound = QStringLiteral("'2026-02-01'");
        p.estimatedRows = 12345;
        p.dataBytes = 409600;
        spec.partitions.append(p);

        const auto roundTrip = partitionSpecFromJson(partitionSpecToJson(spec));
        QCOMPARE(roundTrip, spec);

        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.schema = QStringLiteral("shop");
        tbl.object = QStringLiteral("orders");

        ConnectionProfile my;
        my.driver = DatabaseKind::MySQL;
        QString from = QStringLiteral(" FROM `shop`.`orders`");
        QStringList preds;
        applyPartitionScopeToDataPage(my, tbl, QStringLiteral("p202601"), {}, {}, {}, 0, from, preds);
        QCOMPARE(from, QStringLiteral(" FROM `shop`.`orders` PARTITION (`p202601`)"));

        ConnectionProfile pg;
        pg.driver = DatabaseKind::PostgreSQL;
        QString pgFrom = QStringLiteral(" FROM \"public\".\"orders\"");
        applyPartitionScopeToDataPage(pg, tbl, QStringLiteral("orders_202601"), QStringLiteral("part_schema"), {}, {}, 0, pgFrom, preds);
        QCOMPARE(pgFrom, QStringLiteral(" FROM \"part_schema\".\"orders_202601\""));

        ConnectionProfile ss;
        ss.driver = DatabaseKind::SQLServer;
        QString ssFrom = QStringLiteral(" FROM [dbo].[Orders]");
        QStringList ssPreds;
        applyPartitionScopeToDataPage(ss, tbl, QStringLiteral("2"), {}, QStringLiteral("pf_OrderDate"), QStringLiteral("OrderDate"), 2, ssFrom, ssPreds);
        QCOMPARE(ssPreds.first(), QStringLiteral("$PARTITION.[pf_OrderDate]([OrderDate]) = 2"));
    }

    void metadataLoadersAndNodeActions() {
        struct MockDb final : Database {
            QString serverVersion() override { return QStringLiteral("8.0.36"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                QueryResult r;
                if (sql.contains(QStringLiteral("information_schema.PARTITIONS"))) {
                    r.rows = {
                        {QStringLiteral("p2026"), QStringLiteral("p2026_s0"), 1, 1, QStringLiteral("RANGE"),
                         QStringLiteral("HASH"), QStringLiteral("YEAR(created_at)"), QStringLiteral("id"),
                         QStringLiteral("2027"), 100, 8192, 4096, QString{}, QString{}},
                        {QStringLiteral("p2026"), QStringLiteral("p2026_s1"), 1, 2, QStringLiteral("RANGE"),
                         QStringLiteral("HASH"), QStringLiteral("YEAR(created_at)"), QStringLiteral("id"),
                         QStringLiteral("2027"), 200, 16384, 4096, QString{}, QString{}}
                    };
                    return r;
                }
                if (sql.contains(QStringLiteral("sys.partition_functions"))) {
                    r.rows = {{QStringLiteral("pf_OrderDate"), QStringLiteral("date"), QStringLiteral("RIGHT"), 4}};
                    return r;
                }
                return r;
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits l, const Cancellation& c) override {
                return execute(sql, l, c);
            }
        } db;

        ConnectionProfile my;
        my.driver = DatabaseKind::MySQL;
        CatalogNode parent;
        parent.kind = QStringLiteral("partitions");
        parent.database = QStringLiteral("shop");
        parent.object = QStringLiteral("orders");
        const auto res = loadRelationalTablePartitions(db, my, parent, cancellation());
        QVERIFY(res.error.isEmpty());
        QCOMPARE(int(res.nodes.size()), 1);
        QVERIFY(res.nodes[0].expandable);
        QCOMPARE(res.nodes[0].tableProperties.value(QStringLiteral("estimatedRows")).toLongLong(), 300LL);

        ConnectionProfile ss;
        ss.driver = DatabaseKind::SQLServer;
        CatalogNode pfFolder;
        pfFolder.kind = QStringLiteral("partitionFunctions");
        pfFolder.database = QStringLiteral("Sales");
        const auto pfRes = loadSqlServerPartitionObjects(db, ss, pfFolder, cancellation());
        QCOMPARE(int(pfRes.nodes.size()), 1);
        QCOMPARE(pfRes.nodes[0].kind, QStringLiteral("partitionFunction"));

        QVERIFY(nodeActions(parent, false, DatabaseKind::MySQL).contains(NodeAction::ManagePartitions));
        QVERIFY(nodeActions(res.nodes[0], false, DatabaseKind::MySQL).contains(NodeAction::Preview));
        QVERIFY(nodeActions(pfFolder, false, DatabaseKind::SQLServer).contains(NodeAction::ManagePartitions));
    }

    void partitionOpsDialogUiAcrossThemes() {
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-p1");
        pg.name = QStringLiteral("pg-local");
        pg.driver = DatabaseKind::PostgreSQL;
        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.schema = QStringLiteral("public");
        tbl.object = QString{};

        PartitionOpsDialog dlg(pg, tbl, PartitionOpKind::Add, {}, {}, nullptr);
        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            ui::applyTheme(&dlg, quesail::themeSpecById(themeId));
            QApplication::processEvents();
        }
        ui::applyTheme(&dlg, quesail::themeSpecById(QStringLiteral("light")));

        CatalogNode realTbl = tbl;
        realTbl.object = QStringLiteral("orders");
        PartitionOpsDialog pgDlg(pg, realTbl, PartitionOpKind::Add, {}, {}, nullptr);
        TablePartitionSpec spec;
        spec.enabled = true;
        spec.strategy = PartitionStrategy::Range;
        spec.keyColumns = QStringList{QStringLiteral("created_at")};
        pgDlg.setPartitionSpecForTest(spec);
        pgDlg.setBoundInputsForTest(QStringLiteral("orders_202601"), QStringLiteral("'2026-01-01'"), QStringLiteral("'2026-02-01'"));
        QVERIFY(pgDlg.sqlPreviewText().contains(QStringLiteral("PARTITION OF \"public\".\"orders\"")));

        pgDlg.selectOperation(PartitionOpKind::BatchAddByTime);
        pgDlg.setBatchTimeInputsForTest(QStringLiteral("orders_"), TimePartitionGranularity::Monthly,
                                        QDate(2026, 1, 1), 3, true);
        const QString batchSql = pgDlg.sqlPreviewText();
        QVERIFY(batchSql.contains(QStringLiteral("orders_202601")));
        QVERIFY(batchSql.contains(QStringLiteral("orders_202603")));
        QVERIFY(batchSql.contains(QStringLiteral("DEFAULT")));

        ConnectionProfile ora;
        ora.driver = DatabaseKind::Oracle;
        PartitionOpsDialog oraDlg(ora, realTbl, PartitionOpKind::Drop, QStringLiteral("P1"), {}, nullptr);
        QVERIFY(oraDlg.isUpdateGlobalIndexesChecked());
        QVERIFY(oraDlg.sqlPreviewText().contains(QStringLiteral("UPDATE GLOBAL INDEXES")));
    }

    void partitionContextMenuHasDistinctSemanticIcons() {
        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        CatalogNode partNode;
        partNode.kind = QStringLiteral("partition");
        partNode.database = QStringLiteral("app");
        partNode.object = QStringLiteral("orders");
        partNode.name = QStringLiteral("p1");
        partNode.tableProperties.insert(QStringLiteral("parentTable"), QStringLiteral("orders"));
        partNode.tableProperties.insert(QStringLiteral("partitionName"), QStringLiteral("p1"));

        QMenu menu;
        appendPartitionContextActions(menu, nullptr, mysql, partNode, false, true, {}, {});
        int nonSepCount = 0;
        QSet<QByteArray> renderedPngs;
        for (QAction* act : menu.actions()) {
            if (act->isSeparator())
                continue;
            ++nonSepCount;
            QVERIFY2(!act->icon().isNull(), qPrintable(act->text()));
            const QPixmap pm = act->icon().pixmap(16, 16);
            QByteArray bytes;
            QBuffer buf(&bytes);
            buf.open(QIODevice::WriteOnly);
            pm.save(&buf, "PNG");
            renderedPngs.insert(bytes);
        }
        QVERIFY(nonSepCount >= 8);
        QCOMPARE(renderedPngs.size(), nonSepCount);

        ConnectionProfile pg;
        pg.driver = DatabaseKind::PostgreSQL;
        CatalogNode pgNode = partNode;
        pgNode.schema = QStringLiteral("public");
        QMenu pgMenu;
        appendPartitionContextActions(pgMenu, nullptr, pg, pgNode, false, true, {}, {});
        for (QAction* act : pgMenu.actions()) {
            if (!act->isSeparator())
                QVERIFY2(!act->icon().isNull(), qPrintable(act->text()));
        }
    }
};

QTEST_MAIN(PartitionPhase1Test)
#include "partition_phase1_test.moc"
