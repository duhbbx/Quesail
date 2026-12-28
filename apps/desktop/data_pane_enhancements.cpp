// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_pane_enhancements.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "data_staging_drawer.hpp"
#include "grid_column_freeze.hpp"
#include "grid_fk_peek.hpp"
#include "grid_selection_stats.hpp"
#include "result_pivot_dialog.hpp"
#include "result_profile_host.hpp"
#include "result_profile_widget.hpp"
#include "ui_motion.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QSplitter>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

namespace {
constexpr const char *kEnhancementsProp = "quesailDataPaneEnhancements";
}

DataPaneEnhancements *DataPaneEnhancements::attach(DataPane *pane,
                                                   QVBoxLayout *rootLayout,
                                                   QHBoxLayout *footerLayout,
                                                   bool hideWriteButtons) {
    if (!pane || !rootLayout || !footerLayout)
        return nullptr;
    if (auto *existing = forPane(pane))
        return existing;
    return new DataPaneEnhancements(pane, rootLayout, footerLayout, hideWriteButtons);
}

DataPaneEnhancements *DataPaneEnhancements::forPane(const DataPane *pane) {
    if (!pane)
        return nullptr;
    return qobject_cast<DataPaneEnhancements *>(
        pane->property(kEnhancementsProp).value<QObject *>());
}

DataPaneEnhancements::DataPaneEnhancements(DataPane *pane,
                                           QVBoxLayout *rootLayout,
                                           QHBoxLayout *footerLayout,
                                           bool hideWriteButtons)
    : QObject(pane), pane_(pane) {
    pane_->setProperty(kEnhancementsProp, QVariant::fromValue(static_cast<QObject *>(this)));

    // 1. Normal grid column freeze + smart cell hover preview (timestamps / JWT / Base64 / GeoJSON/WKT)
    quesail::ui::ensureGridColumnFreeze(pane_->grid);
    quesail::ui::installSmartCellHoverPreview(pane_->grid);

    // 1b. FK hover card + Cmd/Ctrl+Click peek with 15s LRU cache
    quesail::ui::GridFkPeekController::attach(pane_->grid, {
        [this](int col, const QVariant &val) -> std::optional<quesail::FkJumpTarget> {
            if (!pane_ || !pane_->model || col < 0 || col >= int(pane_->model->schema.columns.size()))
                return std::nullopt;
            const QString colName = pane_->model->schema.columns.at(col).name;
            const auto jumps = quesail::findOutgoingFkJumps(pane_->model->schema, colName, val, pane_->driver_);
            return jumps.isEmpty() ? std::nullopt : std::optional<quesail::FkJumpTarget>(jumps.first());
        },
        [this]() -> std::optional<quesail::ConnectionProfile> {
            return pane_ ? pane_->targetProfile() : std::nullopt;
        },
        [this](const quesail::FkJumpTarget &target, const QVariant &val,
               quesail::ui::FkInlinePreviewPopup::FetchDoneCallback done) {
            if (!pane_) {
                if (done) done({}, {});
                return;
            }
            const auto prof = pane_->targetProfile();
            if (!prof) {
                if (done) done({}, {});
                return;
            }
            quesail::CatalogNode dest = pane_->tableNode();
            dest.kind = QStringLiteral("table");
            dest.schema = target.targetSchema.isEmpty() ? pane_->tableNode().schema : target.targetSchema;
            dest.name = dest.object = dest.key = target.targetTable;
            quesail::DataPageRequest req;
            req.node = dest;
            req.pageSize = 1;
            req.filters = {{target.targetColumn, quesail::DataFilter::Equal, val.toString()}};
            const QString rid = QStringLiteral("fk-peek-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
            auto conn = std::make_shared<QMetaObject::Connection>();
            *conn = connect(&pane_->service_, &quesail::QueryService::dataPageCompleted, pane_,
                            [rid, conn, done = std::move(done)](const QString &id, const quesail::DataPageResult &res) {
                                if (id != rid) return;
                                QObject::disconnect(*conn);
                                if (done) done(res.result, res.error);
                            });
            if (!pane_->service_.dataPage(*prof, req, rid)) {
                QObject::disconnect(*conn);
                if (done) done({}, {});
            }
        },
        [this](const quesail::FkJumpTarget &t, const QVariant &val) {
            if (pane_) emit pane_->foreignKeyJumpRequested(t, val);
        },
    });

    // 1c. Quick Pivot / Group By button in footer
    auto *pivotBtn = new quesail::ui::Button(
        quesail::trText(QStringLiteral("透视聚合")),
        QStringLiteral("dataQuickPivot"),
        quesail::ui::QuickActionIcon::Bi,
        pane_);
    pivotBtn->setToolTip(quesail::trText(QStringLiteral("对当前缓存的数据行进行一键透视/分组聚合与图表分析")));
    footerLayout->insertWidget(qMax(0, footerLayout->count() - 1), pivotBtn);
    connect(pivotBtn, &QToolButton::clicked, this, [this] {
        if (!pane_ || !pane_->model)
            return;
        quesail::ui::openResultPivotDialog(
            pane_,
            pane_->model->exportResult(),
            pane_->tableNode().name,
            pane_->tableNode().name);
    });

    // 1d. Generic Data Profiling button in footer
    profileBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("数据剖析")),
        QStringLiteral("dataProfileBtn"),
        quesail::ui::QuickActionIcon::Dashboard,
        pane_);
    profileBtn_->setCheckable(true);
    profileBtn_->setToolTip(quesail::trText(QStringLiteral("分析当前表数据各字段的填充率、基数、值分布、异常值与服务端精确统计")));
    footerLayout->insertWidget(qMax(0, footerLayout->count() - 1), profileBtn_);
    connect(profileBtn_, &QToolButton::toggled, this, [this](bool checked) {
        if (!pane_ || !pane_->bodySplitter_)
            return;
        if (checked) {
            if (!profileWidget_) {
                quesail::ui::ResultProfileWidget::Config cfg;
                cfg.title = pane_->tableNode().name;
                cfg.supportsFullCacheScope = false;
                cfg.allowHeaderMiniBarToggle = true;
                cfg.showLayoutToggle = true;
                cfg.showCloseButton = true;
                cfg.dataProvider = [this](quesail::ui::ResultProfileWidget::ScopeMode) {
                    return pane_ && pane_->model ? pane_->model->exportResult() : quesail::QueryResult{};
                };
                cfg.serverTargetProvider = [this]() -> std::optional<quesail::ServerProfileTarget> {
                    if (!pane_ || !pane_->model || !quesail::supportsServerSideDatasetProfiling(pane_->driver_))
                        return std::nullopt;
                    const auto node = pane_->tableNode();
                    if (node.name.isEmpty())
                        return std::nullopt;
                    quesail::ServerProfileTarget t;
                    t.driver = pane_->driver_;
                    t.database = node.database.isEmpty() ? pane_->database : node.database;
                    t.schema = node.schema;
                    t.tableName = node.name;
                    for (const auto &col : pane_->model->schema.columns) {
                        t.columns.push_back(col.name);
                        t.columnTypes.push_back(col.type);
                    }
                    const QString previewSql = pane_->buildPreviewSelectSql();
                    const int whereIdx = previewSql.indexOf(QStringLiteral(" WHERE "), 0, Qt::CaseInsensitive);
                    if (whereIdx >= 0) {
                        QString w = previewSql.mid(whereIdx + 7);
                        const int cutOrder = w.indexOf(QStringLiteral(" ORDER BY "), 0, Qt::CaseInsensitive);
                        if (cutOrder >= 0) w = w.left(cutOrder);
                        const int cutLimit = w.indexOf(QStringLiteral(" LIMIT "), 0, Qt::CaseInsensitive);
                        if (cutLimit >= 0) w = w.left(cutLimit);
                        const int cutFetch = w.indexOf(QStringLiteral(" FETCH "), 0, Qt::CaseInsensitive);
                        if (cutFetch >= 0) w = w.left(cutFetch);
                        while (w.endsWith(QLatin1Char(';')) || w.endsWith(QLatin1Char(' '))) w.chop(1);
                        t.whereClause = w.trimmed();
                    }
                    return t.columns.isEmpty() ? std::nullopt : std::optional<quesail::ServerProfileTarget>(t);
                };
                cfg.profileProvider = [this]() -> std::optional<quesail::ConnectionProfile> {
                    return pane_ ? pane_->targetProfile() : std::nullopt;
                };
                cfg.onFilterColumn = [this](int col, ResultModel::FilterOperator op, const QString &val) {
                    if (!pane_ || !pane_->model || col < 0 || col >= int(pane_->model->schema.columns.size()))
                        return;
                    if (op == ResultModel::FilterOperator::IsNull) {
                        pane_->applyInitialFilter(pane_->model->schema.columns.at(col).name, quesail::DataFilter::IsNull, {});
                        pane_->requestRefresh();
                    } else {
                        pane_->linkColumnToFilterBar(col, val);
                    }
                };
                cfg.onLocateColumn = [this](int col) {
                    if (!pane_ || !pane_->grid || !pane_->model || col < 0 || col >= pane_->model->columnCount())
                        return;
                    pane_->grid->setVisible(true);
                    const QModelIndex idx = pane_->model->index(qMax(0, pane_->grid->currentIndex().row()), col);
                    if (idx.isValid()) {
                        pane_->grid->setCurrentIndex(idx);
                        pane_->grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
                    }
                };
                cfg.onOpenSql = [this](const QString &sql) {
                    if (pane_) emit pane_->newTableQueryRequested(sql);
                };
                cfg.onReportReady = [this](const quesail::DatasetProfileReport &rep) {
                    if (!pane_ || !pane_->grid)
                        return;
                    if (profileWidget_ && profileWidget_->isHeaderMiniBarEnabled())
                        quesail::ui::setGridHeaderMiniProfiles(pane_->grid, quesail::ui::buildHeaderMiniProfiles(rep));
                    else
                        quesail::ui::clearGridHeaderMiniProfiles(pane_->grid);
                };
                cfg.onHeaderMiniBarToggled = [this](bool enabled) {
                    if (!pane_ || !pane_->grid)
                        return;
                    if (!enabled)
                        quesail::ui::clearGridHeaderMiniProfiles(pane_->grid);
                    else if (profileWidget_ && !profileWidget_->currentReport().columns.isEmpty())
                        quesail::ui::setGridHeaderMiniProfiles(pane_->grid, quesail::ui::buildHeaderMiniProfiles(profileWidget_->currentReport()));
                };
                profileWidget_ = new quesail::ui::ResultProfileWidget(std::move(cfg), pane_->bodySplitter_);
                profileWidget_->setObjectName(QStringLiteral("dataPaneProfileWidget"));
                profileWidget_->hide();
                pane_->bodySplitter_->addWidget(profileWidget_);
                pane_->bodySplitter_->setStretchFactor(pane_->bodySplitter_->indexOf(profileWidget_), 1);
                connect(profileWidget_, &quesail::ui::ResultProfileWidget::splitModeToggled, this, [this](bool sideBySide) {
                    if (pane_ && pane_->grid)
                        pane_->grid->setVisible(sideBySide);
                });
                connect(profileWidget_, &quesail::ui::ResultProfileWidget::closeRequested, this, [this] {
                    if (profileBtn_)
                        profileBtn_->setChecked(false);
                });
                connect(pane_->model, &QAbstractItemModel::modelReset, this, [this] {
                    if (profileWidget_)
                        profileWidget_->markStale();
                });
            }
            profileWidget_->show();
            const int totalW = qMax(400, pane_->bodySplitter_->width());
            const int idx = pane_->bodySplitter_->indexOf(profileWidget_);
            if (idx > 0) {
                QList<int> sizes = pane_->bodySplitter_->sizes();
                if (sizes.size() > idx) {
                    sizes[0] = totalW / 2;
                    sizes[idx] = totalW / 2;
                    pane_->bodySplitter_->setSizes(sizes);
                }
            }
            profileWidget_->refreshNow();
        } else {
            if (pane_->grid)
                pane_->grid->show();
            if (profileWidget_) {
                profileWidget_->cancelRunning();
                profileWidget_->hide();
            }
        }
    });

    // 2. Selection stats label in footer with click-to-copy popup menu
    selectionStatsLabel_ = new QLabel(pane_);
    selectionStatsLabel_->setObjectName(QStringLiteral("dataSelectionStats"));
    selectionStatsLabel_->hide();
    const int insertPos = qMax(0, footerLayout->indexOf(pane_->summary) + 1);
    footerLayout->insertWidget(insertPos, selectionStatsLabel_);
    quesail::ui::attachGridSelectionStats(pane_->grid, selectionStatsLabel_, 50000);

    // 3. TablePlus-style staging SQL review drawer inside a vertical splitter
    if (!hideWriteButtons && pane_->bodySplitter_) {
        const int bodyIdx = rootLayout->indexOf(pane_->bodySplitter_);
        if (bodyIdx >= 0) {
            rootLayout->removeWidget(pane_->bodySplitter_);
            verticalSplitter_ = new QSplitter(Qt::Vertical, pane_);
            verticalSplitter_->setObjectName(QStringLiteral("dataBodyStagingSplitter"));
            verticalSplitter_->setChildrenCollapsible(false);
            verticalSplitter_->setHandleWidth(1);
            verticalSplitter_->addWidget(pane_->bodySplitter_);

            stagingDrawer_ = new quesail::ui::DataStagingDrawer(verticalSplitter_);
            stagingDrawer_->hide();
            verticalSplitter_->addWidget(stagingDrawer_);
            verticalSplitter_->setStretchFactor(0, 3);
            verticalSplitter_->setStretchFactor(1, 2);
            rootLayout->insertWidget(bodyIdx, verticalSplitter_, 1);

            reviewBtn_ = new quesail::ui::Button(
                quesail::trText(QStringLiteral("变更审核")),
                QStringLiteral("dataReviewStagedChanges"),
                quesail::ui::QuickActionIcon::Outline,
                pane_);
            reviewBtn_->setCheckable(true);
            reviewBtn_->setToolTip(quesail::trText(QStringLiteral("展开或收起待提交 SQL 审核栏（可勾选部分行提交或丢弃）")));
            footerLayout->insertWidget(qMax(0, footerLayout->count() - 1), reviewBtn_);

            connect(reviewBtn_, &QToolButton::toggled, this, [this](bool checked) {
                setStagingDrawerVisible(checked);
            });
            connect(stagingDrawer_, &quesail::ui::DataStagingDrawer::closeRequested, this, [this] {
                setStagingDrawerVisible(false);
            });
            connect(stagingDrawer_, &quesail::ui::DataStagingDrawer::rowFocusRequested, this, [this](int modelRow) {
                if (!pane_ || !pane_->model || !pane_->grid)
                    return;
                if (modelRow >= 0 && modelRow < pane_->model->rowCount()) {
                    const QModelIndex idx = pane_->model->index(modelRow, 0);
                    pane_->grid->setCurrentIndex(idx);
                    pane_->grid->scrollTo(idx);
                }
            });
            connect(stagingDrawer_, &quesail::ui::DataStagingDrawer::discardSelectedRequested, this, [this](const QSet<int> &rows) {
                if (!pane_ || !pane_->model || rows.isEmpty())
                    return;
                pane_->finishCellEditing();
                pane_->model->discardRows(rows);
            });
            connect(stagingDrawer_, &quesail::ui::DataStagingDrawer::commitSelectedRequested, this, [this](const QSet<int> &rows) {
                commitSubset(rows);
            });
        }
    }

    connect(pane_->model, &DataGridModel::pendingChanged, this, [this] {
        refreshStagingPreview();
    });
    updateStagingButton();
}

void DataPaneEnhancements::appendHeaderMenuActions(QMenu &menu, int logicalColumn) {
    if (!pane_ || !pane_->grid)
        return;
    quesail::ui::appendGridColumnFreezeMenuActions(menu, pane_->grid, logicalColumn);
}

void DataPaneEnhancements::refreshStagingPreview() {
    if (!pane_)
        return;
    updateStagingButton();
    if (!stagingDrawer_)
        return;
    stagingDrawer_->setReadOnly(pane_->busy_ || pane_->blocked || pane_->connectionReadOnly_);
    const int count = pane_->model->pendingCount();
    if (count == 0) {
        stagingDrawer_->updatePreview(pane_->driver_, pane_->model->schema, pane_->model->rows);
        if (stagingDrawer_->isVisible())
            setStagingDrawerVisible(false);
        return;
    }
    if (stagingDrawer_->isVisible())
        stagingDrawer_->updatePreview(pane_->driver_, pane_->model->schema, pane_->model->rows);
}

void DataPaneEnhancements::setStagingDrawerVisible(bool visible) {
    if (!stagingDrawer_)
        return;
    stagingOpen_ = visible;
    if (visible && pane_ && pane_->model) {
        stagingDrawer_->setReadOnly(pane_->busy_ || pane_->blocked || pane_->connectionReadOnly_);
        stagingDrawer_->updatePreview(pane_->driver_, pane_->model->schema, pane_->model->rows);
    }
    if (reviewBtn_ && reviewBtn_->isChecked() != visible)
        reviewBtn_->setChecked(visible);
    if (verticalSplitter_ && verticalSplitter_->indexOf(stagingDrawer_) >= 0) {
        const int targetH = qBound(180, verticalSplitter_->height() * 2 / 5, 320);
        quesail::ui::animateSplitterPane(verticalSplitter_, verticalSplitter_->indexOf(stagingDrawer_), visible, targetH);
    } else {
        stagingDrawer_->setVisible(visible);
    }
}

bool DataPaneEnhancements::isStagingDrawerVisible() const {
    return stagingDrawer_ && stagingOpen_;
}

bool DataPaneEnhancements::interceptCommitClick() {
    if (!pane_ || !stagingDrawer_)
        return false;
    if (pane_->connectionEnvironment_ == quesail::ConnectionEnvironment::Production &&
        pane_->model->pendingCount() > 0 && !stagingDrawer_->isVisible()) {
        setStagingDrawerVisible(true);
        emit pane_->statusChanged(quesail::trText(QStringLiteral("生产环境提交前请先在变更审核栏核对 SQL，再点击提交选中")));
        return true;
    }
    return false;
}

void DataPaneEnhancements::commitSubset(const QSet<int> &modelRows) {
    if (!pane_ || pane_->service_.busy() || pane_->blocked || modelRows.isEmpty())
        return;
    pane_->finishCellEditing();
    QApplication::sendPostedEvents();
    const auto subset = pane_->model->changesForRows(modelRows);
    if (subset.isEmpty())
        return;
    const auto profile = pane_->targetProfile();
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (profile && pane_->service_.commitData(*profile, pane_->model->schema, subset, id)) {
        pendingSubset_ = modelRows;
        committingSubset_ = (subset.size() < pane_->model->pendingCount());
        pane_->startOperation(
            DataPane::Operation::Commit,
            id,
            committingSubset_
                ? quesail::trText(QStringLiteral("正在提交所选 %1 行变更…")).arg(modelRows.size())
                : quesail::trText(QStringLiteral("正在事务中提交修改…")));
    }
}

bool DataPaneEnhancements::handleCommitSucceeded() {
    if (!committingSubset_ || !pane_ || !pane_->model) {
        pendingSubset_.clear();
        committingSubset_ = false;
        return false;
    }
    const QSet<int> committed = std::move(pendingSubset_);
    pendingSubset_.clear();
    committingSubset_ = false;
    pane_->model->acceptCommittedSubset(committed);
    updateStagingButton();
    return true;
}

void DataPaneEnhancements::updateStagingButton() {
    if (!reviewBtn_ || !pane_ || !pane_->model)
        return;
    const int count = pane_->model->pendingCount();
    reviewBtn_->setText(count > 0
        ? quesail::trText(QStringLiteral("变更审核 (%1)")).arg(count)
        : quesail::trText(QStringLiteral("变更审核")));
    reviewBtn_->setEnabled(count > 0 || isStagingDrawerVisible());
}
