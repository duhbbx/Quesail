// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "script_repo_sidebar.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "git_repo_registry.hpp"
#include "git_workspace_actions.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QSignalBlocker>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace {
constexpr int kRoleAbsPath = Qt::UserRole;
constexpr int kRoleRelPath = Qt::UserRole + 1;
constexpr int kRoleIsDir = Qt::UserRole + 2;
constexpr int kRoleStatus = Qt::UserRole + 3;
constexpr int kRoleStaged = Qt::UserRole + 4;
constexpr int kRoleUnstaged = Qt::UserRole + 5;
} // namespace

ScriptRepoSidebar::ScriptRepoSidebar(const QString &dataDirectory, QWidget *parent)
    : QWidget(parent), dataDirectory_(dataDirectory) {
    setObjectName(QStringLiteral("scriptRepoSidebar"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    // Row 1: repo selector + actions
    auto *repoRow = new QHBoxLayout;
    repoRow->setContentsMargins(0, 0, 0, 0);
    repoRow->setSpacing(4);
    repoSelect_ = new quesail::ui::Select(this);
    repoSelect_->setObjectName(QStringLiteral("scriptRepoSelect"));
    repoMenuBtn_ = new quesail::ui::Button(QStringLiteral("+"), QStringLiteral("scriptRepoMenuBtn"), this);
    repoMenuBtn_->setToolTip(quesail::trText(QStringLiteral("管理 SQL 脚本仓库")));
    repoRow->addWidget(repoSelect_, 1);
    repoRow->addWidget(repoMenuBtn_);
    root->addLayout(repoRow);

    // Row 2: branch + ahead/behind + git quick buttons
    auto *branchRow = new QHBoxLayout;
    branchRow->setContentsMargins(0, 0, 0, 0);
    branchRow->setSpacing(4);
    branchSelect_ = new quesail::ui::Select(this);
    branchSelect_->setObjectName(QStringLiteral("scriptRepoBranchSelect"));
    aheadBehindBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("default"), this);
    aheadBehindBadge_->setProperty("i18nSkip", true);
    aheadBehindBadge_->setVisible(false);
    pullBtn_ = new quesail::ui::Button(QString(), QStringLiteral("scriptRepoPull"),
                                       quesail::ui::QuickActionIcon::Export, this);
    pullBtn_->setToolTip(quesail::trText(QStringLiteral("拉取 (Pull)")));
    pushBtn_ = new quesail::ui::Button(QString(), QStringLiteral("scriptRepoPush"),
                                       quesail::ui::QuickActionIcon::Import, this);
    pushBtn_->setToolTip(quesail::trText(QStringLiteral("推送 (Push)")));
    refreshBtn_ = new quesail::ui::Button(QString(), QStringLiteral("scriptRepoRefresh"),
                                          quesail::ui::QuickActionIcon::Refresh, this);
    refreshBtn_->setToolTip(quesail::trText(QStringLiteral("刷新仓库状态")));
    openPanelBtn_ = new quesail::ui::Button(QString(), QStringLiteral("scriptRepoOpenPanel"),
                                            quesail::ui::QuickActionIcon::Query, this);
    openPanelBtn_->setToolTip(quesail::trText(QStringLiteral("打开 Git 工作区")));
    branchRow->addWidget(branchSelect_, 1);
    branchRow->addWidget(aheadBehindBadge_);
    branchRow->addWidget(pullBtn_);
    branchRow->addWidget(pushBtn_);
    branchRow->addWidget(refreshBtn_);
    branchRow->addWidget(openPanelBtn_);
    root->addLayout(branchRow);

    // Row 3: search + filter mode
    auto *filterRow = new QHBoxLayout;
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(4);
    searchInput_ = new quesail::ui::TextInput(this);
    searchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索 SQL 脚本")));
    filterMode_ = new quesail::ui::Select(this);
    filterMode_->addItem(quesail::trText(QStringLiteral("仅 SQL")), QStringLiteral("sql"));
    filterMode_->addItem(quesail::trText(QStringLiteral("已变更")), QStringLiteral("dirty"));
    filterMode_->addItem(quesail::trText(QStringLiteral("全部文件")), QStringLiteral("all"));
    filterRow->addWidget(searchInput_, 1);
    filterRow->addWidget(filterMode_);
    root->addLayout(filterRow);

    // File tree
    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("scriptRepoTree"));
    tree_->setHeaderHidden(true);
    tree_->setUniformRowHeights(true);
    tree_->setAnimated(false);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    root->addWidget(tree_, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("未挂载 Git 脚本仓库")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    root->addWidget(statusLabel_);

    watchDebounce_.setSingleShot(true);
    watchDebounce_.setInterval(450);
    auto onWatchEvent = [this] {
        if (!isVisible() || scanning_)
            return;
        if (lastScanCompleted_.isValid() && lastScanCompleted_.elapsed() < 1200)
            return;
        watchDebounce_.start();
    };
    connect(&watchDebounce_, &QTimer::timeout, this, [this] {
        if (isVisible() && !scanning_)
            refreshCurrentRepo();
    });
    connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, onWatchEvent);
    connect(&watcher_, &QFileSystemWatcher::fileChanged, this, onWatchEvent);

    connect(repoSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const QString path = repoSelect_->itemData(idx).toString();
        if (path.isEmpty() || path == activeRepoRoot_)
            return;
        activeRepoRoot_ = path;
        setActiveGitRepoPath(dataDirectory_, path);
        refreshCurrentRepo();
    });
    connect(repoMenuBtn_, &QToolButton::clicked, this, &ScriptRepoSidebar::showRepoActionsMenu);
    connect(branchSelect_, qOverload<int>(&QComboBox::activated), this, &ScriptRepoSidebar::switchBranch);
    connect(pullBtn_, &QToolButton::clicked, this, [this] {
        if (!activeRepoRoot_.isEmpty())
            runGitAndRefresh(quesail::trText(QStringLiteral("正在拉取")),
                             [root = activeRepoRoot_] { return quesail::pullGitRemote(root, false); });
    });
    connect(pushBtn_, &QToolButton::clicked, this, [this] {
        if (!activeRepoRoot_.isEmpty())
            runGitAndRefresh(quesail::trText(QStringLiteral("正在推送")),
                             [root = activeRepoRoot_] { return quesail::pushGitRemote(root, false); });
    });
    connect(refreshBtn_, &QToolButton::clicked, this, &ScriptRepoSidebar::refreshCurrentRepo);
    connect(openPanelBtn_, &QToolButton::clicked, this, [this] {
        if (!activeRepoRoot_.isEmpty())
            emit openGitWorkspaceRequested(activeRepoRoot_);
    });
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { rebuildTree(); });
    connect(filterMode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const bool sqlOnly = filterMode_->currentData().toString() != QLatin1String("all");
        if (!activeRepoRoot_.isEmpty() && sqlOnly != lastScanSqlOnly_)
            refreshCurrentRepo();
        else
            rebuildTree();
    });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &ScriptRepoSidebar::showTreeContextMenu);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item || item->data(0, kRoleIsDir).toBool())
            return;
        const QString abs = item->data(0, kRoleAbsPath).toString();
        const QString rel = item->data(0, kRoleRelPath).toString();
        if (!abs.isEmpty() && !activeRepoRoot_.isEmpty())
            emit openScriptRequested(activeRepoRoot_, abs, rel);
    });

    reloadMountedRepos();
}

ScriptRepoSidebar::~ScriptRepoSidebar() {
    if (cancel_)
        cancel_->store(true);
}

void ScriptRepoSidebar::reloadMountedRepos() {
    activeRepoRoot_ = loadActiveGitRepoPath(dataDirectory_);
    rebuildRepoCombo();
    refreshCurrentRepo();
}

void ScriptRepoSidebar::mountAndActivateRepo(const QString &repoPath, const QString &label) {
    const QString root = quesail::findGitRepoRoot(repoPath);
    const QString target = root.isEmpty() ? QDir::cleanPath(repoPath) : root;
    addMountedGitRepo(dataDirectory_, target, label);
    activeRepoRoot_ = target;
    rebuildRepoCombo();
    refreshCurrentRepo();
}

void ScriptRepoSidebar::rebuildRepoCombo() {
    const auto repos = loadMountedGitRepos(dataDirectory_);
    const QSignalBlocker blocker(repoSelect_);
    repoSelect_->clear();
    if (repos.isEmpty()) {
        repoSelect_->addItem(quesail::trText(QStringLiteral("（无已挂载仓库）")), QString());
        activeRepoRoot_.clear();
        return;
    }
    int activeIdx = 0;
    for (int i = 0; i < int(repos.size()); ++i) {
        repoSelect_->addItem(repos.at(i).label, repos.at(i).path);
        repoSelect_->setItemData(i, repos.at(i).path, Qt::ToolTipRole);
        if (repos.at(i).path == activeRepoRoot_)
            activeIdx = i;
    }
    repoSelect_->setCurrentIndex(activeIdx);
    activeRepoRoot_ = repos.at(activeIdx).path;
}

void ScriptRepoSidebar::refreshCurrentRepo() {
    watchDebounce_.stop();
    if (activeRepoRoot_.isEmpty()) {
        scanning_ = false;
        summary_ = quesail::GitWorkspaceSummary{};
        branches_.clear();
        entries_.clear();
        {
            const QSignalBlocker b(branchSelect_);
            branchSelect_->clear();
        }
        aheadBehindBadge_->setVisible(false);
        tree_->clear();
        statusLabel_->setText(quesail::trText(QStringLiteral("点击右侧 + 添加或初始化 Git SQL 仓库")));
        updateWatcher();
        return;
    }
    if (cancel_)
        cancel_->store(true);
    const auto cancel = quesail::cancellation();
    cancel_ = cancel;
    const quint64 gen = ++generation_;
    const QString repo = activeRepoRoot_;
    const bool sqlOnly = filterMode_->currentData().toString() != QLatin1String("all");
    scanning_ = true;
    lastScanSqlOnly_ = sqlOnly;
    statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描仓库")));

    QPointer<ScriptRepoSidebar> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, gen, repo, sqlOnly, cancel] {
        quesail::GitWorkspaceSummary summary;
        QVector<quesail::GitBranchInfo> branches;
        QVector<quesail::GitRepoTreeEntry> entries;
        try {
            summary = quesail::inspectGitWorkspace(repo, cancel);
            if (summary.isGitRepo && !(cancel && cancel->load())) {
                branches = quesail::listGitBranches(summary.repoRoot, cancel);
                entries = quesail::listGitRepositoryFiles(summary.repoRoot, sqlOnly, summary.files, 6000, cancel);
            }
        } catch (const std::exception &ex) {
            summary.isGitRepo = false;
            summary.error = QString::fromUtf8(ex.what());
        }
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, summary, branches, entries] {
                if (!self || gen != self->generation_)
                    return;
                self->scanning_ = false;
                self->lastScanCompleted_.restart();
                self->watchDebounce_.stop();
                self->summary_ = summary;
                self->branches_ = branches;
                self->entries_ = entries;
                {
                    const QSignalBlocker b(self->branchSelect_);
                    self->branchSelect_->clear();
                    int curIdx = -1;
                    for (const auto &br : branches) {
                        if (br.isRemote)
                            continue;
                        const int idx = self->branchSelect_->count();
                        self->branchSelect_->addItem(br.name, br.name);
                        if (br.isCurrent)
                            curIdx = idx;
                    }
                    if (self->branchSelect_->count() == 0 && !summary.branch.isEmpty()) {
                        self->branchSelect_->addItem(summary.branch, summary.branch);
                        curIdx = 0;
                    }
                    self->branchSelect_->addItem(quesail::trText(QStringLiteral("新建分支")), QStringLiteral("__new_branch__"));
                    if (curIdx >= 0)
                        self->branchSelect_->setCurrentIndex(curIdx);
                }
                if (summary.ahead > 0 || summary.behind > 0) {
                    self->aheadBehindBadge_->setText(QStringLiteral("↑%1 ↓%2").arg(summary.ahead).arg(summary.behind));
                    self->aheadBehindBadge_->setVisible(true);
                } else {
                    self->aheadBehindBadge_->setVisible(false);
                }
                self->rebuildTree();
                self->updateWatcher();
                if (!summary.isGitRepo) {
                    self->statusLabel_->setText(summary.error.isEmpty()
                                                    ? quesail::trText(QStringLiteral("当前目录不是 Git 仓库"))
                                                    : summary.error);
                } else {
                    self->statusLabel_->setText(quesail::trText(QStringLiteral("%1 项变更 · 分支 %2"))
                                                    .arg(int(summary.files.size()))
                                                    .arg(summary.branch.isEmpty() ? QStringLiteral("HEAD") : summary.branch));
                }
            }, Qt::QueuedConnection);
        }
    }));
}

void ScriptRepoSidebar::rebuildTree() {
    tree_->clear();
    if (!summary_.isGitRepo)
        return;

    const QString query = searchInput_->text().trimmed();
    const QString mode = filterMode_->currentData().toString();
    const auto &c = quesail::activeThemeSpec().colors;

    QHash<QString, QTreeWidgetItem *> dirItems;
    std::function<QTreeWidgetItem *(const QString &)> ensureDir = [&](const QString &relDir) -> QTreeWidgetItem * {
        if (relDir.isEmpty())
            return nullptr;
        if (auto *existing = dirItems.value(relDir))
            return existing;
        const int slash = relDir.lastIndexOf(QLatin1Char('/'));
        const QString parentRel = slash > 0 ? relDir.left(slash) : QString();
        const QString name = slash > 0 ? relDir.mid(slash + 1) : relDir;
        QTreeWidgetItem *parentItem = ensureDir(parentRel);
        auto *item = parentItem ? new QTreeWidgetItem(parentItem) : new QTreeWidgetItem(tree_);
        item->setText(0, name);
        item->setData(0, kRoleAbsPath, QDir(summary_.repoRoot).filePath(relDir));
        item->setData(0, kRoleRelPath, relDir);
        item->setData(0, kRoleIsDir, true);
        item->setIcon(0, quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false));
        dirItems.insert(relDir, item);
        return item;
    };

    for (const auto &e : entries_) {
        if (e.isDir) {
            if (query.isEmpty() && mode != QLatin1String("dirty")) {
                auto *item = ensureDir(e.relativePath);
                if (item && e.hasDirtyChild)
                    item->setForeground(0, QColor(c.warning));
            }
            continue;
        }
        if (mode == QLatin1String("dirty") && e.statusCode.isEmpty())
            continue;
        if (!query.isEmpty() && !e.relativePath.contains(query, Qt::CaseInsensitive))
            continue;

        const int slash = e.relativePath.lastIndexOf(QLatin1Char('/'));
        const QString parentRel = slash > 0 ? e.relativePath.left(slash) : QString();
        const QString fileName = slash > 0 ? e.relativePath.mid(slash + 1) : e.relativePath;
        QTreeWidgetItem *parentItem = ensureDir(parentRel);
        auto *item = parentItem ? new QTreeWidgetItem(parentItem) : new QTreeWidgetItem(tree_);

        QString label = fileName;
        if (!e.statusCode.isEmpty())
            label += QStringLiteral("  [%1]").arg(e.statusCode);
        item->setText(0, label);
        item->setToolTip(0, e.relativePath);
        item->setData(0, kRoleAbsPath, e.absolutePath);
        item->setData(0, kRoleRelPath, e.relativePath);
        item->setData(0, kRoleIsDir, false);
        item->setData(0, kRoleStatus, e.statusCode);
        item->setData(0, kRoleStaged, e.staged);
        item->setData(0, kRoleUnstaged, e.unstaged);
        item->setIcon(0, quesail::ui::quickActionIcon(
                             e.isSql ? quesail::ui::QuickActionIcon::Query : quesail::ui::QuickActionIcon::Document, false));
        if (!e.statusCode.isEmpty()) {
            const QColor tint = e.statusCode.contains(QLatin1Char('D'))
                                    ? QColor(c.danger)
                                    : (e.statusCode == QLatin1String("??") || e.statusCode.contains(QLatin1Char('A')))
                                          ? QColor(c.success)
                                          : QColor(c.warning);
            item->setForeground(0, tint);
        }
    }
    if (!query.isEmpty() || mode == QLatin1String("dirty"))
        tree_->expandAll();
}

void ScriptRepoSidebar::updateWatcher() {
    QStringList desiredDirs;
    QStringList desiredFiles;
    if (!activeRepoRoot_.isEmpty() && summary_.isGitRepo) {
        desiredDirs.append(summary_.repoRoot);
        const QString gitHead = QDir(summary_.repoRoot).filePath(QStringLiteral(".git/HEAD"));
        if (QFileInfo::exists(gitHead))
            desiredFiles.append(gitHead);
        const QString gitIndex = QDir(summary_.repoRoot).filePath(QStringLiteral(".git/index"));
        if (QFileInfo::exists(gitIndex))
            desiredFiles.append(gitIndex);
    }
    const QStringList oldDirs = watcher_.directories();
    if (oldDirs != desiredDirs) {
        if (!oldDirs.isEmpty())
            watcher_.removePaths(oldDirs);
        if (!desiredDirs.isEmpty())
            watcher_.addPaths(desiredDirs);
    }
    const QStringList oldFiles = watcher_.files();
    if (oldFiles != desiredFiles) {
        if (!oldFiles.isEmpty())
            watcher_.removePaths(oldFiles);
        if (!desiredFiles.isEmpty())
            watcher_.addPaths(desiredFiles);
    }
}

void ScriptRepoSidebar::switchBranch(int comboIndex) {
    if (activeRepoRoot_.isEmpty())
        return;
    const QString val = branchSelect_->itemData(comboIndex).toString();
    if (val == QLatin1String("__new_branch__")) {
        const auto req = promptGitNewBranchDialog(this, summary_.branch);
        if (!req) {
            refreshCurrentRepo();
            return;
        }
        runGitAndRefresh(quesail::trText(QStringLiteral("正在创建分支")),
                         [root = activeRepoRoot_, req = *req] {
                             return quesail::createGitBranch(root, req.branchName, req.startPoint, req.checkout);
                         });
        return;
    }
    if (val.isEmpty() || val == summary_.branch)
        return;
    runGitAndRefresh(quesail::trText(QStringLiteral("正在切换分支")),
                     [root = activeRepoRoot_, val] { return quesail::checkoutGitBranch(root, val); });
}

void ScriptRepoSidebar::showRepoActionsMenu() {
    QMenu menu(this);
    menu.addAction(quesail::trText(QStringLiteral("添加已有 Git 仓库")), this, &ScriptRepoSidebar::addExistingRepo);
    menu.addAction(quesail::trText(QStringLiteral("初始化新 Git 仓库")), this, &ScriptRepoSidebar::initNewRepo);
    menu.addAction(quesail::trText(QStringLiteral("克隆远程仓库")), this, &ScriptRepoSidebar::cloneRemoteRepo);
    menu.addAction(quesail::trText(QStringLiteral("将查询库纳入 Git")), this, [this] { emit initQueryLibraryRequested(); });
    menu.addSeparator();
    auto *removeAct = menu.addAction(quesail::trText(QStringLiteral("从列表移除当前仓库")), this, &ScriptRepoSidebar::removeCurrentRepo);
    removeAct->setEnabled(!activeRepoRoot_.isEmpty());
    menu.exec(repoMenuBtn_->mapToGlobal(QPoint(0, repoMenuBtn_->height())));
}

void ScriptRepoSidebar::addExistingRepo() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择 Git SQL 脚本仓库目录")),
        quesail::ui::defaultOpenDirectory(this));
    if (dir.isEmpty())
        return;
    const QString root = quesail::findGitRepoRoot(dir);
    if (root.isEmpty()) {
        const auto init = quesail::ui::MessageDialog::question(
            this, quesail::trText(QStringLiteral("不是 Git 仓库")),
            quesail::trText(QStringLiteral("所选目录尚未初始化 Git 仓库。是否立即在此初始化并挂载？")),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes);
        if (init != QMessageBox::Yes)
            return;
        const auto res = quesail::initGitRepository(dir, true);
        if (!res.ok) {
            quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("初始化失败")), res.error);
            return;
        }
    }
    mountAndActivateRepo(root.isEmpty() ? dir : root);
}

void ScriptRepoSidebar::initNewRepo() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择要初始化为 Git 仓库的目录")),
        quesail::ui::defaultOpenDirectory(this));
    if (dir.isEmpty())
        return;
    const auto res = quesail::initGitRepository(dir, true);
    if (!res.ok) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("初始化失败")), res.error);
        return;
    }
    mountAndActivateRepo(dir);
}

void ScriptRepoSidebar::cloneRemoteRepo() {
    const auto req = promptGitCloneDialog(this);
    if (!req)
        return;
    runGitAndRefresh(quesail::trText(QStringLiteral("正在克隆仓库")),
                     [this, req = *req] {
                         const auto res = quesail::cloneGitRepository(req.remoteUrl, req.targetDirectory);
                         if (res.ok) {
                             QPointer<ScriptRepoSidebar> self(this);
                             if (auto *app = QCoreApplication::instance()) {
                                 QMetaObject::invokeMethod(app, [self, target = req.targetDirectory] {
                                     if (self)
                                         self->mountAndActivateRepo(target);
                                 }, Qt::QueuedConnection);
                             }
                         }
                         return res;
                     });
}

void ScriptRepoSidebar::removeCurrentRepo() {
    if (activeRepoRoot_.isEmpty())
        return;
    removeMountedGitRepo(dataDirectory_, activeRepoRoot_);
    reloadMountedRepos();
}

void ScriptRepoSidebar::showTreeContextMenu(const QPoint &pos) {
    if (!summary_.isGitRepo)
        return;
    QTreeWidgetItem *item = tree_->itemAt(pos);
    QMenu menu(this);
    if (!item) {
        menu.addAction(quesail::trText(QStringLiteral("新建 SQL 文件")), this, [this] { createNewSqlFile(summary_.repoRoot); });
        menu.addAction(quesail::trText(QStringLiteral("新建目录")), this, [this] { createNewSubFolder(summary_.repoRoot); });
        menu.addAction(quesail::trText(QStringLiteral("打开 Git 工作区")), this, [this] { emit openGitWorkspaceRequested(summary_.repoRoot); });
        menu.exec(tree_->viewport()->mapToGlobal(pos));
        return;
    }

    const QString abs = item->data(0, kRoleAbsPath).toString();
    const QString rel = item->data(0, kRoleRelPath).toString();
    const bool isDir = item->data(0, kRoleIsDir).toBool();
    const QString status = item->data(0, kRoleStatus).toString();
    const bool staged = item->data(0, kRoleStaged).toBool();
    const bool unstaged = item->data(0, kRoleUnstaged).toBool();

    if (isDir) {
        menu.addAction(quesail::trText(QStringLiteral("新建 SQL 文件")), this, [this, abs] { createNewSqlFile(abs); });
        menu.addAction(quesail::trText(QStringLiteral("新建目录")), this, [this, abs] { createNewSubFolder(abs); });
        menu.addAction(quesail::trText(QStringLiteral("重命名")), this, [this, abs] { renameTreeEntry(abs); });
        menu.addAction(quesail::trText(QStringLiteral("删除")), this, [this, abs, rel] { deleteTreeEntry(abs, rel); });
    } else {
        menu.addAction(quesail::trText(QStringLiteral("在查询页打开")), this, [this, abs, rel] {
            emit openScriptRequested(summary_.repoRoot, abs, rel);
        });
        menu.addAction(quesail::trText(QStringLiteral("在当前查询中插入引用")), this, [this, abs, rel] {
            emit insertScriptReferenceRequested(summary_.repoRoot, abs, rel);
        });
        menu.addAction(quesail::trText(QStringLiteral("查看 Diff")), this, [this, rel, staged, unstaged] {
            emit openDiffRequested(summary_.repoRoot, rel, staged && !unstaged);
        });
        menu.addAction(quesail::trText(QStringLiteral("文件历史")), this, [this, rel] {
            emit openHistoryRequested(summary_.repoRoot, rel);
        });
        menu.addSeparator();
        if (unstaged) {
            menu.addAction(quesail::trText(QStringLiteral("暂存")), this, [this, rel] {
                runGitAndRefresh(quesail::trText(QStringLiteral("正在暂存")),
                                 [root = summary_.repoRoot, rel] { return quesail::stageGitFiles(root, QStringList{rel}); });
            });
        }
        if (staged) {
            menu.addAction(quesail::trText(QStringLiteral("取消暂存")), this, [this, rel] {
                runGitAndRefresh(quesail::trText(QStringLiteral("正在取消暂存")),
                                 [root = summary_.repoRoot, rel] { return quesail::unstageGitFiles(root, QStringList{rel}); });
            });
        }
        if (!status.isEmpty() && status != QLatin1String("??")) {
            menu.addAction(quesail::trText(QStringLiteral("放弃更改")), this, [this, rel] {
                const auto ans = quesail::ui::MessageDialog::question(
                    this, quesail::trText(QStringLiteral("放弃更改")),
                    quesail::trText(QStringLiteral("确定放弃 %1 的未提交更改并还原到 HEAD？")).arg(rel),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
                if (ans == QMessageBox::Yes) {
                    runGitAndRefresh(quesail::trText(QStringLiteral("正在还原")),
                                     [root = summary_.repoRoot, rel] { return quesail::discardGitFileChanges(root, QStringList{rel}, false); });
                }
            });
        }
        menu.addAction(quesail::trText(QStringLiteral("添加到 .gitignore")), this, [this, rel] {
            const auto res = quesail::appendGitignorePattern(summary_.repoRoot, rel);
            if (!res.ok)
                quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("操作失败")), res.error);
            else
                refreshCurrentRepo();
        });
        menu.addSeparator();
        menu.addAction(quesail::trText(QStringLiteral("重命名")), this, [this, abs] { renameTreeEntry(abs); });
        menu.addAction(quesail::trText(QStringLiteral("删除")), this, [this, abs, rel] { deleteTreeEntry(abs, rel); });
    }
    menu.exec(tree_->viewport()->mapToGlobal(pos));
}

void ScriptRepoSidebar::createNewSqlFile(const QString &parentDir) {
    bool ok = false;
    QString name = QInputDialog::getText(this, quesail::trText(QStringLiteral("新建 SQL 文件")),
                                         quesail::trText(QStringLiteral("文件名：")), QLineEdit::Normal,
                                         QStringLiteral("new_query.sql"), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (!name.contains(QLatin1Char('.')))
        name += QStringLiteral(".sql");
    const QString fullPath = QDir(parentDir).filePath(name);
    if (QFileInfo::exists(fullPath)) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("文件已存在")), fullPath);
        return;
    }
    QFile f(fullPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("创建失败")), f.errorString());
        return;
    }
    f.close();
    refreshCurrentRepo();
    const QString rel = QDir::fromNativeSeparators(QDir(summary_.repoRoot).relativeFilePath(fullPath));
    emit openScriptRequested(summary_.repoRoot, fullPath, rel);
}

void ScriptRepoSidebar::createNewSubFolder(const QString &parentDir) {
    bool ok = false;
    const QString name = QInputDialog::getText(this, quesail::trText(QStringLiteral("新建目录")),
                                               quesail::trText(QStringLiteral("目录名：")), QLineEdit::Normal,
                                               QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    if (!QDir(parentDir).mkpath(name))
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("创建目录失败")), name);
    else
        refreshCurrentRepo();
}

void ScriptRepoSidebar::renameTreeEntry(const QString &absPath) {
    const QFileInfo fi(absPath);
    bool ok = false;
    const QString nextName = QInputDialog::getText(this, quesail::trText(QStringLiteral("重命名")),
                                                   quesail::trText(QStringLiteral("新名称：")), QLineEdit::Normal,
                                                   fi.fileName(), &ok).trimmed();
    if (!ok || nextName.isEmpty() || nextName == fi.fileName())
        return;
    const QString target = fi.dir().filePath(nextName);
    if (!QFile::rename(absPath, target))
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("重命名失败")), target);
    else
        refreshCurrentRepo();
}

void ScriptRepoSidebar::deleteTreeEntry(const QString &absPath, const QString &relPath) {
    const auto ans = quesail::ui::MessageDialog::question(
        this, quesail::trText(QStringLiteral("删除确认")),
        quesail::trText(QStringLiteral("确定删除 %1？")).arg(relPath),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (ans != QMessageBox::Yes)
        return;
    const QFileInfo fi(absPath);
    const bool ok = fi.isDir() ? QDir(absPath).removeRecursively() : QFile::remove(absPath);
    if (!ok)
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("删除失败")), relPath);
    else
        refreshCurrentRepo();
}

void ScriptRepoSidebar::runGitAndRefresh(const QString &busyText, std::function<quesail::GitOperationResult()> op) {
    statusLabel_->setText(busyText);
    QPointer<ScriptRepoSidebar> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, op = std::move(op)] {
        const auto res = op();
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, res] {
                if (!self)
                    return;
                if (!res.ok)
                    quesail::ui::MessageDialog::warning(self, quesail::trText(QStringLiteral("Git 操作失败")), res.error);
                self->refreshCurrentRepo();
            }, Qt::QueuedConnection);
        }
    }));
}
