// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/batch_object_rename.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/table_design.hpp"
#include "sqlite_fixture.hpp"

#include <QTemporaryDir>
#include <QTest>

using namespace quesail;

namespace {

CatalogNode tableNode(const QString &db, const QString &schema, const QString &name) {
    CatalogNode n;
    n.kind = QStringLiteral("table");
    n.database = db;
    n.schema = schema;
    n.object = name;
    n.name = name;
    return n;
}

CatalogNode objectNode(const QString &kind, const QString &db, const QString &schema, const QString &name) {
    CatalogNode n;
    n.kind = kind;
    n.database = db;
    n.schema = schema;
    n.object = name;
    n.name = name;
    return n;
}

} // namespace

class BatchObjectRenameTest final : public QObject {
    Q_OBJECT

private slots:
    void detectsConflictsAndDuplicates() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("app");

        const QVector<CatalogNode> nodes = {
            tableNode(QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("t1")),
            tableNode(QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("t2")),
        };

        // Duplicate target names
        const auto dup = planBatchObjectRename(
            profile, nodes, {QStringLiteral("same"), QStringLiteral("same")},
            {QStringLiteral("t1"), QStringLiteral("t2")});
        QVERIFY(dup.hasChanges);
        QVERIFY(dup.hasBlockingErrors);
        QCOMPARE(dup.rows[0].status, BatchRenameRowStatus::Conflict);
        QCOMPARE(dup.rows[1].status, BatchRenameRowStatus::Conflict);

        // Collision with unselected sibling
        const auto occupied = planBatchObjectRename(
            profile, nodes, {QStringLiteral("existing_tbl"), QStringLiteral("t2_new")},
            {QStringLiteral("t1"), QStringLiteral("t2"), QStringLiteral("existing_tbl")});
        QVERIFY(occupied.hasBlockingErrors);
        QCOMPARE(occupied.rows[0].status, BatchRenameRowStatus::Conflict);
        QCOMPARE(occupied.rows[1].status, BatchRenameRowStatus::Ready);
    }

    void reordersChainWithoutTempNames() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("app");

        const QVector<CatalogNode> nodes = {
            tableNode(QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("a")),
            tableNode(QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("b")),
        };
        const auto plan = planBatchObjectRename(
            profile, nodes, {QStringLiteral("b"), QStringLiteral("c")},
            {QStringLiteral("a"), QStringLiteral("b")});
        QVERIFY(plan.hasChanges);
        QVERIFY(!plan.hasBlockingErrors);
        QVERIFY(plan.hasChainReordering);
        QVERIFY(!plan.hasCycles);
        QCOMPARE(plan.steps.size(), 2);
        QCOMPARE(plan.steps[0].fromName, QStringLiteral("b"));
        QCOMPARE(plan.steps[0].toName, QStringLiteral("c"));
        QCOMPARE(plan.steps[1].fromName, QStringLiteral("a"));
        QCOMPARE(plan.steps[1].toName, QStringLiteral("b"));
        QCOMPARE(plan.rows[0].status, BatchRenameRowStatus::Reordered);
        QCOMPARE(plan.rows[1].status, BatchRenameRowStatus::Ready);
    }

    void mysqlTableSwapUsesSingleAtomicRenameTable() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = QStringLiteral("shop");

        const QVector<CatalogNode> nodes = {
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("a")),
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("b")),
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("c")),
        };
        // 3-way cycle: a -> b, b -> c, c -> a
        const auto plan = planBatchObjectRename(
            profile, nodes, {QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("a")},
            {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")});
        QVERIFY(!plan.hasBlockingErrors);
        QVERIFY(plan.hasCycles);
        QVERIFY(plan.usesAtomicMysqlSwap);
        QCOMPARE(plan.steps.size(), 1);
        QVERIFY(plan.steps[0].isAtomicMysqlTableSwap);
        const QString sql = plan.steps[0].sql;
        // Order must be: a -> tmp, c -> a, b -> c, tmp -> b (every target already freed)
        const int posA = sql.indexOf(QStringLiteral("`shop`.`a` TO `shop`.`qtmp_"));
        const int posC = sql.indexOf(QStringLiteral("`shop`.`c` TO `shop`.`a`"));
        const int posB = sql.indexOf(QStringLiteral("`shop`.`b` TO `shop`.`c`"));
        const int posTmp = sql.indexOf(QStringLiteral("` TO `shop`.`b`"));
        QVERIFY2(posA >= 0 && posC > posA && posB > posC && posTmp > posB, qPrintable(sql));
    }

    void rebuildSimulatedObjectsAllowedAndUseTempHop() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = QStringLiteral("shop");

        const QVector<CatalogNode> nodes = {
            objectNode(QStringLiteral("procedure"), QStringLiteral("shop"), {}, QStringLiteral("p1")),
            objectNode(QStringLiteral("procedure"), QStringLiteral("shop"), {}, QStringLiteral("p2")),
        };
        QVERIFY(supportsObjectBatchRename(profile.driver, nodes[0]));
        const auto plan = planBatchObjectRename(
            profile, nodes, {QStringLiteral("p2"), QStringLiteral("p1")},
            {QStringLiteral("p1"), QStringLiteral("p2")});
        QVERIFY(!plan.hasBlockingErrors);
        QVERIFY(plan.hasCycles);
        QVERIFY(!plan.usesAtomicMysqlSwap);
        QVERIFY(plan.usesRebuildSimulation);
        QCOMPARE(plan.steps.size(), 3);
        QVERIFY(plan.steps[0].isTempHop);
        QVERIFY(plan.steps[2].isTempHop);
        QVERIFY(plan.rows[0].tempName.size() <= 28);
    }

    void sqliteCaseOnlyRenameUsesTempHop() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        const QVector<CatalogNode> nodes = {
            tableNode({}, {}, QStringLiteral("users")),
        };
        const auto plan = planBatchObjectRename(
            profile, nodes, {QStringLiteral("Users")}, {QStringLiteral("users")});
        QVERIFY(!plan.hasBlockingErrors);
        QVERIFY(plan.hasCycles);
        QCOMPARE(plan.steps.size(), 2);
        QCOMPARE(plan.rows[0].status, BatchRenameRowStatus::CycleTempHop);
    }

    void sqliteExecutesSwapChainAndTableDesignRename() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-tmp");
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());

        const auto cancel = cancellation();
        {
            auto db = connectDatabase(profile);
            QVERIFY(db);
            QVERIFY(db->execute("CREATE TABLE t1 (id INTEGER PRIMARY KEY, val TEXT)", {}, cancel).error.isEmpty());
            QVERIFY(db->execute("CREATE TABLE t2 (id INTEGER PRIMARY KEY, val TEXT)", {}, cancel).error.isEmpty());
            QVERIFY(db->execute("INSERT INTO t1 VALUES (1, 'from_t1')", {}, cancel).error.isEmpty());
            QVERIFY(db->execute("INSERT INTO t2 VALUES (2, 'from_t2')", {}, cancel).error.isEmpty());
        }

        // Swap t1 <-> t2 end-to-end in SQLite transaction
        const QVector<CatalogNode> nodes = {
            tableNode(profile.database, {}, QStringLiteral("t1")),
            tableNode(profile.database, {}, QStringLiteral("t2")),
        };
        const auto swapPlan = planBatchObjectRename(
            profile, nodes, {QStringLiteral("t2"), QStringLiteral("t1")},
            {QStringLiteral("t1"), QStringLiteral("t2")});
        QVERIFY(!swapPlan.hasBlockingErrors);
        const auto swapRes = executeBatchObjectRename(profile, swapPlan, cancel);
        QVERIFY2(swapRes.error.isEmpty() && !swapRes.cancelled, qPrintable(swapRes.error));
        QCOMPARE(swapRes.succeeded, 3);
        {
            auto db = connectDatabase(profile);
            QCOMPARE(db->execute("SELECT val FROM t1", {}, cancel).rows.value(0).value(0).toString(), QStringLiteral("from_t2"));
            QCOMPARE(db->execute("SELECT val FROM t2", {}, cancel).rows.value(0).value(0).toString(), QStringLiteral("from_t1"));
        }

        // Table Design: conflict rejection when renaming t1 -> t2 (t2 already exists)
        TableDefinition before;
        {
            auto db = connectDatabase(profile);
            before = readTableDefinition(*db, profile, tableNode(profile.database, {}, QStringLiteral("t1")), cancel);
        }
        QVERIFY(before.exists);
        auto conflictDraft = before;
        conflictDraft.node.object = conflictDraft.node.name = QStringLiteral("t2");
        const auto conflictRes = applyTableChanges(profile, before, conflictDraft, cancel);
        QVERIFY(!conflictRes.error.isEmpty());
        QVERIFY(conflictRes.error.contains(QStringLiteral("t2")));

        // Table Design: add column AND rename t1 -> t1_renamed in one save
        auto draft = before;
        draft.node.object = draft.node.name = QStringLiteral("t1_renamed");
        TableColumn extra;
        extra.name = QStringLiteral("note");
        extra.type = QStringLiteral("TEXT");
        extra.nullable = true;
        draft.columns.push_back(extra);

        const auto ddl = tableChangeSql(profile, before, draft);
        QVERIFY(ddl.size() >= 2);
        QVERIFY(ddl.last().contains(QStringLiteral("RENAME TO")));
        const auto saveRes = applyTableChanges(profile, before, draft, cancel);
        QVERIFY2(saveRes.error.isEmpty() && !saveRes.cancelled, qPrintable(saveRes.error));
        QCOMPARE(saveRes.definition.node.object, QStringLiteral("t1_renamed"));
        QCOMPARE(saveRes.definition.columns.size(), 3);
    }

    void mysqlNonCycleBatchCoalescesIntoSingleRenameTable() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = QStringLiteral("shop");

        const QVector<CatalogNode> nodes = {
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("a")),
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("b")),
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("d")),
        };
        const auto plan = planBatchObjectRename(
            profile, nodes,
            QStringList{QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("e")},
            QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("d")});
        QVERIFY(!plan.hasBlockingErrors);
        QVERIFY(plan.hasChainReordering);
        QVERIFY(!plan.hasCycles);
        QVERIFY(!plan.usesAtomicMysqlSwap);
        QCOMPARE(int(plan.steps.size()), 1);
        QVERIFY(plan.steps[0].isAtomicMysqlTableSwap);
        QCOMPARE(int(plan.steps[0].atomicPairs.size()), 3);
        const QString sql = plan.steps[0].sql;
        const int posB = sql.indexOf(QStringLiteral("`shop`.`b` TO `shop`.`c`"));
        const int posA = sql.indexOf(QStringLiteral("`shop`.`a` TO `shop`.`b`"));
        const int posD = sql.indexOf(QStringLiteral("`shop`.`d` TO `shop`.`e`"));
        QVERIFY2(posB >= 0 && posA > posB && posD >= 0, qPrintable(sql));
    }

    void nonTransactionalBatchReusesSingleConnection() {
        struct MockRenameDb final : Database {
            QStringList executed;
            QString serverVersion() override { return QStringLiteral("8.0"); }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                executed.push_back(sql);
                return {};
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                                     QueryLimits lim, const Cancellation &cancel) override {
                return execute(sql, lim, cancel);
            }
            QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &,
                                     QueryLimits, const Cancellation &) override {
                return {};
            }
        };

        // Dameng: 4 tables execute on the single injected connection.
        ConnectionProfile dm;
        dm.driver = DatabaseKind::Dameng;
        const QVector<CatalogNode> dmNodes = {
            tableNode({}, QStringLiteral("APP"), QStringLiteral("T1")),
            tableNode({}, QStringLiteral("APP"), QStringLiteral("T2")),
            tableNode({}, QStringLiteral("APP"), QStringLiteral("T3")),
            tableNode({}, QStringLiteral("APP"), QStringLiteral("T4")),
        };
        const auto dmPlan = planBatchObjectRename(
            dm, dmNodes,
            QStringList{QStringLiteral("N1"), QStringLiteral("N2"), QStringLiteral("N3"), QStringLiteral("N4")},
            QStringList{QStringLiteral("T1"), QStringLiteral("T2"), QStringLiteral("T3"), QStringLiteral("T4")});
        MockRenameDb dmDb;
        const auto dmRes = executeBatchObjectRename(dmDb, dm, dmPlan, cancellation());
        QVERIFY2(dmRes.error.isEmpty() && !dmRes.cancelled, qPrintable(dmRes.error));
        QCOMPARE(dmRes.succeeded, 4);
        QCOMPARE(int(dmDb.executed.size()), 4);
        QCOMPARE(int(dmRes.appliedRenames.size()), 4);

        // MySQL: 3 non-cycle tables coalesce into 1 RENAME TABLE statement.
        ConnectionProfile my;
        my.driver = DatabaseKind::MySQL;
        my.database = QStringLiteral("shop");
        const QVector<CatalogNode> myNodes = {
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("a")),
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("b")),
            tableNode(QStringLiteral("shop"), {}, QStringLiteral("d")),
        };
        const auto myPlan = planBatchObjectRename(
            my, myNodes,
            QStringList{QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("e")},
            QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("d")});
        MockRenameDb myDb;
        const auto myRes = executeBatchObjectRename(myDb, my, myPlan, cancellation());
        QVERIFY2(myRes.error.isEmpty() && !myRes.cancelled, qPrintable(myRes.error));
        QCOMPARE(myRes.succeeded, 1);
        QCOMPARE(int(myDb.executed.size()), 1);
        QCOMPARE(int(myRes.appliedRenames.size()), 3);
    }
};

QTEST_MAIN(BatchObjectRenameTest)
#include "batch_object_rename_test.moc"
