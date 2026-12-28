// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/data_staging_sql.hpp"

#include <QtTest>

class DataStagingSqlTest final : public QObject {
    Q_OBJECT

private slots:
    void generatesInsertUpdateDeleteAndRespectsCap() {
        quesail::TableDefinition schema;
        schema.node.schema = QStringLiteral("public");
        schema.node.object = QStringLiteral("orders");

        quesail::TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.primaryKey = true;
        quesail::TableColumn nameCol;
        nameCol.name = QStringLiteral("customer");
        quesail::TableColumn amountCol;
        amountCol.name = QStringLiteral("amount");
        schema.columns = {idCol, nameCol, amountCol};

        QVector<quesail::DataRowChange> rows;

        // Row 0: Clean (ignored)
        quesail::DataRowChange clean;
        clean.state = quesail::DataRowState::Clean;
        clean.original = clean.values = QVector<QVariant>{1, QStringLiteral("Alice"), 100};
        rows.append(clean);

        // Row 1: Inserted
        quesail::DataRowChange ins;
        ins.state = quesail::DataRowState::Inserted;
        ins.values = QVector<QVariant>{2, QStringLiteral("O'Brien"), 250.5};
        ins.touched = {0, 1, 2};
        rows.append(ins);

        // Row 2: Modified
        quesail::DataRowChange mod;
        mod.state = quesail::DataRowState::Modified;
        mod.original = QVector<QVariant>{3, QStringLiteral("Carol"), 50};
        mod.values = QVector<QVariant>{3, QStringLiteral("Carol"), 99};
        mod.touched = {2};
        rows.append(mod);

        // Row 3: Deleted
        quesail::DataRowChange del;
        del.state = quesail::DataRowState::Deleted;
        del.original = del.values = QVector<QVariant>{4, QStringLiteral("Dave"), 10};
        rows.append(del);

        const auto preview = quesail::buildStagedChangesPreview(quesail::DatabaseKind::PostgreSQL, schema, rows);
        QCOMPARE(preview.insertedCount, 1);
        QCOMPARE(preview.updatedCount, 1);
        QCOMPARE(preview.deletedCount, 1);
        QVERIFY(!preview.truncated);
        QCOMPARE(preview.items.size(), 3);

        QCOMPARE(preview.items.at(0).modelRow, 1);
        QVERIFY(preview.items.at(0).sql.contains(QStringLiteral("INSERT INTO")));
        QVERIFY(preview.items.at(0).sql.contains(QStringLiteral("'O''Brien'")));

        QCOMPARE(preview.items.at(1).modelRow, 2);
        QCOMPARE(preview.items.at(1).keySummary, QStringLiteral("id=3"));
        QVERIFY(preview.items.at(1).sql.contains(QStringLiteral("UPDATE")));
        QVERIFY(preview.items.at(1).sql.contains(QStringLiteral("WHERE \"id\" = 3")));
        QCOMPARE(preview.items.at(1).fieldDiffs.size(), 1);
        QCOMPARE(preview.items.at(1).fieldDiffs.at(0).oldValueText, QStringLiteral("50"));
        QCOMPARE(preview.items.at(1).fieldDiffs.at(0).newValueText, QStringLiteral("99"));

        QCOMPARE(preview.items.at(2).modelRow, 3);
        QVERIFY(preview.items.at(2).sql.contains(QStringLiteral("DELETE FROM")));
        QVERIFY(preview.items.at(2).sql.contains(QStringLiteral("WHERE \"id\" = 4")));

        const auto capped = quesail::buildStagedChangesPreview(quesail::DatabaseKind::PostgreSQL, schema, rows, 2);
        QVERIFY(capped.truncated);
        QCOMPARE(capped.items.size(), 2);
    }
};

QTEST_MAIN(DataStagingSqlTest)
#include "data_staging_sql_test.moc"
