// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "grid_column_freeze.hpp"
#include "components.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemModel>
#include <QAbstractSlider>
#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QMenu>
#include <QPaintEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSettings>
#include <QTableView>
#include <QTimer>
#include <QWidget>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr const char *kFreezeControllerProp = "quesailColumnFreezeController";
constexpr const char *kSettingsGroup = "grid_frozen_columns";

class FrozenBorderOverlay final : public QWidget {
public:
    explicit FrozenBorderOverlay(QWidget *parent) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setFocusPolicy(Qt::NoFocus);
        hide();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const auto &c = quesail::activeThemeSpec().colors;
        p.fillRect(rect(), QColor(c.border));
    }
};

class FrozenGridOverlay final : public QTableView {
public:
    explicit FrozenGridOverlay(QTableView *owner) : QTableView(owner), owner_(owner) {
        setObjectName(QStringLiteral("frozenColumnOverlay"));
        setProperty("quesailDisableAutoFit", true); // autofit-allow: frozen overlay mirrors owner grid column widths
        setFocusPolicy(Qt::NoFocus);
        setFrameShape(QFrame::NoFrame);
        setEditTriggers(QAbstractItemView::NoEditTriggers);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        setSelectionBehavior(QAbstractItemView::SelectItems);
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setAlternatingRowColors(true);
        setWordWrap(false);
        setSortingEnabled(false);
        setContextMenuPolicy(Qt::CustomContextMenu);
        verticalHeader()->hide();
        horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        horizontalHeader()->setStretchLastSection(false);
        horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        horizontalHeader()->setHighlightSections(false);
        horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
        horizontalHeader()->setSectionsMovable(false);
    }

protected:
    void wheelEvent(QWheelEvent *event) override {
        if (owner_ && owner_->verticalScrollBar()) {
            QCoreApplication::sendEvent(owner_->viewport(), event);
            return;
        }
        QTableView::wheelEvent(event);
    }

private:
    QPointer<QTableView> owner_;
};

} // namespace

GridColumnFreezeController::GridColumnFreezeController(QTableView *grid)
    : QObject(grid), grid_(grid) {
    if (!grid_)
        return;

    grid_->setProperty(kFreezeControllerProp, QVariant::fromValue(static_cast<QObject *>(this)));
    frozenView_ = new FrozenGridOverlay(grid_);
    divider_ = new FrozenBorderOverlay(grid_);

    if (grid_->viewport())
        grid_->viewport()->stackUnder(frozenView_);
    frozenView_->stackUnder(divider_);
    frozenView_->hide();
    divider_->hide();

    // Forward overlay context menus and double clicks to the primary grid.
    connect(frozenView_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!grid_ || !frozenView_)
            return;
        const QPoint mapped = grid_->viewport()->mapFromGlobal(frozenView_->viewport()->mapToGlobal(pos));
        emit grid_->customContextMenuRequested(mapped);
    });
    connect(frozenView_->horizontalHeader(), &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!grid_ || !frozenView_)
            return;
        const int logical = frozenView_->horizontalHeader()->logicalIndexAt(pos);
        if (logical < 0)
            return;
        const QPoint mapped = grid_->horizontalHeader()->mapFromGlobal(
            frozenView_->horizontalHeader()->mapToGlobal(pos));
        // If the primary header has a custom context menu, emit at a coordinate pointing to that column.
        const int mainVisual = grid_->horizontalHeader()->visualIndex(logical);
        const int mainX = grid_->horizontalHeader()->sectionViewportPosition(logical) + 4;
        Q_UNUSED(mainVisual);
        emit grid_->horizontalHeader()->customContextMenuRequested(
            QPoint(mainX >= 0 ? mainX : mapped.x(), pos.y()));
    });
    connect(frozenView_, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        if (grid_)
            emit grid_->doubleClicked(index);
    });
    connect(frozenView_->horizontalHeader(), &QHeaderView::sectionClicked, this, [this](int logical) {
        if (grid_ && grid_->horizontalHeader())
            emit grid_->horizontalHeader()->sectionClicked(logical);
    });
    connect(frozenView_->horizontalHeader(), &QHeaderView::sectionResized, this, [this](int logical, int, int newSize) {
        if (syncingWidth_ || !grid_ || !pinnedColumns_.contains(logical))
            return;
        syncingWidth_ = true;
        grid_->setColumnWidth(logical, newSize);
        syncingWidth_ = false;
        updateFrozenGeometry();
    });

    if (auto *mh = grid_->horizontalHeader()) {
        connect(mh, &QHeaderView::sectionResized, this, [this](int logical, int, int newSize) {
            if (syncingWidth_ || !frozenView_ || !pinnedColumns_.contains(logical))
                return;
            syncingWidth_ = true;
            frozenView_->setColumnWidth(logical, newSize);
            syncingWidth_ = false;
            updateFrozenGeometry();
        });
        connect(mh, &QHeaderView::sectionMoved, this, [this] {
            if (!reordering_ && !pinnedColumns_.isEmpty())
                QTimer::singleShot(0, this, [this] { syncFromGrid(); });
        });
    }

    if (auto *mv = grid_->verticalHeader()) {
        connect(mv, &QHeaderView::sectionResized, this, [this](int logical, int, int newSize) {
            if (frozenView_ && logical >= 0 && !pinnedColumns_.isEmpty())
                frozenView_->setRowHeight(logical, newSize);
        });
    }

    if (auto *vsb = grid_->verticalScrollBar(); vsb && frozenView_->verticalScrollBar()) {
        connect(vsb, &QAbstractSlider::valueChanged, this, [this](int value) {
            if (syncingScroll_ || !frozenView_ || !frozenView_->verticalScrollBar())
                return;
            syncingScroll_ = true;
            frozenView_->verticalScrollBar()->setValue(value);
            syncingScroll_ = false;
        });
        connect(frozenView_->verticalScrollBar(), &QAbstractSlider::valueChanged, this, [this](int value) {
            if (syncingScroll_ || !grid_ || !grid_->verticalScrollBar())
                return;
            syncingScroll_ = true;
            grid_->verticalScrollBar()->setValue(value);
            syncingScroll_ = false;
        });
    }

    grid_->installEventFilter(this);
    if (grid_->horizontalHeader())
        grid_->horizontalHeader()->installEventFilter(this);

    bindThemeRefresh(grid_, [this] { applyOverlayTheme(); });
    applyOverlayTheme();
    connectModelSignals(grid_->model());
}

void GridColumnFreezeController::connectModelSignals(QAbstractItemModel *model) {
    if (connectedModel_ == model)
        return;
    if (connectedModel_)
        disconnect(connectedModel_, nullptr, this, nullptr);
    connectedModel_ = model;
    if (!connectedModel_)
        return;
    connect(connectedModel_, &QAbstractItemModel::modelReset, this, [this] {
        restoreFromSettings();
        syncFromGrid();
    });
    connect(connectedModel_, &QAbstractItemModel::layoutChanged, this, [this] {
        syncFromGrid();
    });
    connect(connectedModel_, &QAbstractItemModel::columnsInserted, this, [this] {
        syncFromGrid();
    });
    connect(connectedModel_, &QAbstractItemModel::columnsRemoved, this, [this] {
        syncFromGrid();
    });
}

bool GridColumnFreezeController::eventFilter(QObject *watched, QEvent *event) {
    if (watched == grid_ && event) {
        switch (event->type()) {
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::LayoutRequest:
            updateFrozenGeometry();
            break;
        case QEvent::StyleChange:
        case QEvent::PaletteChange:
        case QEvent::ApplicationPaletteChange:
            applyOverlayTheme();
            break;
        default:
            break;
        }
    } else if (grid_ && watched == grid_->horizontalHeader() && event) {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show)
            updateFrozenGeometry();
    }
    return QObject::eventFilter(watched, event);
}

QTableView *GridColumnFreezeController::frozenOverlay() const {
    return frozenView_;
}

bool GridColumnFreezeController::isColumnPinned(int logicalColumn) const {
    return pinnedColumns_.contains(logicalColumn);
}

void GridColumnFreezeController::pinColumn(int logicalColumn) {
    if (!grid_ || !grid_->model())
        return;
    if (logicalColumn < 0 || logicalColumn >= grid_->model()->columnCount())
        return;
    if (!pinnedColumns_.contains(logicalColumn))
        pinnedColumns_.append(logicalColumn);
    reorderPinnedColumnsToFront();
    saveToSettings();
    syncFromGrid();
}

void GridColumnFreezeController::unpinColumn(int logicalColumn) {
    if (!pinnedColumns_.removeAll(logicalColumn))
        return;
    saveToSettings();
    syncFromGrid();
}

void GridColumnFreezeController::pinColumnsUpToVisual(int logicalColumn) {
    if (!grid_ || !grid_->model() || !grid_->horizontalHeader())
        return;
    auto *header = grid_->horizontalHeader();
    const int targetVisual = header->visualIndex(logicalColumn);
    if (targetVisual < 0)
        return;
    QVector<int> next;
    for (int v = 0; v <= targetVisual; ++v) {
        const int logical = header->logicalIndex(v);
        if (logical >= 0 && !grid_->isColumnHidden(logical))
            next.append(logical);
    }
    pinnedColumns_ = next;
    reorderPinnedColumnsToFront();
    saveToSettings();
    syncFromGrid();
}

void GridColumnFreezeController::clearPinnedColumns() {
    if (pinnedColumns_.isEmpty())
        return;
    pinnedColumns_.clear();
    saveToSettings();
    syncFromGrid();
}

void GridColumnFreezeController::reorderPinnedColumnsToFront() {
    if (!grid_ || !grid_->horizontalHeader() || reordering_)
        return;
    auto *header = grid_->horizontalHeader();
    reordering_ = true;
    int targetVisual = 0;
    for (int i = 0; i < pinnedColumns_.size(); ++i) {
        const int logical = pinnedColumns_.at(i);
        const int curVisual = header->visualIndex(logical);
        if (curVisual >= 0 && curVisual != targetVisual)
            header->moveSection(curVisual, targetVisual);
        if (curVisual >= 0)
            ++targetVisual;
    }
    reordering_ = false;
}

QString GridColumnFreezeController::settingsKey() const {
    if (!grid_)
        return {};
    return grid_->property("quesailColumnOrderKey").toString().trimmed();
}

void GridColumnFreezeController::saveToSettings() const {
    const QString key = settingsKey();
    if (key.isEmpty() || !grid_ || !grid_->model())
        return;
    QStringList names;
    for (int i = 0; i < pinnedColumns_.size(); ++i) {
        const int col = pinnedColumns_.at(i);
        if (col < 0 || col >= grid_->model()->columnCount())
            continue;
        QString name = grid_->model()->headerData(col, Qt::Horizontal, Qt::UserRole).toString().trimmed();
        if (name.isEmpty())
            name = grid_->model()->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
        if (!name.isEmpty())
            names.append(name);
    }
    QSettings settings;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    if (names.isEmpty())
        settings.remove(key);
    else
        settings.setValue(key, names);
    settings.endGroup();
}

void GridColumnFreezeController::restoreFromSettings() {
    if (restoring_ || !grid_ || !grid_->model())
        return;
    const QString key = settingsKey();
    if (key.isEmpty())
        return;
    QSettings settings;
    settings.beginGroup(QLatin1String(kSettingsGroup));
    const QStringList savedNames = settings.value(key).toStringList();
    settings.endGroup();
    if (savedNames.isEmpty())
        return;

    auto *model = grid_->model();
    QVector<int> matched;
    for (int i = 0; i < savedNames.size(); ++i) {
        const QString &target = savedNames.at(i);
        for (int c = 0; c < model->columnCount(); ++c) {
            QString colName = model->headerData(c, Qt::Horizontal, Qt::UserRole).toString().trimmed();
            if (colName.isEmpty())
                colName = model->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
            if (colName == target && !matched.contains(c)) {
                matched.append(c);
                break;
            }
        }
    }
    if (matched.isEmpty())
        return;
    restoring_ = true;
    pinnedColumns_ = matched;
    reorderPinnedColumnsToFront();
    restoring_ = false;
}

int GridColumnFreezeController::firstUnpinnedHorizontalLimit() const {
    if (!grid_)
        return 0;
    const int avail = qMax(0, grid_->viewport()->width() - 48);
    return avail > 0 ? avail : 0;
}

void GridColumnFreezeController::syncFromGrid() {
    if (!grid_ || !frozenView_ || !divider_)
        return;
    auto *model = grid_->model();
    connectModelSignals(model);

    if (!model || model->columnCount() <= 0 || pinnedColumns_.isEmpty()) {
        pinnedColumns_.clear();
        frozenView_->hide();
        divider_->hide();
        return;
    }

    QVector<int> valid;
    for (int i = 0; i < pinnedColumns_.size(); ++i) {
        const int c = pinnedColumns_.at(i);
        if (c >= 0 && c < model->columnCount() && !valid.contains(c))
            valid.append(c);
    }
    pinnedColumns_ = valid;
    if (pinnedColumns_.isEmpty()) {
        frozenView_->hide();
        divider_->hide();
        return;
    }

    if (frozenView_->model() != model)
        frozenView_->setModel(model);
    if (grid_->selectionModel() && frozenView_->selectionModel() != grid_->selectionModel())
        frozenView_->setSelectionModel(grid_->selectionModel());
    if (grid_->itemDelegate() && frozenView_->itemDelegate() != grid_->itemDelegate())
        frozenView_->setItemDelegate(grid_->itemDelegate());

    const int colCount = model->columnCount();
    syncingWidth_ = true;
    for (int c = 0; c < colCount; ++c) {
        const bool showInOverlay = pinnedColumns_.contains(c) && !grid_->isColumnHidden(c);
        frozenView_->setColumnHidden(c, !showInOverlay);
        if (showInOverlay)
            frozenView_->setColumnWidth(c, grid_->columnWidth(c));
    }
    if (auto *fh = frozenView_->horizontalHeader()) {
        int targetVisual = 0;
        for (int i = 0; i < pinnedColumns_.size(); ++i) {
            const int c = pinnedColumns_.at(i);
            if (!grid_->isColumnHidden(c)) {
                const int cur = fh->visualIndex(c);
                if (cur >= 0 && cur != targetVisual)
                    fh->moveSection(cur, targetVisual);
                ++targetVisual;
            }
        }
    }
    syncingWidth_ = false;

    if (auto *mv = grid_->verticalHeader(); mv && frozenView_->verticalHeader()) {
        frozenView_->verticalHeader()->setDefaultSectionSize(mv->defaultSectionSize());
        const int rowLimit = qMin(model->rowCount(), 5000);
        for (int r = 0; r < rowLimit; ++r) {
            const int h = grid_->rowHeight(r);
            if (h > 0 && h != mv->defaultSectionSize())
                frozenView_->setRowHeight(r, h);
        }
    }

    if (grid_->verticalScrollBar() && frozenView_->verticalScrollBar()) {
        syncingScroll_ = true;
        frozenView_->verticalScrollBar()->setValue(grid_->verticalScrollBar()->value());
        syncingScroll_ = false;
    }

    updateFrozenGeometry();
}

void GridColumnFreezeController::updateFrozenGeometry() {
    if (!grid_ || !frozenView_ || !divider_)
        return;
    auto *model = grid_->model();
    if (!model || pinnedColumns_.isEmpty()) {
        frozenView_->hide();
        divider_->hide();
        return;
    }

    int width = 0;
    int visiblePinned = 0;
    for (int i = 0; i < pinnedColumns_.size(); ++i) {
        const int c = pinnedColumns_.at(i);
        if (c >= 0 && c < model->columnCount() && !grid_->isColumnHidden(c)) {
            width += grid_->columnWidth(c);
            ++visiblePinned;
        }
    }
    if (visiblePinned == 0 || width <= 0) {
        frozenView_->hide();
        divider_->hide();
        return;
    }

    const int maxW = firstUnpinnedHorizontalLimit();
    if (maxW > 0 && width > maxW)
        width = maxW;

    const int vHeaderWidth = grid_->verticalHeader() && grid_->verticalHeader()->isVisible()
                                 ? grid_->verticalHeader()->width()
                                 : 0;
    const int headerHeight = grid_->horizontalHeader() ? grid_->horizontalHeader()->height() : 0;
    const int height = headerHeight + grid_->viewport()->height();
    const int x = grid_->frameWidth() + vHeaderWidth;
    const int y = grid_->frameWidth();

    frozenView_->setGeometry(x, y, width, height);
    if (auto *fh = frozenView_->horizontalHeader())
        fh->setFixedHeight(qMax(1, headerHeight));
    divider_->setGeometry(x + width - 1, y, 1, height);

    if (grid_->isVisible()) {
        frozenView_->show();
        frozenView_->raise();
        divider_->show();
        divider_->raise();
    }
}

void GridColumnFreezeController::applyOverlayTheme() {
    if (!frozenView_ || !divider_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    frozenView_->setPalette(grid_ ? grid_->palette() : qApp->palette());
    if (auto *fh = frozenView_->horizontalHeader())
        fh->setPalette(grid_ && grid_->horizontalHeader() ? grid_->horizontalHeader()->palette() : qApp->palette());
    Q_UNUSED(c);
    divider_->update();
}

GridColumnFreezeController *gridColumnFreezeController(const QTableView *grid) {
    if (!grid)
        return nullptr;
    return qobject_cast<GridColumnFreezeController *>(
        grid->property(kFreezeControllerProp).value<QObject *>());
}

GridColumnFreezeController *ensureGridColumnFreeze(QTableView *grid) {
    if (!grid)
        return nullptr;
    if (auto *existing = gridColumnFreezeController(grid))
        return existing;
    return new GridColumnFreezeController(grid);
}

void appendGridColumnFreezeMenuActions(QMenu &menu, QTableView *grid, int logicalColumn) {
    if (!grid || !grid->model() || logicalColumn < 0 || logicalColumn >= grid->model()->columnCount())
        return;
    auto *controller = ensureGridColumnFreeze(grid);
    if (!controller)
        return;

    menu.addSeparator();
    const bool pinned = controller->isColumnPinned(logicalColumn);
    if (pinned) {
        addIconAction(menu, QuickActionIcon::Close, QStringLiteral("取消固定此列"), grid,
                      [controller, logicalColumn] { controller->unpinColumn(logicalColumn); })
            ->setObjectName(QStringLiteral("gridUnpinColumn"));
    } else {
        addIconAction(menu, QuickActionIcon::Save, QStringLiteral("固定此列到左侧"), grid,
                      [controller, logicalColumn] { controller->pinColumn(logicalColumn); })
            ->setObjectName(QStringLiteral("gridPinColumn"));
    }

    int visibleUpTo = 0;
    if (auto *header = grid->horizontalHeader()) {
        const int visual = header->visualIndex(logicalColumn);
        for (int v = 0; v <= visual; ++v) {
            const int l = header->logicalIndex(v);
            if (l >= 0 && !grid->isColumnHidden(l))
                ++visibleUpTo;
        }
    }
    if (visibleUpTo > 1) {
        addIconAction(menu, QuickActionIcon::Columns,
                      quesail::trText(QStringLiteral("固定前 %1 列")).arg(visibleUpTo), grid,
                      [controller, logicalColumn] { controller->pinColumnsUpToVisual(logicalColumn); })
            ->setObjectName(QStringLiteral("gridPinColumnsUpTo"));
    }
    if (!controller->pinnedColumns().isEmpty()) {
        addIconAction(menu, QuickActionIcon::Undo, QStringLiteral("取消全部固定列"), grid,
                      [controller] { controller->clearPinnedColumns(); })
            ->setObjectName(QStringLiteral("gridClearPinnedColumns"));
    }
}

} // namespace quesail::ui
