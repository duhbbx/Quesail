#pragma once

#include "quesail/git_workspace.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTableView;

namespace quesail::ui {
class Button;
class TextInput;
} // namespace quesail::ui

class GitWorkspacePane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit GitWorkspacePane(QWidget *parent = nullptr);
    ~GitWorkspacePane() override;

    std::function<void(const QString &filePath)> openSqlFileRequested;

    void setRepositoryPath(const QString &directory);
    void refreshStatus();
    void restoreSessionState(const QJsonObject &state);
    QJsonObject sessionState() const override;

private:
    class FileStatusModel;
    class CommitHistoryModel;

    struct WorkerHandle {
        quesail::Cancellation cancel;
        std::shared_ptr<std::atomic_bool> finished;
        std::thread thread;
    };

    void chooseDirectory();
    void applyFilter();
    void loadSelectedFileDiff();
    void openSelectedFileInEditor();
    void updateBranchBadge();
    void updateActionStates();
    void reapFinishedWorkers();

    void onRefreshFinished(quint64 generation, const quesail::GitWorkspaceSummary &summary,
                           const QVector<quesail::GitCommitEntry> &commits);
    void onDiffFinished(quint64 generation, const QString &path, bool staged, const QString &diffText);

    quesail::ui::TextInput *repoPathInput_ = nullptr;
    quesail::ui::Button *browseButton_ = nullptr;
    quesail::ui::Button *refreshButton_ = nullptr;
    QLabel *branchBadge_ = nullptr;
    QCheckBox *sqlOnlyCheck_ = nullptr;
    QCheckBox *stagedDiffCheck_ = nullptr;
    quesail::ui::Button *openEditorButton_ = nullptr;

    QTableView *fileTable_ = nullptr;
    FileStatusModel *fileModel_ = nullptr;
    QPlainTextEdit *diffPreview_ = nullptr;
    QLabel *diffHeaderLabel_ = nullptr;
    QTableView *commitTable_ = nullptr;
    CommitHistoryModel *commitModel_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QSplitter *verticalSplitter_ = nullptr;
    QSplitter *topSplitter_ = nullptr;

    quesail::GitWorkspaceSummary summary_;
    QVector<quesail::GitCommitEntry> commits_;

    quesail::Cancellation refreshCancel_;
    quesail::Cancellation diffCancel_;
    quint64 refreshGeneration_ = 0;
    quint64 diffGeneration_ = 0;
    bool refreshing_ = false;
    bool loadingDiff_ = false;
    std::vector<WorkerHandle> workers_;
};
