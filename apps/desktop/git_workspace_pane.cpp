// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "git_workspace_pane.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "git_file_history_dialog.hpp"
#include "git_repo_registry.hpp"
#include "git_workspace_actions.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "sql_diff_view.hpp"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRunnable>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QThreadPool>
#include <QVBoxLayout>

namespace {
constexpr int kRoleRelPath = Qt::UserRole;
constexpr int kRoleStatus = Qt::UserRole + 1;
constexpr int kRoleIsSql = Qt::UserRole + 2;

quesail::DatabaseKind guessDialectForFile(const quesail::GitRepoScriptConfig &cfg, const QString &relPath) {
    if (const auto rule = quesail::matchGitScriptRule(cfg, relPath)) {
        const auto kind = quesail::databaseKindFromKey(rule->dialectKey);
        if (kind != quesail::DatabaseKind::Unknown)
            return kind;
    }
    return quesail::DatabaseKind::PostgreSQL;
}

bool isScriptExt(const QString &path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    static const QStringList kExts{
        QStringLiteral("sh"), QStringLiteral("bash"), QStringLiteral("zsh"),
        QStringLiteral("ps1"), QStringLiteral("bat"), QStringLiteral("cmd"), QStringLiteral("py")
    };
    return kExts.contains(ext);
}
} // namespace

GitWorkspacePane::GitWorkspacePane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("gitWorkspacePane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("queryToolbar"));
    auto *bar = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(bar, 6, 6, 10);
    bar->setSpacing(6);

    repoSelect_ = new quesail::ui::Select(toolbar);
    repoSelect_->setMinimumWidth(200);
    chooseDirBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("选择目录")), QStringLiteral("gitChooseDir"), toolbar);
    initBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("初始化")), QStringLiteral("gitInitRepo"), toolbar);
    cloneBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("克隆")), QStringLiteral("gitCloneRepo"), toolbar);
    branchSelect_ = new quesail::ui::Select(toolbar);
    branchSelect_->setMinimumWidth(140);
    branchBadge_ = quesail::ui::makeBadgeLabel(quesail::trText(QStringLiteral("未加载仓库")), QStringLiteral("default"), toolbar);
    fetchBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("获取")), QStringLiteral("gitFetch"), toolbar);
    pullBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("拉取")), QStringLiteral("gitPull"), toolbar);
    pushBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("推送")), QStringLiteral("gitPush"), toolbar);
    refreshBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")), QStringLiteral("gitRefresh"),
                                          quesail::ui::QuickActionIcon::Refresh, toolbar);
    sqlOnlyCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("仅 SQL 与脚本")), toolbar);
    sqlOnlyCheck_->setChecked(true);

    bar->addWidget(repoSelect_);
    bar->addWidget(chooseDirBtn_);
    bar->addWidget(initBtn_);
    bar->addWidget(cloneBtn_);
    bar->addSpacing(6);
    bar->addWidget(branchSelect_);
    bar->addWidget(branchBadge_);
    bar->addWidget(fetchBtn_);
    bar->addWidget(pullBtn_);
    bar->addWidget(pushBtn_);
    bar->addWidget(refreshBtn_);
    bar->addStretch(1);
    bar->addWidget(sqlOnlyCheck_);
    root->addWidget(toolbar);

    // Main splitters
    auto *vSplit = new QSplitter(Qt::Vertical, this);
    auto *topSplit = new QSplitter(Qt::Horizontal, vSplit);

    // Left: staged + unstaged + commit composer
    auto *left = new QWidget(topSplit);
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(8, 6, 4, 4);
    leftLayout->setSpacing(6);

    auto *stagedRow = new QHBoxLayout;
    stagedRow->addWidget(new QLabel(quesail::trText(QStringLiteral("已暂存的更改")), left), 1);
    unstageBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("取消暂存")), QStringLiteral("gitUnstageSel"), left);
    unstageAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全部取消")), QStringLiteral("gitUnstageAll"), left);
    stagedRow->addWidget(unstageBtn_);
    stagedRow->addWidget(unstageAllBtn_);
    leftLayout->addLayout(stagedRow);

    stagedList_ = new QListWidget(left);
    stagedList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    leftLayout->addWidget(stagedList_, 1);

    auto *unstagedRow = new QHBoxLayout;
    unstagedRow->addWidget(new QLabel(quesail::trText(QStringLiteral("未暂存的更改")), left), 1);
    stageBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("暂存")), QStringLiteral("gitStageSel"), left);
    stageAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全部暂存")), QStringLiteral("gitStageAll"), left);
    discardBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("放弃更改")), QStringLiteral("gitDiscardSel"), left);
    unstagedRow->addWidget(stageBtn_);
    unstagedRow->addWidget(stageAllBtn_);
    unstagedRow->addWidget(discardBtn_);
    leftLayout->addLayout(unstagedRow);

    unstagedList_ = new QListWidget(left);
    unstagedList_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    leftLayout->addWidget(unstagedList_, 1);

    auto *quickRow = new QHBoxLayout;
    openEditorBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("在编辑器打开")), QStringLiteral("gitOpenInEditor"),
                                             quesail::ui::QuickActionIcon::Query, left);
    historyBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("文件历史")), QStringLiteral("gitFileHistory"), left);
    quickRow->addWidget(openEditorBtn_);
    quickRow->addWidget(historyBtn_);
    quickRow->addStretch(1);
    leftLayout->addLayout(quickRow);

    safetyBanner_ = new QLabel(left);
    safetyBanner_->setWordWrap(true);
    safetyBanner_->setVisible(false);
    leftLayout->addWidget(safetyBanner_);

    commitMsgEdit_ = new QPlainTextEdit(left);
    commitMsgEdit_->setPlaceholderText(quesail::trText(QStringLiteral("输入提交说明")));
    commitMsgEdit_->setMaximumHeight(82);
    leftLayout->addWidget(commitMsgEdit_);

    auto *commitOptRow = new QHBoxLayout;
    amendCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("Amend 上次提交")), left);
    lintCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("提交前检查 SQL 语法")), left);
    lintCheck_->setChecked(true);
    commitBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("提交")), QStringLiteral("gitCommitBtn"), left);
    commitBtn_->setProperty("primary", true);
    commitOptRow->addWidget(amendCheck_);
    commitOptRow->addWidget(lintCheck_);
    commitOptRow->addStretch(1);
    commitOptRow->addWidget(commitBtn_);
    leftLayout->addLayout(commitOptRow);

    // Right: reusable Side-by-Side / Unified SQL diff view
    auto *right = new QWidget(topSplit);
    auto *rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(4, 6, 8, 4);
    diffView_ = new SqlDiffView(right);
    rightLayout->addWidget(diffView_, 1);

    topSplit->addWidget(left);
    topSplit->addWidget(right);
    topSplit->setStretchFactor(0, 2);
    topSplit->setStretchFactor(1, 3);

    // Bottom tabs
    bottomTabs_ = new QTabWidget(vSplit);

    // Tab 0: History
    auto *historyPage = new QSplitter(Qt::Horizontal, bottomTabs_);
    commitTable_ = new QTableWidget(0, 4, historyPage);
    commitTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("提交")), quesail::trText(QStringLiteral("作者")),
        quesail::trText(QStringLiteral("时间")), quesail::trText(QStringLiteral("提交说明"))
    });
    commitTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    commitTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    commitTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    commitTable_->verticalHeader()->hide();
    commitTable_->verticalHeader()->setDefaultSectionSize(23);
    commitTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    commitFilesList_ = new QListWidget(historyPage);
    historyPage->addWidget(commitTable_);
    historyPage->addWidget(commitFilesList_);
    historyPage->setStretchFactor(0, 3);
    historyPage->setStretchFactor(1, 1);
    bottomTabs_->addTab(historyPage, quesail::trText(QStringLiteral("提交历史")));

    // Tab 1: Stash
    auto *stashPage = new QWidget(bottomTabs_);
    auto *stashLayout = new QVBoxLayout(stashPage);
    auto *stashBtns = new QHBoxLayout;
    auto *stashPushBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("保存当前改动")), QStringLiteral("gitStashPush"), stashPage);
    auto *stashApplyBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("应用")), QStringLiteral("gitStashApply"), stashPage);
    auto *stashPopBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("弹出")), QStringLiteral("gitStashPop"), stashPage);
    auto *stashDropBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("删除")), QStringLiteral("gitStashDrop"), stashPage);
    stashBtns->addWidget(stashPushBtn);
    stashBtns->addWidget(stashApplyBtn);
    stashBtns->addWidget(stashPopBtn);
    stashBtns->addWidget(stashDropBtn);
    stashBtns->addStretch(1);
    stashLayout->addLayout(stashBtns);
    stashTable_ = new QTableWidget(0, 3, stashPage);
    stashTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("引用")), quesail::trText(QStringLiteral("分支")), quesail::trText(QStringLiteral("说明"))
    });
    stashTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    stashTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    stashTable_->verticalHeader()->hide();
    stashTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    stashLayout->addWidget(stashTable_, 1);
    bottomTabs_->addTab(stashPage, quesail::trText(QStringLiteral("暂存栈")));

    // Tab 2: .quesail-scripts.json rules
    auto *rulesPage = new QWidget(bottomTabs_);
    auto *rulesLayout = new QVBoxLayout(rulesPage);
    auto *rulesBtns = new QHBoxLayout;
    auto *addRuleBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("添加规则")), QStringLiteral("gitRuleAdd"), rulesPage);
    auto *delRuleBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("删除规则")), QStringLiteral("gitRuleDel"), rulesPage);
    auto *saveRulesBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("保存规则文件")), QStringLiteral("gitRuleSave"), rulesPage);
    rulesBtns->addWidget(addRuleBtn);
    rulesBtns->addWidget(delRuleBtn);
    rulesBtns->addWidget(saveRulesBtn);
    rulesBtns->addStretch(1);
    rulesLayout->addLayout(rulesBtns);
    rulesTable_ = new QTableWidget(0, 4, rulesPage);
    rulesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("路径通配符")), quesail::trText(QStringLiteral("SQL 方言键")),
        quesail::trText(QStringLiteral("默认数据库")), quesail::trText(QStringLiteral("默认 Schema"))
    });
    rulesTable_->verticalHeader()->hide();
    rulesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    rulesLayout->addWidget(rulesTable_, 1);
    bottomTabs_->addTab(rulesPage, quesail::trText(QStringLiteral("方言规则")));

    vSplit->addWidget(topSplit);
    vSplit->addWidget(bottomTabs_);
    vSplit->setStretchFactor(0, 3);
    vSplit->setStretchFactor(1, 1);
    root->addWidget(vSplit, 1);

    auto *statusBar = new QWidget(this);
    statusBar->setObjectName(QStringLiteral("resultHeader"));
    auto *sLayout = new QHBoxLayout(statusBar);
    sLayout->setContentsMargins(10, 4, 10, 4);
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("请选择或初始化 Git SQL 脚本仓库")), statusBar);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    sLayout->addWidget(statusLabel_, 1);
    root->addWidget(statusBar);

    // Wiring
    connect(repoSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString p = repoSelect_->itemData(idx).toString();
        if (!p.isEmpty() && p != currentRepoPath_)
            setRepositoryPath(p);
    });
    connect(chooseDirBtn_, &QToolButton::clicked, this, &GitWorkspacePane::chooseDirectory);
    connect(initBtn_, &QToolButton::clicked, this, &GitWorkspacePane::initRepo);
    connect(cloneBtn_, &QToolButton::clicked, this, &GitWorkspacePane::cloneRepo);
    connect(branchSelect_, qOverload<int>(&QComboBox::activated), this, &GitWorkspacePane::switchBranch);
    connect(fetchBtn_, &QToolButton::clicked, this, [this] {
        if (summary_.isGitRepo)
            runAsyncOp(quesail::trText(QStringLiteral("正在获取远程更新")),
                       [r = summary_.repoRoot] { return quesail::fetchGitRemote(r); });
    });
    connect(pullBtn_, &QToolButton::clicked, this, [this] {
        if (summary_.isGitRepo)
            runAsyncOp(quesail::trText(QStringLiteral("正在拉取")),
                       [r = summary_.repoRoot] { return quesail::pullGitRemote(r, false); });
    });
    connect(pushBtn_, &QToolButton::clicked, this, [this] {
        if (summary_.isGitRepo)
            runAsyncOp(quesail::trText(QStringLiteral("正在推送")),
                       [r = summary_.repoRoot] { return quesail::pushGitRemote(r, false); });
    });
    connect(refreshBtn_, &QToolButton::clicked, this, &GitWorkspacePane::refreshStatus);
    connect(sqlOnlyCheck_, &QCheckBox::toggled, this, &GitWorkspacePane::rebuildFileLists);

    connect(stagedList_, &QListWidget::itemSelectionChanged, this, [this] {
        if (!stagedList_->selectedItems().isEmpty()) {
            const QSignalBlocker b(unstagedList_);
            unstagedList_->clearSelection();
            loadSelectedFileDiff(true);
        }
        updateActionStates();
    });
    connect(unstagedList_, &QListWidget::itemSelectionChanged, this, [this] {
        if (!unstagedList_->selectedItems().isEmpty()) {
            const QSignalBlocker b(stagedList_);
            stagedList_->clearSelection();
            loadSelectedFileDiff(false);
        }
        updateActionStates();
    });
    connect(stagedList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (item && openSqlFileRequested && summary_.isGitRepo)
            openSqlFileRequested(QDir(summary_.repoRoot).filePath(item->data(kRoleRelPath).toString()));
    });
    connect(unstagedList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (item && openSqlFileRequested && summary_.isGitRepo)
            openSqlFileRequested(QDir(summary_.repoRoot).filePath(item->data(kRoleRelPath).toString()));
    });

    connect(stageBtn_, &QToolButton::clicked, this, &GitWorkspacePane::stageSelected);
    connect(unstageBtn_, &QToolButton::clicked, this, &GitWorkspacePane::unstageSelected);
    connect(stageAllBtn_, &QToolButton::clicked, this, &GitWorkspacePane::stageAll);
    connect(unstageAllBtn_, &QToolButton::clicked, this, &GitWorkspacePane::unstageAll);
    connect(discardBtn_, &QToolButton::clicked, this, &GitWorkspacePane::discardSelected);
    connect(commitBtn_, &QToolButton::clicked, this, &GitWorkspacePane::performCommit);
    connect(openEditorBtn_, &QToolButton::clicked, this, [this] {
        if (!activeDiffRelPath_.isEmpty() && openSqlFileRequested && summary_.isGitRepo)
            openSqlFileRequested(QDir(summary_.repoRoot).filePath(activeDiffRelPath_));
    });
    connect(historyBtn_, &QToolButton::clicked, this, [this] {
        if (!summary_.isGitRepo || activeDiffRelPath_.isEmpty())
            return;
        GitFileHistoryDialog dlg(summary_.repoRoot, activeDiffRelPath_,
                                 guessDialectForFile(scriptConfig_, activeDiffRelPath_), this);
        dlg.openRevisionRequested = openRevisionRequested;
        dlg.fileRestored = [this] { refreshStatus(); };
        dlg.exec();
    });

    // Hunk actions on SqlDiffView
    connect(diffView_, &SqlDiffView::stageHunkRequested, this, [this](const quesail::TextDiffHunk &hunk) {
        if (!summary_.isGitRepo || activeDiffRelPath_.isEmpty())
            return;
        const QString patch = quesail::buildHunkUnifiedPatch(activeDiffRelPath_, hunk);
        runAsyncOp(quesail::trText(QStringLiteral("正在暂存当前块")),
                   [r = summary_.repoRoot, patch] { return quesail::stageGitHunkPatch(r, patch, false); });
    });
    connect(diffView_, &SqlDiffView::unstageHunkRequested, this, [this](const quesail::TextDiffHunk &hunk) {
        if (!summary_.isGitRepo || activeDiffRelPath_.isEmpty())
            return;
        const QString patch = quesail::buildHunkUnifiedPatch(activeDiffRelPath_, hunk);
        runAsyncOp(quesail::trText(QStringLiteral("正在取消暂存当前块")),
                   [r = summary_.repoRoot, patch] { return quesail::stageGitHunkPatch(r, patch, true); });
    });
    connect(diffView_, &SqlDiffView::revertHunkRequested, this, [this](const quesail::TextDiffHunk &hunk) {
        if (!summary_.isGitRepo || activeDiffRelPath_.isEmpty())
            return;
        const QString fullPath = QDir(summary_.repoRoot).filePath(activeDiffRelPath_);
        QFile rf(fullPath);
        if (!rf.open(QIODevice::ReadOnly))
            return;
        const QString cur = QString::fromUtf8(rf.readAll());
        rf.close();
        const QString next = quesail::revertHunkInText(cur, hunk);
        QFile wf(fullPath);
        if (wf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            wf.write(next.toUtf8());
            wf.close();
            refreshStatus();
        }
    });

    connect(commitTable_, &QTableWidget::itemSelectionChanged, this, &GitWorkspacePane::loadSelectedCommitFiles);
    connect(commitFilesList_, &QListWidget::itemSelectionChanged, this, &GitWorkspacePane::loadSelectedCommitFileDiff);

    connect(stashPushBtn, &QToolButton::clicked, this, [this] {
        if (!summary_.isGitRepo)
            return;
        if (const auto req = promptGitStashDialog(this))
            runAsyncOp(quesail::trText(QStringLiteral("正在保存到暂存栈")),
                       [r = summary_.repoRoot, req = *req] {
                           return quesail::pushGitStash(r, req.message, req.includeUntracked);
                       });
    });
    connect(stashApplyBtn, &QToolButton::clicked, this, [this] {
        const int row = stashTable_->currentRow();
        if (summary_.isGitRepo && row >= 0 && row < int(stashes_.size()))
            runAsyncOp(quesail::trText(QStringLiteral("正在应用暂存栈")),
                       [r = summary_.repoRoot, ref = stashes_.at(row).ref] {
                           return quesail::applyOrPopGitStash(r, ref, false);
                       });
    });
    connect(stashPopBtn, &QToolButton::clicked, this, [this] {
        const int row = stashTable_->currentRow();
        if (summary_.isGitRepo && row >= 0 && row < int(stashes_.size()))
            runAsyncOp(quesail::trText(QStringLiteral("正在弹出暂存栈")),
                       [r = summary_.repoRoot, ref = stashes_.at(row).ref] {
                           return quesail::applyOrPopGitStash(r, ref, true);
                       });
    });
    connect(stashDropBtn, &QToolButton::clicked, this, [this] {
        const int row = stashTable_->currentRow();
        if (summary_.isGitRepo && row >= 0 && row < int(stashes_.size()))
            runAsyncOp(quesail::trText(QStringLiteral("正在删除暂存栈")),
                       [r = summary_.repoRoot, ref = stashes_.at(row).ref] {
                           return quesail::dropGitStash(r, ref);
                       });
    });

    connect(addRuleBtn, &QToolButton::clicked, this, [this] {
        const int row = rulesTable_->rowCount();
        rulesTable_->insertRow(row);
        rulesTable_->setItem(row, 0, new QTableWidgetItem(QStringLiteral("mysql/**")));
        rulesTable_->setItem(row, 1, new QTableWidgetItem(quesail::databaseKindKey(quesail::DatabaseKind::MySQL)));
        rulesTable_->setItem(row, 2, new QTableWidgetItem(QString()));
        rulesTable_->setItem(row, 3, new QTableWidgetItem(QString()));
    });
    connect(delRuleBtn, &QToolButton::clicked, this, [this] {
        const int row = rulesTable_->currentRow();
        if (row >= 0)
            rulesTable_->removeRow(row);
    });
    connect(saveRulesBtn, &QToolButton::clicked, this, &GitWorkspacePane::saveRulesFile);

    updateActionStates();
}

GitWorkspacePane::~GitWorkspacePane() {
    if (cancel_)
        cancel_->store(true);
}

void GitWorkspacePane::setDataDirectory(const QString &dataDirectory) {
    dataDirectory_ = dataDirectory;
    refreshRepoCombo();
}

void GitWorkspacePane::setRepositoryPath(const QString &directory) {
    currentRepoPath_ = directory.trimmed();
    if (!dataDirectory_.isEmpty() && !currentRepoPath_.isEmpty()) {
        const QString root = quesail::findGitRepoRoot(currentRepoPath_);
        if (!root.isEmpty())
            addMountedGitRepo(dataDirectory_, root);
        refreshRepoCombo();
    }
    refreshStatus();
}

void GitWorkspacePane::selectFileDiff(const QString &relativePath, bool staged) {
    activeDiffRelPath_ = relativePath;
    activeDiffStaged_ = staged;
    activeDiffIsCommit_ = false;
    QListWidget *list = staged ? stagedList_ : unstagedList_;
    for (int i = 0; i < list->count(); ++i) {
        if (list->item(i)->data(kRoleRelPath).toString() == relativePath) {
            list->setCurrentRow(i);
            return;
        }
    }
    loadSelectedFileDiff(staged);
}

void GitWorkspacePane::restoreSessionState(const QJsonObject &state) {
    const QString path = state.value(QStringLiteral("repoPath")).toString().trimmed();
    if (state.contains(QStringLiteral("sqlOnly")))
        sqlOnlyCheck_->setChecked(state.value(QStringLiteral("sqlOnly")).toBool(true));
    if (!path.isEmpty())
        setRepositoryPath(path);
}

QJsonObject GitWorkspacePane::sessionState() const {
    QJsonObject obj;
    if (!currentRepoPath_.isEmpty())
        obj.insert(QStringLiteral("repoPath"), currentRepoPath_);
    obj.insert(QStringLiteral("sqlOnly"), sqlOnlyCheck_->isChecked());
    return obj;
}

void GitWorkspacePane::chooseDirectory() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择 Git 仓库目录")),
        quesail::ui::defaultOpenDirectory(this, currentRepoPath_));
    if (!dir.isEmpty())
        setRepositoryPath(dir);
}

void GitWorkspacePane::initRepo() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择要初始化为 Git 仓库的目录")),
        quesail::ui::defaultOpenDirectory(this, currentRepoPath_));
    if (dir.isEmpty())
        return;
    const auto res = quesail::initGitRepository(dir, true);
    if (!res.ok) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("初始化失败")), res.error);
        return;
    }
    setRepositoryPath(dir);
}

void GitWorkspacePane::cloneRepo() {
    const auto req = promptGitCloneDialog(this);
    if (!req)
        return;
    runAsyncOp(quesail::trText(QStringLiteral("正在克隆仓库")), [this, req = *req] {
        const auto res = quesail::cloneGitRepository(req.remoteUrl, req.targetDirectory);
        if (res.ok) {
            QPointer<GitWorkspacePane> self(this);
            if (auto *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [self, target = req.targetDirectory] {
                    if (self)
                        self->setRepositoryPath(target);
                }, Qt::QueuedConnection);
            }
        }
        return res;
    });
}

void GitWorkspacePane::refreshRepoCombo() {
    if (dataDirectory_.isEmpty())
        return;
    const auto repos = loadMountedGitRepos(dataDirectory_);
    const QSignalBlocker b(repoSelect_);
    repoSelect_->clear();
    int cur = -1;
    for (int i = 0; i < int(repos.size()); ++i) {
        repoSelect_->addItem(repos.at(i).label, repos.at(i).path);
        if (repos.at(i).path == currentRepoPath_)
            cur = i;
    }
    if (cur >= 0)
        repoSelect_->setCurrentIndex(cur);
}

void GitWorkspacePane::refreshStatus() {
    if (currentRepoPath_.isEmpty()) {
        updateActionStates();
        return;
    }
    if (cancel_)
        cancel_->store(true);
    const auto cancel = quesail::cancellation();
    cancel_ = cancel;
    const quint64 gen = ++generation_;
    const QString path = currentRepoPath_;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描 Git 仓库状态")));

    QPointer<GitWorkspacePane> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, gen, path, cancel] {
        const auto summary = quesail::inspectGitWorkspace(path, cancel);
        QVector<quesail::GitBranchInfo> branches;
        QVector<quesail::GitCommitEntry> commits;
        QVector<quesail::GitStashEntry> stashes;
        quesail::GitRepoScriptConfig cfg;
        if (summary.isGitRepo && !(cancel && cancel->load())) {
            branches = quesail::listGitBranches(summary.repoRoot, cancel);
            commits = quesail::listGitHistory(summary.repoRoot, {}, 60, cancel);
            stashes = quesail::listGitStashes(summary.repoRoot, cancel);
            cfg = quesail::loadGitRepoScriptConfig(summary.repoRoot);
        }
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, summary, branches, commits, stashes, cfg] {
                if (!self || gen != self->generation_)
                    return;
                self->summary_ = summary;
                self->branches_ = branches;
                self->commits_ = commits;
                self->stashes_ = stashes;
                self->scriptConfig_ = cfg;
                self->refreshBranchCombo();
                self->rebuildFileLists();
                self->rebuildHistoryTab();
                self->rebuildStashTab();
                self->rebuildRulesTab();
                if (!summary.isGitRepo) {
                    self->branchBadge_->setText(quesail::trText(QStringLiteral("非 Git 仓库")));
                    self->statusLabel_->setText(summary.error);
                } else {
                    const QString ab = (summary.ahead > 0 || summary.behind > 0)
                                           ? QStringLiteral("  ↑%1 ↓%2").arg(summary.ahead).arg(summary.behind)
                                           : QString();
                    self->branchBadge_->setText((summary.branch.isEmpty() ? QStringLiteral("HEAD") : summary.branch) + ab);
                    self->statusLabel_->setText(quesail::trText(QStringLiteral("仓库 %1 · %2 项变更"))
                                                    .arg(summary.repoRoot)
                                                    .arg(int(summary.files.size())));
                }
                self->updateActionStates();
                if (self->repoStateChanged && summary.isGitRepo)
                    self->repoStateChanged(summary.repoRoot);
            }, Qt::QueuedConnection);
        }
    }));
}

void GitWorkspacePane::refreshBranchCombo() {
    const QSignalBlocker b(branchSelect_);
    branchSelect_->clear();
    int curIdx = -1;
    for (const auto &br : branches_) {
        if (br.isRemote)
            continue;
        const int idx = branchSelect_->count();
        branchSelect_->addItem(br.name, br.name);
        if (br.isCurrent)
            curIdx = idx;
    }
    branchSelect_->addItem(quesail::trText(QStringLiteral("新建分支")), QStringLiteral("__new__"));
    if (curIdx >= 0)
        branchSelect_->setCurrentIndex(curIdx);
}

void GitWorkspacePane::switchBranch(int index) {
    if (!summary_.isGitRepo)
        return;
    const QString target = branchSelect_->itemData(index).toString();
    if (target == QLatin1String("__new__")) {
        if (const auto req = promptGitNewBranchDialog(this, summary_.branch))
            runAsyncOp(quesail::trText(QStringLiteral("正在创建分支")),
                       [r = summary_.repoRoot, req = *req] {
                           return quesail::createGitBranch(r, req.branchName, req.startPoint, req.checkout);
                       });
        else
            refreshBranchCombo();
        return;
    }
    if (!target.isEmpty() && target != summary_.branch)
        runAsyncOp(quesail::trText(QStringLiteral("正在切换分支")),
                   [r = summary_.repoRoot, target] { return quesail::checkoutGitBranch(r, target); });
}

void GitWorkspacePane::rebuildFileLists() {
    stagedList_->clear();
    unstagedList_->clear();
    const bool sqlOnly = sqlOnlyCheck_->isChecked();
    const auto &c = quesail::activeThemeSpec().colors;
    QStringList stagedPaths;
    for (const auto &f : summary_.files) {
        if (sqlOnly && !f.isSql && !isScriptExt(f.path))
            continue;
        const QColor color = f.statusCode.contains(QLatin1Char('D'))
                                 ? QColor(c.danger)
                                 : (f.statusCode == QLatin1String("??") || f.statusCode.contains(QLatin1Char('A')))
                                       ? QColor(c.success)
                                       : QColor(c.warning);
        if (f.staged) {
            auto *item = new QListWidgetItem(QStringLiteral("[%1]  %2").arg(f.statusCode, f.path), stagedList_);
            item->setData(kRoleRelPath, f.path);
            item->setData(kRoleStatus, f.statusCode);
            item->setData(kRoleIsSql, f.isSql);
            item->setForeground(color);
            stagedPaths << f.path;
        }
        if (f.unstaged) {
            auto *item = new QListWidgetItem(QStringLiteral("[%1]  %2").arg(f.statusCode, f.path), unstagedList_);
            item->setData(kRoleRelPath, f.path);
            item->setData(kRoleStatus, f.statusCode);
            item->setData(kRoleIsSql, f.isSql);
            item->setForeground(color);
        }
    }
    const auto warnings = summary_.isGitRepo ? quesail::checkGitCommitSafety(summary_.repoRoot, stagedPaths)
                                             : QVector<quesail::GitCommitSafetyWarning>{};
    if (!warnings.isEmpty()) {
        QStringList lines;
        for (const auto &w : warnings)
            lines << QStringLiteral("• %1: %2").arg(w.path, w.reason);
        safetyBanner_->setText(quesail::trText(QStringLiteral("提交安全提示：\n%1")).arg(lines.join(QLatin1Char('\n'))));
        safetyBanner_->setVisible(true);
    } else {
        safetyBanner_->setVisible(false);
    }
    updateActionStates();
}

void GitWorkspacePane::rebuildHistoryTab() {
    commitTable_->setRowCount(int(commits_.size()));
    for (int i = 0; i < int(commits_.size()); ++i) {
        const auto &c = commits_.at(i);
        commitTable_->setItem(i, 0, new QTableWidgetItem(c.shortHash));
        commitTable_->setItem(i, 1, new QTableWidgetItem(c.author));
        commitTable_->setItem(i, 2, new QTableWidgetItem(c.dateIso));
        commitTable_->setItem(i, 3, new QTableWidgetItem(c.subject));
    }
    commitFilesList_->clear();
}

void GitWorkspacePane::rebuildStashTab() {
    stashTable_->setRowCount(int(stashes_.size()));
    for (int i = 0; i < int(stashes_.size()); ++i) {
        stashTable_->setItem(i, 0, new QTableWidgetItem(stashes_.at(i).ref));
        stashTable_->setItem(i, 1, new QTableWidgetItem(stashes_.at(i).branch));
        stashTable_->setItem(i, 2, new QTableWidgetItem(stashes_.at(i).message));
    }
}

void GitWorkspacePane::rebuildRulesTab() {
    rulesTable_->setRowCount(int(scriptConfig_.rules.size()));
    for (int i = 0; i < int(scriptConfig_.rules.size()); ++i) {
        const auto &r = scriptConfig_.rules.at(i);
        rulesTable_->setItem(i, 0, new QTableWidgetItem(r.pattern));
        rulesTable_->setItem(i, 1, new QTableWidgetItem(r.dialectKey));
        rulesTable_->setItem(i, 2, new QTableWidgetItem(r.database));
        rulesTable_->setItem(i, 3, new QTableWidgetItem(r.schema));
    }
}

void GitWorkspacePane::loadSelectedFileDiff(bool stagedList) {
    QListWidget *list = stagedList ? stagedList_ : unstagedList_;
    const auto selected = list->selectedItems();
    if (selected.isEmpty() || !summary_.isGitRepo) {
        diffView_->clearView(quesail::trText(QStringLiteral("选择变更文件以查看 SQL 差异")));
        return;
    }
    const QString rel = selected.first()->data(kRoleRelPath).toString();
    const QString status = selected.first()->data(kRoleStatus).toString();
    activeDiffRelPath_ = rel;
    activeDiffStaged_ = stagedList;
    activeDiffIsCommit_ = false;
    const auto dialect = guessDialectForFile(scriptConfig_, rel);
    const quint64 gen = ++diffGeneration_;
    const QString root = summary_.repoRoot;
    QPointer<GitWorkspacePane> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, gen, root, rel, status, stagedList, dialect] {
        QString leftTitle;
        QString leftText;
        QString rightTitle;
        QString rightText;
        if (stagedList) {
            leftTitle = QStringLiteral("HEAD");
            leftText = quesail::readGitFileAtRevision(root, rel, QStringLiteral("HEAD"));
            rightTitle = quesail::trText(QStringLiteral("暂存区"));
            rightText = quesail::readGitFileAtRevision(root, rel, QStringLiteral(":0"));
        } else {
            leftTitle = (status == QLatin1String("??")) ? quesail::trText(QStringLiteral("（未跟踪）")) : quesail::trText(QStringLiteral("暂存区 / HEAD"));
            bool existsInIndex = false;
            leftText = quesail::readGitFileAtRevision(root, rel, QStringLiteral(":0"), 1048576, quesail::cancellation(), &existsInIndex);
            if (!existsInIndex)
                leftText = quesail::readGitFileAtRevision(root, rel, QStringLiteral("HEAD"));
            rightTitle = quesail::trText(QStringLiteral("工作区"));
            QFile f(QDir(root).filePath(rel));
            if (f.open(QIODevice::ReadOnly))
                rightText = QString::fromUtf8(f.read(1048576));
        }
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, leftTitle, leftText, rightTitle, rightText, dialect, rel, stagedList, status] {
                if (!self || gen != self->diffGeneration_)
                    return;
                self->diffView_->setHunkActions(!stagedList && status != QLatin1String("??"),
                                                stagedList,
                                                !stagedList && status != QLatin1String("??"));
                self->diffView_->setDiffTexts(leftTitle, leftText, rightTitle, rightText, dialect, rel);
            }, Qt::QueuedConnection);
        }
    }));
}

void GitWorkspacePane::loadSelectedCommitFiles() {
    const int row = commitTable_->currentRow();
    commitFilesList_->clear();
    commitFiles_.clear();
    if (!summary_.isGitRepo || row < 0 || row >= int(commits_.size()))
        return;
    const QString hash = commits_.at(row).hash;
    activeDiffCommitHash_ = hash;
    QPointer<GitWorkspacePane> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, root = summary_.repoRoot, hash] {
        const auto files = quesail::listGitCommitFiles(root, hash);
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, hash, files] {
                if (!self || self->activeDiffCommitHash_ != hash)
                    return;
                self->commitFiles_ = files;
                for (const auto &f : files) {
                    auto *item = new QListWidgetItem(QStringLiteral("[%1]  %2").arg(f.statusCode, f.path), self->commitFilesList_);
                    item->setData(kRoleRelPath, f.path);
                }
            }, Qt::QueuedConnection);
        }
    }));
}

void GitWorkspacePane::loadSelectedCommitFileDiff() {
    const int row = commitFilesList_->currentRow();
    if (!summary_.isGitRepo || activeDiffCommitHash_.isEmpty() || row < 0 || row >= int(commitFiles_.size()))
        return;
    const QString rel = commitFiles_.at(row).path;
    const QString hash = activeDiffCommitHash_;
    activeDiffRelPath_ = rel;
    activeDiffIsCommit_ = true;
    const auto dialect = guessDialectForFile(scriptConfig_, rel);
    const quint64 gen = ++diffGeneration_;
    QPointer<GitWorkspacePane> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, gen, root = summary_.repoRoot, hash, rel, dialect] {
        const QString left = quesail::readGitFileAtRevision(root, rel, hash + QStringLiteral("~1"));
        const QString right = quesail::readGitFileAtRevision(root, rel, hash);
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, hash, left, right, dialect, rel] {
                if (!self || gen != self->diffGeneration_)
                    return;
                self->diffView_->setHunkActions(false, false, false);
                self->diffView_->setDiffTexts(hash.left(7) + QStringLiteral("~1"), left, hash.left(7), right, dialect, rel);
            }, Qt::QueuedConnection);
        }
    }));
}

void GitWorkspacePane::stageSelected() {
    QStringList paths;
    for (auto *item : unstagedList_->selectedItems())
        paths << item->data(kRoleRelPath).toString();
    if (!paths.isEmpty() && summary_.isGitRepo)
        runAsyncOp(quesail::trText(QStringLiteral("正在暂存选中文件")),
                   [r = summary_.repoRoot, paths] { return quesail::stageGitFiles(r, paths); });
}

void GitWorkspacePane::unstageSelected() {
    QStringList paths;
    for (auto *item : stagedList_->selectedItems())
        paths << item->data(kRoleRelPath).toString();
    if (!paths.isEmpty() && summary_.isGitRepo)
        runAsyncOp(quesail::trText(QStringLiteral("正在取消暂存选中文件")),
                   [r = summary_.repoRoot, paths] { return quesail::unstageGitFiles(r, paths); });
}

void GitWorkspacePane::stageAll() {
    QStringList paths;
    for (int i = 0; i < unstagedList_->count(); ++i)
        paths << unstagedList_->item(i)->data(kRoleRelPath).toString();
    if (!paths.isEmpty() && summary_.isGitRepo)
        runAsyncOp(quesail::trText(QStringLiteral("正在暂存全部文件")),
                   [r = summary_.repoRoot, paths] { return quesail::stageGitFiles(r, paths); });
}

void GitWorkspacePane::unstageAll() {
    QStringList paths;
    for (int i = 0; i < stagedList_->count(); ++i)
        paths << stagedList_->item(i)->data(kRoleRelPath).toString();
    if (!paths.isEmpty() && summary_.isGitRepo)
        runAsyncOp(quesail::trText(QStringLiteral("正在取消暂存全部文件")),
                   [r = summary_.repoRoot, paths] { return quesail::unstageGitFiles(r, paths); });
}

void GitWorkspacePane::discardSelected() {
    QStringList paths;
    for (auto *item : unstagedList_->selectedItems())
        paths << item->data(kRoleRelPath).toString();
    if (paths.isEmpty() || !summary_.isGitRepo)
        return;
    const auto ans = quesail::ui::MessageDialog::question(
        this, quesail::trText(QStringLiteral("放弃更改")),
        quesail::trText(QStringLiteral("确定放弃选中的 %1 个文件的未提交修改？（未跟踪文件会被删除）")).arg(int(paths.size())),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (ans != QMessageBox::Yes)
        return;
    runAsyncOp(quesail::trText(QStringLiteral("正在放弃更改")),
               [r = summary_.repoRoot, paths] { return quesail::discardGitFileChanges(r, paths, true); });
}

void GitWorkspacePane::performCommit() {
    if (!summary_.isGitRepo)
        return;
    const QString msg = commitMsgEdit_->toPlainText().trimmed();
    const bool amend = amendCheck_->isChecked();
    if (!amend && msg.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("提示")), quesail::trText(QStringLiteral("请输入提交说明")));
        return;
    }
    QStringList stagedPaths;
    for (int i = 0; i < stagedList_->count(); ++i)
        stagedPaths << stagedList_->item(i)->data(kRoleRelPath).toString();
    if (!amend && stagedPaths.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("提示")), quesail::trText(QStringLiteral("请先暂存要提交的文件")));
        return;
    }
    if (lintCheck_->isChecked() && !stagedPaths.isEmpty()) {
        const QStringList issues = checkStagedSqlSyntaxIssues(summary_.repoRoot, stagedPaths);
        if (!issues.isEmpty()) {
            const auto ans = quesail::ui::MessageDialog::question(
                this, quesail::trText(QStringLiteral("SQL 语法检查警告")),
                quesail::trText(QStringLiteral("检测到以下 SQL 语法问题：\n%1\n\n仍要继续提交？")).arg(issues.join(QLatin1Char('\n'))),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (ans != QMessageBox::Yes)
                return;
        }
    }
    runAsyncOp(quesail::trText(QStringLiteral("正在提交")), [this, r = summary_.repoRoot, msg, amend] {
        const auto res = quesail::commitGitChanges(r, msg, amend);
        if (res.ok) {
            QPointer<GitWorkspacePane> self(this);
            if (auto *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(app, [self] {
                    if (self) {
                        self->commitMsgEdit_->clear();
                        self->amendCheck_->setChecked(false);
                    }
                }, Qt::QueuedConnection);
            }
        }
        return res;
    });
}

void GitWorkspacePane::saveRulesFile() {
    if (!summary_.isGitRepo)
        return;
    quesail::GitRepoScriptConfig cfg;
    for (int i = 0; i < rulesTable_->rowCount(); ++i) {
        quesail::GitScriptDialectRule rule;
        if (auto *it = rulesTable_->item(i, 0)) rule.pattern = it->text().trimmed();
        if (auto *it = rulesTable_->item(i, 1)) rule.dialectKey = it->text().trimmed().toLower();
        if (auto *it = rulesTable_->item(i, 2)) rule.database = it->text().trimmed();
        if (auto *it = rulesTable_->item(i, 3)) rule.schema = it->text().trimmed();
        if (!rule.pattern.isEmpty())
            cfg.rules.append(rule);
    }
    QString err;
    if (!quesail::saveGitRepoScriptConfig(summary_.repoRoot, cfg, &err)) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("保存规则失败")), err);
        return;
    }
    scriptConfig_ = cfg;
    statusLabel_->setText(quesail::trText(QStringLiteral("已保存 .quesail-scripts.json 方言规则")));
    refreshStatus();
}

void GitWorkspacePane::runAsyncOp(const QString &busyText, std::function<quesail::GitOperationResult()> op) {
    statusLabel_->setText(busyText);
    QPointer<GitWorkspacePane> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, op = std::move(op)] {
        const auto res = op();
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, res] {
                if (!self)
                    return;
                if (!res.ok)
                    quesail::ui::MessageDialog::warning(self, quesail::trText(QStringLiteral("Git 操作失败")), res.error);
                self->refreshStatus();
            }, Qt::QueuedConnection);
        }
    }));
}

void GitWorkspacePane::updateActionStates() {
    const bool ready = summary_.isGitRepo;
    branchSelect_->setEnabled(ready);
    fetchBtn_->setEnabled(ready);
    pullBtn_->setEnabled(ready);
    pushBtn_->setEnabled(ready);
    stageBtn_->setEnabled(ready && !unstagedList_->selectedItems().isEmpty());
    unstageBtn_->setEnabled(ready && !stagedList_->selectedItems().isEmpty());
    stageAllBtn_->setEnabled(ready && unstagedList_->count() > 0);
    unstageAllBtn_->setEnabled(ready && stagedList_->count() > 0);
    discardBtn_->setEnabled(ready && !unstagedList_->selectedItems().isEmpty());
    commitBtn_->setEnabled(ready);
    openEditorBtn_->setEnabled(ready && !activeDiffRelPath_.isEmpty());
    historyBtn_->setEnabled(ready && !activeDiffRelPath_.isEmpty());
}
