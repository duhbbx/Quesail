#include "query_pane.hpp"
#include "editor_live_template_session.hpp"
#include "local_history_dialog.hpp"
#include "result_diff_dialog.hpp"
#include <QTimer>
#include "data_pane.hpp"
#include "quesail/ui_theme.hpp"
#include <QClipboard>
#include <QFrame>
#include <QGuiApplication>
#include <QKeySequence>
#include <QMenu>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTableView>

void QueryPane::setShowColumnComments(bool show) {
    showColumnComments_ = show;
    for (auto *page : resultPages()) {
        if (page->model)
            page->model->setShowColumnComments(show);
        if (page && page->initialized && page->grid && page->model && page->model->columnCount() > 0)
            quesail::ui::autoFitGridColumns(page->grid, maxGridColumnWidth_);
    }
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv)) {
            if (auto *rm = dynamic_cast<ResultModel *>(grid->model())) {
                rm->setShowColumnComments(show);
                if (rm->columnCount() > 0)
                    quesail::ui::autoFitGridColumns(grid, maxGridColumnWidth_);
            }
        }
    }
}

void QueryPane::setTypeColorCodingEnabled(bool enabled) {
    typeColorCoding_ = enabled;
    for (auto *page : resultPages()) {
        if (page->model)
            page->model->setTypeColorCodingEnabled(enabled);
        if (page->editor && page->editor->model())
            page->editor->model()->setTypeColorCodingEnabled(enabled);
    }
    for (auto *tv : findChildren<QTableView *>()) {
        if (auto *grid = dynamic_cast<quesail::ui::ObjectGrid *>(tv)) {
            if (auto *rm = dynamic_cast<ResultModel *>(grid->model()))
                rm->setTypeColorCodingEnabled(enabled);
            else if (auto *dm = dynamic_cast<DataGridModel *>(grid->model()))
                dm->setTypeColorCodingEnabled(enabled);
        }
    }
}

void QueryPane::setFreezeTransposedFieldColumns(bool freeze) {
    freezeTransposedFieldColumns_ = freeze;
    for (auto *page : resultPages()) {
        if (page && page->initialized && page->transposedGrid)
            quesail::ui::setTransposedResultGridFreezeFieldColumns(page->transposedGrid, freeze);
    }
}

void QueryPane::setMaxGridColumnWidth(int px) {
    maxGridColumnWidth_ = qBound(quesail::ui::kMinMaxGridColumnWidth, px, quesail::ui::kMaxMaxGridColumnWidth);
    for (auto *page : resultPages()) {
        if (!page || !page->initialized)
            continue;
        if (page->grid && page->grid->model() && page->grid->model()->columnCount() > 0)
            quesail::ui::autoFitGridColumns(page->grid, maxGridColumnWidth_);
        if (page->transposedGrid && page->transposedGrid->model() && page->transposedGrid->model()->columnCount() > 0) {
            quesail::ui::autoFitGridColumns(page->transposedGrid, maxGridColumnWidth_);
            quesail::ui::syncTransposedResultGridFrozenColumns(page->transposedGrid);
        }
    }
}

void QueryPane::setupResultPanelControls() {
    if (kind != quesail::WorkspaceTabKind::Query || !resultTabs)
        return;
    if (editor) {
        quesail::ui::SqlLiveTemplateController::install(editor, [this] {
            return quesail::ui::SqlLiveTemplateController::EditorContext{
                statementDriver_, database, schema, {}};
        });
        if (!editor->property("_quesailLocalHistoryWired").toBool()) {
            editor->setProperty("_quesailLocalHistoryWired", true);
            auto *histTimer = new QTimer(this);
            histTimer->setSingleShot(true);
            histTimer->setInterval(10000);
            const auto docKey = [this] {
                if (!script.path.trimmed().isEmpty())
                    return QStringLiteral("file:") + script.path.trimmed();
                return QStringLiteral("tab:%1:%2").arg(profileId, property("tabSessionId").toString());
            };
            connect(editor, &QPlainTextEdit::textChanged, histTimer, [histTimer] { histTimer->start(); });
            connect(histTimer, &QTimer::timeout, this, [this, docKey] {
                if (editor && !editor->largeDocument() && !editor->toPlainText().trimmed().isEmpty())
                    quesail::globalLocalHistoryStore().recordSnapshot(
                        docKey(), editor->toPlainText(), quesail::LocalHistoryTrigger::AutoEdit);
            });
            if (auto *toolbar = findChild<QWidget *>(QStringLiteral("queryViewToolbar"))) {
                if (auto *hl = qobject_cast<QHBoxLayout *>(toolbar->layout())) {
                    auto *histBtn = new quesail::ui::Button(
                        quesail::trText(QStringLiteral("本地历史")),
                        QStringLiteral("queryLocalHistory"),
                        quesail::ui::QuickActionIcon::Events,
                        toolbar);
                    histBtn->setToolTip(quesail::trText(QStringLiteral("查看当前 SQL 的本地历史快照并对比恢复")));
                    hl->addWidget(histBtn);
                    connect(histBtn, &QToolButton::clicked, this, [this, docKey] {
                        if (!editor) return;
                        const QString key = docKey();
                        quesail::globalLocalHistoryStore().recordSnapshot(
                            key, editor->toPlainText(), quesail::LocalHistoryTrigger::ManualSave);
                        quesail::ui::LocalHistoryDialog dlg(
                            key, windowTitle(), editor->toPlainText(), nullptr, this);
                        if (dlg.exec() == QDialog::Accepted && dlg.restoredContent().has_value()) {
                            QTextCursor tc = editor->textCursor();
                            tc.beginEditBlock();
                            tc.select(QTextCursor::Document);
                            tc.insertText(*dlg.restoredContent());
                            tc.endEditBlock();
                        }
                    });
                }
            }
        }
    }
    if (resultTabs->cornerWidget(Qt::TopRightCorner)) {
        refreshResultPanelControls();
        return;
    }
    auto *corner = new QWidget(resultTabs);
    corner->setObjectName(QStringLiteral("resultPanelCornerControls"));
    auto *lay = new QHBoxLayout(corner);
    lay->setContentsMargins(4, 1, 6, 1);
    lay->setSpacing(3);
    auto *divider = new QFrame(corner);
    divider->setObjectName(QStringLiteral("resultPanelCornerDivider"));
    divider->setFixedSize(1, 12);
    maximizeResultPanel_ = new QToolButton(corner);
    maximizeResultPanel_->setObjectName(QStringLiteral("toggleMaximizeResultPanel"));
    maximizeResultPanel_->setAutoRaise(true);
    maximizeResultPanel_->setCheckable(true);
    maximizeResultPanel_->setIconSize(QSize(13, 13));
    maximizeResultPanel_->setFixedSize(20, 20);
    maximizeResultPanel_->setCursor(Qt::PointingHandCursor);
    hideResultPanel_ = new QToolButton(corner);
    hideResultPanel_->setObjectName(QStringLiteral("hideResultPanel"));
    hideResultPanel_->setAutoRaise(true);
    hideResultPanel_->setIconSize(QSize(13, 13));
    hideResultPanel_->setFixedSize(20, 20);
    hideResultPanel_->setCursor(Qt::PointingHandCursor);
    lay->addWidget(divider, 0, Qt::AlignVCenter);
    lay->addWidget(maximizeResultPanel_, 0, Qt::AlignVCenter);
    lay->addWidget(hideResultPanel_, 0, Qt::AlignVCenter);
    connect(maximizeResultPanel_, &QToolButton::clicked, this, [this](bool checked) {
        setResultPanelMaximized(checked);
    });
    connect(hideResultPanel_, &QToolButton::clicked, this, [this] {
        setEditorFocus(true);
    });
    resultTabs->setCornerWidget(corner, Qt::TopRightCorner);
    if (auto *bar = resultTabs->tabBar()) {
        bar->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(bar, &QWidget::customContextMenuRequested, this, [this, bar](const QPoint &pos) {
            const int idx = bar->tabAt(pos);
            if (idx < 0 || idx >= resultTabs->count())
                return;
            auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(idx));
            if (!page)
                return;
            using Icon = quesail::ui::QuickActionIcon;
            QMenu menu(this);
            if (!page->statementSql.trimmed().isEmpty()) {
                quesail::ui::addIconAction(menu, Icon::Locate, "定位到对应 SQL", &menu, [this, idx, page] {
                    resultTabs->setCurrentIndex(idx);
                    locateResultStatementInEditor(page, true);
                });
                quesail::ui::addIconAction(menu, Icon::Document, "查看执行 SQL", &menu, [this, idx, page] {
                    resultTabs->setCurrentIndex(idx);
                    ensureResultSqlOriginBar(page);
                    if (page->sqlOriginBar) {
                        if (auto *btn = page->sqlOriginBar->findChild<QToolButton *>(QStringLiteral("resultInspectSqlBtn")))
                            btn->setChecked(true);
                    }
                });
                quesail::ui::addIconAction(menu, Icon::Copy, "复制执行 SQL", &menu, [this, page] {
                    QGuiApplication::clipboard()->setText(page->statementSql);
                    emit statusRequested(quesail::trText(QStringLiteral("已复制该结果对应的 SQL 语句")));
                });
                menu.addSeparator();
            }
            quesail::ui::addIconAction(menu, Icon::Edit, "重命名结果标签", &menu, [this, idx] {
                renameResultTab(idx);
            });
            if (!page->isPinned && page->initialized && page->grid) {
                quesail::ui::addIconAction(menu, Icon::Save, "固定结果", &menu, [this, page] {
                    pinPageResult(page);
                });
            }
            // Quick result comparison submenu against any other non-empty result tab.
            QVector<int> otherIndices;
            QVector<quesail::ui::ResultDiffSource> diffSources;
            int leftSourceIdx = -1;
            for (int i = 0; i < resultTabs->count(); ++i) {
                auto *rp = qobject_cast<QueryResultPage *>(resultTabs->widget(i));
                if (!rp)
                    continue;
                quesail::QueryResult snap;
                if (!rp->initialized) {
                    if (rp->pendingResult) snap = *rp->pendingResult;
                } else if (rp->editor && rp->editor->model()) {
                    snap = rp->editor->model()->exportResult();
                } else if (rp->model) {
                    snap = rp->model->displayedResult();
                }
                if (snap.columns.isEmpty())
                    continue;
                if (rp == page)
                    leftSourceIdx = diffSources.size();
                else
                    otherIndices.append(diffSources.size());
                QString title = resultTabs->tabText(i).trimmed();
                if (title.isEmpty())
                    title = quesail::trText(QStringLiteral("结果 %1")).arg(diffSources.size() + 1);
                diffSources.append({title, std::move(snap)});
            }
            if (leftSourceIdx >= 0 && !otherIndices.isEmpty()) {
                QMenu *cmpMenu = menu.addMenu(quesail::ui::quickActionIcon(Icon::Compare, false,
                    QColor(quesail::activeThemeSpec().colors.textSecondary)),
                    quesail::trText(QStringLiteral("对比结果")));
                for (int k = 0; k < otherIndices.size(); ++k) {
                    const int rIdx = otherIndices.at(k);
                    const QString targetTitle = diffSources.at(rIdx).title;
                    quesail::ui::addIconAction(*cmpMenu, Icon::Compare,
                        quesail::trText(QStringLiteral("与「%1」对比")).arg(targetTitle),
                        cmpMenu, [this, diffSources, leftSourceIdx, rIdx] {
                            quesail::ui::ResultDiffDialog dialog(diffSources, leftSourceIdx, rIdx, this);
                            dialog.exec();
                        });
                }
            }
            if (page->isPinned) {
                menu.addSeparator();
                quesail::ui::addIconAction(menu, Icon::Close, "关闭固定结果", &menu, [this, page] {
                    pinnedResultTabs_.removeAll(page);
                    const int rmIdx = resultTabs->indexOf(page);
                    if (rmIdx >= 0) resultTabs->removeTab(rmIdx);
                    page->deleteLater();
                    QTimer::singleShot(0, this, [this] { updateResultColumnActions(); });
                });
                if (pinnedResultTabs_.size() >= 2) {
                    quesail::ui::addIconAction(menu, Icon::Erase, "关闭其他固定结果", &menu, [this, page] {
                        const auto copy = pinnedResultTabs_;
                        for (auto *other : copy) {
                            if (other == page) continue;
                            pinnedResultTabs_.removeAll(other);
                            const int rmIdx = resultTabs->indexOf(other);
                            if (rmIdx >= 0) resultTabs->removeTab(rmIdx);
                            other->deleteLater();
                        }
                        QTimer::singleShot(0, this, [this] { updateResultColumnActions(); });
                    });
                }
            }
            menu.exec(bar->mapToGlobal(pos));
        });
    }
    refreshResultPanelControls();
}

void QueryPane::refreshResultPanelControls() {
    using Icon = quesail::ui::QuickActionIcon;
    const QColor fg(quesail::activeThemeSpec().colors.textSecondary);
    if (maximizeResultPanel_) {
        const QSignalBlocker block(maximizeResultPanel_);
        maximizeResultPanel_->setChecked(resultPanelMaximized);
        maximizeResultPanel_->setIcon(quesail::ui::quickActionIcon(
            resultPanelMaximized ? Icon::RestorePanel : Icon::MaximizePanel, false, fg));
        const QString maxTip = quesail::trText(
            resultPanelMaximized ? QStringLiteral("还原结果面板") : QStringLiteral("最大化结果面板"));
        maximizeResultPanel_->setToolTip(maxTip);
        maximizeResultPanel_->setAccessibleName(maxTip);
    }
    if (hideResultPanel_) {
        hideResultPanel_->setIcon(quesail::ui::quickActionIcon(Icon::Close, false, fg));
        const QString shortcutText = QKeySequence(QStringLiteral("Ctrl+J")).toString(QKeySequence::NativeText);
        hideResultPanel_->setToolTip(quesail::trText(QStringLiteral("隐藏结果面板 (%1)")).arg(shortcutText));
        hideResultPanel_->setAccessibleName(quesail::trText(QStringLiteral("隐藏结果面板")));
    }
}

void QueryPane::setEditorFocus(bool value) {
    if (kind != quesail::WorkspaceTabKind::Query) {
        editorFocus = false;
        return;
    }
    if (value) {
        if (!editorFocus && !resultPanelMaximized && resultSplitter) {
            const auto sizes = resultSplitter->sizes();
            if (sizes.size() >= 2 && sizes[0] > 0 && sizes[1] > 0)
                savedResultSplitterSizes_ = sizes;
        }
        if (resultPanelMaximized) {
            resultPanelMaximized = false;
            if (editorArea_)
                editorArea_->setVisible(true);
        }
        editorFocus = true;
        resultArea->setVisible(false);
        focusEditor->setChecked(true);
        if (editor && editor->isVisible())
            editor->setFocus();
    } else {
        editorFocus = false;
        resultArea->setVisible(true);
        focusEditor->setChecked(false);
        if (!resultPanelMaximized) {
            if (editorArea_)
                editorArea_->setVisible(true);
            if (resultSplitter && resultSplitter->sizes().value(1) <= 0) {
                const bool horiz = resultSplitter->orientation() == Qt::Horizontal;
                const QList<int> fallback = horiz ? QList<int>{600, 600} : QList<int>{360, 350};
                resultSplitter->setSizes(
                    savedResultSplitterSizes_.size() >= 2 && savedResultSplitterSizes_[0] > 0 && savedResultSplitterSizes_[1] > 0
                        ? savedResultSplitterSizes_
                        : fallback);
            }
        }
    }
    refreshResultPanelControls();
}

void QueryPane::setResultPanelMaximized(bool maximized) {
    if (kind != quesail::WorkspaceTabKind::Query) {
        resultPanelMaximized = false;
        return;
    }
    if (maximized) {
        if (!resultPanelMaximized && !editorFocus && resultSplitter) {
            const auto sizes = resultSplitter->sizes();
            if (sizes.size() >= 2 && sizes[0] > 0 && sizes[1] > 0)
                savedResultSplitterSizes_ = sizes;
        }
        if (editorFocus) {
            editorFocus = false;
            if (focusEditor)
                focusEditor->setChecked(false);
        }
        resultPanelMaximized = true;
        if (editorArea_)
            editorArea_->setVisible(false);
        resultArea->setVisible(true);
    } else if (resultPanelMaximized) {
        resultPanelMaximized = false;
        if (editorArea_)
            editorArea_->setVisible(true);
        if (!editorFocus && resultSplitter) {
            const bool horiz = resultSplitter->orientation() == Qt::Horizontal;
            const QList<int> fallback = horiz ? QList<int>{600, 600} : QList<int>{360, 350};
            resultSplitter->setSizes(
                savedResultSplitterSizes_.size() >= 2 && savedResultSplitterSizes_[0] > 0 && savedResultSplitterSizes_[1] > 0
                    ? savedResultSplitterSizes_
                    : fallback);
        }
    }
    refreshResultPanelControls();
}

void QueryPane::toggleResultPanelVisible() {
    if (kind != quesail::WorkspaceTabKind::Query)
        return;
    const bool hidden = editorFocus || !resultArea->isVisible() ||
                        (resultSplitter && resultSplitter->sizes().value(1) <= 0);
    setEditorFocus(!hidden);
}

void QueryPane::setResultsLayout(bool horizontal) {
    if (kind != quesail::WorkspaceTabKind::Query)
        return;
    setResultPanelMaximized(false);
    setEditorFocus(false);
    resultsBelow->setChecked(!horizontal);
    resultsBeside->setChecked(horizontal);
    resultSplitter->setOrientation(horizontal ? Qt::Horizontal : Qt::Vertical);
    resultSplitter->setSizes(horizontal ? QList<int>{600, 600} : QList<int>{360, 350});
}

bool QueryPane::continueOnErrorEnabled() const {
    return continueOnError && continueOnError->isChecked();
}

void QueryPane::setContinueOnError(bool enabled) {
    if (!continueOnError)
        return;
    const QSignalBlocker blocker(continueOnError);
    continueOnError->setChecked(enabled);
}
