// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "grid_selection_stats.hpp"
#include "components.hpp"
#include "quesail/cell_smart_decode.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemModel>
#include <QClipboard>
#include <QEvent>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QTableView>
#include <QTimer>
#include <QToolTip>
#include <QVector>

namespace quesail::ui {
namespace {

constexpr const char *kSmartHoverProp = "quesailSmartCellHoverInstalled";
constexpr const char *kStatsCopyMenuProp = "quesailStatsCopyMenuInstalled";
constexpr const char *kStatsAttachedProp = "quesailSelectionStatsAttached";

QString formatMetricNumber(double value) {
    if (value == static_cast<qint64>(value) && std::abs(value) < 1e15)
        return QString::number(static_cast<qint64>(value));
    return QString::number(value, 'g', 12);
}

QVector<QVariant> collectSelectedCellValues(QTableView *grid, int maxCells) {
    QVector<QVariant> values;
    if (!grid || !grid->selectionModel() || !grid->model())
        return values;
    const QModelIndexList indexes = grid->selectionModel()->selectedIndexes();
    if (indexes.isEmpty())
        return values;
    const int limit = qMin(indexes.size(), qMax(1, maxCells));
    values.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QModelIndex &idx = indexes.at(i);
        QVariant val = grid->model()->data(idx, Qt::UserRole);
        if (!val.isValid())
            val = grid->model()->data(idx, Qt::DisplayRole);
        values.append(std::move(val));
    }
    return values;
}

class StatsCopyClickFilter final : public QObject {
public:
    StatsCopyClickFilter(QTableView *grid, QLabel *label, int maxCells)
        : QObject(label), grid_(grid), label_(label), maxCells_(maxCells) {
        label_->setCursor(Qt::PointingHandCursor);
        label_->setToolTip(quesail::trText(QStringLiteral("点击复制汇总或单项统计值")));
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == label_ && event && event->type() == QEvent::MouseButtonRelease) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton || mouse->button() == Qt::RightButton) {
                showCopyMenu(label_->mapToGlobal(mouse->pos()));
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void showCopyMenu(const QPoint &globalPos) {
        if (!grid_ || !label_)
            return;
        const QVector<QVariant> values = collectSelectedCellValues(grid_, maxCells_);
        if (values.isEmpty())
            return;
        const auto stats = quesail::computeSelectionSummary(values, maxCells_);
        ContextMenu menu(label_);
        const auto addCopy = [&menu, this](const QString &caption, const QString &payload) {
            addIconAction(menu, QuickActionIcon::Copy, caption, label_.data(), [payload] {
                if (auto *cb = QGuiApplication::clipboard())
                    cb->setText(payload);
            });
        };
        addCopy(quesail::trText(QStringLiteral("复制完整汇总")), stats.formattedStatus);
        menu.addSeparator();
        addCopy(quesail::trText(QStringLiteral("复制非空数 (%1)")).arg(stats.nonNullCells),
                QString::number(stats.nonNullCells));
        addCopy(quesail::trText(QStringLiteral("复制去重数 (%1)")).arg(stats.distinctValues),
                QString::number(stats.distinctValues));
        if (stats.hasNumeric) {
            menu.addSeparator();
            const QString sumStr = formatMetricNumber(stats.sum);
            const QString avgStr = formatMetricNumber(stats.average);
            const QString minStr = formatMetricNumber(stats.minValue);
            const QString maxStr = formatMetricNumber(stats.maxValue);
            addCopy(quesail::trText(QStringLiteral("复制求和 (%1)")).arg(sumStr), sumStr);
            addCopy(quesail::trText(QStringLiteral("复制均值 (%1)")).arg(avgStr), avgStr);
            addCopy(quesail::trText(QStringLiteral("复制最小值 (%1)")).arg(minStr), minStr);
            addCopy(quesail::trText(QStringLiteral("复制最大值 (%1)")).arg(maxStr), maxStr);
        }
        menu.execAt(globalPos, label_);
    }

    QPointer<QTableView> grid_;
    QPointer<QLabel> label_;
    int maxCells_;
};

class SmartCellHoverFilter final : public QObject {
public:
    explicit SmartCellHoverFilter(QTableView *grid) : QObject(grid), grid_(grid) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (!grid_ || !event || event->type() != QEvent::ToolTip)
            return QObject::eventFilter(watched, event);
        if (watched != grid_->viewport())
            return QObject::eventFilter(watched, event);
        auto *help = static_cast<QHelpEvent *>(event);
        const QModelIndex idx = grid_->indexAt(help->pos());
        if (!idx.isValid() || !grid_->model())
            return QObject::eventFilter(watched, event);
        QVariant val = grid_->model()->data(idx, Qt::UserRole);
        if (!val.isValid())
            val = grid_->model()->data(idx, Qt::DisplayRole);
        QString colTypeHint = grid_->model()->headerData(idx.column(), Qt::Horizontal, Qt::UserRole + 2).toString();
        if (colTypeHint.isEmpty())
            colTypeHint = grid_->model()->headerData(idx.column(), Qt::Horizontal, Qt::UserRole).toString();
        const auto tip = quesail::formatSmartCellHoverPreview(val, colTypeHint);
        if (tip && !tip->isEmpty()) {
            QToolTip::showText(help->globalPos(), *tip, grid_->viewport(), grid_->visualRect(idx));
            return true;
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QPointer<QTableView> grid_;
};

} // namespace

void installSelectionStatsCopyMenu(QTableView *grid, QLabel *label, int maxCells) {
    if (!grid || !label)
        return;
    if (label->property(kStatsCopyMenuProp).toBool())
        return;
    label->setProperty(kStatsCopyMenuProp, true);
    label->installEventFilter(new StatsCopyClickFilter(grid, label, maxCells));
}

void attachGridSelectionStats(QTableView *grid, QLabel *label, int maxCells) {
    if (!grid || !label)
        return;
    if (label->property(kStatsAttachedProp).toBool())
        return;
    label->setProperty(kStatsAttachedProp, true);
    label->setTextFormat(Qt::PlainText);
    label->hide();

    installSelectionStatsCopyMenu(grid, label, maxCells);

    auto *debounce = new QTimer(label);
    debounce->setSingleShot(true);
    debounce->setInterval(30);

    QPointer<QTableView> gridPtr(grid);
    QPointer<QLabel> labelPtr(label);
    const auto recompute = [gridPtr, labelPtr, maxCells] {
        if (!gridPtr || !labelPtr)
            return;
        if (!gridPtr->selectionModel() || !gridPtr->model()) {
            labelPtr->clear();
            labelPtr->hide();
            return;
        }
        const QModelIndexList indexes = gridPtr->selectionModel()->selectedIndexes();
        if (indexes.size() < 2) {
            labelPtr->clear();
            labelPtr->hide();
            return;
        }
        const QVector<QVariant> values = collectSelectedCellValues(gridPtr, maxCells);
        const auto stats = quesail::computeSelectionSummary(values, maxCells);
        if (!stats.formattedStatus.isEmpty()) {
            labelPtr->setText(stats.formattedStatus);
            labelPtr->show();
        } else {
            labelPtr->clear();
            labelPtr->hide();
        }
    };

    QObject::connect(debounce, &QTimer::timeout, label, recompute);
    if (auto *sel = grid->selectionModel()) {
        QObject::connect(sel, &QItemSelectionModel::selectionChanged, debounce, [debounce] {
            debounce->start();
        });
    }
    if (auto *model = grid->model()) {
        QObject::connect(model, &QAbstractItemModel::modelReset, label, [labelPtr] {
            if (labelPtr) {
                labelPtr->clear();
                labelPtr->hide();
            }
        });
    }
}

void installSmartCellHoverPreview(QTableView *grid) {
    if (!grid || !grid->viewport())
        return;
    if (grid->property(kSmartHoverProp).toBool())
        return;
    grid->setProperty(kSmartHoverProp, true);
    grid->viewport()->installEventFilter(new SmartCellHoverFilter(grid));
}

} // namespace quesail::ui
