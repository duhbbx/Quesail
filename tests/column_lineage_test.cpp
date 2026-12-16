#include "quesail/column_lineage.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/types.hpp"
#include <QtTest>
#include <cmath>

using namespace quesail;

namespace {

const ColumnLineageNode *findNode(const ColumnLineageGraph &g,
                                  LineageNodeKind kind,
                                  const QString &scope,
                                  const QString &col) {
    for (const auto &n : g.nodes) {
        if (n.kind == kind &&
            n.tableOrScope.compare(scope, Qt::CaseInsensitive) == 0 &&
            n.columnName.compare(col, Qt::CaseInsensitive) == 0) {
            return &n;
        }
    }
    return nullptr;
}

bool hasEdge(const ColumnLineageGraph &g,
             const QString &fromId,
             const QString &toId,
             const QString &transformContains = {}) {
    for (const auto &e : g.edges) {
        if (e.fromNodeId == fromId && e.toNodeId == toId) {
            if (transformContains.isEmpty() ||
                e.transform.contains(transformContains, Qt::CaseInsensitive)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

class ColumnLineageTest : public QObject {
    Q_OBJECT
private slots:
    void selectJoinAliasesAndAggregates();
    void withCtePropagation();
    void insertIntoSelectMapping();
    void createViewAsSelectMapping();
    void selectStarAndUnknownExpressions();
    void estimatedPlanJsonRoundTripAndDiff();
    void relMetadataLineageAlignment();
};

#ifndef Q_MOC_RUN

void ColumnLineageTest::selectJoinAliasesAndAggregates() {
    const QString sql = QStringLiteral(
        "SELECT a.id AS user_id, b.amount * 2 AS doubled, COUNT(*) AS cnt "
        "FROM users a JOIN orders b ON a.id = b.user_id");
    const auto g = analyzeColumnLineage(sql, DatabaseKind::PostgreSQL);

    const auto *srcUsersId = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("users"), QStringLiteral("id"));
    const auto *srcOrdersAmount = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("orders"), QStringLiteral("amount"));
    const auto *outUserId = findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("user_id"));
    const auto *outDoubled = findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("doubled"));
    const auto *outCnt = findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("cnt"));

    QVERIFY(srcUsersId != nullptr);
    QVERIFY(srcOrdersAmount != nullptr);
    QVERIFY(outUserId != nullptr);
    QVERIFY(outDoubled != nullptr);
    QVERIFY(outCnt != nullptr);

    QVERIFY(hasEdge(g, srcUsersId->id, outUserId->id, QStringLiteral("alias")));
    QVERIFY(hasEdge(g, srcOrdersAmount->id, outDoubled->id, QStringLiteral("expression")));
    QVERIFY(outUserId->layer > srcUsersId->layer);

    bool foundCountEdge = false;
    for (const auto &e : g.edges) {
        if (e.toNodeId == outCnt->id && e.transform.contains(QStringLiteral("COUNT"), Qt::CaseInsensitive))
            foundCountEdge = true;
    }
    QVERIFY(foundCountEdge);
}

void ColumnLineageTest::withCtePropagation() {
    const QString sql = QStringLiteral(
        "WITH cte AS (SELECT u.id, u.email FROM users u) "
        "SELECT c.id, c.email AS user_email FROM cte c");
    const auto g = analyzeColumnLineage(sql, DatabaseKind::PostgreSQL);

    const auto *srcId = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("users"), QStringLiteral("id"));
    const auto *srcEmail = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("users"), QStringLiteral("email"));
    const auto *cteId = findNode(g, LineageNodeKind::Cte, QStringLiteral("cte"), QStringLiteral("id"));
    const auto *cteEmail = findNode(g, LineageNodeKind::Cte, QStringLiteral("cte"), QStringLiteral("email"));
    const auto *outId = findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("id"));
    const auto *outEmail = findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("user_email"));

    QVERIFY(srcId != nullptr);
    QVERIFY(srcEmail != nullptr);
    QVERIFY(cteId != nullptr);
    QVERIFY(cteEmail != nullptr);
    QVERIFY(outId != nullptr);
    QVERIFY(outEmail != nullptr);

    QVERIFY(hasEdge(g, srcId->id, cteId->id, QStringLiteral("direct")));
    QVERIFY(hasEdge(g, srcEmail->id, cteEmail->id, QStringLiteral("direct")));
    QVERIFY(hasEdge(g, cteId->id, outId->id, QStringLiteral("direct")));
    QVERIFY(hasEdge(g, cteEmail->id, outEmail->id, QStringLiteral("alias")));
    QVERIFY(srcId->layer < cteId->layer);
    QVERIFY(cteId->layer < outId->layer);
}

void ColumnLineageTest::insertIntoSelectMapping() {
    const QString sql = QStringLiteral(
        "INSERT INTO target (c1, c2) SELECT s.a, s.b + 10 FROM src s");
    const auto g = analyzeColumnLineage(sql, DatabaseKind::PostgreSQL);

    const auto *srcA = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("src"), QStringLiteral("a"));
    const auto *srcB = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("src"), QStringLiteral("b"));
    const auto *tgtC1 = findNode(g, LineageNodeKind::TargetTable, QStringLiteral("target"), QStringLiteral("c1"));
    const auto *tgtC2 = findNode(g, LineageNodeKind::TargetTable, QStringLiteral("target"), QStringLiteral("c2"));

    QVERIFY(srcA != nullptr);
    QVERIFY(srcB != nullptr);
    QVERIFY(tgtC1 != nullptr);
    QVERIFY(tgtC2 != nullptr);

    QVERIFY(hasEdge(g, srcA->id, tgtC1->id));
    QVERIFY(hasEdge(g, srcB->id, tgtC2->id, QStringLiteral("expression")));
}

void ColumnLineageTest::createViewAsSelectMapping() {
    const QString sql = QStringLiteral(
        "CREATE OR REPLACE VIEW v_user_orders AS "
        "SELECT u.id AS uid, SUM(o.amount) AS total_amt "
        "FROM users u JOIN orders o ON u.id = o.user_id GROUP BY u.id");
    const auto g = analyzeColumnLineage(sql, DatabaseKind::PostgreSQL);

    const auto *srcUid = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("users"), QStringLiteral("id"));
    const auto *srcAmt = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("orders"), QStringLiteral("amount"));
    const auto *viewUid = findNode(g, LineageNodeKind::TargetTable, QStringLiteral("v_user_orders"), QStringLiteral("uid"));
    const auto *viewTot = findNode(g, LineageNodeKind::TargetTable, QStringLiteral("v_user_orders"), QStringLiteral("total_amt"));

    QVERIFY(srcUid != nullptr);
    QVERIFY(srcAmt != nullptr);
    QVERIFY(viewUid != nullptr);
    QVERIFY(viewTot != nullptr);

    QVERIFY(hasEdge(g, srcUid->id, viewUid->id, QStringLiteral("alias")));
    QVERIFY(hasEdge(g, srcAmt->id, viewTot->id, QStringLiteral("SUM")));
}

void ColumnLineageTest::selectStarAndUnknownExpressions() {
    const auto gStar = analyzeColumnLineage(QStringLiteral("SELECT * FROM users"), DatabaseKind::MySQL);
    QVERIFY(!gStar.warnings.isEmpty());
    bool hasUnknown = false;
    for (const auto &n : gStar.nodes) {
        if (n.kind == LineageNodeKind::Unknown)
            hasUnknown = true;
    }
    QVERIFY(hasUnknown);

    // Ambiguous unqualified column across multi-table join without catalog metadata
    const auto gAmb = analyzeColumnLineage(
        QStringLiteral("SELECT status FROM orders JOIN customers ON orders.customer_id = customers.id"),
        DatabaseKind::PostgreSQL);
    QVERIFY(!gAmb.warnings.isEmpty());
    bool hasAmbiguousUnknown = false;
    for (const auto &n : gAmb.nodes) {
        if (n.kind == LineageNodeKind::Unknown && n.columnName == QStringLiteral("status"))
            hasAmbiguousUnknown = true;
    }
    QVERIFY(hasAmbiguousUnknown);
}

void ColumnLineageTest::estimatedPlanJsonRoundTripAndDiff() {
    // 1. Round-trip via decodeEstimatedPlan -> estimatedPlanJson -> parseEstimatedPlanJson
    QueryResult beforeRaw;
    beforeRaw.columns = {QStringLiteral("plan")};
    beforeRaw.rows = {{QStringLiteral(
        R"PLAN([{"Plan":{"Node Type":"Hash Join","Plan Rows":1000,"Startup Cost":10,"Total Cost":450.0,"Plans":[{"Node Type":"Seq Scan","Schema":"public","Relation Name":"orders","Alias":"o","Plan Rows":50000,"Total Cost":300.0},{"Node Type":"Sort","Plan Rows":1000,"Total Cost":120.0}]}}])PLAN")}};
    const EstimatedPlan decodedBefore = decodeEstimatedPlan(DatabaseKind::PostgreSQL, beforeRaw);
    QVERIFY2(decodedBefore.complete, qPrintable(decodedBefore.warning));

    const QByteArray exportedJson = estimatedPlanJson(decodedBefore);
    const EstimatedPlan reparsedBefore = parseEstimatedPlanJson(exportedJson);
    QVERIFY2(reparsedBefore.complete, qPrintable(reparsedBefore.warning));
    QCOMPARE(reparsedBefore.driver, DatabaseKind::PostgreSQL);
    QCOMPARE(reparsedBefore.nodes.size(), 3);
    QCOMPARE(reparsedBefore.roots, (QVector<int>{0}));
    QCOMPARE(*reparsedBefore.nodes[0].totalCost, 450.0);
    QCOMPARE(reparsedBefore.nodes[1].object, QStringLiteral("public.orders"));

    // 2. Parse native PostgreSQL JSON directly for "after" plan:
    //    - Hash Join cost 450 -> 200 (Improved)
    //    - Seq Scan(public.orders) removed, replaced by Index Scan(public.orders, idx_orders_uid) (Added)
    //    - Sort cost 120 -> 150 (Regressed)
    //    - Limit added (Added)
    const QByteArray afterNativeJson = R"PLAN([{
      "Plan": {
        "Node Type": "Hash Join",
        "Plan Rows": 400,
        "Total Cost": 200.0,
        "Plans": [
          {
            "Node Type": "Index Scan",
            "Schema": "public",
            "Relation Name": "orders",
            "Index Name": "idx_orders_uid",
            "Plan Rows": 400,
            "Total Cost": 25.0
          },
          {
            "Node Type": "Sort",
            "Plan Rows": 1000,
            "Total Cost": 150.0
          },
          {
            "Node Type": "Limit",
            "Plan Rows": 100,
            "Total Cost": 5.0
          }
        ]
      }
    }])PLAN";
    const EstimatedPlan parsedAfter = parseEstimatedPlanJson(afterNativeJson);
    QVERIFY2(parsedAfter.complete, qPrintable(parsedAfter.warning));
    QCOMPARE(parsedAfter.nodes.size(), 4);

    const PlanDiffResult diff = compareEstimatedPlans(reparsedBefore, parsedAfter);
    QCOMPARE(diff.improvedCount, 1);
    QCOMPARE(diff.regressedCount, 1);
    QCOMPARE(diff.removedCount, 1);
    QCOMPARE(diff.addedCount, 2);
    QVERIFY(diff.beforeTotalCost && *diff.beforeTotalCost == 450.0);
    QVERIFY(diff.afterTotalCost && *diff.afterTotalCost == 200.0);
    QVERIFY(!diff.summary.isEmpty());

    bool foundImprovedJoin = false;
    bool foundRegressedSort = false;
    for (const auto &d : diff.diffs) {
        if (d.operation == QStringLiteral("Hash Join") && d.status == PlanDiffStatus::Improved) {
            foundImprovedJoin = true;
            QVERIFY(d.costDeltaPct && std::abs(*d.costDeltaPct - (-55.5555)) < 0.1);
        }
        if (d.operation == QStringLiteral("Sort") && d.status == PlanDiffStatus::Regressed) {
            foundRegressedSort = true;
            QVERIFY(d.costDeltaPct && std::abs(*d.costDeltaPct - 25.0) < 0.1);
        }
    }
    QVERIFY(foundImprovedJoin);
    QVERIFY(foundRegressedSort);
}

void ColumnLineageTest::relMetadataLineageAlignment() {
    const QString sql = QStringLiteral(
        "WITH base AS (SELECT id, total_amount FROM app.orders WHERE status = 'paid') "
        "SELECT b.id AS order_id, b.total_amount * 1.1 AS taxed_total FROM base b");
    const auto g = analyzeColumnLineage(sql, DatabaseKind::PostgreSQL);
    QVERIFY(findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("order_id")) != nullptr);
    QVERIFY(findNode(g, LineageNodeKind::Output, QStringLiteral("output"), QStringLiteral("taxed_total")) != nullptr);
    const auto *srcId = findNode(g, LineageNodeKind::SourceTable, QStringLiteral("app.orders"), QStringLiteral("id"));
    QVERIFY(srcId != nullptr);
}

#endif

QTEST_GUILESS_MAIN(ColumnLineageTest)
#include "column_lineage_test.moc"
