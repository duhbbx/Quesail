#include "query_pane.hpp"
#include "data_pane.hpp"
#include "result_diff_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_filter.hpp"
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <algorithm>
#include <utility>

void QueryPane::compareResults() {
    comparePageResults(activeResultPage());
}

void QueryPane::comparePageResults(QueryResultPage *preferredLeft) {
    if (!resultTabs)
        return;
    QVector<quesail::ui::ResultDiffSource> sources;
    int leftIdx = 0;
    int rightIdx = 1;
    for (int i = 0; i < resultTabs->count(); ++i) {
        auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(i));
        if (!page)
            continue;
        quesail::QueryResult snapshot;
        if (!page->initialized) {
            if (page->pendingResult)
                snapshot = *page->pendingResult;
        } else if (page->editor && page->editor->model()) {
            snapshot = page->editor->model()->exportResult();
        } else if (page->model) {
            snapshot = page->model->displayedResult();
        }
        if (snapshot.columns.isEmpty())
            continue;
        if (page == preferredLeft)
            leftIdx = sources.size();
        QString tabTitle = resultTabs->tabText(i).trimmed();
        if (tabTitle.isEmpty())
            tabTitle = quesail::trText(QStringLiteral("结果 %1")).arg(sources.size() + 1);
        sources.append({tabTitle, std::move(snapshot)});
    }
    if (sources.size() < 2) {
        summary->setText(quesail::trText(QStringLiteral("至少需要 2 个非空结果集才可进行对比（可先固定一个结果后再执行）")));
        return;
    }
    if (leftIdx == rightIdx)
        rightIdx = (leftIdx + 1) % sources.size();
    quesail::ui::ResultDiffDialog dialog(sources, leftIdx, rightIdx, this);
    dialog.exec();
}

void QueryPane::pinPageResult(QueryResultPage *page) {
    if (!page || !page->initialized || !page->grid)
        return;
    quesail::QueryResult snapshot;
    if (auto *rm = dynamic_cast<ResultModel *>(page->grid->model()))
        snapshot = rm->displayedResult();
    else if (page->editor)
        snapshot = page->editor->model()->exportResult();
    if (snapshot.columns.isEmpty())
        return;
    constexpr int maxPinnedTabs = 8;
    if (pinnedResultTabs_.size() >= maxPinnedTabs) {
        summary->setText(quesail::trText(QString("最多同时固定 %1 个结果快照，请先关闭不需要的固定结果页。")).arg(maxPinnedTabs));
        return;
    }
    auto *pinnedPage = new QueryResultPage(false, true,
                                           kind == quesail::WorkspaceTabKind::Query,
                                           kind == quesail::WorkspaceTabKind::Definition,
                                           resultTabs);
    pinnedPage->ensureInitialized();
    wireResultPage(pinnedPage);
    pinnedPage->unmaskedResult = snapshot;
    pinnedPage->grid->setObjectName("pinnedResultTable");
    pinnedPage->grid->setProperty("quesailDialect", int(resultExportDriver));
    pinnedPage->grid->setProperty("quesailMinimalQuoting", minimalQuoting_);
    pinnedPage->model->setProperty("isPinnedSnapshot", true);
    pinnedPage->model->setShowColumnComments(showColumnComments_);
    pinnedPage->model->setTypeColorCodingEnabled(typeColorCoding_);
    pinnedPage->model->setPageSize(100);
    pinnedPage->model->setResult(std::move(snapshot));
    quesail::ui::configureResultGrid(pinnedPage->grid, [this, pinnedPage](QMenu &menu, const QModelIndex &) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Close, "关闭固定结果", pinnedPage, [this, pinnedPage] {
            pinnedResultTabs_.removeAll(pinnedPage);
            const int idx = resultTabs->indexOf(pinnedPage);
            if (idx >= 0) resultTabs->removeTab(idx);
            pinnedPage->deleteLater();
            QTimer::singleShot(0, this, [this] { updateResultColumnActions(); });
        });
    });
    quesail::ui::autoFitGridColumns(pinnedPage->grid, maxGridColumnWidth_);
    hookGridSelection(pinnedPage->grid);
    pinnedPage->grid->horizontalHeader()->setSortIndicatorShown(true);
    pinnedPage->grid->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    connect(pinnedPage->grid->horizontalHeader(), &QHeaderView::sectionClicked, this, [this, pinnedPage](int column) {
        if (!pinnedPage->model || column < 0 || column >= pinnedPage->model->columnCount())
            return;
        const auto order = pinnedPage->grid->horizontalHeader()->sortIndicatorSection() == column
            ? pinnedPage->grid->horizontalHeader()->sortIndicatorOrder() : Qt::AscendingOrder;
        pinnedPage->model->setSortColumn(column, order, false);
        updatePageColumnActions(pinnedPage);
    });
    retranslatePageControls(pinnedPage);
    if (page->summaryLabel && pinnedPage->summaryLabel)
        pinnedPage->summaryLabel->setText(page->summaryLabel->text());
    const int sourceIdx = resultTabs->indexOf(page);
    const QString sourceTitle = sourceIdx >= 0 ? resultTabs->tabText(sourceIdx) : resultTabs->tabText(resultTabs->currentIndex());
    const int insertAt = resultTabs->indexOf(messages);
    const int tabIndex = resultTabs->insertTab(insertAt >= 0 ? insertAt : resultTabs->count(),
                                             pinnedPage,
                                             quesail::trText(QStringLiteral("固定 · %1")).arg(sourceTitle));
    pinnedResultTabs_.append(pinnedPage);
    resultTabs->setCurrentIndex(tabIndex);
    updateResultColumnActions();
}

void QueryPane::renameResultTab(int index) {
    if (index < 0 || index >= resultTabs->count())
        return;
    QWidget *widget = resultTabs->widget(index);
    if (!widget || widget == messages || widget == analysis || widget == astView ||
        widget == generatedSqlPage_ || widget == planView || widget == chartView)
        return;
    if (widget != primaryPage_ && !pinnedResultTabs_.contains(widget) && !qobject_cast<QueryResultPage *>(widget))
        return;
    bool ok = false;
    QString name = QInputDialog::getText(this, QStringLiteral("重命名结果标签"),
                                         QStringLiteral("标签名称"), QLineEdit::Normal,
                                         resultTabs->tabText(index), &ok).trimmed();
    if (!ok)
        return;
    if (name.size() > 48) {
        int len = 48;
        if (len > 0 && name.at(len - 1).isHighSurrogate())
            --len;
        name = name.left(len).trimmed();
    }
    if (widget == primaryPage_) {
        customPrimaryResultTitle_ = name;
        const QString effective = !name.isEmpty()
            ? name
            : (primaryPage_ && !primaryPage_->unmaskedResult.title.isEmpty()
                   ? primaryPage_->unmaskedResult.title
                   : QStringLiteral("结果 1"));
        resultTabs->setTabText(index, effective);
    } else if (!name.isEmpty()) {
        resultTabs->setTabText(index, name);
    }
}

void QueryPane::updateResultSearchHighlight(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->searchCount)
        return;
    auto* grid = page->grid;
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    const QString query = page->searchInput ? page->searchInput->text() : QString{};
    if (!rm && !dm) {
        page->searchCount->setText(quesail::trText(QStringLiteral("0 匹配")));
        if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(false);
        if (page->searchNextBtn) page->searchNextBtn->setEnabled(false);
        return;
    }
    if (rm) rm->setSearchHighlight(query, false);
    else dm->setSearchHighlight(query, false);
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    if (matches.isEmpty()) {
        page->searchCount->setText(quesail::trText(query.isEmpty() ? QStringLiteral("0 匹配") : QStringLiteral("无匹配")));
        if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(false);
        if (page->searchNextBtn) page->searchNextBtn->setEnabled(false);
        return;
    }
    page->searchCount->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(true);
    if (page->searchNextBtn) page->searchNextBtn->setEnabled(true);
    if (curIdx >= 0 && curIdx < matches.size()) {
        const auto m = matches.at(curIdx);
        const QModelIndex idx = grid->model()->index(m.row, m.column);
        if (idx.isValid()) {
            grid->setCurrentIndex(idx);
            grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        }
    }
}

void QueryPane::stepResultSearchMatch(int delta, QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page)
        return;
    auto* grid = page->grid;
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    if ((!rm && !dm) || !page->searchCount)
        return;
    const auto next = rm ? rm->navigateSearchMatch(delta) : dm->navigateSearchMatch(delta);
    if (!next)
        return;
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    page->searchCount->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    const QModelIndex idx = grid->model()->index(next->row, next->column);
    if (idx.isValid()) {
        grid->setCurrentIndex(idx);
        grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
    }
}

