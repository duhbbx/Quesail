#include "query_pane.hpp"
#include "data_pane.hpp"
#include "result_diff_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_filter.hpp"
#include "theme_style.hpp"
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

namespace {

constexpr int kMaxResultTabTitleLength = 48;

QString clampResultTabTitle(QString name) {
    name = name.trimmed();
    if (name.size() > kMaxResultTabTitleLength) {
        int len = kMaxResultTabTitleLength;
        if (len > 0 && name.at(len - 1).isHighSurrogate())
            --len;
        name = name.left(len).trimmed();
    }
    return name;
}

class ResultTabRenameDialog final : public quesail::ui::Dialog {
public:
    ResultTabRenameDialog(const QString &currentTitle, const QString &defaultTitle,
                          bool canResetToDefault, QWidget *parent = nullptr)
        : quesail::ui::Dialog(parent), defaultTitle_(defaultTitle), canReset_(canResetToDefault) {
        setObjectName(QStringLiteral("resultTabRenameDialog"));
        setWindowTitle(quesail::trText(QStringLiteral("重命名结果标签")));
        setMinimumWidth(440);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(20, 18, 20, 16);
        root->setSpacing(14);

        auto *header = new QHBoxLayout;
        header->setSpacing(12);
        auto *iconLbl = new QLabel(this);
        iconLbl->setObjectName(QStringLiteral("resultTabRenameIcon"));
        iconLbl->setFixedSize(32, 32);
        iconLbl->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Edit, true).pixmap(32, 32));
        header->addWidget(iconLbl, 0, Qt::AlignTop);

        auto *titleCol = new QVBoxLayout;
        titleCol->setSpacing(2);
        auto *titleLbl = new QLabel(quesail::trText(QStringLiteral("重命名结果标签")), this);
        titleLbl->setObjectName(QStringLiteral("resultTabRenameTitle"));
        titleLbl->setTextFormat(Qt::PlainText);
        quesail::ui::applyRelativeFont(titleLbl, 3, true);
        titleCol->addWidget(titleLbl);
        auto *subtitleLbl = new QLabel(quesail::trText(QStringLiteral("自定义当前结果集标签名称，最多 48 个字符")), this);
        subtitleLbl->setObjectName(QStringLiteral("muted"));
        subtitleLbl->setTextFormat(Qt::PlainText);
        subtitleLbl->setWordWrap(true);
        titleCol->addWidget(subtitleLbl);
        header->addLayout(titleCol, 1);
        root->addLayout(header);

        auto *inputCol = new QVBoxLayout;
        inputCol->setSpacing(6);
        auto *labelRow = new QHBoxLayout;
        labelRow->setSpacing(8);
        auto *nameLbl = new QLabel(quesail::trText(QStringLiteral("标签名称")), this);
        nameLbl->setObjectName(QStringLiteral("resultTabRenameLabel"));
        nameLbl->setTextFormat(Qt::PlainText);
        labelRow->addWidget(nameLbl);
        labelRow->addStretch(1);
        counterLbl_ = new QLabel(this);
        counterLbl_->setObjectName(QStringLiteral("muted"));
        counterLbl_->setProperty("i18nSkip", true);
        counterLbl_->setTextFormat(Qt::PlainText);
        labelRow->addWidget(counterLbl_);
        inputCol->addLayout(labelRow);

        input_ = new quesail::ui::TextInput(this);
        input_->setObjectName(QStringLiteral("resultTabRenameInput"));
        input_->setMinimumHeight(34);
        input_->setMaxLength(kMaxResultTabTitleLength);
        input_->setClearButtonEnabled(true);
        input_->setPlaceholderText(quesail::trText(canReset_
            ? QStringLiteral("输入标签名称，留空将恢复默认名称")
            : QStringLiteral("输入标签名称")));
        input_->setText(currentTitle);
        inputCol->addWidget(input_);
        root->addLayout(inputCol);

        auto *footer = new QHBoxLayout;
        footer->setSpacing(8);
        if (canReset_) {
            resetBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("恢复默认")), this);
            resetBtn_->setObjectName(QStringLiteral("resultTabRenameReset"));
            resetBtn_->setAutoDefault(false);
            footer->addWidget(resetBtn_);
            connect(resetBtn_, &QPushButton::clicked, this, [this] {
                input_->setText(defaultTitle_);
                input_->selectAll();
                input_->setFocus();
            });
        }
        footer->addStretch(1);
        auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
        cancelBtn->setObjectName(QStringLiteral("resultTabRenameCancel"));
        cancelBtn->setAutoDefault(false);
        okBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("确定")), this);
        okBtn_->setObjectName(QStringLiteral("resultTabRenameConfirm"));
        okBtn_->setProperty("primary", true);
        okBtn_->setDefault(true);
        footer->addWidget(cancelBtn);
        footer->addWidget(okBtn_);
        root->addLayout(footer);

        const auto updateState = [this] {
            const QString raw = input_->text();
            const QString trimmed = raw.trimmed();
            counterLbl_->setText(QStringLiteral("%1 / %2").arg(raw.size()).arg(kMaxResultTabTitleLength));
            if (resetBtn_)
                resetBtn_->setEnabled(trimmed != defaultTitle_);
            okBtn_->setEnabled(canReset_ || !trimmed.isEmpty());
        };
        connect(input_, &QLineEdit::textChanged, this, updateState);
        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(okBtn_, &QPushButton::clicked, this, [this] {
            if (okBtn_->isEnabled())
                accept();
        });
        connect(input_, &QLineEdit::returnPressed, this, [this] {
            if (okBtn_->isEnabled())
                accept();
        });

        quesail::ui::applyTheme(this, quesail::activeThemeSpec());
        updateState();
        input_->selectAll();
        input_->setFocus();
    }

    QString titleText() const { return clampResultTabTitle(input_->text()); }

private:
    QString defaultTitle_;
    bool canReset_ = false;
    quesail::ui::TextInput *input_ = nullptr;
    QLabel *counterLbl_ = nullptr;
    QPushButton *resetBtn_ = nullptr;
    QPushButton *okBtn_ = nullptr;
};

} // namespace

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
    pinnedPage->statementSource = page->statementSource;
    pinnedPage->statementBegin = page->statementBegin;
    pinnedPage->statementEnd = page->statementEnd;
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

void QueryPane::bindResultStatementSource(QueryResultPage *page, const quesail::QueryOutcome &outcome,
                                          const quesail::QueryResult &result, int resultIndex,
                                          bool primaryOnly, const QueryMessageSource &source) {
    if (!page)
        return;
    page->statementSource = {};
    page->statementBegin = 0;
    page->statementEnd = 0;
    if (kind != quesail::WorkspaceTabKind::Query || !source.document)
        return;
    const int targetIdx = result.statementIndex >= 0 ? result.statementIndex : resultIndex;
    auto it = std::find_if(outcome.statementTrace.cbegin(), outcome.statementTrace.cend(),
                           [targetIdx](const auto &t) { return t.index == targetIdx; });
    if (it == outcome.statementTrace.cend() && primaryOnly && outcome.statementTrace.size() == 1)
        it = outcome.statementTrace.cbegin();
    if (it != outcome.statementTrace.cend() && it->end > it->begin) {
        page->statementSource = source;
        page->statementBegin = it->begin;
        page->statementEnd = it->end;
    } else if (outcome.statementTrace.isEmpty() && source.length > 0) {
        page->statementSource = source;
        page->statementBegin = 0;
        page->statementEnd = source.length;
    }
}

void QueryPane::locateResultTabStatement(int index) {
    if (kind != quesail::WorkspaceTabKind::Query || !resultTabs || !editor ||
        editor->largeDocument() || !scriptReady())
        return;
    if (index < 0 || index >= resultTabs->count())
        return;
    auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(index));
    if (!page)
        return;
    auto *doc = editor->document();
    if (!doc || page->statementSource.document != doc || page->statementSource.revision != doc->revision())
        return;
    const int start = page->statementSource.start + page->statementBegin;
    const int end = page->statementSource.start + page->statementEnd;
    if (start < 0 || end <= start || start >= doc->characterCount() || end > doc->characterCount())
        return;
    editor->centerRangeInViewport(start, qMin(end, doc->characterCount() - 1), true);
}

void QueryPane::renameResultTab(int index) {
    if (index < 0 || index >= resultTabs->count())
        return;
    QWidget *widget = resultTabs->widget(index);
    if (!widget || widget == messages || widget == analysis || widget == astView ||
        widget == generatedSqlPage_ || widget == planView || widget == chartView)
        return;
    auto *resultPage = qobject_cast<QueryResultPage *>(widget);
    if (widget != primaryPage_ && !pinnedResultTabs_.contains(widget) && !resultPage)
        return;
    QString defaultTitle;
    bool canResetToDefault = false;
    if (widget == primaryPage_) {
        canResetToDefault = true;
        defaultTitle = (primaryPage_ && !primaryPage_->unmaskedResult.title.isEmpty())
            ? primaryPage_->unmaskedResult.title
            : quesail::trText(QStringLiteral("结果 %1")).arg(1);
    } else if (resultPage && !resultPage->isPinned) {
        canResetToDefault = true;
        int ordinal = 0;
        for (int i = 0; i <= index; ++i) {
            if (auto *rp = qobject_cast<QueryResultPage *>(resultTabs->widget(i)); rp && !rp->isPinned)
                ++ordinal;
        }
        const QString resTitle = !resultPage->unmaskedResult.title.isEmpty()
            ? resultPage->unmaskedResult.title
            : (resultPage->pendingResult ? resultPage->pendingResult->title : QString{});
        defaultTitle = !resTitle.isEmpty()
            ? resTitle
            : quesail::trText(QStringLiteral("结果 %1")).arg(qMax(1, ordinal));
    }
    ResultTabRenameDialog dialog(resultTabs->tabText(index), defaultTitle, canResetToDefault, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString name = dialog.titleText();
    if (widget == primaryPage_) {
        customPrimaryResultTitle_ = (name.isEmpty() || name == defaultTitle) ? QString{} : name;
        resultTabs->setTabText(index, !name.isEmpty() ? name : defaultTitle);
    } else if (canResetToDefault) {
        resultTabs->setTabText(index, !name.isEmpty() ? name : defaultTitle);
    } else if (!name.isEmpty()) {
        resultTabs->setTabText(index, name);
    }
    relayoutResultTabBar();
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

