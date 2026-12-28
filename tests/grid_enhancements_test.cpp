// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cell_inspector_drawer.hpp"
#include "data_staging_drawer.hpp"
#include "grid_column_freeze.hpp"

#include <QStandardItemModel>
#include <QTableView>
#include <QtTest>

class GridEnhancementsTest final : public QObject {
    Q_OBJECT

private slots:
    void freezeControllerPinsAndUnpinsColumns() {
        QStandardItemModel model(4, 5);
        for (int c = 0; c < 5; ++c)
            model.setHeaderData(c, Qt::Horizontal, QStringLiteral("col_%1").arg(c));
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 5; ++c)
                model.setItem(r, c, new QStandardItem(QStringLiteral("r%1c%2").arg(r).arg(c)));

        QTableView grid;
        grid.resize(640, 240);
        grid.setModel(&model);
        grid.show();

        auto *ctrl = quesail::ui::ensureGridColumnFreeze(&grid);
        QVERIFY(ctrl != nullptr);
        QVERIFY(ctrl->pinnedColumns().isEmpty());

        ctrl->pinColumn(3);
        QVERIFY(ctrl->isColumnPinned(3));
        QCOMPARE(ctrl->pinnedColumns(), QVector<int>{3});
        QVERIFY(ctrl->frozenOverlay() != nullptr);
        QVERIFY(ctrl->frozenOverlay()->isVisible());
        QVERIFY(!ctrl->frozenOverlay()->isColumnHidden(3));
        QVERIFY(ctrl->frozenOverlay()->isColumnHidden(1));

        ctrl->unpinColumn(3);
        QVERIFY(ctrl->pinnedColumns().isEmpty());
        QVERIFY(!ctrl->frozenOverlay()->isVisible());
    }

    void stagingDrawerReflectsCheckedSubset() {
        quesail::TableDefinition schema;
        schema.node.object = QStringLiteral("items");
        quesail::TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.primaryKey = true;
        quesail::TableColumn valCol;
        valCol.name = QStringLiteral("val");
        schema.columns = {idCol, valCol};

        quesail::DataRowChange mod1;
        mod1.state = quesail::DataRowState::Modified;
        mod1.original = QVector<QVariant>{1, QStringLiteral("a")};
        mod1.values = QVector<QVariant>{1, QStringLiteral("b")};
        mod1.touched = {1};

        quesail::DataRowChange del1;
        del1.state = quesail::DataRowState::Deleted;
        del1.original = del1.values = QVector<QVariant>{2, QStringLiteral("c")};

        quesail::ui::DataStagingDrawer drawer;
        drawer.updatePreview(quesail::DatabaseKind::SQLite, schema, {mod1, del1});
        QCOMPARE(drawer.pendingRowCount(), 2);
        QCOMPARE(drawer.selectedModelRows().size(), 2);
    }

    void cellInspectorEnablesSmartAndGeoTabs() {
        quesail::ui::CellInspectorDrawer drawer;
        drawer.inspectRow(QStringList{QStringLiteral("created_at"), QStringLiteral("geom")},
                          QVector<QVariant>{QVariant(qint64(1700000000LL)),
                                            QVariant(QStringLiteral("POINT(116.397 39.908)"))},
                          0);
        QVERIFY(drawer.hasSmartDecode());
        QVERIFY(!drawer.hasGeoPreview());

        drawer.inspectRow(QStringList{QStringLiteral("created_at"), QStringLiteral("geom")},
                          QVector<QVariant>{QVariant(qint64(1700000000LL)),
                                            QVariant(QStringLiteral("POINT(116.397 39.908)"))},
                          1);
        QVERIFY(drawer.hasGeoPreview());
        QVERIFY(!drawer.hasSmartDecode());
    }
};

QTEST_MAIN(GridEnhancementsTest)
#include "grid_enhancements_test.moc"
