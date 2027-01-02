// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_auto_fit.hpp"
#include "result_grid.hpp"

#include <QAbstractItemDelegate>
#include <QAbstractItemModel>
#include <QApplication>
#include <QEvent>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QPointer>
#include <QScopedValueRollback>
#include <QSet>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTimer>
#include <QVariant>
#include <QVector>
#include <QWidget>
#include <cmath>

namespace quesail::ui {
namespace {

constexpr const char *kDisableProp = "quesailDisableAutoFit";
constexpr const char *kBoundProp = "_quesailTableAutoFitBound";
constexpr const char *kApplyingProp = "_quesailTableAutoFitApplying";
constexpr const char *kGlobalInstalledProp = "_quesailGlobalTableAutoFitInstalled";
constexpr const char *kMinWidthProp = "quesailAutoFitMinWidth";
constexpr const char *kMaxWidthProp = "quesailAutoFitMaxWidth";
constexpr int kTailSampleRows = 20;

bool isAutoFitSkipped(const QTableView *view) {
    if (!view)
        return true;
    if (view->property(kDisableProp).toBool())
        return true;
    const QString name = view->objectName();
    return name == QLatin1String("frozenColumnOverlay") ||
           name == QLatin1String("frozenTransposedColumnsView");
}

bool isResultHeader(const QHeaderView *header) {
    return header && header->objectName() == QLatin1String("resultHorizontalHeader");
}

int resolvedWidthProp(const QTableView *view, const char *propName, int fallback) {
    if (!view)
        return fallback;
    const QVariant v = view->property(propName);
    if (v.isValid() && v.toInt() > 0)
        return v.toInt();
    return fallback;
}

void applyAutoFitPass(QTableView *view, const TableAutoFitOptions &options,
                      const QSet<int> *userResizedColumns) {
    if (isAutoFitSkipped(view))
        return;
    auto *model = view->model();
    auto *header = view->horizontalHeader();
    if (!model || !header)
        return;
    const int colCount = model->columnCount();
    if (colCount <= 0)
        return;
    const int minW = qMax(44, resolvedWidthProp(view, kMinWidthProp, options.minColumnWidth));
    const int maxW = qBound(minW, resolvedWidthProp(view, kMaxWidthProp, options.maxColumnWidth), 1200);
    if (isResultHeader(header)) {
        autoFitGridColumns(view, maxW, minW, options.maxSampleRows);
        return;
    }

    view->ensurePolished();
    header->ensurePolished();
    if (header->count() != colCount)
        header->doItemsLayout();

    const int rowCount = model->rowCount();
    const int maxSample = qMax(1, options.maxSampleRows);
    QVector<int> sampledRows;
    if (rowCount <= maxSample) {
        sampledRows.reserve(rowCount);
        for (int r = 0; r < rowCount; ++r)
            sampledRows.append(r);
    } else {
        const int headCount = qMax(1, maxSample - kTailSampleRows);
        const int tailStart = qMax(headCount, rowCount - kTailSampleRows);
        sampledRows.reserve(headCount + (rowCount - tailStart));
        for (int r = 0; r < headCount; ++r)
            sampledRows.append(r);
        for (int r = tailStart; r < rowCount; ++r)
            sampledRows.append(r);
    }

    const QFontMetricsF headerFm(header->font(), header);
    QFont demiFont = header->font();
    demiFont.setWeight(QFont::DemiBold);
    const QFontMetricsF demiHeaderFm(demiFont, header);
    const QFontMetricsF cellFm(view->font(), view);
    const int minSection = qMax(minW, header->minimumSectionSize());
    const int iconExtra = qMax(20, (view->iconSize().isValid() ? view->iconSize().width() : 16) + 6);

    for (int col = 0; col < colCount; ++col) {
        if (header->isSectionHidden(col))
            continue;
        if (header->sectionResizeMode(col) != QHeaderView::Interactive)
            continue;
        if (userResizedColumns && userResizedColumns->contains(col))
            continue;

        int width = minSection;
        const int hintW = header->sectionSizeHint(col);
        if (hintW > 0)
            width = qMax(width, hintW);

        const QString rawHeader = model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
        const QStringList headerLines = rawHeader.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        int headerTextW = 0;
        for (const QString &line : headerLines) {
            headerTextW = qMax(headerTextW, int(std::ceil(headerFm.horizontalAdvance(line))));
            headerTextW = qMax(headerTextW, int(std::ceil(demiHeaderFm.horizontalAdvance(line))));
        }
        if (headerTextW > 0) {
            int extra = 28;
            const bool hasSort = header->isSortIndicatorShown() && header->sortIndicatorSection() == col;
            if (view->isSortingEnabled() || hasSort)
                extra += 14;
            const QVariant hdrDec = model->headerData(col, Qt::Horizontal, Qt::DecorationRole);
            if (hdrDec.isValid() && !hdrDec.isNull())
                extra += 20;
            width = qMax(width, headerTextW + extra);
        }

        if (width >= maxW) {
            header->resizeSection(col, maxW);
            continue;
        }

        bool hasAnyCheck = false;
        bool allEmptyText = true;
        auto *colDelegate = view->itemDelegateForColumn(col);
        QStyleOptionViewItem delOpt;
        if (colDelegate) {
            delOpt.font = view->font();
            delOpt.widget = view;
            delOpt.decorationSize = view->iconSize().isValid() ? view->iconSize() : QSize(16, 16);
        }
        for (int i = 0; i < int(sampledRows.size()); ++i) {
            const int r = sampledRows[i];
            const QModelIndex idx = model->index(r, col);
            QString text = model->data(idx, Qt::DisplayRole).toString();
            const int nl = int(text.indexOf(QLatin1Char('\n')));
            if (nl >= 0)
                text.truncate(nl);
            if (text.size() > 200)
                text.truncate(200);
            const bool hasCheck = model->data(idx, Qt::CheckStateRole).isValid();
            const QVariant dec = model->data(idx, Qt::DecorationRole);
            const bool hasIcon = dec.isValid() && !dec.isNull();
            if (hasCheck)
                hasAnyCheck = true;
            if (!text.isEmpty())
                allEmptyText = false;
            int cellW = text.isEmpty() ? 0 : (int(std::ceil(cellFm.horizontalAdvance(text))) + 24);
            if (hasCheck)
                cellW = (cellW > 0 ? cellW : 14) + (text.isEmpty() ? 28 : 24);
            if (hasIcon)
                cellW = (cellW > 0 ? cellW : 14) + iconExtra;
            if (colDelegate)
                cellW = qMax(cellW, colDelegate->sizeHint(delOpt, idx).width() + 4);
            if (QWidget *cw = view->indexWidget(idx))
                cellW = qMax(cellW, cw->sizeHint().width() + 12);
            width = qMax(width, cellW);
            if (width >= maxW) {
                width = maxW;
                break;
            }
        }
        if (hasAnyCheck && allEmptyText && rawHeader.trimmed().size() <= 2)
            header->resizeSection(col, qBound(48, width, 72));
        else
            header->resizeSection(col, qBound(minW, width, maxW));
    }
    if (view->property("_quesailAdaptiveStretchLast").toBool() &&
        view->isVisible() && view->viewport() && view->viewport()->width() > 0) {
        int totalW = 0;
        int lastVisCol = -1;
        int lastColFittedW = 0;
        for (int c = 0; c < colCount; ++c) {
            if (header->isSectionHidden(c))
                continue;
            const int w = header->sectionSize(c);
            totalW += w;
            lastVisCol = c;
            lastColFittedW = w;
        }
        const bool shouldStretch = (totalW < view->viewport()->width());
        header->setStretchLastSection(shouldStretch);
        if (!shouldStretch && lastVisCol >= 0)
            header->resizeSection(lastVisCol, lastColFittedW);
    }
}

class TableAutoFitController final : public QObject {
public:
    TableAutoFitController(QTableView *view, const TableAutoFitOptions &options)
        : QObject(view), view_(view), options_(options) {
        setObjectName(QStringLiteral("_quesailTableAutoFitController"));
        if (!view_)
            return;
        view_->installEventFilter(this);
        if (auto *vp = view_->viewport())
            vp->installEventFilter(this);
        if (auto *header = view_->horizontalHeader()) {
            if (auto *hvp = header->viewport())
                hvp->installEventFilter(this);
            connect(header, &QHeaderView::sectionCountChanged, this, [this](int, int) {
                rebindModel();
                userResizedColumns_.clear();
                scheduleFit();
            });
            connect(header, &QHeaderView::geometriesChanged, this, [this] {
                if (rebindModel())
                    scheduleFit();
            });
            connect(header, &QHeaderView::sectionResized, this, [this](int logical, int, int) {
                if (!view_ || applying_ || view_->property(kApplyingProp).toBool())
                    return;
                auto *hdr = view_->horizontalHeader();
                if (!hdr || !view_->isVisible())
                    return;
                if (logical >= 0 && hdr->sectionResizeMode(logical) == QHeaderView::Interactive)
                    userResizedColumns_.insert(logical);
            });
        }
        rebindModel();
        scheduleFit();
    }

    void updateOptions(const TableAutoFitOptions &options) {
        options_ = options;
    }

    void runFitNow(const TableAutoFitOptions &options, bool respectUserResized) {
        if (!view_ || applying_)
            return;
        const QScopedValueRollback<bool> guard(applying_, true);
        view_->setProperty(kApplyingProp, true);
        applyAutoFitPass(view_, options, respectUserResized ? &userResizedColumns_ : nullptr);
        view_->setProperty(kApplyingProp, false);
    }

    bool rebindModel() {
        QAbstractItemModel *current = view_ ? view_->model() : nullptr;
        if (current == trackedModel_.data())
            return false;
        for (int i = 0; i < int(modelConns_.size()); ++i)
            QObject::disconnect(modelConns_[i]);
        modelConns_.clear();
        trackedModel_ = current;
        userResizedColumns_.clear();
        if (!current)
            return true;
        modelConns_.append(connect(current, &QAbstractItemModel::modelReset, this, [this] {
            userResizedColumns_.clear();
            scheduleFit();
        }));
        modelConns_.append(connect(current, &QAbstractItemModel::columnsInserted, this, [this] {
            userResizedColumns_.clear();
            scheduleFit();
        }));
        modelConns_.append(connect(current, &QAbstractItemModel::columnsRemoved, this, [this] {
            userResizedColumns_.clear();
            scheduleFit();
        }));
        modelConns_.append(connect(current, &QAbstractItemModel::rowsInserted, this, [this] {
            scheduleFit();
        }));
        modelConns_.append(connect(current, &QAbstractItemModel::layoutChanged, this, [this] {
            scheduleFit();
        }));
        modelConns_.append(connect(current, &QAbstractItemModel::headerDataChanged, this,
                                   [this](Qt::Orientation orientation, int, int) {
                                       if (orientation == Qt::Horizontal)
                                           scheduleFit();
                                   }));
        modelConns_.append(connect(current, &QAbstractItemModel::dataChanged, this,
                                   [this](const QModelIndex &topLeft, const QModelIndex &bottomRight,
                                          const QList<int> &) {
                                       if (!trackedModel_)
                                           return;
                                       const int rows = trackedModel_->rowCount();
                                       if (topLeft.row() < options_.maxSampleRows ||
                                           bottomRight.row() >= rows - kTailSampleRows) {
                                           scheduleFit();
                                       }
                                   }));
        return true;
    }

    void scheduleFit() {
        if (pending_ || !view_)
            return;
        pending_ = true;
        QTimer::singleShot(0, this, [this] {
            pending_ = false;
            if (!view_)
                return;
            rebindModel();
            runFitNow(options_, options_.respectUserResized);
        });
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event) {
            const auto t = event->type();
            if (watched == view_) {
                if (t == QEvent::Show || t == QEvent::FontChange || t == QEvent::LanguageChange) {
                    rebindModel();
                    scheduleFit();
                } else if ((t == QEvent::ChildAdded || t == QEvent::LayoutRequest || t == QEvent::UpdateRequest) &&
                           rebindModel()) {
                    scheduleFit();
                }
            } else if ((t == QEvent::Paint || t == QEvent::UpdateRequest) && rebindModel()) {
                scheduleFit();
            }
        }
        return false;
    }

private:
    QPointer<QTableView> view_;
    QPointer<QAbstractItemModel> trackedModel_;
    QVector<QMetaObject::Connection> modelConns_;
    QSet<int> userResizedColumns_;
    TableAutoFitOptions options_;
    bool applying_ = false;
    bool pending_ = false;
};

class GlobalTableAutoFitFilter final : public QObject {
public:
    explicit GlobalTableAutoFitFilter(QObject *parent) : QObject(parent) {}

protected:
    bool eventFilter(QObject *obj, QEvent *event) override {
        if (event && (event->type() == QEvent::Show || event->type() == QEvent::Polish)) {
            if (auto *tv = qobject_cast<QTableView *>(obj))
                attachTableAutoFit(tv);
        }
        return false;
    }
};

TableAutoFitController *findController(QTableView *view) {
    if (!view)
        return nullptr;
    return dynamic_cast<TableAutoFitController *>(
        view->findChild<QObject *>(QStringLiteral("_quesailTableAutoFitController"), Qt::FindDirectChildrenOnly));
}

} // namespace

void autoFitTableColumns(QTableView *view, const TableAutoFitOptions &options) {
    if (isAutoFitSkipped(view))
        return;
    if (auto *ctrl = findController(view)) {
        ctrl->updateOptions(options);
        ctrl->runFitNow(options, options.respectUserResized);
        return;
    }
    view->setProperty(kApplyingProp, true);
    applyAutoFitPass(view, options, nullptr);
    view->setProperty(kApplyingProp, false);
}

void attachTableAutoFit(QTableView *view, const TableAutoFitOptions &options) {
    if (isAutoFitSkipped(view))
        return;
    if (isResultHeader(view->horizontalHeader()))
        return;
    if (view->property(kBoundProp).toBool()) {
        if (auto *ctrl = findController(view)) {
            ctrl->updateOptions(options);
            ctrl->rebindModel();
        }
        return;
    }
    view->setProperty(kBoundProp, true);
    new TableAutoFitController(view, options);
}

void installGlobalTableAutoFit(QApplication *app) {
    if (!app || app->property(kGlobalInstalledProp).toBool())
        return;
    app->setProperty(kGlobalInstalledProp, true);
    app->installEventFilter(new GlobalTableAutoFitFilter(app));
}

} // namespace quesail::ui
