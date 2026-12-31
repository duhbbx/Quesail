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
#include "script_repo_query_tree.hpp"
#include "ui_motion.hpp"

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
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
#include <QPair>
#include <QPainter>
#include <QPointer>
#include <QRunnable>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QThreadPool>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace {
using namespace quesail::desktop::script_repo_roles;

class ScriptRepoItemDelegate final : public QStyledItemDelegate {
public:
    explicit ScriptRepoItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const QSize base = QStyledItemDelegate::sizeHint(option, index);
        const int targetH = qMax(20, qMin(base.height(), option.fontMetrics.height() + 5));
        return QSize(base.width(), targetH);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        const bool isDir = index.data(kRoleIsDir).toBool();
        const int lines = index.data(kRoleLineCount).toInt();
        if (isDir || lines < 0) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QString fullText = opt.text;
        const QString sub = quesail::trText(QStringLiteral("%1 行")).arg(lines);

        QFont subFont = opt.font;
        const qreal basePt = subFont.pointSizeF() > 0.0
                                 ? subFont.pointSizeF()
                                 : (subFont.pixelSize() > 0 ? subFont.pixelSize() * 72.0 / 96.0 : 12.0);
        subFont.setPointSizeF(qMax(8.5, basePt - 1.0));
        const QFontMetrics subFm(subFont);
        const int subWidth = subFm.horizontalAdvance(sub);

        const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        opt.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);
        const auto &c = quesail::activeThemeSpec().colors;
        const bool selected = opt.state.testFlag(QStyle::State_Selected);

        painter->save();
        const int availMain = qMax(0, textRect.width() - subWidth - 10);
        const QString elided = opt.fontMetrics.elidedText(fullText, Qt::ElideRight, availMain);
        QColor mainColor = selected ? QColor(c.textSelected) : index.data(Qt::ForegroundRole).value<QColor>();
        if (!mainColor.isValid())
            mainColor = QColor(c.textPrimary);
        painter->setPen(mainColor);
        painter->setFont(opt.font);
        painter->drawText(QRect(textRect.left(), textRect.top(), availMain, textRect.height()),
                          Qt::AlignVCenter | Qt::AlignLeft, elided);

        painter->setFont(subFont);
        painter->setPen(selected ? QColor(c.textSecondary) : QColor(c.textMuted));
        painter->drawText(QRect(textRect.right() - subWidth, textRect.top(), subWidth, textRect.height()),
                          Qt::AlignVCenter | Qt::AlignRight, sub);
        painter->restore();
    }
};

bool hasDotGitMarkerUpward(const QString &dirPath) {
    QDir dir(QDir::cleanPath(dirPath));
    for (int depth = 0; depth < 64; ++depth) {
        if (dir.exists(QStringLiteral(".git")))
            return true;
        if (!dir.cdUp())
            break;
    }
    return false;
}

QString readGitHeadBranchHint(const QString &dirPath) {
    QDir dir(QDir::cleanPath(dirPath));
    for (int depth = 0; depth < 64; ++depth) {
        const QString headPath = dir.filePath(QStringLiteral(".git/HEAD"));
        if (QFileInfo::exists(headPath)) {
            QFile f(headPath);
            if (!f.open(QIODevice::ReadOnly))
                return {};
            const QString raw = QString::fromUtf8(f.read(256)).trimmed();
            if (raw.startsWith(QLatin1String("ref: refs/heads/")))
                return raw.mid(16).trimmed();
            if (raw.size() >= 7)
                return QStringLiteral("HEAD (%1)").arg(raw.left(7));
            return {};
        }
        if (!dir.cdUp())
            break;
    }
    return {};
}

void populateBranchSelect(quesail::ui::Select *branchSelect,
                          const quesail::GitWorkspaceSummary &summary,
                          const QVector<quesail::GitBranchInfo> &branches) {
    if (!branchSelect)
        return;
    QStringList desiredNames;
    int curIdx = -1;
    for (const auto &br : branches) {
        if (br.isRemote)
            continue;
        if (br.isCurrent)
            curIdx = int(desiredNames.size());
        desiredNames.append(br.name);
    }
    if (desiredNames.isEmpty() && !summary.branch.isEmpty()) {
        desiredNames.append(summary.branch);
        curIdx = 0;
    }
    const int expectedCount = int(desiredNames.size()) + 1;
    bool unchanged = (branchSelect->count() == expectedCount);
    if (unchanged) {
        for (int i = 0; i < int(desiredNames.size()); ++i) {
            if (branchSelect->itemText(i) != desiredNames.at(i)) {
                unchanged = false;
                break;
            }
        }
        if (unchanged && branchSelect->itemData(expectedCount - 1).toString() != QLatin1String("__new_branch__"))
            unchanged = false;
    }
    if (unchanged) {
        if (curIdx >= 0 && branchSelect->currentIndex() != curIdx) {
            const QSignalBlocker b(branchSelect);
            branchSelect->setCurrentIndex(curIdx);
        }
        return;
    }
    const QSignalBlocker b(branchSelect);
    branchSelect->clear();
    for (const QString &name : desiredNames)
        branchSelect->addItem(name, name);
    branchSelect->addItem(quesail::trText(QStringLiteral("新建分支")), QStringLiteral("__new_branch__"));
    if (curIdx >= 0)
        branchSelect->setCurrentIndex(curIdx);
}
void buildTreeOnlySnapshot(const QString &repo, bool sqlOnly, const quesail::Cancellation &cancel,
                           QString *outError, bool *outDirExists, bool *outHasDotGit,
                           quesail::GitWorkspaceSummary *outSummary,
                           QVector<quesail::GitRepoTreeEntry> *outEntries, bool *outGitEnriched) {
    try {
        const QFileInfo fi(repo);
        *outDirExists = fi.exists() && fi.isDir();
        if (!*outDirExists) {
            outSummary->isGitRepo = false; outSummary->gitAvailable = quesail::isGitExecutableAvailable();
            *outError = quesail::trText(QStringLiteral("目录不存在：%1")).arg(repo); *outGitEnriched = true;
            return;
        }
        const QString root = QDir::cleanPath(fi.absoluteFilePath());
        *outHasDotGit = hasDotGitMarkerUpward(root);
        outSummary->gitAvailable = quesail::isGitExecutableAvailable(); outSummary->repoRoot = root;
        outSummary->isGitRepo = (*outHasDotGit && outSummary->gitAvailable);
        if (outSummary->isGitRepo) outSummary->branch = readGitHeadBranchHint(root);
        *outGitEnriched = !outSummary->isGitRepo;
        if (!(cancel && cancel->load()))
            *outEntries = quesail::listGitRepositoryFiles(root, sqlOnly, {}, 4000, cancel, false);
    } catch (const std::exception &ex) {
        outSummary->isGitRepo = false; *outError = QString::fromUtf8(ex.what()); *outGitEnriched = true;
    }
}
} // namespace

ScriptRepoSidebar::ScriptRepoSidebar(const QString &dataDirectory, QWidget *parent)
    : QWidget(parent),
      dataDirectory_(dataDirectory),
      persistSeq_(std::make_shared<std::atomic<quint64>>(0)) {
    if (!dataDirectory_.trimmed().isEmpty()) {
        const QFileInfo qfi(QDir(dataDirectory_).filePath(QStringLiteral("queries")));
        const QString canon = qfi.canonicalFilePath();
        canonicalQueryRoot_ = QDir::cleanPath(canon.isEmpty() ? qfi.absoluteFilePath() : canon);
    }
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

    // Row 2: branch + ahead/behind + git quick buttons (adapts to local folder mode when Git is absent)
    auto *branchRow = new QHBoxLayout;
    branchRow->setContentsMargins(0, 0, 0, 0);
    branchRow->setSpacing(4);
    branchSelect_ = new quesail::ui::Select(this);
    branchSelect_->setObjectName(QStringLiteral("scriptRepoBranchSelect"));
    modeLabel_ = new QLabel(this);
    modeLabel_->setObjectName(QStringLiteral("muted"));
    modeLabel_->hide();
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
    branchRow->addWidget(modeLabel_, 1);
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
    tree_->setIconSize(QSize(14, 14));
    tree_->setIndentation(14);
    tree_->setItemDelegate(new ScriptRepoItemDelegate(tree_));
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    root->addWidget(tree_, 1);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("未挂载 Git 脚本仓库")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    root->addWidget(statusLabel_);

    treeScanPool_.setMaxThreadCount(2);
    treeScanPool_.setExpiryTimeout(15000);
    bgPool_.setMaxThreadCount(2);
    bgPool_.setExpiryTimeout(15000);

    watchDebounce_.setSingleShot(true);
    watchDebounce_.setInterval(450);
    watcherUpdateTimer_.setSingleShot(true);
    watcherUpdateTimer_.setInterval(800);
    connect(&watcherUpdateTimer_, &QTimer::timeout, this, &ScriptRepoSidebar::applyWatcherPaths);
    prewarmTimer_.setSingleShot(true);
    prewarmTimer_.setInterval(1200);
    connect(&prewarmTimer_, &QTimer::timeout, this, &ScriptRepoSidebar::schedulePrewarmOtherRepos);
    persistTimer_.setSingleShot(true);
    persistTimer_.setInterval(350);
    connect(&persistTimer_, &QTimer::timeout, this, [this] {
        if (pendingPersistRepo_.isEmpty())
            return;
        const QString dataDir = dataDirectory_;
        const QString repoPath = pendingPersistRepo_;
        const auto seqPtr = persistSeq_;
        const quint64 seq = ++(*seqPtr);
        QThreadPool::globalInstance()->start(QRunnable::create([dataDir, repoPath, seqPtr, seq] {
            if (seq != seqPtr->load())
                return;
            setActiveGitRepoPath(dataDir, repoPath);
        }));
    });
    staleRefreshTimer_.setSingleShot(true);
    staleRefreshTimer_.setInterval(120);
    connect(&staleRefreshTimer_, &QTimer::timeout, this, [this] {
        if (!activeRepoRoot_.isEmpty() && !scanning_)
            startRepoScan(true);
    });
    gitEnrichTimer_.setSingleShot(true);
    gitEnrichTimer_.setInterval(180);
    connect(&gitEnrichTimer_, &QTimer::timeout, this, [this] {
        if (!activeRepoRoot_.isEmpty() && !scanning_)
            startGitEnrichment(generation_, activeRepoRoot_, lastScanSqlOnly_);
    });
    lazyLineTimer_.setSingleShot(true);
    lazyLineTimer_.setInterval(150);
    connect(&lazyLineTimer_, &QTimer::timeout, this, [this] {
        if (!activeRepoRoot_.isEmpty() && !scanning_)
            scheduleShallowLineCounts();
    });
    searchDebounce_.setSingleShot(true);
    searchDebounce_.setInterval(90);
    connect(&searchDebounce_, &QTimer::timeout, this, [this] {
        rebuildTree();
    });
    auto onWatchEvent = [this] {
        if (!isVisible() || scanning_)
            return;
        if (lastScanCompleted_.isValid() && lastScanCompleted_.elapsed() < 2000)
            return;
        markRepoCacheDirty(activeRepoRoot_);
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
        if (cancel_) cancel_->store(true);
        if (gitCancel_) gitCancel_->store(true);
        if (prewarmCancel_) prewarmCancel_->store(true);
        if (lineCountCancel_) lineCountCancel_->store(true);
        scanning_ = false;
        watchDebounce_.stop();
        prewarmTimer_.stop();
        staleRefreshTimer_.stop();
        gitEnrichTimer_.stop();
        lazyLineTimer_.stop();
        const quint64 gen = ++generation_;
        QPointer<ScriptRepoSidebar> self(this);
        const int deferMs = (quesail::ui::prefersReducedMotion() || !repoSelect_->isVisible()) ? 0 : 50;
        // Defer switch past popup dismissal so the macOS dropdown closes cleanly without stuttering.
        QTimer::singleShot(deferMs, this, [self, gen, path] {
            if (!self || gen != self->generation_ || path != self->activeRepoRoot_)
                return;
            self->persistActiveRepoAsync(path);
            const bool sqlOnly = self->filterMode_->currentData().toString() != QLatin1String("all");
            const QString key = cacheKey(path, sqlOnly);
            if (self->repoCache_.contains(key)) {
                const CachedRepoSnapshot snap = self->repoCache_.value(key);
                self->applySnapshot(snap, false);
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (snap.dirty || snap.fetchedAtMs <= 0 || (now - snap.fetchedAtMs >= 30000)) {
                    self->staleRefreshTimer_.start(120);
                } else {
                    if (snap.hasDotGit && snap.summary.gitAvailable &&
                        (!snap.gitEnriched || snap.gitFetchedAtMs <= 0 || (now - snap.gitFetchedAtMs >= 30000))) {
                        self->gitEnrichTimer_.start(180);
                    }
                    self->lazyLineTimer_.start(150);
                    if (self->isVisible())
                        self->prewarmTimer_.start();
                }
            } else {
                self->lastScanSqlOnly_ = sqlOnly;
                self->dirExists_ = false;
                self->hasDotGitMarker_ = false;
                self->gitEnriched_ = false;
                self->hasQueryLibraryMeta_ = false;
                self->queryLibraryMeta_.clear();
                self->childrenByDir_.clear();
                self->summary_ = quesail::GitWorkspaceSummary{};
                self->branches_.clear();
                self->entries_.clear();
                self->watchFiles_.clear();
                self->tree_->clear();
                self->statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描目录")));
                self->startRepoScan(false);
            }
        });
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
    connect(searchInput_, &QLineEdit::textChanged, this, [this] { searchDebounce_.start(); });
    connect(filterMode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const bool sqlOnly = filterMode_->currentData().toString() != QLatin1String("all");
        const QString repo = activeRepoRoot_;
        QPointer<ScriptRepoSidebar> self(this);
        const int deferMs = (quesail::ui::prefersReducedMotion() || !filterMode_->isVisible()) ? 0 : 40;
        QTimer::singleShot(deferMs, this, [self, repo, sqlOnly] {
            if (!self || repo != self->activeRepoRoot_)
                return;
            if (!repo.isEmpty() && sqlOnly != self->lastScanSqlOnly_) {
                const QString key = cacheKey(repo, sqlOnly);
                if (self->repoCache_.contains(key)) {
                    const CachedRepoSnapshot snap = self->repoCache_.value(key);
                    self->applySnapshot(snap, false);
                    const qint64 ageMs = QDateTime::currentMSecsSinceEpoch() - snap.fetchedAtMs;
                    if (snap.dirty || snap.fetchedAtMs <= 0 || ageMs >= 30000)
                        self->staleRefreshTimer_.start(120);
                } else {
                    self->refreshCurrentRepo();
                }
            } else {
                self->rebuildTree();
            }
        });
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem *item) {
        quesail::desktop::populateLazyRepoDirChildren(
            item, summary_.repoRoot, entries_, childrenByDir_, filterMode_->currentData().toString());
        scheduleLazyLineCounts(item);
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
    watchDebounce_.stop();
    watcherUpdateTimer_.stop();
    prewarmTimer_.stop();
    persistTimer_.stop();
    staleRefreshTimer_.stop();
    gitEnrichTimer_.stop();
    lazyLineTimer_.stop();
    searchDebounce_.stop();
    if (cancel_) cancel_->store(true);
    if (gitCancel_) gitCancel_->store(true);
    if (prewarmCancel_) prewarmCancel_->store(true);
    if (lineCountCancel_) lineCountCancel_->store(true);
    treeScanPool_.waitForDone(500);
    bgPool_.waitForDone(500);
}

void ScriptRepoSidebar::reloadMountedRepos() {
    activeRepoRoot_ = loadActiveGitRepoPath(dataDirectory_);
    rebuildRepoCombo();
    refreshCurrentRepo();
}

void ScriptRepoSidebar::setQueryLibraryTreeResolver(quesail::desktop::QueryLibraryTreeResolver resolver) {
    queryLibraryResolver_ = std::move(resolver);
    if (isCanonicalQueryLibPath(summary_.repoRoot) && !entries_.isEmpty())
        rebuildTree(false);
}

void ScriptRepoSidebar::setQueryLibraryInputProvider(quesail::desktop::QueryLibraryInputProvider provider) {
    queryLibraryInputProvider_ = std::move(provider);
    if (isCanonicalQueryLibPath(activeRepoRoot_)) {
        markRepoCacheDirty(activeRepoRoot_);
        startRepoScan(false);
    }
}

bool ScriptRepoSidebar::isCanonicalQueryLibPath(const QString &repoPath) const {
    if (canonicalQueryRoot_.isEmpty() || repoPath.trimmed().isEmpty())
        return false;
    const QString cleaned = QDir::cleanPath(repoPath.trimmed());
    if (cleaned == canonicalQueryRoot_)
        return true;
    const QFileInfo fi(cleaned);
    const QString canon = fi.canonicalFilePath();
    return QDir::cleanPath(canon.isEmpty() ? fi.absoluteFilePath() : canon) == canonicalQueryRoot_;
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

QString ScriptRepoSidebar::cacheKey(const QString &repoPath, bool sqlOnly) {
    return QDir::cleanPath(repoPath) + (sqlOnly ? QStringLiteral("|sql") : QStringLiteral("|all"));
}

bool ScriptRepoSidebar::snapshotMatchesCurrent(const CachedRepoSnapshot &snap) const {
    if (snap.dirExists != dirExists_ ||
        snap.hasDotGit != hasDotGitMarker_ ||
        snap.sqlOnly != lastScanSqlOnly_ ||
        snap.summary.isGitRepo != summary_.isGitRepo ||
        snap.summary.gitAvailable != summary_.gitAvailable ||
        snap.summary.repoRoot != summary_.repoRoot ||
        snap.summary.branch != summary_.branch ||
        snap.summary.ahead != summary_.ahead ||
        snap.summary.behind != summary_.behind ||
        snap.summary.files.size() != summary_.files.size() ||
        snap.watchFiles != watchFiles_ ||
        snap.entries.size() != entries_.size() ||
        snap.branches.size() != branches_.size()) {
        return false;
    }
    for (int i = 0; i < int(entries_.size()); ++i) {
        const auto &a = snap.entries.at(i);
        const auto &b = entries_.at(i);
        if (a.relativePath != b.relativePath || a.isDir != b.isDir ||
            a.statusCode != b.statusCode || a.lineCount != b.lineCount ||
            a.hasDirtyChild != b.hasDirtyChild) {
            return false;
        }
    }
    return true;
}

void ScriptRepoSidebar::markRepoCacheDirty(const QString &repoPath) {
    if (repoPath.isEmpty())
        return;
    for (bool sqlOnly : {true, false}) {
        auto it = repoCache_.find(cacheKey(repoPath, sqlOnly));
        if (it != repoCache_.end()) {
            it->dirty = true;
            it->gitEnriched = false;
        }
    }
}

void ScriptRepoSidebar::persistActiveRepoAsync(const QString &repoPath) {
    pendingPersistRepo_ = repoPath;
    persistTimer_.start(350);
}

void ScriptRepoSidebar::applySnapshot(const CachedRepoSnapshot &snap, bool preserveExpanded) {
    struct SidebarUpdatesGuard {
        QWidget *w;
        explicit SidebarUpdatesGuard(QWidget *widget) : w(widget) { w->setUpdatesEnabled(false); }
        ~SidebarUpdatesGuard() { w->setUpdatesEnabled(true); }
    } guard(this);

    dirExists_ = snap.dirExists;
    hasDotGitMarker_ = snap.hasDotGit;
    gitEnriched_ = snap.gitEnriched;
    lastScanSqlOnly_ = snap.sqlOnly;
    summary_ = snap.summary;
    branches_ = snap.branches;
    entries_ = snap.entries;
    childrenByDir_ = snap.childrenByDir;
    queryLibraryMeta_ = snap.queryLibraryMeta;
    hasQueryLibraryMeta_ = snap.hasQueryLibraryMeta;
    watchFiles_ = snap.watchFiles;

    if (summary_.isGitRepo) {
        populateBranchSelect(branchSelect_, summary_, branches_);
    } else if (filterMode_->currentData().toString() == QLatin1String("dirty")) {
        const QSignalBlocker b(filterMode_);
        filterMode_->setCurrentIndex(0);
    }
    if (summary_.isGitRepo && (summary_.ahead > 0 || summary_.behind > 0)) {
        aheadBehindBadge_->setText(QStringLiteral("↑%1 ↓%2").arg(summary_.ahead).arg(summary_.behind));
    }
    updateModeChrome();
    rebuildTree(preserveExpanded);
    updateWatcher();

    if (!dirExists_) {
        quesail::ui::setStatusLabelText(statusLabel_, summary_.error.isEmpty()
                                  ? quesail::trText(QStringLiteral("目录不存在"))
                                  : summary_.error, quesail::ui::StatusTone::Warning);
    } else if (summary_.isGitRepo && !summary_.error.isEmpty()) {
        quesail::ui::setStatusLabelText(statusLabel_, summary_.error, quesail::ui::StatusTone::Error);
    } else if (summary_.isGitRepo && gitEnriched_) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("%1 项变更 · 分支 %2"))
                                  .arg(int(summary_.files.size()))
                                  .arg(summary_.branch.isEmpty() ? QStringLiteral("HEAD") : summary_.branch), quesail::ui::StatusTone::Normal);
    } else {
        int fileCount = 0;
        for (const auto &e : entries_) {
            if (!e.isDir)
                ++fileCount;
        }
        if (summary_.isGitRepo) {
            statusLabel_->setText(quesail::trText(QStringLiteral("%1 个脚本 · 分支 %2"))
                                      .arg(fileCount)
                                      .arg(summary_.branch.isEmpty() ? QStringLiteral("HEAD") : summary_.branch));
        } else {
            statusLabel_->setText(
                hasDotGitMarker_ && !summary_.gitAvailable
                    ? quesail::trText(QStringLiteral("本地目录（未检测到 Git）· %1 个脚本")).arg(fileCount)
                    : quesail::trText(QStringLiteral("本地目录 · %1 个脚本")).arg(fileCount));
        }
    }
}

void ScriptRepoSidebar::refreshCurrentRepo() {
    watchDebounce_.stop();
    staleRefreshTimer_.stop();
    gitEnrichTimer_.stop();
    lazyLineTimer_.stop();
    if (activeRepoRoot_.isEmpty()) {
        scanning_ = false;
        dirExists_ = false;
        hasDotGitMarker_ = false;
        gitEnriched_ = false;
        summary_ = quesail::GitWorkspaceSummary{};
        branches_.clear();
        entries_.clear();
        watchFiles_.clear();
        {
            const QSignalBlocker b(branchSelect_);
            branchSelect_->clear();
        }
        tree_->clear();
        statusLabel_->setText(quesail::trText(QStringLiteral("点击右侧 + 添加本地脚本目录或 Git 仓库")));
        updateModeChrome();
        updateWatcher();
        return;
    }
    markRepoCacheDirty(activeRepoRoot_);
    startRepoScan(false);
}

void ScriptRepoSidebar::refreshIfStale(int minAgeMs) {
    if (activeRepoRoot_.isEmpty() || scanning_)
        return;
    if (lastScanCompleted_.isValid() && lastScanCompleted_.elapsed() < minAgeMs)
        return;
    startRepoScan(true);
}

void ScriptRepoSidebar::startRepoScan(bool silent) {
    watchDebounce_.stop();
    prewarmTimer_.stop();
    staleRefreshTimer_.stop();
    gitEnrichTimer_.stop();
    lazyLineTimer_.stop();
    if (activeRepoRoot_.isEmpty())
        return;
    if (cancel_) cancel_->store(true);
    if (gitCancel_) gitCancel_->store(true);
    if (prewarmCancel_) prewarmCancel_->store(true);
    if (lineCountCancel_) lineCountCancel_->store(true);
    const auto cancel = quesail::cancellation();
    cancel_ = cancel;
    lineCountCancel_ = quesail::cancellation();
    const quint64 gen = ++generation_;
    const QString repo = activeRepoRoot_;
    const bool sqlOnly = filterMode_->currentData().toString() != QLatin1String("all");
    scanning_ = true;
    lastScanSqlOnly_ = sqlOnly;
    if (!silent)
        statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描目录")));

    // Stage 1: tree-first scan with ZERO git status / branch subprocesses and ZERO line counting.
    // Capture in-memory Query Library inputs on GUI thread so SQLite/index sync runs completely off-GUI.
    const bool isQueryLib = isCanonicalQueryLibPath(repo);
    const QString dataDir = dataDirectory_;
    const bool hasInputProvider = isQueryLib && bool(queryLibraryInputProvider_);
    const quesail::desktop::QueryLibraryMetadataInput qlInput =
        hasInputProvider ? queryLibraryInputProvider_() : quesail::desktop::QueryLibraryMetadataInput{};
    QPointer<ScriptRepoSidebar> self(this);
    treeScanPool_.start(QRunnable::create([self, gen, repo, dataDir, sqlOnly, silent, hasInputProvider, qlInput, cancel] {
        CachedRepoSnapshot snap;
        snap.sqlOnly = sqlOnly;
        buildTreeOnlySnapshot(repo, sqlOnly, cancel, &snap.summary.error, &snap.dirExists,
                              &snap.hasDotGit, &snap.summary, &snap.entries, &snap.gitEnriched);
        if (hasInputProvider && snap.dirExists && !(cancel && cancel->load())) {
            snap.queryLibraryMeta = quesail::desktop::resolveQueryLibraryRepoMetadataFromInput(dataDir, qlInput);
            snap.hasQueryLibraryMeta = true;
        }
        if (snap.dirExists && !(cancel && cancel->load())) {
            snap.childrenByDir = quesail::desktop::indexRepoEntriesByParentDir(
                snap.entries, sqlOnly ? QStringLiteral("sql") : QStringLiteral("all"));
        }
        const bool wasCancelled = (cancel && cancel->load());
        snap.fetchedAtMs = QDateTime::currentMSecsSinceEpoch();
        snap.dirty = false;
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, repo, sqlOnly, silent, wasCancelled, snap = std::move(snap)] {
                if (!self || gen != self->generation_)
                    return;
                self->scanning_ = false;
                if (wasCancelled)
                    return;
                self->lastScanCompleted_.restart();
                self->watchDebounce_.stop();

                const QString key = cacheKey(repo, sqlOnly);
                self->repoCache_.insert(key, snap);
                self->repoCacheOrder_.removeAll(key);
                self->repoCacheOrder_.append(key);
                while (int(self->repoCacheOrder_.size()) > 12) {
                    const QString evicted = self->repoCacheOrder_.takeFirst();
                    self->repoCache_.remove(evicted);
                }

                if (!silent || !self->snapshotMatchesCurrent(snap))
                    self->applySnapshot(snap, silent);

                if (snap.hasDotGit && snap.summary.gitAvailable && snap.dirExists)
                    self->gitEnrichTimer_.start(silent ? 60 : 180);
                if (snap.dirExists)
                    self->lazyLineTimer_.start(150);
                if (self->isVisible())
                    self->prewarmTimer_.start();
            }, Qt::QueuedConnection);
        }
    }));
}

void ScriptRepoSidebar::startGitEnrichment(quint64 gen, const QString &repo, bool sqlOnly) {
    if (activeRepoRoot_.isEmpty() || repo != activeRepoRoot_ || gen != generation_ || !dirExists_)
        return;
    if (gitCancel_)
        gitCancel_->store(true);
    const auto cancel = quesail::cancellation();
    gitCancel_ = cancel;
    QPointer<ScriptRepoSidebar> self(this);
    bgPool_.start(QRunnable::create([self, gen, repo, sqlOnly, cancel] {
        quesail::GitWorkspaceSummary summary;
        QVector<quesail::GitBranchInfo> branches;
        QStringList watchFiles;
        try {
            summary = quesail::inspectGitWorkspace(repo, cancel, 5000);
            if (summary.isGitRepo && !(cancel && cancel->load())) {
                branches = quesail::listGitBranches(summary.repoRoot, cancel, false);
                const QString gitHead = QDir(summary.repoRoot).filePath(QStringLiteral(".git/HEAD"));
                if (QFileInfo::exists(gitHead))
                    watchFiles.append(gitHead);
                const QString gitIndex = QDir(summary.repoRoot).filePath(QStringLiteral(".git/index"));
                if (QFileInfo::exists(gitIndex))
                    watchFiles.append(gitIndex);
            }
        } catch (const std::exception &ex) {
            summary.isGitRepo = false;
            summary.error = QString::fromUtf8(ex.what());
        }
        if (cancel && cancel->load())
            return;
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, repo, sqlOnly, cancel, summary = std::move(summary),
                                            branches = std::move(branches), watchFiles = std::move(watchFiles)] {
                if (!self || gen != self->generation_ || repo != self->activeRepoRoot_ || (cancel && cancel->load()))
                    return;
                self->applyGitEnrichment(repo, sqlOnly, summary, branches, watchFiles);
            }, Qt::QueuedConnection);
        }
    }));
}

void ScriptRepoSidebar::applyGitEnrichment(const QString &repo, bool sqlOnly,
                                           const quesail::GitWorkspaceSummary &summary,
                                           const QVector<quesail::GitBranchInfo> &branches,
                                           const QStringList &watchFiles) {
    if (!summary.error.isEmpty() && summary.isGitRepo) {
        quesail::ui::setStatusLabelText(statusLabel_, summary.error, quesail::ui::StatusTone::Error);
        return;
    }
    summary_ = summary;
    branches_ = branches;
    watchFiles_ = watchFiles;
    gitEnriched_ = true;

    QHash<QString, quesail::GitFileStatus> statusByPath;
    QSet<QString> dirtyDirs;
    for (const auto &st : summary_.files) {
        const QString rel = QDir::fromNativeSeparators(st.path);
        statusByPath.insert(rel, st);
        int slash = rel.lastIndexOf(QLatin1Char('/'));
        while (slash > 0) {
            dirtyDirs.insert(rel.left(slash));
            slash = rel.lastIndexOf(QLatin1Char('/'), slash - 1);
        }
    }
    bool missingDirtyFile = false;
    QSet<QString> seenPaths;
    for (auto &e : entries_) {
        if (e.isDir) {
            e.hasDirtyChild = dirtyDirs.contains(e.relativePath);
            continue;
        }
        seenPaths.insert(e.relativePath);
        if (auto it = statusByPath.constFind(e.relativePath); it != statusByPath.constEnd()) {
            e.statusCode = it->statusCode;
            e.staged = it->staged;
            e.unstaged = it->unstaged;
        } else {
            e.statusCode.clear();
            e.staged = false;
            e.unstaged = false;
        }
    }
    for (auto it = statusByPath.constBegin(); it != statusByPath.constEnd(); ++it) {
        if (!seenPaths.contains(it.key()) && (!sqlOnly || it->isSql))
            missingDirtyFile = true;
    }
    if (auto cacheIt = repoCache_.find(cacheKey(repo, sqlOnly)); cacheIt != repoCache_.end()) {
        cacheIt->summary = summary_;
        cacheIt->branches = branches_;
        cacheIt->watchFiles = watchFiles_;
        cacheIt->entries = entries_;
        cacheIt->gitEnriched = true;
        cacheIt->gitFetchedAtMs = QDateTime::currentMSecsSinceEpoch();
    }

    if (summary_.isGitRepo) {
        populateBranchSelect(branchSelect_, summary_, branches_);
        if (summary_.ahead > 0 || summary_.behind > 0)
            aheadBehindBadge_->setText(QStringLiteral("↑%1 ↓%2").arg(summary_.ahead).arg(summary_.behind));
        statusLabel_->setText(quesail::trText(QStringLiteral("%1 项变更 · 分支 %2"))
                                  .arg(int(summary_.files.size()))
                                  .arg(summary_.branch.isEmpty() ? QStringLiteral("HEAD") : summary_.branch));
    }
    updateModeChrome();
    updateWatcher();

    const QString mode = filterMode_->currentData().toString();
    if (mode == QLatin1String("dirty") || missingDirtyFile) {
        rebuildTree(true);
        return;
    }
    // Patch existing tree items in place so we never flicker or collapse expanded folders.
    quesail::desktop::patchScriptRepoTreeGitStatus(tree_, statusByPath, dirtyDirs);
}

void ScriptRepoSidebar::updateModeChrome() {
    const bool hasRoot = !activeRepoRoot_.isEmpty() && !summary_.repoRoot.isEmpty() && dirExists_;
    const bool gitMode = hasRoot && summary_.isGitRepo;
    auto setVis = [this](QWidget *w, bool want) {
        if (w && w->isVisibleTo(this) != want)
            w->setVisible(want);
    };
    setVis(branchSelect_, gitMode);
    setVis(pullBtn_, gitMode);
    setVis(pushBtn_, gitMode);
    setVis(openPanelBtn_, gitMode);
    setVis(aheadBehindBadge_, gitMode && (summary_.ahead > 0 || summary_.behind > 0));
    setVis(refreshBtn_, hasRoot);
    if (hasRoot && !gitMode) {
        const QString nextText =
            hasDotGitMarker_ && !summary_.gitAvailable
                ? quesail::trText(QStringLiteral("本地目录（未检测到 Git）"))
                : quesail::trText(QStringLiteral("本地目录"));
        if (modeLabel_->text() != nextText)
            modeLabel_->setText(nextText);
        setVis(modeLabel_, true);
    } else {
        setVis(modeLabel_, false);
    }
}

void ScriptRepoSidebar::rebuildTree(bool preserveExpanded) {
    QSet<QString> expandedDirs;
    if (preserveExpanded) {
        std::function<void(QTreeWidgetItem *)> collectExpanded = [&](QTreeWidgetItem *parent) {
            const int count = parent ? parent->childCount() : tree_->topLevelItemCount();
            for (int i = 0; i < count; ++i) {
                QTreeWidgetItem *it = parent ? parent->child(i) : tree_->topLevelItem(i);
                if (it && !it->data(0, kRoleLazyPlaceholder).toBool() &&
                    it->data(0, kRoleIsDir).toBool() && it->isExpanded()) {
                    expandedDirs.insert(it->data(0, kRoleRelPath).toString());
                    collectExpanded(it);
                }
            }
        };
        collectExpanded(nullptr);
    }

    struct UpdatesGuard {
        QWidget *w;
        explicit UpdatesGuard(QWidget *widget) : w(widget) { w->setUpdatesEnabled(false); }
        ~UpdatesGuard() { w->setUpdatesEnabled(true); }
    } guard(tree_);
    const QSignalBlocker treeSignalBlocker(tree_);

    tree_->clear();
    if (summary_.repoRoot.isEmpty() || !dirExists_)
        return;

    const QString query = searchInput_->text().trimmed();
    const QString mode = filterMode_->currentData().toString();
    if (isCanonicalQueryLibPath(summary_.repoRoot)) {
        if (hasQueryLibraryMeta_) {
            quesail::desktop::buildQueryLibraryRepoTree(
                tree_, summary_.repoRoot, entries_, queryLibraryMeta_, query, mode, preserveExpanded, expandedDirs);
            return;
        }
        if (queryLibraryResolver_) {
            quesail::desktop::buildQueryLibraryRepoTree(
                tree_, summary_.repoRoot, entries_, queryLibraryResolver_(), query, mode, preserveExpanded, expandedDirs);
            return;
        }
    }
    quesail::desktop::buildFilesystemRepoTree(
        tree_, summary_.repoRoot, entries_, childrenByDir_, query, mode, preserveExpanded, expandedDirs);
}

void ScriptRepoSidebar::scheduleLazyLineCounts(QTreeWidgetItem *parentItem) {
    if (activeRepoRoot_.isEmpty() || summary_.repoRoot.isEmpty() || !tree_)
        return;
    const QString parentRel = parentItem ? parentItem->data(0, kRoleRelPath).toString() : QString();
    const int maxDepth = parentItem ? 0 : 3;
    const int maxBatch = parentItem ? 80 : 40;
    const qint64 budgetMs = parentItem ? 40 : 25;
    QVector<QPair<QString, QString>> targets;
    std::function<void(QTreeWidgetItem *, int)> collect = [&](QTreeWidgetItem *p, int depth) {
        if (depth > maxDepth || int(targets.size()) >= maxBatch)
            return;
        const int n = p ? p->childCount() : tree_->topLevelItemCount();
        for (int i = 0; i < n && int(targets.size()) < maxBatch; ++i) {
            QTreeWidgetItem *it = p ? p->child(i) : tree_->topLevelItem(i);
            if (!it || it->data(0, kRoleLazyPlaceholder).toBool())
                continue;
            if (it->data(0, kRoleIsDir).toBool()) {
                if (depth < maxDepth)
                    collect(it, depth + 1);
                continue;
            }
            if (it->data(0, kRoleLineCount).toInt() != -1)
                continue;
            const QString abs = it->data(0, kRoleAbsPath).toString();
            const QString rel = it->data(0, kRoleRelPath).toString();
            if (!abs.isEmpty() && !rel.isEmpty())
                targets.append(qMakePair(abs, rel));
        }
    };
    collect(parentItem, 0);
    if (targets.isEmpty())
        return;
    if (!lineCountCancel_)
        lineCountCancel_ = quesail::cancellation();
    const auto cancel = lineCountCancel_;
    const quint64 gen = generation_;
    const QString repo = activeRepoRoot_;
    const bool sqlOnly = lastScanSqlOnly_;
    QPointer<ScriptRepoSidebar> self(this);
    bgPool_.start(QRunnable::create([self, gen, repo, sqlOnly, parentRel, maxDepth, budgetMs, targets, cancel] {
        QHash<QString, int> counts;
        QElapsedTimer budget;
        budget.start();
        for (const auto &pair : targets) {
            if ((cancel && cancel->load()) || budget.elapsed() >= budgetMs)
                break;
            if (const int n = quesail::countScriptFileLinesBounded(pair.first); n >= 0)
                counts.insert(pair.second, n);
        }
        if (counts.isEmpty() || (cancel && cancel->load()))
            return;
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, repo, sqlOnly, parentRel, maxDepth, counts = std::move(counts), cancel] {
                if (!self || gen != self->generation_ || repo != self->activeRepoRoot_ || (cancel && cancel->load()))
                    return;
                for (auto &e : self->entries_) {
                    if (auto it = counts.constFind(e.relativePath); it != counts.constEnd())
                        e.lineCount = it.value();
                }
                if (auto cacheIt = self->repoCache_.find(cacheKey(repo, sqlOnly)); cacheIt != self->repoCache_.end()) {
                    for (auto &e : cacheIt->entries) {
                        if (auto it = counts.constFind(e.relativePath); it != counts.constEnd())
                            e.lineCount = it.value();
                    }
                }
                QTreeWidgetItem *container = nullptr;
                if (!parentRel.isEmpty()) {
                    std::function<QTreeWidgetItem *(QTreeWidgetItem *)> findDir = [&](QTreeWidgetItem *p) -> QTreeWidgetItem * {
                        const int n = p ? p->childCount() : self->tree_->topLevelItemCount();
                        for (int i = 0; i < n; ++i) {
                            QTreeWidgetItem *ch = p ? p->child(i) : self->tree_->topLevelItem(i);
                            if (!ch || !ch->data(0, kRoleIsDir).toBool())
                                continue;
                            const QString rel = ch->data(0, kRoleRelPath).toString();
                            if (rel == parentRel) return ch;
                            if (parentRel.startsWith(rel + QLatin1Char('/'))) return findDir(ch);
                        }
                        return nullptr;
                    };
                    container = findDir(nullptr);
                    if (!container)
                        return;
                }
                bool anyUpdated = false;
                std::function<void(QTreeWidgetItem *, int)> apply = [&](QTreeWidgetItem *p, int depth) {
                    if (depth > maxDepth)
                        return;
                    const int n = p ? p->childCount() : self->tree_->topLevelItemCount();
                    for (int i = 0; i < n; ++i) {
                        QTreeWidgetItem *ch = p ? p->child(i) : self->tree_->topLevelItem(i);
                        if (!ch)
                            continue;
                        if (ch->data(0, kRoleIsDir).toBool()) {
                            if (depth < maxDepth) apply(ch, depth + 1);
                            continue;
                        }
                        if (auto it = counts.constFind(ch->data(0, kRoleRelPath).toString()); it != counts.constEnd()) {
                            ch->setData(0, kRoleLineCount, it.value());
                            anyUpdated = true;
                        }
                    }
                };
                apply(container, 0);
                if (anyUpdated && self->tree_->viewport())
                    self->tree_->viewport()->update();
            }, Qt::QueuedConnection);
        }
    }));
}

void ScriptRepoSidebar::scheduleShallowLineCounts() {
    scheduleLazyLineCounts(nullptr);
}

void ScriptRepoSidebar::updateWatcher() {
    scheduleWatcherUpdate();
}

void ScriptRepoSidebar::scheduleWatcherUpdate() {
    watcherUpdateTimer_.start();
}

void ScriptRepoSidebar::applyWatcherPaths() {
    QStringList desiredDirs;
    QStringList desiredFiles;
    if (!activeRepoRoot_.isEmpty() && !summary_.repoRoot.isEmpty() && dirExists_) {
        desiredDirs.append(summary_.repoRoot);
        if (summary_.isGitRepo)
            desiredFiles = watchFiles_;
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

void ScriptRepoSidebar::schedulePrewarmOtherRepos() {
    if (!isVisible() || scanning_ || prewarming_ || !repoSelect_)
        return;
    const bool sqlOnly = filterMode_->currentData().toString() != QLatin1String("all");
    QStringList candidates;
    for (int i = 0; i < repoSelect_->count() && int(candidates.size()) < 3; ++i) {
        const QString path = repoSelect_->itemData(i).toString();
        if (path.isEmpty() || path == activeRepoRoot_)
            continue;
        if (!repoCache_.contains(cacheKey(path, sqlOnly)))
            candidates.append(path);
    }
    if (!candidates.isEmpty())
        prewarmNextRepo(candidates, sqlOnly);
}

void ScriptRepoSidebar::prewarmNextRepo(QStringList remainingPaths, bool sqlOnly) {
    if (remainingPaths.isEmpty() || scanning_ || !isVisible()) {
        prewarming_ = false;
        return;
    }
    const QString repo = remainingPaths.takeFirst();
    if (repoCache_.contains(cacheKey(repo, sqlOnly))) {
        prewarmNextRepo(remainingPaths, sqlOnly);
        return;
    }
    prewarming_ = true;
    const auto cancel = quesail::cancellation();
    prewarmCancel_ = cancel;
    const bool isQueryLib = isCanonicalQueryLibPath(repo);
    const QString dataDir = dataDirectory_;
    const bool hasInputProvider = isQueryLib && bool(queryLibraryInputProvider_);
    const quesail::desktop::QueryLibraryMetadataInput qlInput =
        hasInputProvider ? queryLibraryInputProvider_() : quesail::desktop::QueryLibraryMetadataInput{};
    QPointer<ScriptRepoSidebar> self(this);
    bgPool_.start(QRunnable::create([self, repo, dataDir, sqlOnly, remainingPaths, hasInputProvider, qlInput, cancel] {
        CachedRepoSnapshot snap;
        snap.sqlOnly = sqlOnly;
        if (!(cancel && cancel->load()))
            buildTreeOnlySnapshot(repo, sqlOnly, cancel, &snap.summary.error, &snap.dirExists,
                                  &snap.hasDotGit, &snap.summary, &snap.entries, &snap.gitEnriched);
        if (hasInputProvider && snap.dirExists && !(cancel && cancel->load())) {
            snap.queryLibraryMeta = quesail::desktop::resolveQueryLibraryRepoMetadataFromInput(dataDir, qlInput);
            snap.hasQueryLibraryMeta = true;
        }
        if (snap.dirExists && !(cancel && cancel->load())) {
            snap.childrenByDir = quesail::desktop::indexRepoEntriesByParentDir(
                snap.entries, sqlOnly ? QStringLiteral("sql") : QStringLiteral("all"));
        }
        snap.fetchedAtMs = QDateTime::currentMSecsSinceEpoch();
        snap.dirty = false;
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, repo, sqlOnly, remainingPaths, cancel, snap = std::move(snap)] {
                if (!self)
                    return;
                if (cancel && cancel->load()) {
                    self->prewarming_ = false;
                    return;
                }
                const bool cacheable = !snap.summary.isGitRepo || snap.summary.error.isEmpty();
                if (cacheable) {
                    const QString key = cacheKey(repo, sqlOnly);
                    self->repoCache_.insert(key, snap);
                    self->repoCacheOrder_.removeAll(key);
                    self->repoCacheOrder_.append(key);
                    while (int(self->repoCacheOrder_.size()) > 12) {
                        const QString evicted = self->repoCacheOrder_.takeFirst();
                        self->repoCache_.remove(evicted);
                    }
                }
                self->prewarmNextRepo(remainingPaths, sqlOnly);
            }, Qt::QueuedConnection);
        }
    }));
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
    menu.setToolTipsVisible(true);
    menu.addAction(quesail::trText(QStringLiteral("添加本地脚本目录")), this, &ScriptRepoSidebar::addExistingRepo);
    const bool gitAvail = quesail::isGitExecutableAvailable();
    if (!activeRepoRoot_.isEmpty() && !summary_.isGitRepo && QFileInfo(activeRepoRoot_).isDir() && gitAvail) {
        menu.addAction(quesail::trText(QStringLiteral("为当前目录初始化 Git")), this, &ScriptRepoSidebar::initGitForCurrentDir);
    }
    auto *initAct = menu.addAction(quesail::trText(QStringLiteral("初始化新 Git 仓库")), this, &ScriptRepoSidebar::initNewRepo);
    auto *cloneAct = menu.addAction(quesail::trText(QStringLiteral("克隆远程仓库")), this, &ScriptRepoSidebar::cloneRemoteRepo);
    auto *queryLibAct = menu.addAction(quesail::trText(QStringLiteral("将查询库纳入 Git")), this, [this] { emit initQueryLibraryRequested(); });
    if (!gitAvail) {
        const QString tip = quesail::trText(QStringLiteral("未检测到 Git，本地目录功能可正常使用"));
        for (QAction *act : {initAct, cloneAct, queryLibAct}) {
            act->setEnabled(false);
            act->setToolTip(tip);
        }
    }
    menu.addSeparator();
    auto *removeAct = menu.addAction(quesail::trText(QStringLiteral("从列表移除当前目录")), this, &ScriptRepoSidebar::removeCurrentRepo);
    removeAct->setEnabled(!activeRepoRoot_.isEmpty());
    menu.exec(repoMenuBtn_->mapToGlobal(QPoint(0, repoMenuBtn_->height())));
}

void ScriptRepoSidebar::addExistingRepo() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择 SQL 脚本目录")),
        quesail::ui::defaultOpenDirectory(this));
    if (dir.isEmpty())
        return;
    mountAndActivateRepo(dir);
}

void ScriptRepoSidebar::initGitForCurrentDir() {
    if (activeRepoRoot_.isEmpty() || !QFileInfo(activeRepoRoot_).isDir())
        return;
    const auto res = quesail::initGitRepository(activeRepoRoot_, true);
    if (!res.ok) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("初始化失败")), res.error);
        return;
    }
    refreshCurrentRepo();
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
    if (summary_.repoRoot.isEmpty() || !dirExists_)
        return;
    QTreeWidgetItem *item = tree_->itemAt(pos);
    QMenu menu(this);
    const bool isQueryLib = quesail::desktop::isQueryLibraryRepoPath(dataDirectory_, summary_.repoRoot);
    auto createScoped = [this](const QString &pid, const QString &db, const QString &sc, const QString &gid) {
        QString abs, rel;
        if (quesail::desktop::createScopedQueryLibraryFile(this, dataDirectory_, pid, db, sc, gid, &abs, &rel)) {
            refreshCurrentRepo();
            emit openScriptRequested(summary_.repoRoot, abs, rel);
        }
    };
    if (!item) {
        menu.addAction(quesail::trText(QStringLiteral("新建 SQL 文件")), this, [this, isQueryLib, createScoped] {
            if (isQueryLib) createScoped(QString(), QString(), QString(), QString());
            else createNewSqlFile(summary_.repoRoot);
        });
        if (!isQueryLib)
            menu.addAction(quesail::trText(QStringLiteral("新建目录")), this, [this] { createNewSubFolder(summary_.repoRoot); });
        if (summary_.isGitRepo)
            menu.addAction(quesail::trText(QStringLiteral("打开 Git 工作区")), this, [this] { emit openGitWorkspaceRequested(summary_.repoRoot); });
        menu.exec(tree_->viewport()->mapToGlobal(pos));
        return;
    }

    const QString abs = item->data(0, kRoleAbsPath).toString();
    const QString rel = item->data(0, kRoleRelPath).toString();
    const bool isDir = item->data(0, kRoleIsDir).toBool();
    const bool isVirtualDir = item->data(0, kRoleIsVirtualDir).toBool();
    const QString status = item->data(0, kRoleStatus).toString();
    const bool staged = item->data(0, kRoleStaged).toBool();
    const bool unstaged = item->data(0, kRoleUnstaged).toBool();

    if (isDir && isVirtualDir) {
        const QString pid = item->data(0, kRoleVirtualProfileId).toString();
        const QString db = item->data(0, kRoleVirtualDatabase).toString();
        const QString sc = item->data(0, kRoleVirtualSchema).toString();
        const QString gid = item->data(0, kRoleVirtualGroupId).toString();
        menu.addAction(quesail::trText(QStringLiteral("新建 SQL 文件")), this, [createScoped, pid, db, sc, gid] { createScoped(pid, db, sc, gid); });
    } else if (isDir) {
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
        if (summary_.isGitRepo) {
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
        }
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
    if (!QFile::rename(absPath, target)) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("重命名失败")), target);
    } else {
        if (quesail::desktop::isQueryLibraryRepoPath(dataDirectory_, summary_.repoRoot))
            quesail::desktop::updateQueryLibraryIndexOnRename(dataDirectory_, summary_.repoRoot, absPath, target);
        refreshCurrentRepo();
    }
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
