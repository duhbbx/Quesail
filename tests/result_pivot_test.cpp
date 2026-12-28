// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/result_pivot.hpp"

#include <QtTest>

class ResultPivotTest final : public QObject {
    Q_OBJECT

private:
    static quesail::QueryResult sampleSales() {
        quesail::QueryResult r;
        r.columns = QStringList{QStringLiteral("region"), QStringLiteral("status"), QStringLiteral("amount")};
        r.columnTypes = QStringList{QStringLiteral("TEXT"), QStringLiteral("TEXT"), QStringLiteral("DOUBLE")};
        r.rows = {
            {QStringLiteral("north"), QStringLiteral("paid"), 100.0},
            {QStringLiteral("north"), QStringLiteral("paid"), 50.0},
            {QStringLiteral("north"), QStringLiteral("pending"), 25.0},
            {QStringLiteral("south"), QStringLiteral("paid"), 200.0},
            {QStringLiteral("south"), QStringLiteral("refund"), 30.0},
        };
        return r;
    }

private slots:
    void recommendsDimensionAndNumericMetric() {
        const auto spec = quesail::recommendPivotSpec(sampleSales());
        QCOMPARE(spec.rowColumns.size(), 1);
        QCOMPARE(spec.rowColumns.first(), 0); // region
        QCOMPARE(spec.valueColumn, 2);        // amount
        QCOMPARE(spec.agg, quesail::PivotAggregation::Sum);
    }

    void computesCrossTabWithTotalsAndExports() {
        quesail::PivotSpec spec;
        spec.rowColumns = {0};
        spec.pivotColumn = 1;
        spec.valueColumn = 2;
        spec.agg = quesail::PivotAggregation::Sum;
        spec.showRowTotals = true;
        spec.showColumnTotals = true;
        spec.sortByValueDesc = true;

        const auto res = quesail::computeResultPivot(sampleSales(), spec, QStringLiteral("orders"));
        QCOMPARE(res.groupCount, 2);
        // Columns: region, paid, pending, refund, 合计
        QCOMPARE(res.table.columns.size(), 5);
        // Rows: south (230), north (175), 总计 (405)
        QCOMPARE(res.table.rows.size(), 3);
        QCOMPARE(res.table.rows.at(0).at(0).toString(), QStringLiteral("south"));
        QCOMPARE(res.table.rows.at(0).at(1).toDouble(), 200.0);
        QCOMPARE(res.table.rows.at(0).at(4).toDouble(), 230.0);
        QCOMPARE(res.table.rows.at(1).at(0).toString(), QStringLiteral("north"));
        QCOMPARE(res.table.rows.at(1).at(1).toDouble(), 150.0);
        QCOMPARE(res.table.rows.at(2).at(4).toDouble(), 405.0);

        QVERIFY(res.equivalentSql.contains(QStringLiteral("GROUP BY region")));
        QVERIFY(res.equivalentSql.contains(QStringLiteral("FROM orders")));

        const QString md = quesail::pivotTableToMarkdown(res.table);
        QVERIFY(md.contains(QStringLiteral("| region | paid | pending | refund |")));
        QVERIFY(md.contains(QStringLiteral("| south | 200 |")));

        const QString csv = quesail::pivotTableToCsv(res.table);
        QVERIFY(csv.startsWith(QStringLiteral("region,paid,pending,refund,")));
        QVERIFY(csv.contains(QStringLiteral("south,200,")));
    }

    void computesCountDistinctWithoutPivotColumn() {
        quesail::PivotSpec spec;
        spec.rowColumns = {0};
        spec.pivotColumn = -1;
        spec.valueColumn = 1;
        spec.agg = quesail::PivotAggregation::CountDistinct;
        spec.showColumnTotals = false;

        const auto res = quesail::computeResultPivot(sampleSales(), spec);
        QCOMPARE(res.table.rows.size(), 2);
        QCOMPARE(res.table.columns.size(), 2);
        QCOMPARE(res.table.rows.at(0).at(1).toLongLong(), 2LL);
    }
};

QTEST_MAIN(ResultPivotTest)
#include "result_pivot_test.moc"
