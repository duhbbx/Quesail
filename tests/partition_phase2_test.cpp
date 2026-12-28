// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_partition_editor.hpp"
#include "theme_style.hpp"
#include "quesail/table_design.hpp"
#include "quesail/table_design_impact.hpp"
#include "quesail/table_partition_ddl.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QDate>
#include <QSignalSpy>
#include <QTest>

using namespace quesail;
using namespace quesail::ui;

class PartitionPhase2Test final : public QObject {
    Q_OBJECT

private:
    static TableDefinition makeOrdersDraft(DatabaseKind driver, const QString& schema = QStringLiteral("shop")) {
        TableDefinition d;
        d.node.kind = QStringLiteral("table");
        d.node.database = (driver == DatabaseKind::MySQL || driver == DatabaseKind::MariaDB) ? schema : QStringLiteral("appdb");
        d.node.schema = schema;
        d.node.object = d.node.name = QStringLiteral("orders");

        TableColumn id;
        id.name = QStringLiteral("id");
        id.type = driver == DatabaseKind::Oracle ? QStringLiteral("NUMBER(19)") : QStringLiteral("BIGINT");
        id.nullable = false;
        id.primaryKey = 1;
        d.columns.append(id);

        TableColumn dt;
        dt.name = QStringLiteral("created_at");
        dt.type = QStringLiteral("DATE");
        dt.nullable = false;
        d.columns.append(dt);
        return d;
    }

private slots:
    void validationCatchesPkUkDuplicatesAndCatchAllOrder() {
        // MySQL PK missing partition key
        {
            auto draft = makeOrdersDraft(DatabaseKind::MySQL);
            draft.partitionSpec.enabled = true;
            draft.partitionSpec.strategy = PartitionStrategy::RangeColumns;
            draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
            TablePartitionItem pMax;
            pMax.name = QStringLiteral("p_max");
            pMax.boundKind = PartitionBoundKind::LessThan;
            pMax.upperBound = QStringLiteral("MAXVALUE");
            TablePartitionItem pLate;
            pLate.name = QStringLiteral("p_2026");
            pLate.boundKind = PartitionBoundKind::LessThan;
            pLate.upperBound = QStringLiteral("'2027-01-01'");
            TablePartitionItem pDup = pLate;
            draft.partitionSpec.partitions = {pMax, pLate, pDup};

            TableObject uk;
            uk.kind = TableObjectKind::Index;
            uk.name = QStringLiteral("uk_order_id");
            uk.unique = true;
            uk.columns = QStringList{QStringLiteral("id")};
            uk.expression = QStringLiteral("id");
            draft.objects.append(uk);

            const auto issues = validateTablePartitionDesign(DatabaseKind::MySQL, draft);
            bool sawPkMissing = false;
            bool sawUkMissing = false;
            bool sawDup = false;
            bool sawCatchAll = false;
            for (const auto& is : issues) {
                if (is.missingPartitionKeyColumns.contains(QStringLiteral("created_at")))
                    sawPkMissing = true;
                if (is.message.contains(QStringLiteral("uk_order_id")))
                    sawUkMissing = true;
                if (is.message.contains(QStringLiteral("重复")))
                    sawDup = true;
                if (is.message.contains(QStringLiteral("MAXVALUE")))
                    sawCatchAll = true;
            }
            QVERIFY(sawPkMissing);
            QVERIFY(sawUkMissing);
            QVERIFY(sawDup);
            QVERIFY(sawCatchAll);
        }

        // Valid PG spec with PK containing partition key passes
        {
            auto draft = makeOrdersDraft(DatabaseKind::PostgreSQL, QStringLiteral("public"));
            draft.columns[1].primaryKey = 2;
            draft.partitionSpec.enabled = true;
            draft.partitionSpec.strategy = PartitionStrategy::Range;
            draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
            TablePartitionItem p1;
            p1.name = QStringLiteral("orders_202601");
            p1.boundKind = PartitionBoundKind::RangeFromTo;
            p1.lowerBound = QStringLiteral("'2026-01-01'");
            p1.upperBound = QStringLiteral("'2026-02-01'");
            draft.partitionSpec.partitions = {p1};
            QVERIFY(validateTablePartitionDesign(DatabaseKind::PostgreSQL, draft).isEmpty());
        }
    }

    void createTableAndAlterTablePartitionDdl() {
        // MySQL CREATE with RANGE + SUBPARTITION
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MySQL;
            auto draft = makeOrdersDraft(DatabaseKind::MySQL);
            draft.columns[1].primaryKey = 2;
            draft.partitionSpec.enabled = true;
            draft.partitionSpec.strategy = PartitionStrategy::RangeColumns;
            draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
            draft.partitionSpec.subpartitionStrategy = PartitionStrategy::Hash;
            draft.partitionSpec.subpartitionExpression = QStringLiteral("id");
            draft.partitionSpec.subpartitionCount = 4;
            TablePartitionItem p1;
            p1.name = QStringLiteral("p202601");
            p1.boundKind = PartitionBoundKind::LessThan;
            p1.upperBound = QStringLiteral("'2026-02-01'");
            draft.partitionSpec.partitions = {p1};

            const QString ddl = createTableSql(p, draft);
            QVERIFY(ddl.contains(QStringLiteral("PARTITION BY RANGE COLUMNS (`created_at`)")));
            QVERIFY(ddl.contains(QStringLiteral("SUBPARTITION BY HASH (id)")));
            QVERIFY(ddl.contains(QStringLiteral("SUBPARTITIONS 4")));
            QVERIFY(ddl.contains(QStringLiteral("PARTITION `p202601` VALUES LESS THAN ('2026-02-01')")));

            // ALTER: add + drop + remove partitioning
            auto before = draft;
            before.exists = true;
            before.detailsLoaded = true;
            before.columns[0].originalName = before.columns[0].name;
            before.columns[1].originalName = before.columns[1].name;
            before.partitionSpec.partitions[0].originalName = QStringLiteral("p202601");
            auto after = before;
            TablePartitionItem p2;
            p2.name = QStringLiteral("p202602");
            p2.boundKind = PartitionBoundKind::LessThan;
            p2.upperBound = QStringLiteral("'2026-03-01'");
            after.partitionSpec.partitions.append(p2);
            const auto addStmts = tableChangeSql(p, before, after);
            QVERIFY(addStmts.join(QLatin1Char('\n')).contains(QStringLiteral("ADD PARTITION")));

            auto stripped = before;
            stripped.partitionSpec.enabled = false;
            const auto rmStmts = tableChangeSql(p, before, stripped);
            QVERIFY(rmStmts.join(QLatin1Char('\n')).contains(QStringLiteral("REMOVE PARTITIONING")));
        }

        // PostgreSQL CREATE parent + child PARTITION OF, ALTER add/drop/bound-change/reject-strategy-change
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            auto draft = makeOrdersDraft(DatabaseKind::PostgreSQL, QStringLiteral("public"));
            draft.columns[1].primaryKey = 2;
            draft.partitionSpec.enabled = true;
            draft.partitionSpec.strategy = PartitionStrategy::Range;
            draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
            TablePartitionItem p1;
            p1.name = QStringLiteral("orders_202601");
            p1.schema = QStringLiteral("public");
            p1.boundKind = PartitionBoundKind::RangeFromTo;
            p1.lowerBound = QStringLiteral("'2026-01-01'");
            p1.upperBound = QStringLiteral("'2026-02-01'");
            draft.partitionSpec.partitions = {p1};

            const auto stmts = tableChangeSql(p, TableDefinition{}, draft);
            QVERIFY(stmts.size() >= 2);
            QVERIFY(stmts[0].contains(QStringLiteral("PARTITION BY RANGE")));
            QVERIFY(stmts[1].contains(QStringLiteral("PARTITION OF \"public\".\"orders\"")));

            auto before = draft;
            before.exists = true;
            before.detailsLoaded = true;
            before.columns[0].originalName = before.columns[0].name;
            before.columns[1].originalName = before.columns[1].name;
            before.partitionSpec.partitions[0].originalName = QStringLiteral("orders_202601");

            auto changedBound = before;
            changedBound.partitionSpec.partitions[0].upperBound = QStringLiteral("'2026-03-01'");
            const auto bStmts = tableChangeSql(p, before, changedBound);
            QVERIFY(bStmts.join(QLatin1Char('\n')).contains(QStringLiteral("DETACH PARTITION")));
            QVERIFY(bStmts.join(QLatin1Char('\n')).contains(QStringLiteral("ATTACH PARTITION")));

            auto changedStrat = before;
            changedStrat.partitionSpec.strategy = PartitionStrategy::List;
            bool rejected = false;
            try {
                (void)tableChangeSql(p, before, changedStrat);
            } catch (const std::exception&) {
                rejected = true;
            }
            QVERIFY(rejected);
        }

        // Oracle INTERVAL + LOCAL index scope
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Oracle;
            auto draft = makeOrdersDraft(DatabaseKind::Oracle, QStringLiteral("APP"));
            draft.partitionSpec.enabled = true;
            draft.partitionSpec.strategy = PartitionStrategy::Interval;
            draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
            draft.partitionSpec.intervalExpression = QStringLiteral("NUMTOYMINTERVAL(1,'MONTH')");
            TablePartitionItem p1;
            p1.name = QStringLiteral("P_INIT");
            p1.boundKind = PartitionBoundKind::LessThan;
            p1.upperBound = QStringLiteral("DATE '2026-01-01'");
            draft.partitionSpec.partitions = {p1};
            TableObject localIdx;
            localIdx.kind = TableObjectKind::Index;
            localIdx.name = QStringLiteral("IDX_ORD_DT");
            localIdx.expression = QStringLiteral("\"created_at\"");
            localIdx.indexPartitionScope = QStringLiteral("LOCAL");
            draft.objects.append(localIdx);

            const auto stmts = tableChangeSql(p, TableDefinition{}, draft);
            QVERIFY(stmts[0].contains(QStringLiteral("INTERVAL (NUMTOYMINTERVAL(1,'MONTH'))")));
            QVERIFY(stmts.join(QLatin1Char('\n')).contains(QStringLiteral(" LOCAL")));
        }

        // SQL Server pre-create PF & PS + ON ps(col)
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::SQLServer;
            auto draft = makeOrdersDraft(DatabaseKind::SQLServer, QStringLiteral("dbo"));
            draft.partitionSpec.enabled = true;
            draft.partitionSpec.strategy = PartitionStrategy::Range;
            draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
            draft.partitionSpec.sqlServerFunctionName = QStringLiteral("pf_OrderDate");
            draft.partitionSpec.sqlServerSchemeName = QStringLiteral("ps_OrderDate");
            draft.partitionSpec.sqlServerBoundaryType = QStringLiteral("DATE");
            draft.partitionSpec.sqlServerRangeSide = SqlServerRangeSide::Right;
            draft.partitionSpec.sqlServerFilegroups = QStringList{QStringLiteral("PRIMARY")};
            TablePartitionItem p1;
            p1.name = QStringLiteral("1");
            p1.upperBound = QStringLiteral("'2026-01-01'");
            draft.partitionSpec.partitions = {p1};

            const auto stmts = tableChangeSql(p, TableDefinition{}, draft);
            QVERIFY(stmts.size() >= 3);
            QVERIFY(stmts[0].contains(QStringLiteral("CREATE PARTITION FUNCTION [pf_OrderDate]")));
            QVERIFY(stmts[1].contains(QStringLiteral("CREATE PARTITION SCHEME [ps_OrderDate]")));
            QVERIFY(stmts[2].contains(QStringLiteral("ON [ps_OrderDate]([created_at])")));
        }
    }

    void jsonRoundTripAndImpactAnalysis() {
        auto draft = makeOrdersDraft(DatabaseKind::Oracle, QStringLiteral("APP"));
        draft.exists = true;
        draft.columns[0].originalName = draft.columns[0].name;
        draft.columns[1].originalName = draft.columns[1].name;
        draft.partitionSpec.enabled = true;
        draft.partitionSpec.strategy = PartitionStrategy::Range;
        draft.partitionSpec.keyColumns = QStringList{QStringLiteral("created_at")};
        TableObject idx;
        idx.kind = TableObjectKind::Index;
        idx.name = QStringLiteral("IDX_LOC");
        idx.expression = QStringLiteral("\"created_at\"");
        idx.indexPartitionScope = QStringLiteral("LOCAL");
        draft.objects.append(idx);

        const auto loaded = tableDefinitionFromJson(tableDefinitionJson(draft));
        QCOMPARE(loaded.partitionSpec, draft.partitionSpec);
        QCOMPARE(loaded.objects.first().indexPartitionScope, QStringLiteral("LOCAL"));

        // Drop / rename / type-change on partition key triggers PartitionKey ManualReviewRequired
        auto afterType = draft;
        afterType.columns[1].type = QStringLiteral("TIMESTAMP");
        const auto typeReport = analyzeTableColumnChangeImpacts(DatabaseKind::Oracle, draft, afterType);
        bool sawType = false;
        for (const auto& imp : typeReport.impacts) {
            if (imp.kind == ColumnChangeImpactKind::PartitionKey &&
                imp.action == ColumnChangeImpactAction::ManualReviewRequired)
                sawType = true;
        }
        QVERIFY(sawType);

        auto afterRename = draft;
        afterRename.columns[1].name = QStringLiteral("order_date");
        const auto renameReport = analyzeTableColumnChangeImpacts(DatabaseKind::Oracle, draft, afterRename);
        bool sawRename = false;
        for (const auto& imp : renameReport.impacts) {
            if (imp.kind == ColumnChangeImpactKind::PartitionKey)
                sawRename = true;
        }
        QVERIFY(sawRename);
    }

    void tablePartitionEditorUiAcrossThemesAndFixPk() {
        ConnectionProfile pg;
        pg.driver = DatabaseKind::PostgreSQL;
        auto draft = makeOrdersDraft(DatabaseKind::PostgreSQL, QStringLiteral("public"));

        TablePartitionEditor editor(pg);
        editor.setTableContext(draft.node, draft.columns, draft.objects);
        editor.setEnabledForTest(true);
        editor.setStrategyForTest(PartitionStrategy::Range);
        editor.setKeyExpressionForTest(QStringLiteral("created_at"));

        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            ui::applyTheme(&editor, quesail::themeSpecById(themeId));
            QApplication::processEvents();
        }
        ui::applyTheme(&editor, quesail::themeSpecById(QStringLiteral("light")));

        QVERIFY(editor.hasFixPrimaryKeyButton());
        QSignalSpy fixSpy(&editor, &TablePartitionEditor::addColumnsToPrimaryKeyRequested);
        editor.triggerFixPrimaryKeyForTest();
        QCOMPARE(fixSpy.count(), 1);
        QCOMPARE(fixSpy.takeFirst().at(0).toStringList(), QStringList{QStringLiteral("created_at")});

        // Apply fix and batch generate partitions
        draft.columns[1].primaryKey = 2;
        editor.setTableContext(draft.node, draft.columns, draft.objects);
        QVERIFY(!editor.hasFixPrimaryKeyButton());

        TimePartitionBatchSpec batch;
        batch.prefix = QStringLiteral("orders_");
        batch.granularity = TimePartitionGranularity::Monthly;
        batch.startDate = QDate(2026, 1, 1);
        batch.count = 3;
        batch.includeCatchAll = true;
        editor.applyBatchTimeForTest(batch);
        QCOMPARE(editor.partitionCount(), 4);
    }
};

QTEST_MAIN(PartitionPhase2Test)
#include "partition_phase2_test.moc"
