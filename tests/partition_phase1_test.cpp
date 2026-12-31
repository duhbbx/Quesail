// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "partition_ops_dialog.hpp"
#include "editor.hpp"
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
#include <QToolButton>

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
                               DatabaseKind::Kingbase, DatabaseKind::HighGo}) {
            const auto caps = partitionCapabilitiesFor(k);
            QVERIFY2(caps.supportsPartitions, qPrintable(databaseKindName(k)));
            QVERIFY(caps.usesChildTablePartitions);
            QVERIFY(caps.supportsDefaultPartition);
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Attach));
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Detach));
        }
        for (DatabaseKind k : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb, DatabaseKind::MogDb,
                               DatabaseKind::Vastbase, DatabaseKind::GBase8c}) {
            const auto caps = partitionCapabilitiesFor(k);
            QVERIFY2(caps.supportsPartitions, qPrintable(databaseKindName(k)));
            QVERIFY(!caps.usesChildTablePartitions);
            QVERIFY(caps.supportsInterval);
            QVERIFY(caps.supportsUpdateGlobalIndexes);
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Split));
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Merge));
            QVERIFY(caps.supportedOps.contains(PartitionOpKind::Exchange));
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
        QVERIFY(dlg.findChild<::SqlReadOnlyView*>(QStringLiteral("partitionSqlPreview")) != nullptr);
        QVERIFY(dlg.findChild<QToolButton*>(QStringLiteral("formatSqlPreview")) != nullptr);
        QVERIFY(dlg.findChild<QToolButton*>(QStringLiteral("copySqlPreview")) != nullptr);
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

    void damengAndOraclePartitionMetadataQuotingAndFallback() {
        struct MockDmDb final : Database {
            bool rejectIntervalColumn = false;
            QString intervalValue;
            QStringList seenSqls;

            QString serverVersion() override { return QStringLiteral("DM8"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                seenSqls.append(sql);
                QueryResult r;
                if (sql.contains(QStringLiteral(", INTERVAL FROM"), Qt::CaseInsensitive)) {
                    r.error = QStringLiteral("第 1 行, 第 74 列[FROM]附近出现错误: 语法分析出错");
                    return r;
                }
                if (sql.contains(QStringLiteral("ALL_PART_TABLES"), Qt::CaseInsensitive)) {
                    if (sql.contains(QStringLiteral("t.\"INTERVAL\""))) {
                        if (rejectIntervalColumn) {
                            r.error = QStringLiteral("无效的列名[INTERVAL]");
                            return r;
                        }
                        r.rows = {{QStringLiteral("RANGE"), QStringLiteral("NONE"), 3, intervalValue}};
                        return r;
                    }
                    r.rows = {{QStringLiteral("RANGE"), QStringLiteral("NONE"), 3}};
                    return r;
                }
                if (sql.contains(QStringLiteral("ALL_PART_KEY_COLUMNS"), Qt::CaseInsensitive)) {
                    if (!sql.contains(QStringLiteral("OBJECT_TYPE"), Qt::CaseInsensitive)) {
                        r.error = QStringLiteral("missing OBJECT_TYPE filter");
                        return r;
                    }
                    r.rows = {{QStringLiteral("id")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("ALL_TAB_PARTITIONS"), Qt::CaseInsensitive)) {
                    r.rows = {
                        {QStringLiteral("p1"), 1, QStringLiteral("30"), QStringLiteral("MAIN"), 10, 0},
                        {QStringLiteral("p2"), 2, QStringLiteral("60"), QStringLiteral("MAIN"), 20, 0},
                        {QStringLiteral("p_max"), 3, QStringLiteral("MAXVALUE"), QStringLiteral("MAIN"), 0, 0},
                    };
                    return r;
                }
                return r;
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits l, const Cancellation& c) override {
                return execute(sql, l, c);
            }
        };

        ConnectionProfile dm;
        dm.driver = DatabaseKind::Dameng;
        CatalogNode tbl;
        tbl.kind = QStringLiteral("partitions");
        tbl.schema = QStringLiteral("demo001");
        tbl.object = QStringLiteral("p_table");

        // 1. Standard DM8: quotes t."INTERVAL", filters OBJECT_TYPE='TABLE', loads 3 partitions
        {
            MockDmDb db;
            const auto spec = readTablePartitionSpec(db, dm, tbl, cancellation());
            QVERIFY(spec.enabled);
            QCOMPARE(spec.strategy, PartitionStrategy::Range);
            QCOMPARE(spec.keyColumns, QStringList{QStringLiteral("id")});
            QVERIFY(spec.keyExpression.isEmpty());
            QCOMPARE(int(spec.partitions.size()), 3);
            QCOMPARE(spec.partitions.at(0).name, QStringLiteral("p1"));
            QCOMPARE(spec.partitions.at(2).upperBound, QStringLiteral("MAXVALUE"));

            const auto res = loadRelationalTablePartitions(db, dm, tbl, cancellation());
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
            QCOMPARE(int(res.nodes.size()), 3);
        }

        // 2. Fallback mode: t."INTERVAL" missing on older view -> falls back to 3-column query
        {
            MockDmDb db;
            db.rejectIntervalColumn = true;
            const auto spec = readTablePartitionSpec(db, dm, tbl, cancellation());
            QVERIFY(spec.enabled);
            QCOMPARE(spec.strategy, PartitionStrategy::Range);
            QCOMPARE(int(spec.partitions.size()), 3);
        }

        // 3. Interval partitioning detected when t."INTERVAL" is populated
        {
            MockDmDb db;
            db.intervalValue = QStringLiteral("NUMTOYMINTERVAL(1,'MONTH')");
            const auto spec = readTablePartitionSpec(db, dm, tbl, cancellation());
            QVERIFY(spec.enabled);
            QCOMPARE(spec.strategy, PartitionStrategy::Interval);
            QCOMPARE(spec.intervalExpression, QStringLiteral("NUMTOYMINTERVAL(1,'MONTH')"));
        }
    }

    void partitionMeaningAndCommentsSupport() {
        QVERIFY(partitionCapabilitiesFor(DatabaseKind::MySQL).supportsPartitionComments);
        QVERIFY(partitionCapabilitiesFor(DatabaseKind::PostgreSQL).supportsPartitionComments);
        QVERIFY(!partitionCapabilitiesFor(DatabaseKind::Dameng).supportsPartitionComments);
        QVERIFY(!partitionCapabilitiesFor(DatabaseKind::Oracle).supportsPartitionComments);
        QVERIFY(!partitionCapabilitiesFor(DatabaseKind::SQLServer).supportsPartitionComments);

        // MySQL & PG comment DDL
        {
            QString err;
            PartitionOpRequest r;
            r.op = PartitionOpKind::Add;
            r.schema = QStringLiteral("shop");
            r.tableName = QStringLiteral("orders");
            r.partitionName = QStringLiteral("p202601");
            r.boundKind = PartitionBoundKind::LessThan;
            r.upperBound = QStringLiteral("'2026-02-01'");
            r.comment = QStringLiteral("2026年1月订单");
            const auto mySql = buildPartitionOpSql(DatabaseKind::MySQL, r, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QVERIFY(mySql.first().contains(QStringLiteral("COMMENT = '2026年1月订单'")));

            r.schema = QStringLiteral("public");
            r.boundKind = PartitionBoundKind::RangeFromTo;
            r.lowerBound = QStringLiteral("'2026-01-01'");
            r.comment = QStringLiteral("Jan's orders");
            const auto pgSql = buildPartitionOpSql(DatabaseKind::PostgreSQL, r, &err);
            QVERIFY2(err.isEmpty(), qPrintable(err));
            QCOMPARE(int(pgSql.size()), 2);
            QCOMPARE(pgSql.at(1), QStringLiteral("COMMENT ON TABLE \"public\".\"p202601\" IS 'Jan''s orders';"));
        }

        // Dameng sequential RANGE meaning
        {
            struct DmMeaningDb final : Database {
                QString serverVersion() override { return QStringLiteral("DM8"); }
                QStringList tables() override { return {}; }
                QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                    QueryResult r;
                    if (sql.contains(QStringLiteral("ALL_PART_TABLES")))
                        r.rows = {{QStringLiteral("RANGE"), QStringLiteral("NONE"), 3, QString{}}};
                    else if (sql.contains(QStringLiteral("ALL_PART_KEY_COLUMNS")))
                        r.rows = {{QStringLiteral("id")}};
                    else if (sql.contains(QStringLiteral("ALL_TAB_PARTITIONS")))
                        r.rows = {
                            {QStringLiteral("p1"), 1, QStringLiteral("30"), QStringLiteral("MAIN"), 10, 0},
                            {QStringLiteral("p2"), 2, QStringLiteral("60"), QStringLiteral("MAIN"), 20, 0},
                            {QStringLiteral("p_max"), 3, QStringLiteral("MAXVALUE"), QStringLiteral("MAIN"), 0, 0},
                        };
                    return r;
                }
                QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits l, const Cancellation& c) override {
                    return execute(sql, l, c);
                }
            } db;
            ConnectionProfile dm;
            dm.driver = DatabaseKind::Dameng;
            CatalogNode tbl;
            tbl.kind = QStringLiteral("partitions");
            tbl.schema = QStringLiteral("demo001");
            tbl.object = QStringLiteral("p_table");
            const auto res = loadRelationalTablePartitions(db, dm, tbl, cancellation());
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
            QCOMPARE(int(res.nodes.size()), 3);
            QCOMPARE(res.nodes.at(0).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id < 30"));
            QCOMPARE(res.nodes.at(1).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("30 ≤ id < 60"));
            QCOMPARE(res.nodes.at(2).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id ≥ 60 (MAXVALUE)"));
        }

        // MySQL & PG metadata comment + meaning
        {
            struct MetaCommentDb final : Database {
                bool isPg = false;
                QString serverVersion() override { return isPg ? QStringLiteral("16.2") : QStringLiteral("8.0.36"); }
                QStringList tables() override { return {}; }
                QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                    QueryResult r;
                    if (sql.contains(QStringLiteral("information_schema.PARTITIONS"))) {
                        r.rows = {{QStringLiteral("p1"), QString{}, 1, 0, QStringLiteral("RANGE"), QString{},
                                   QStringLiteral("id"), QString{}, QStringLiteral("100"), 5, 1024, 512, QString{}, QStringLiteral("首段数据")}};
                    } else if (sql.contains(QStringLiteral("pg_get_partkeydef"))) {
                        r.rows = {{QStringLiteral("12345"), QStringLiteral("p"), QStringLiteral("RANGE (created_at)")}};
                    } else if (sql.contains(QStringLiteral("pg_inherits"))) {
                        r.rows = {{QStringLiteral("public"), QStringLiteral("orders_202601"),
                                   QStringLiteral("FOR VALUES FROM ('2026-01-01') TO ('2026-02-01')"),
                                   0, QString{}, 42, 8192, 4096, QStringLiteral("一月订单")}};
                    }
                    return r;
                }
                QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits l, const Cancellation& c) override {
                    return execute(sql, l, c);
                }
            } db;

            CatalogNode tbl;
            tbl.kind = QStringLiteral("partitions");
            tbl.database = tbl.schema = QStringLiteral("shop");
            tbl.object = QStringLiteral("orders");
            ConnectionProfile my;
            my.driver = DatabaseKind::MySQL;
            const auto myRes = loadRelationalTablePartitions(db, my, tbl, cancellation());
            QCOMPARE(myRes.nodes.at(0).comment, QStringLiteral("首段数据"));
            QVERIFY(myRes.nodes.at(0).detail.contains(QStringLiteral("首段数据")));
            QCOMPARE(myRes.nodes.at(0).tableProperties.value(QStringLiteral("partitionSummary")).toString(), QStringLiteral("id < 100"));

            db.isPg = true;
            tbl.schema = QStringLiteral("public");
            ConnectionProfile pg;
            pg.driver = DatabaseKind::PostgreSQL;
            const auto pgRes = loadRelationalTablePartitions(db, pg, tbl, cancellation());
            QCOMPARE(pgRes.nodes.at(0).comment, QStringLiteral("一月订单"));
            QCOMPARE(pgRes.nodes.at(0).tableProperties.value(QStringLiteral("partitionSummary")).toString(),
                     QStringLiteral("created_at: ['2026-01-01', '2026-02-01')"));
        }
    }

    void openGaussPartitionReadAvoidsWithOrdinality() {
        struct MockOpenGaussDb final : Database {
            QStringList seenSqls;

            QString serverVersion() override { return QStringLiteral("openGauss 6.0.0"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                seenSqls.append(sql);
                QueryResult r;
                if (sql.contains(QStringLiteral("WITH ORDINALITY"), Qt::CaseInsensitive) ||
                    sql.contains(QStringLiteral("LATERAL"), Qt::CaseInsensitive)) {
                    r.error = QStringLiteral("ERROR: syntax error at or near \"WITH ORDINALITY\"");
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM pg_catalog.pg_class"), Qt::CaseInsensitive)) {
                    r.rows = {{QStringLiteral("16384"), QStringLiteral("p"), QStringLiteral("r")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM pg_catalog.pg_attribute"), Qt::CaseInsensitive)) {
                    r.rows = {
                        {1, QStringLiteral("id")},
                        {2, QStringLiteral("created_at")},
                    };
                    return r;
                }
                if (sql.contains(QStringLiteral("FROM pg_catalog.pgxc_class"), Qt::CaseInsensitive)) {
                    r.rows = {{QStringLiteral("H"), QStringLiteral("2,1")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("p.parttype = 'r'"), Qt::CaseInsensitive)) {
                    r.rows = {{QStringLiteral("r"), QString{}, QStringLiteral("2,1")}};
                    return r;
                }
                if (sql.contains(QStringLiteral("p.parttype = 'p'"), Qt::CaseInsensitive)) {
                    r.rows = {
                        {QStringLiteral("p202601"), QStringLiteral("{2026-02-01}"), QStringLiteral("pg_default"), 12, 8192, 0},
                        {QStringLiteral("p202602"), QStringLiteral("{MAXVALUE}"), QStringLiteral("pg_default"), 5, 4096, 0},
                    };
                    return r;
                }
                return r;
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits l, const Cancellation& c) override {
                return execute(sql, l, c);
            }
        };

        MockOpenGaussDb db;
        ConnectionProfile og;
        og.driver = DatabaseKind::OpenGauss;
        CatalogNode tbl;
        tbl.kind = QStringLiteral("partitions");
        tbl.schema = QStringLiteral("public");
        tbl.object = QStringLiteral("orders");

        const auto spec = readTablePartitionSpec(db, og, tbl, cancellation());
        QVERIFY(spec.enabled);
        QCOMPARE(spec.strategy, PartitionStrategy::Range);
        QCOMPARE(spec.rawPartitionClause, QStringLiteral("DISTRIBUTE BY HASH(\"created_at\", \"id\")"));
        QCOMPARE(spec.keyColumns, (QStringList{QStringLiteral("created_at"), QStringLiteral("id")}));
        QCOMPARE(spec.keyExpression, QStringLiteral("created_at, id"));
        QCOMPARE(int(spec.partitions.size()), 2);
        QCOMPARE(spec.partitions.at(0).name, QStringLiteral("p202601"));
        QCOMPARE(spec.partitions.at(0).upperBound, QStringLiteral("2026-02-01"));
        QCOMPARE(spec.partitions.at(0).estimatedRows, qint64(12));
        QCOMPARE(spec.partitions.at(1).name, QStringLiteral("p202602"));
        QCOMPARE(spec.partitions.at(1).upperBound, QStringLiteral("MAXVALUE"));
        QCOMPARE(spec.partitions.at(1).estimatedRows, qint64(5));
        for (const auto& sql : db.seenSqls) {
            QVERIFY(!sql.contains(QStringLiteral("WITH ORDINALITY"), Qt::CaseInsensitive));
            QVERIFY(!sql.contains(QStringLiteral("LATERAL"), Qt::CaseInsensitive));
        }
    }
};

QTEST_MAIN(PartitionPhase1Test)
#include "partition_phase1_test.moc"
