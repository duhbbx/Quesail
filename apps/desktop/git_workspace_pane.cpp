#include "git_workspace_pane.hpp"
#include "quesail/i18n.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QTableView>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QVBoxLayout>
#include <exception>
#include <utility>

namespace {

constexpr int kMaxDiffPreviewBytes = 524288;
constexpr int kMaxCommitHistory = 50;

bool isScriptExtension(const QString &path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    static const QStringList kScriptExts = {
        QStringLiteral("sh"),  QStringLiteral("bash"), QStringLiteral("zsh"),
        QStringLiteral("ps1"), QStringLiteral("bat"),  QStringLiteral("cmd"),
        QStringLiteral("py"),
    };
    return kScriptExts.contains(ext);
}

bool matchesSqlOrScript(const quesail::GitFileStatus &file) {
    return file.isSql || isScriptExtension(file.path);
}

QString stageStateLabel(const quesail::GitFileStatus &file) {
    if (file.staged && file.unstaged)
        return QStringLiteral("已暂存 + 未暂存");
    if (file.staged)
        return QStringLiteral("已暂存");
    if (file.statusCode == QLatin1String("??"))
        return QStringLiteral("未跟踪");
    if (file.unstaged)
        return QStringLiteral("未暂存");
    return QStringLiteral("-");
}

void applyBadgeStyle(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

class DiffSyntaxHighlighter final : public QSyntaxHighlighter {
public:
    explicit DiffSyntaxHighlighter(QTextDocument *doc) : QSyntaxHighlighter(doc) {}

protected:
    void highlightBlock(const QString &text) override {
        const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        const bool dark = (quesail::ui::currentThemeMode() == quesail::ui::ThemeMode::Dark);
        QTextCharFormat fmt;
        if (text.startsWith(QLatin1String("+++")) || text.startsWith(QLatin1String("---")) ||
            text.startsWith(QLatin1String("diff ")) || text.startsWith(QLatin1String("index "))) {
            fmt.setForeground(QColor(p.textMuted));
            fmt.setFontWeight(QFont::Bold);
            setFormat(0, text.size(), fmt);
        } else if (text.startsWith(QLatin1String("@@"))) {
            fmt.setForeground(QColor(p.accent));
            fmt.setFontWeight(QFont::DemiBold);
            setFormat(0, text.size(), fmt);
        } else if (text.startsWith(QLatin1Char('+'))) {
            fmt.setForeground(QColor(p.success));
            fmt.setBackground(QColor(dark ? QStringLiteral("#122b20") : QStringLiteral("#ecfdf3")));
            setFormat(0, text.size(), fmt);
        } else if (text.startsWith(QLatin1Char('-'))) {
            fmt.setForeground(QColor(p.danger));
            fmt.setBackground(QColor(dark ? QStringLiteral("#33181b") : QStringLiteral("#fef2f2")));
            setFormat(0, text.size(), fmt);
        }
    }
};

} // namespace

class GitWorkspacePane::FileStatusModel final : public QAbstractTableModel {
public:
    explicit FileStatusModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setFiles(const QVector<quesail::GitFileStatus> &allFiles, bool sqlOnly) {
        beginResetModel();
        rows_.clear();
        for (const auto &file : allFiles) {
            if (!sqlOnly || matchesSqlOrScript(file))
                rows_.append(file);
        }
        endResetModel();
    }

    const quesail::GitFileStatus *fileAt(int row) const {
        if (row < 0 || row >= rows_.size())
            return nullptr;
        return &rows_.at(row);
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : rows_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("状态"));
        case 1: return quesail::trText(QStringLiteral("工作区位置"));
        case 2: return quesail::trText(QStringLiteral("类型"));
        case 3: return quesail::trText(QStringLiteral("文件路径"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const auto &file = rows_.at(index.row());
        const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return file.statusCode;
            case 1: return stageStateLabel(file);
            case 2: return file.isSql ? QStringLiteral("SQL") : (isScriptExtension(file.path) ? QStringLiteral("脚本") : QStringLiteral("文件"));
            case 3: return file.path;
            default: return {};
            }
        }
        if (role == Qt::TextAlignmentRole && index.column() == 0)
            return int(Qt::AlignCenter);
        if (role == Qt::ForegroundRole && index.column() == 0) {
            if (file.statusCode.contains(QLatin1Char('D')))
                return QColor(p.danger);
            if (file.statusCode == QLatin1String("??") || file.statusCode.contains(QLatin1Char('A')))
                return QColor(p.success);
            return QColor(p.warning);
        }
        if (role == Qt::ToolTipRole)
            return file.path;
        return {};
    }

private:
    QVector<quesail::GitFileStatus> rows_;
};

class GitWorkspacePane::CommitHistoryModel final : public QAbstractTableModel {
public:
    explicit CommitHistoryModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setCommits(QVector<quesail::GitCommitEntry> commits) {
        beginResetModel();
        commits_ = std::move(commits);
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : commits_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("提交"));
        case 1: return quesail::trText(QStringLiteral("作者"));
        case 2: return quesail::trText(QStringLiteral("时间"));
        case 3: return quesail::trText(QStringLiteral("提交说明"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= commits_.size())
            return {};
        const auto &c = commits_.at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return c.shortHash;
            case 1: return c.author;
            case 2: return c.dateIso;
            case 3: return c.subject;
            default: return {};
            }
        }
        if (role == Qt::FontRole && index.column() == 0)
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        if (role == Qt::ToolTipRole)
            return QStringLiteral("%1\n%2 (%3)\n%4").arg(c.hash, c.author, c.dateIso, c.subject);
        return {};
    }

private:
    QVector<quesail::GitCommitEntry> commits_;
};

GitWorkspacePane::GitWorkspacePane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("gitWorkspacePane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("queryToolbar"));
    toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *barLayout = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(barLayout, 6, 6, 10);
    barLayout->setSpacing(6);

    auto *repoLabel = new QLabel(QStringLiteral("Git 仓库"), toolbar);
    repoPathInput_ = new quesail::ui::TextInput(toolbar);
    repoPathInput_->setPlaceholderText(QStringLiteral("输入或选择包含 SQL 脚本的 Git 仓库目录"));
    repoPathInput_->setMinimumWidth(260);

    browseButton_ = new quesail::ui::Button(QStringLiteral("选择目录"), QStringLiteral("gitChooseDir"), toolbar);
    refreshButton_ = new quesail::ui::Button(QStringLiteral("刷新状态"), QStringLiteral("gitRefresh"),
                                             quesail::ui::QuickActionIcon::Refresh, toolbar);
    branchBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未加载仓库"), QStringLiteral("default"), toolbar);

    sqlOnlyCheck_ = new quesail::ui::CheckBox(QStringLiteral("仅显示 SQL 与脚本"), toolbar);
    sqlOnlyCheck_->setChecked(true);

    openEditorButton_ = new quesail::ui::Button(QStringLiteral("在编辑器打开"), QStringLiteral("gitOpenInEditor"),
                                                quesail::ui::QuickActionIcon::Query, toolbar);
    openEditorButton_->setProperty("primary", true);

    barLayout->addWidget(repoLabel);
    barLayout->addWidget(repoPathInput_, 1);
    barLayout->addWidget(browseButton_);
    barLayout->addWidget(refreshButton_);
    barLayout->addWidget(branchBadge_);
    barLayout->addSpacing(6);
    barLayout->addWidget(sqlOnlyCheck_);
    barLayout->addWidget(openEditorButton_);
    root->addWidget(toolbar);

    // Main splitters: top (left changed files | right diff preview), bottom (recent commits)
    verticalSplitter_ = new QSplitter(Qt::Vertical, this);
    topSplitter_ = new QSplitter(Qt::Horizontal, verticalSplitter_);

    // Left panel: file status table
    auto *leftPanel = new QWidget(topSplitter_);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(8, 8, 4, 4);
    leftLayout->setSpacing(6);

    auto *filesHeader = new QLabel(QStringLiteral("工作区变更文件"), leftPanel);
    filesHeader->setObjectName(QStringLiteral("sectionTitle"));
    leftLayout->addWidget(filesHeader);

    fileModel_ = new FileStatusModel(this);
    fileTable_ = new QTableView(leftPanel);
    fileTable_->setModel(fileModel_);
    fileTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    fileTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    fileTable_->setAlternatingRowColors(true);
    fileTable_->verticalHeader()->hide();
    fileTable_->verticalHeader()->setDefaultSectionSize(24);
    fileTable_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    fileTable_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    fileTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    fileTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    fileTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    fileTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    fileTable_->setColumnWidth(0, 70);
    fileTable_->setColumnWidth(1, 70);
    fileTable_->setColumnWidth(2, 72);
    leftLayout->addWidget(fileTable_, 1);

    // Right panel: diff preview
    auto *rightPanel = new QWidget(topSplitter_);
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(4, 8, 8, 4);
    rightLayout->setSpacing(6);

    auto *diffHeaderRow = new QHBoxLayout;
    diffHeaderRow->setContentsMargins(0, 0, 0, 0);
    diffHeaderRow->setSpacing(8);
    diffHeaderLabel_ = new QLabel(QStringLiteral("差异预览"), rightPanel);
    diffHeaderLabel_->setObjectName(QStringLiteral("sectionTitle"));
    stagedDiffCheck_ = new quesail::ui::CheckBox(QStringLiteral("查看已暂存差异"), rightPanel);
    stagedDiffCheck_->setEnabled(false);
    diffHeaderRow->addWidget(diffHeaderLabel_, 1);
    diffHeaderRow->addWidget(stagedDiffCheck_);
    rightLayout->addLayout(diffHeaderRow);

    diffPreview_ = new QPlainTextEdit(rightPanel);
    diffPreview_->setReadOnly(true);
    diffPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    diffPreview_->setLineWrapMode(QPlainTextEdit::NoWrap);
    diffPreview_->setPlaceholderText(QStringLiteral("选择左侧变更文件以查看 SQL 或脚本差异"));
    new DiffSyntaxHighlighter(diffPreview_->document());
    rightLayout->addWidget(diffPreview_, 1);

    topSplitter_->addWidget(leftPanel);
    topSplitter_->addWidget(rightPanel);
    topSplitter_->setStretchFactor(0, 2);
    topSplitter_->setStretchFactor(1, 3);

    // Bottom panel: recent commits
    auto *bottomPanel = new QWidget(verticalSplitter_);
    auto *bottomLayout = new QVBoxLayout(bottomPanel);
    bottomLayout->setContentsMargins(8, 4, 8, 6);
    bottomLayout->setSpacing(6);

    auto *commitsHeader = new QLabel(QStringLiteral("最近提交记录"), bottomPanel);
    commitsHeader->setObjectName(QStringLiteral("sectionTitle"));
    bottomLayout->addWidget(commitsHeader);

    commitModel_ = new CommitHistoryModel(this);
    commitTable_ = new QTableView(bottomPanel);
    commitTable_->setModel(commitModel_);
    commitTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    commitTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    commitTable_->setAlternatingRowColors(true);
    commitTable_->verticalHeader()->hide();
    commitTable_->verticalHeader()->setDefaultSectionSize(24);
    commitTable_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    commitTable_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    commitTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    commitTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    commitTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    commitTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    commitTable_->setColumnWidth(0, 84);
    commitTable_->setColumnWidth(1, 120);
    commitTable_->setColumnWidth(2, 142);
    bottomLayout->addWidget(commitTable_, 1);

    verticalSplitter_->addWidget(topSplitter_);
    verticalSplitter_->addWidget(bottomPanel);
    verticalSplitter_->setStretchFactor(0, 3);
    verticalSplitter_->setStretchFactor(1, 1);
    root->addWidget(verticalSplitter_, 1);

    // Bottom status bar
    auto *statusBar = new QWidget(this);
    statusBar->setObjectName(QStringLiteral("resultHeader"));
    statusBar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto *statusLayout = new QHBoxLayout(statusBar);
    statusLayout->setContentsMargins(10, 4, 10, 4);
    statusLabel_ = new QLabel(QStringLiteral("请选择或输入 Git 仓库目录并刷新状态"), statusBar);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    statusLayout->addWidget(statusLabel_, 1);
    root->addWidget(statusBar);

    // Connections
    connect(browseButton_, &QToolButton::clicked, this, &GitWorkspacePane::chooseDirectory);
    connect(refreshButton_, &QToolButton::clicked, this, &GitWorkspacePane::refreshStatus);
    connect(repoPathInput_, &QLineEdit::returnPressed, this, &GitWorkspacePane::refreshStatus);
    connect(sqlOnlyCheck_, &QCheckBox::toggled, this, &GitWorkspacePane::applyFilter);
    connect(stagedDiffCheck_, &QCheckBox::toggled, this, &GitWorkspacePane::loadSelectedFileDiff);
    connect(openEditorButton_, &QToolButton::clicked, this, &GitWorkspacePane::openSelectedFileInEditor);

    connect(fileTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                const auto *file = fileModel_->fileAt(current.row());
                if (file) {
                    const QSignalBlocker blocker(stagedDiffCheck_);
                    stagedDiffCheck_->setEnabled(file->staged && file->unstaged);
                    stagedDiffCheck_->setChecked(file->staged && !file->unstaged);
                } else {
                    const QSignalBlocker blocker(stagedDiffCheck_);
                    stagedDiffCheck_->setEnabled(false);
                    stagedDiffCheck_->setChecked(false);
                }
                updateActionStates();
                loadSelectedFileDiff();
            });

    connect(fileTable_, &QTableView::doubleClicked, this, [this](const QModelIndex &) {
        openSelectedFileInEditor();
    });

    updateActionStates();
}

GitWorkspacePane::~GitWorkspacePane() {
    if (refreshCancel_)
        refreshCancel_->store(true);
    if (diffCancel_)
        diffCancel_->store(true);
    for (auto &w : workers_) {
        if (w.cancel)
            w.cancel->store(true);
        if (w.thread.joinable())
            w.thread.join();
    }
    workers_.clear();
}

void GitWorkspacePane::setRepositoryPath(const QString &directory) {
    repoPathInput_->setText(directory.trimmed());
    refreshStatus();
}

void GitWorkspacePane::restoreSessionState(const QJsonObject &state) {
    const QString path = state.value(QStringLiteral("repoPath")).toString().trimmed();
    if (state.contains(QStringLiteral("sqlOnly"))) {
        const QSignalBlocker blocker(sqlOnlyCheck_);
        sqlOnlyCheck_->setChecked(state.value(QStringLiteral("sqlOnly")).toBool(true));
    }
    if (!path.isEmpty())
        setRepositoryPath(path);
}

QJsonObject GitWorkspacePane::sessionState() const {
    QJsonObject obj;
    const QString path = repoPathInput_->text().trimmed();
    if (!path.isEmpty())
        obj.insert(QStringLiteral("repoPath"), path);
    obj.insert(QStringLiteral("sqlOnly"), sqlOnlyCheck_->isChecked());
    return obj;
}

void GitWorkspacePane::chooseDirectory() {
    const QString selected = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择 Git 仓库目录"),
        quesail::ui::defaultOpenDirectory(this, repoPathInput_->text().trimmed()));
    if (selected.isEmpty())
        return;
    repoPathInput_->setText(selected);
    refreshStatus();
}

void GitWorkspacePane::refreshStatus() {
    const QString dirPath = repoPathInput_->text().trimmed();
    if (dirPath.isEmpty()) {
        statusLabel_->setText(QStringLiteral("请先输入或选择 Git 仓库目录"));
        return;
    }

    if (refreshCancel_)
        refreshCancel_->store(true);
    if (diffCancel_)
        diffCancel_->store(true);
    reapFinishedWorkers();

    const auto cancel = quesail::cancellation();
    refreshCancel_ = cancel;
    const quint64 generation = ++refreshGeneration_;
    refreshing_ = true;
    statusLabel_->setText(QStringLiteral("正在扫描 Git 仓库状态..."));
    updateActionStates();

    QPointer<GitWorkspacePane> guard(this);
    QObject *dispatchTarget = QCoreApplication::instance();
    auto finished = std::make_shared<std::atomic_bool>(false);

    std::thread worker([guard, dispatchTarget, generation, dirPath, cancel, finished]() {
        quesail::GitWorkspaceSummary summary;
        QVector<quesail::GitCommitEntry> commits;
        try {
            summary = quesail::inspectGitWorkspace(dirPath, cancel);
            if (summary.isGitRepo && !(cancel && cancel->load()))
                commits = quesail::listGitHistory(summary.repoRoot, {}, kMaxCommitHistory, cancel);
        } catch (const std::exception &ex) {
            summary.isGitRepo = false;
            summary.error = QString::fromUtf8(ex.what());
        } catch (...) {
            summary.isGitRepo = false;
            summary.error = QStringLiteral("扫描 Git 仓库时发生未知错误");
        }
        finished->store(true);
        if (dispatchTarget) {
            QMetaObject::invokeMethod(
                dispatchTarget,
                [guard, generation, summary = std::move(summary), commits = std::move(commits)]() mutable {
                    if (!guard)
                        return;
                    guard->onRefreshFinished(generation, summary, commits);
                },
                Qt::QueuedConnection);
        }
    });

    workers_.push_back(WorkerHandle{cancel, finished, std::move(worker)});
}

void GitWorkspacePane::onRefreshFinished(quint64 generation, const quesail::GitWorkspaceSummary &summary,
                                         const QVector<quesail::GitCommitEntry> &commits) {
    if (generation != refreshGeneration_)
        return;
    refreshing_ = false;
    reapFinishedWorkers();

    summary_ = summary;
    commits_ = commits;

    if (summary_.isGitRepo && !summary_.repoRoot.isEmpty())
        repoPathInput_->setText(summary_.repoRoot);

    updateBranchBadge();
    commitModel_->setCommits(commits_);
    applyFilter();

    if (!summary_.isGitRepo) {
        statusLabel_->setText(summary_.error.isEmpty() ? QStringLiteral("当前目录不是 Git 仓库") : summary_.error);
    } else if (!summary_.error.isEmpty()) {
        statusLabel_->setText(summary_.error);
    } else {
        int sqlCount = 0;
        for (const auto &f : summary_.files) {
            if (matchesSqlOrScript(f))
                ++sqlCount;
        }
        statusLabel_->setText(quesail::trText(QStringLiteral("仓库 %1 · 共 %2 个变更文件（其中 SQL 与脚本 %3 个），最近提交 %4 条"))
                                  .arg(summary_.repoRoot)
                                  .arg(summary_.files.size())
                                  .arg(sqlCount)
                                  .arg(commits_.size()));
    }
    updateActionStates();
}

void GitWorkspacePane::applyFilter() {
    fileModel_->setFiles(summary_.files, sqlOnlyCheck_->isChecked());
    diffPreview_->clear();
    diffHeaderLabel_->setText(QStringLiteral("差异预览"));
    if (fileModel_->rowCount() > 0) {
        fileTable_->selectRow(0);
    } else {
        const QSignalBlocker blocker(stagedDiffCheck_);
        stagedDiffCheck_->setEnabled(false);
        stagedDiffCheck_->setChecked(false);
        updateActionStates();
    }
}

void GitWorkspacePane::loadSelectedFileDiff() {
    const QModelIndex current = fileTable_->currentIndex();
    const auto *file = fileModel_->fileAt(current.row());
    if (!file || !summary_.isGitRepo || summary_.repoRoot.isEmpty()) {
        diffPreview_->clear();
        diffHeaderLabel_->setText(QStringLiteral("差异预览"));
        return;
    }

    if (diffCancel_)
        diffCancel_->store(true);
    reapFinishedWorkers();

    const bool staged = stagedDiffCheck_->isChecked() || (file->staged && !file->unstaged);
    const QString repoRoot = summary_.repoRoot;
    const QString relPath = file->path;
    const auto cancel = quesail::cancellation();
    diffCancel_ = cancel;
    const quint64 generation = ++diffGeneration_;
    loadingDiff_ = true;
    diffHeaderLabel_->setText(quesail::trText(QStringLiteral("差异预览 · %1%2"))
                                  .arg(relPath, staged ? QStringLiteral("（已暂存）") : QString()));
    diffPreview_->setPlainText(QStringLiteral("正在读取差异..."));

    QPointer<GitWorkspacePane> guard(this);
    QObject *dispatchTarget = QCoreApplication::instance();
    auto finished = std::make_shared<std::atomic_bool>(false);

    std::thread worker([guard, dispatchTarget, generation, repoRoot, relPath, staged, cancel, finished]() {
        QString diffText;
        try {
            diffText = quesail::readGitFileDiff(repoRoot, relPath, staged, kMaxDiffPreviewBytes, cancel);
        } catch (const std::exception &ex) {
            diffText = quesail::trText(QStringLiteral("读取差异失败：%1")).arg(QString::fromUtf8(ex.what()));
        } catch (...) {
            diffText = QStringLiteral("读取差异时发生未知错误");
        }
        finished->store(true);
        if (dispatchTarget) {
            QMetaObject::invokeMethod(
                dispatchTarget,
                [guard, generation, relPath, staged, diffText = std::move(diffText)]() mutable {
                    if (!guard)
                        return;
                    guard->onDiffFinished(generation, relPath, staged, diffText);
                },
                Qt::QueuedConnection);
        }
    });

    workers_.push_back(WorkerHandle{cancel, finished, std::move(worker)});
}

void GitWorkspacePane::onDiffFinished(quint64 generation, const QString &path, bool staged, const QString &diffText) {
    if (generation != diffGeneration_)
        return;
    loadingDiff_ = false;
    reapFinishedWorkers();

    diffHeaderLabel_->setText(quesail::trText(QStringLiteral("差异预览 · %1%2"))
                                  .arg(path, staged ? QStringLiteral("（已暂存）") : QString()));
    if (diffText.trimmed().isEmpty()) {
        diffPreview_->setPlainText(QStringLiteral("该文件当前没有文本差异输出"));
    } else {
        diffPreview_->setPlainText(diffText);
    }
}

void GitWorkspacePane::openSelectedFileInEditor() {
    const QModelIndex current = fileTable_->currentIndex();
    const auto *file = fileModel_->fileAt(current.row());
    if (!file || !summary_.isGitRepo || summary_.repoRoot.isEmpty())
        return;

    const QString fullPath = QDir(summary_.repoRoot).filePath(file->path);
    const QFileInfo info(fullPath);
    if (!info.exists() || !info.isFile()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法打开文件"),
                                            quesail::trText(QStringLiteral("工作区中不存在该文件（可能已被删除）：\n%1")).arg(fullPath));
        return;
    }

    if (openSqlFileRequested)
        openSqlFileRequested(info.absoluteFilePath());
}

void GitWorkspacePane::updateBranchBadge() {
    if (!summary_.isGitRepo) {
        applyBadgeStyle(branchBadge_, QStringLiteral("非 Git 仓库"), QStringLiteral("danger"));
        return;
    }
    const QString branchName = summary_.branch.isEmpty() ? QStringLiteral("HEAD") : summary_.branch;
    QString text = quesail::trText(QStringLiteral("分支: %1")).arg(branchName);
    if (summary_.ahead > 0 || summary_.behind > 0)
        text += QStringLiteral("  ↑%1 ↓%2").arg(summary_.ahead).arg(summary_.behind);
    const QString kind = summary_.files.isEmpty() ? QStringLiteral("success") : QStringLiteral("staging");
    applyBadgeStyle(branchBadge_, text, kind);
}

void GitWorkspacePane::updateActionStates() {
    refreshButton_->setEnabled(!refreshing_);
    const auto *file = fileModel_->fileAt(fileTable_->currentIndex().row());
    bool canOpen = false;
    if (file && summary_.isGitRepo && !summary_.repoRoot.isEmpty()) {
        const QFileInfo info(QDir(summary_.repoRoot).filePath(file->path));
        canOpen = info.exists() && info.isFile();
    }
    openEditorButton_->setEnabled(canOpen);
}

void GitWorkspacePane::reapFinishedWorkers() {
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (it->finished && it->finished->load()) {
            if (it->thread.joinable())
                it->thread.join();
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }
}
