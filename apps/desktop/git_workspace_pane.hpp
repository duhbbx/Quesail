// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/git_diff_engine.hpp"
#include "quesail/git_workspace.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QVector>
#include <functional>

class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableWidget;
class SqlDiffView;

namespace quesail::ui {
class Button;
class Select;
class TextInput;
}

class GitWorkspacePane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit GitWorkspacePane(QWidget *parent = nullptr);
    ~GitWorkspacePane() override;

    std::function<void(const QString &filePath)> openSqlFileRequested;
    std::function<void(const QString &sqlText, const QString &title)> openRevisionRequested;
    std::function<void(const QString &repoRoot)> repoStateChanged;

    void setDataDirectory(const QString &dataDirectory);
    void setRepositoryPath(const QString &directory);
    void selectFileDiff(const QString &relativePath, bool staged);
    void refreshStatus();
    void restoreSessionState(const QJsonObject &state);
    QJsonObject sessionState() const override;

private:
    void chooseDirectory();
    void initRepo();
    void cloneRepo();
    void refreshRepoCombo();
    void refreshBranchCombo();
    void switchBranch(int index);
    void rebuildFileLists();
    void rebuildHistoryTab();
    void rebuildStashTab();
    void rebuildRulesTab();
    void loadSelectedFileDiff(bool stagedList);
    void loadSelectedCommitFiles();
    void loadSelectedCommitFileDiff();
    void stageSelected();
    void unstageSelected();
    void stageAll();
    void unstageAll();
    void discardSelected();
    void performCommit();
    void saveRulesFile();
    void runAsyncOp(const QString &busyText, std::function<quesail::GitOperationResult()> op);
    void updateActionStates();

    QString dataDirectory_;
    quesail::ui::Select *repoSelect_ = nullptr;
    quesail::ui::Button *chooseDirBtn_ = nullptr;
    quesail::ui::Button *initBtn_ = nullptr;
    quesail::ui::Button *cloneBtn_ = nullptr;
    quesail::ui::Select *branchSelect_ = nullptr;
    QLabel *branchBadge_ = nullptr;
    quesail::ui::Button *fetchBtn_ = nullptr;
    quesail::ui::Button *pullBtn_ = nullptr;
    quesail::ui::Button *pushBtn_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    QCheckBox *sqlOnlyCheck_ = nullptr;

    QListWidget *stagedList_ = nullptr;
    QListWidget *unstagedList_ = nullptr;
    quesail::ui::Button *stageBtn_ = nullptr;
    quesail::ui::Button *unstageBtn_ = nullptr;
    quesail::ui::Button *stageAllBtn_ = nullptr;
    quesail::ui::Button *unstageAllBtn_ = nullptr;
    quesail::ui::Button *discardBtn_ = nullptr;
    quesail::ui::Button *openEditorBtn_ = nullptr;
    quesail::ui::Button *historyBtn_ = nullptr;

    QLabel *safetyBanner_ = nullptr;
    QPlainTextEdit *commitMsgEdit_ = nullptr;
    QCheckBox *amendCheck_ = nullptr;
    QCheckBox *lintCheck_ = nullptr;
    quesail::ui::Button *commitBtn_ = nullptr;

    SqlDiffView *diffView_ = nullptr;

    QTabWidget *bottomTabs_ = nullptr;
    QTableWidget *commitTable_ = nullptr;
    QListWidget *commitFilesList_ = nullptr;
    QTableWidget *stashTable_ = nullptr;
    QTableWidget *rulesTable_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QString currentRepoPath_;
    QString activeDiffRelPath_;
    bool activeDiffStaged_ = false;
    bool activeDiffIsCommit_ = false;
    QString activeDiffCommitHash_;
    quesail::GitWorkspaceSummary summary_;
    QVector<quesail::GitBranchInfo> branches_;
    QVector<quesail::GitCommitEntry> commits_;
    QVector<quesail::GitCommitFile> commitFiles_;
    QVector<quesail::GitStashEntry> stashes_;
    quesail::GitRepoScriptConfig scriptConfig_;

    quesail::Cancellation cancel_;
    quint64 generation_ = 0;
    quint64 diffGeneration_ = 0;
};
