// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_result_profile_controller.hpp"

#include "components.hpp"
#include "grid_fk_peek.hpp"
#include "query_pane.hpp"
#include "result_profile_host.hpp"
#include "result_profile_widget.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemModel>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QSplitter>
#include <QToolButton>

namespace quesail::ui {
namespace {

constexpr const char *kPageProfilerAttachedProp = "quesailResultProfileAttached";

} // namespace

void attachQueryResultPageProfiler(QueryPane *pane, QueryResultPage *page) {
    if (!pane || !page || !page->header || !page->header->layout() || !page->bodySplitter || !page->grid || !page->model)
        return;
    if (page->property(kPageProfilerAttachedProp).toBool())
        return;
    page->setProperty(kPageProfilerAttachedProp, true);

    auto *headerLayout = page->header->layout();
    auto *profileBtn = new Button(
        quesail::trText(QStringLiteral("数据剖析")),
        QStringLiteral("queryResultProfile"),
        QuickActionIcon::Dashboard,
        page->header);
    profileBtn->setCheckable(true);
    profileBtn->setToolTip(quesail::trText(QStringLiteral("分析当前结果集各字段的填充率、基数、值分布、异常值与数据质量（支持分屏与全宽切换）")));
    const int pivotIdx = [&]() {
        auto *pv = page->header->findChild<QToolButton *>(QStringLiteral("queryResultPivot"));
        if (!pv)
            return -1;
        return headerLayout->indexOf(pv);
    }();
    if (auto *hb = qobject_cast<QHBoxLayout *>(headerLayout); hb && pivotIdx >= 0)
        hb->insertWidget(pivotIdx + 1, profileBtn);
    else
        headerLayout->addWidget(profileBtn);

    const QPointer<QueryPane> qpane(pane);
    const QPointer<QueryResultPage> qpage(page);
    const QPointer<QToolButton> qbtn(profileBtn);

    auto profileWidgetHolder = std::make_shared<QPointer<ResultProfileWidget>>();
    auto sideBySideHolder = std::make_shared<bool>(true);

    auto ensureWidget = [qpane, qpage, qbtn, profileWidgetHolder, sideBySideHolder]() -> ResultProfileWidget * {
        if (*profileWidgetHolder)
            return profileWidgetHolder->data();
        if (!qpane || !qpage || !qpage->bodySplitter)
            return nullptr;

        ResultProfileWidget::Config cfg;
        cfg.title = qpage->titleLabel ? qpage->titleLabel->text() : QString();
        cfg.supportsFullCacheScope = true;
        cfg.allowHeaderMiniBarToggle = true;
        cfg.showLayoutToggle = true;
        cfg.showCloseButton = true;
        cfg.dataProvider = [qpage](ResultProfileWidget::ScopeMode scope) {
            if (!qpage || !qpage->model)
                return quesail::QueryResult{};
            if (scope == ResultProfileWidget::ScopeMode::FullCache) {
                if (!qpage->unmaskedResult.columns.isEmpty())
                    return qpage->unmaskedResult;
                return qpage->model->result();
            }
            return qpage->model->displayedResult();
        };
        cfg.serverTargetProvider = [qpane, qpage]() -> std::optional<quesail::ServerProfileTarget> {
            if (!qpane || !qpage || !qpage->model)
                return std::nullopt;
            if (!supportsServerSideDatasetProfiling(qpane->resultExportDriver))
                return std::nullopt;
            const quesail::QueryResult base = qpage->model->result();
            if (base.columns.isEmpty())
                return std::nullopt;
            quesail::ServerProfileTarget t;
            t.driver = qpane->resultExportDriver;
            t.database = qpane->database;
            t.schema = qpane->schema;
            t.columns = base.columns;
            t.columnTypes = base.columnTypes;
            t.quoting = qpage->grid && qpage->grid->property("quesailMinimalQuoting").toBool()
                ? quesail::IdentifierQuoting::Minimal
                : quesail::IdentifierQuoting::Always;
            if (qpage->dataSource.has_value() && !qpage->dataSource->object.isEmpty()) {
                if (!qpage->dataSource->database.isEmpty()) t.database = qpage->dataSource->database;
                if (!qpage->dataSource->schema.isEmpty()) t.schema = qpage->dataSource->schema;
                t.tableName = qpage->dataSource->object;
                t.whereClause = qpage->dataSource->filter;
                return t;
            }
            if (!qpage->statementSql.trimmed().isEmpty() &&
                isSafeReadOnlySelectForProfiling(qpage->statementSql)) {
                t.sourceSelectSql = qpage->statementSql;
                return t;
            }
            return std::nullopt;
        };
        cfg.profileProvider = [qpane]() -> std::optional<quesail::ConnectionProfile> {
            if (!qpane)
                return std::nullopt;
            if (const auto b = queryPaneFkPeekBackend(qpane); b && b->profileProvider)
                return b->profileProvider();
            if (const auto h = findResultProfileWindowHost(qpane); h && h->profileForId)
                return h->profileForId(qpane->profileId);
            return std::nullopt;
        };
        cfg.onFilterColumn = [qpage](int col, ResultModel::FilterOperator op, const QString &val) {
            if (!qpage || !qpage->model)
                return;
            qpage->model->setFilter(ResultModel::Filter{col, op, val});
        };
        cfg.onLocateColumn = [qpage, sideBySideHolder](int col) {
            if (!qpage || !qpage->grid || !qpage->model)
                return;
            if (!*sideBySideHolder)
                qpage->grid->setVisible(true);
            if (col >= 0 && col < qpage->model->columnCount()) {
                const QModelIndex idx = qpage->model->index(qMax(0, qpage->grid->currentIndex().row()), col);
                if (idx.isValid()) {
                    qpage->grid->setCurrentIndex(idx);
                    qpage->grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
                }
            }
        };
        cfg.onReportReady = [qpage, profileWidgetHolder](const quesail::DatasetProfileReport &rep) {
            if (!qpage || !qpage->grid)
                return;
            if (*profileWidgetHolder && (*profileWidgetHolder)->isHeaderMiniBarEnabled())
                setGridHeaderMiniProfiles(qpage->grid, buildHeaderMiniProfiles(rep));
            else
                clearGridHeaderMiniProfiles(qpage->grid);
        };
        cfg.onHeaderMiniBarToggled = [qpage, profileWidgetHolder](bool enabled) {
            if (!qpage || !qpage->grid)
                return;
            if (!enabled)
                clearGridHeaderMiniProfiles(qpage->grid);
            else if (*profileWidgetHolder && !(*profileWidgetHolder)->currentReport().columns.isEmpty())
                setGridHeaderMiniProfiles(qpage->grid, buildHeaderMiniProfiles((*profileWidgetHolder)->currentReport()));
        };

        auto *w = new ResultProfileWidget(std::move(cfg), qpage->bodySplitter);
        w->setObjectName(qpage->isPinned
                             ? QStringLiteral("pinnedResultProfileWidget")
                             : QStringLiteral("queryResultProfileWidget"));
        w->hide();
        qpage->bodySplitter->addWidget(w);
        qpage->bodySplitter->setStretchFactor(qpage->bodySplitter->indexOf(w), 1);
        *profileWidgetHolder = w;

        QObject::connect(w, &ResultProfileWidget::splitModeToggled, qpage, [qpage, sideBySideHolder](bool sideBySide) {
            *sideBySideHolder = sideBySide;
            if (qpage && qpage->grid)
                qpage->grid->setVisible(sideBySide);
        });
        QObject::connect(w, &ResultProfileWidget::closeRequested, qpage, [qbtn] {
            if (qbtn)
                qbtn->setChecked(false);
        });
        return w;
    };

    QObject::connect(profileBtn, &QToolButton::toggled, page, [qpage, ensureWidget, sideBySideHolder](bool checked) {
        if (!qpage || !qpage->bodySplitter)
            return;
        if (checked) {
            auto *w = ensureWidget();
            if (!w)
                return;
            w->show();
            if (!*sideBySideHolder && qpage->grid)
                qpage->grid->hide();
            else if (qpage->grid)
                qpage->grid->show();
            const int totalW = qMax(400, qpage->bodySplitter->width());
            const int idx = qpage->bodySplitter->indexOf(w);
            if (*sideBySideHolder && idx > 0) {
                QList<int> sizes = qpage->bodySplitter->sizes();
                if (sizes.size() > idx) {
                    sizes[0] = totalW / 2;
                    sizes[idx] = totalW / 2;
                    qpage->bodySplitter->setSizes(sizes);
                }
            }
            w->refreshNow();
        } else {
            if (qpage->grid)
                qpage->grid->show();
            if (auto *w = qpage->bodySplitter->findChild<ResultProfileWidget *>(
                    qpage->isPinned ? QStringLiteral("pinnedResultProfileWidget")
                                    : QStringLiteral("queryResultProfileWidget"))) {
                w->cancelRunning();
                w->hide();
            }
        }
    });

    auto onDataChanged = [qpage, profileWidgetHolder] {
        if (!qpage)
            return;
        if (*profileWidgetHolder) {
            (*profileWidgetHolder)->markStale();
            if (!(*profileWidgetHolder)->isHeaderMiniBarEnabled() && qpage->grid)
                clearGridHeaderMiniProfiles(qpage->grid);
        } else if (qpage->grid) {
            clearGridHeaderMiniProfiles(qpage->grid);
        }
    };
    QObject::connect(page->model, &QAbstractItemModel::modelReset, page, onDataChanged);
}

} // namespace quesail::ui
