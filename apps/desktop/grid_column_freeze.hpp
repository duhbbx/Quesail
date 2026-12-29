// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QVector>

class QAbstractItemModel;
class QMenu;
class QTableView;
class QWidget;

namespace quesail::ui {

class GridColumnFreezeController final : public QObject {
    Q_OBJECT

public:
    explicit GridColumnFreezeController(QTableView *grid);
    ~GridColumnFreezeController() override = default;

    void pinColumn(int logicalColumn);
    void unpinColumn(int logicalColumn);
    void pinColumnsUpToVisual(int logicalColumn);
    void clearPinnedColumns();
    bool isColumnPinned(int logicalColumn) const;
    const QVector<int> &pinnedColumns() const { return pinnedColumns_; }
    QTableView *frozenOverlay() const;

    void restoreFromSettings();
    void syncFromGrid();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void connectModelSignals(QAbstractItemModel *model);
    void updateFrozenGeometry();
    void applyOverlayTheme();
    void reorderPinnedColumnsToFront();
    void saveToSettings() const;
    QString settingsKey() const;
    int firstUnpinnedHorizontalLimit() const;

    QPointer<QTableView> grid_;
    QPointer<QTableView> frozenView_;
    QPointer<QWidget> divider_;
    QPointer<QAbstractItemModel> connectedModel_;
    QVector<int> pinnedColumns_;
    bool syncingWidth_ = false;
    bool syncingScroll_ = false;
    bool reordering_ = false;
    bool restoring_ = false;
};

GridColumnFreezeController *ensureGridColumnFreeze(QTableView *grid);
GridColumnFreezeController *gridColumnFreezeController(const QTableView *grid);
void appendGridColumnFreezeMenuActions(QMenu &menu, QTableView *grid, int logicalColumn);

} // namespace quesail::ui
