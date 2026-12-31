// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/git_workspace.hpp"
#include "script_repo_query_tree.hpp"

#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>
#include <atomic>
#include <memory>

class QLabel;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {
class Button;
class Select;
class TextInput;
}

class ScriptRepoSidebar final : public QWidget {
    Q_OBJECT

public:
    explicit ScriptRepoSidebar(const QString &dataDirectory, QWidget *parent = nullptr);
    ~ScriptRepoSidebar() override;

    void reloadMountedRepos();
    void mountAndActivateRepo(const QString &repoPath, const QString &label = {});
    void refreshCurrentRepo();
    void refreshIfStale(int minAgeMs = 3000);
    void setQueryLibraryTreeResolver(quesail::desktop::QueryLibraryTreeResolver resolver);
    void setQueryLibraryInputProvider(quesail::desktop::QueryLibraryInputProvider provider);
    QString activeRepoPath() const { return activeRepoRoot_; }

signals:
    void openScriptRequested(const QString &repoRoot, const QString &absolutePath, const QString &relativePath);
    void insertScriptReferenceRequested(const QString &repoRoot, const QString &absolutePath, const QString &relativePath);
    void openDiffRequested(const QString &repoRoot, const QString &relativePath, bool staged);
    void openHistoryRequested(const QString &repoRoot, const QString &relativePath);
    void openGitWorkspaceRequested(const QString &repoRoot);
    void initQueryLibraryRequested();

private:
    struct CachedRepoSnapshot {
        quesail::GitWorkspaceSummary summary;
        QVector<quesail::GitBranchInfo> branches;
        QVector<quesail::GitRepoTreeEntry> entries;
        QHash<QString, QVector<int>> childrenByDir;
        QHash<QString, quesail::desktop::QueryLibraryRepoEntryMeta> queryLibraryMeta;
        bool hasQueryLibraryMeta = false;
        QStringList watchFiles;
        qint64 fetchedAtMs = 0;
        qint64 gitFetchedAtMs = 0;
        bool gitEnriched = false;
        bool dirty = false;
        bool dirExists = false;
        bool hasDotGit = false;
        bool sqlOnly = true;
    };

    static QString cacheKey(const QString &repoPath, bool sqlOnly);
    bool isCanonicalQueryLibPath(const QString &repoPath) const;
    bool snapshotMatchesCurrent(const CachedRepoSnapshot &snap) const;
    void markRepoCacheDirty(const QString &repoPath);
    void applySnapshot(const CachedRepoSnapshot &snap, bool preserveExpanded);
    void startRepoScan(bool silent);
    void startGitEnrichment(quint64 gen, const QString &repo, bool sqlOnly);
    void applyGitEnrichment(const QString &repo, bool sqlOnly,
                            const quesail::GitWorkspaceSummary &summary,
                            const QVector<quesail::GitBranchInfo> &branches,
                            const QStringList &watchFiles,
                            const QHash<QString, quesail::GitFileStatus> &statusByPath,
                            const QSet<QString> &dirtyDirs);
    void scheduleShallowLineCounts();
    void scheduleLazyLineCounts(QTreeWidgetItem *parentItem);
    void persistActiveRepoAsync(const QString &repoPath);
    void rebuildRepoCombo();
    void rebuildTree(bool preserveExpanded = false);
    void updateModeChrome();
    void updateWatcher();
    void scheduleWatcherUpdate();
    void applyWatcherPaths();
    void schedulePrewarmOtherRepos();
    void prewarmNextRepo(QStringList remainingPaths, bool sqlOnly);
    void switchBranch(int comboIndex);
    void showRepoActionsMenu();
    void showTreeContextMenu(const QPoint &pos);
    void addExistingRepo();
    void initNewRepo();
    void initGitForCurrentDir();
    void cloneRemoteRepo();
    void removeCurrentRepo();
    void createNewSqlFile(const QString &parentDir);
    void createNewSubFolder(const QString &parentDir);
    void renameTreeEntry(const QString &absPath);
    void deleteTreeEntry(const QString &absPath, const QString &relPath);
    void runGitAndRefresh(const QString &busyText, std::function<quesail::GitOperationResult()> op);

    QString dataDirectory_;
    QString canonicalQueryRoot_;
    QString activeRepoRoot_;
    quesail::desktop::QueryLibraryTreeResolver queryLibraryResolver_;
    quesail::desktop::QueryLibraryInputProvider queryLibraryInputProvider_;

    quesail::ui::Select *repoSelect_ = nullptr;
    QToolButton *repoMenuBtn_ = nullptr;
    quesail::ui::Select *branchSelect_ = nullptr;
    QLabel *modeLabel_ = nullptr;
    QLabel *aheadBehindBadge_ = nullptr;
    QToolButton *pullBtn_ = nullptr;
    QToolButton *pushBtn_ = nullptr;
    QToolButton *refreshBtn_ = nullptr;
    QToolButton *openPanelBtn_ = nullptr;
    quesail::ui::TextInput *searchInput_ = nullptr;
    quesail::ui::Select *filterMode_ = nullptr;
    QTreeWidget *tree_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    quesail::GitWorkspaceSummary summary_;
    QVector<quesail::GitBranchInfo> branches_;
    QVector<quesail::GitRepoTreeEntry> entries_;
    QHash<QString, QVector<int>> childrenByDir_;
    QHash<QString, quesail::desktop::QueryLibraryRepoEntryMeta> queryLibraryMeta_;
    bool hasQueryLibraryMeta_ = false;
    QStringList watchFiles_;
    QHash<QString, CachedRepoSnapshot> repoCache_;
    QStringList repoCacheOrder_;
    mutable QHash<QString, bool> queryLibPathCache_;

    QFileSystemWatcher watcher_;
    QTimer watchDebounce_;
    QTimer watcherUpdateTimer_;
    QTimer prewarmTimer_;
    QTimer persistTimer_;
    QTimer staleRefreshTimer_;
    QTimer gitEnrichTimer_;
    QTimer lazyLineTimer_;
    QTimer searchDebounce_;
    QString pendingPersistRepo_;
    QElapsedTimer lastScanCompleted_;
    QThreadPool treeScanPool_;
    QThreadPool bgPool_;
    quesail::Cancellation cancel_;
    quesail::Cancellation gitCancel_;
    quesail::Cancellation prewarmCancel_;
    quesail::Cancellation lineCountCancel_;
    std::shared_ptr<std::atomic<quint64>> persistSeq_;
    quint64 generation_ = 0;
    bool scanning_ = false;
    bool prewarming_ = false;
    bool gitEnriched_ = false;
    bool lastScanSqlOnly_ = true;
    bool dirExists_ = false;
    bool hasDotGitMarker_ = false;
};
