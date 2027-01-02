#pragma once

#include "quesail/team_sync.hpp"

#include <QDialog>
#include <QVector>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableView;
class QWidget;

namespace quesail::ui {
class Button;
class CheckBox;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

class TeamSyncDialog final : public QDialog {
    Q_OBJECT

public:
    TeamSyncDialog(const QVector<quesail::ConnectionProfile> &localConnections,
                   const QVector<quesail::TeamSnippetSpec> &localSnippets,
                   QWidget *parent = nullptr);
    TeamSyncDialog(const QVector<quesail::ConnectionProfile> &localConnections,
                   const QVector<quesail::TeamSnippetSpec> &localSnippets,
                   const QVector<quesail::ConnectionProject> &projects,
                   const QString &activeProjectId,
                   QWidget *parent = nullptr);
    ~TeamSyncDialog() override;

    quesail::TeamWorkspaceBundle mergedBundle() const;
    QString importTargetMode() const;
    QString importTargetProjectId() const;

private:
    class ExportConnectionModel;
    class ExportSnippetModel;
    class DiffTableModel;
    class MergedConnectionModel;

    void refreshExportPreview();
    void selectAllExportConnections(bool checked);
    void selectAllExportSnippets(bool checked);
    void copyExportJson();
    void saveExportJsonFile();

    void openRemoteBundleFile();
    void pushRemoteBundle();
    void pullRemoteBundle();
    void cancelRemoteOperation();
    void updateBackendUi();
    void setRemoteBusy(bool busy, const QString &statusText = {});
    void scrubRemoteSecrets() noexcept;

    quesail::TeamSyncBackend currentBackend() const;
    quesail::TeamSyncRemoteConfig buildRemoteConfig() const;
    quesail::TeamSyncCredentials buildRemoteCredentials() const;

    void recomputeDiffAndMerge();
    void applyMergeAndAccept();
    void applyExportProjectFilter();

    quesail::TeamWorkspaceBundle buildLocalExportBundle(bool selectedOnly) const;
    quesail::TeamWorkspaceBundle buildFullLocalBundle() const;
    quesail::TeamMergeStrategy currentStrategy() const;

    QVector<quesail::TeamConnectionSpec> localConnections_;
    QVector<quesail::TeamConnectionSpec> allLocalConnections_;
    QVector<quesail::ConnectionProfile> localProfiles_;
    QVector<quesail::ConnectionProject> projects_;
    QString activeProjectId_;
    QVector<quesail::TeamSnippetSpec> localSnippets_;

    bool hasRemoteBundle_ = false;
    bool remoteInFlight_ = false;
    quesail::Cancellation remoteCancel_;
    quesail::TeamWorkspaceBundle remoteBundle_;
    quesail::TeamWorkspaceBundle mergedBundle_;
    QVector<quesail::TeamDiffItem> diffs_;

    QTabWidget *tabs_ = nullptr;

    // Remote backend configuration (session-only credentials)
    quesail::ui::Select *backendSelect_ = nullptr;
    QLabel *remoteStatusLabel_ = nullptr;
    quesail::ui::Button *cancelRemoteBtn_ = nullptr;
    QWidget *remoteFieldsWidget_ = nullptr;
    quesail::ui::TextInput *endpointInput_ = nullptr;
    QLabel *bucketLabel_ = nullptr;
    quesail::ui::TextInput *bucketInput_ = nullptr;
    QLabel *objectKeyLabel_ = nullptr;
    quesail::ui::TextInput *objectKeyInput_ = nullptr;
    QLabel *regionLabel_ = nullptr;
    quesail::ui::TextInput *regionInput_ = nullptr;
    QLabel *usernameLabel_ = nullptr;
    quesail::ui::TextInput *usernameInput_ = nullptr;
    QLabel *secretPrimaryLabel_ = nullptr;
    quesail::ui::TextInput *secretPrimaryInput_ = nullptr;
    QLabel *secretSecondaryLabel_ = nullptr;
    quesail::ui::TextInput *secretSecondaryInput_ = nullptr;
    QLabel *sessionTokenLabel_ = nullptr;
    quesail::ui::TextInput *sessionTokenInput_ = nullptr;
    quesail::ui::CheckBox *verifyTlsCheck_ = nullptr;

    // Export tab
    quesail::ui::TextInput *workspaceNameInput_ = nullptr;
    quesail::ui::Select *exportProjectFilter_ = nullptr;
    quesail::ui::TextInput *maskedPatternsInput_ = nullptr;
    QTableView *exportConnTable_ = nullptr;
    ExportConnectionModel *exportConnModel_ = nullptr;
    QTableView *exportSnippetTable_ = nullptr;
    ExportSnippetModel *exportSnippetModel_ = nullptr;
    quesail::ui::Button *selectAllConnsBtn_ = nullptr;
    quesail::ui::Button *deselectAllConnsBtn_ = nullptr;
    quesail::ui::Button *selectAllSnipsBtn_ = nullptr;
    quesail::ui::Button *deselectAllSnipsBtn_ = nullptr;
    QPlainTextEdit *exportJsonPreview_ = nullptr;
    quesail::ui::Button *copyJsonBtn_ = nullptr;
    quesail::ui::PushButton *saveJsonBtn_ = nullptr;
    quesail::ui::PushButton *pushRemoteBtn_ = nullptr;

    // Import & merge tab
    quesail::ui::Button *openRemoteBtn_ = nullptr;
    quesail::ui::PushButton *pullRemoteBtn_ = nullptr;
    QLabel *remoteFileLabel_ = nullptr;
    quesail::ui::Select *strategySelect_ = nullptr;
    quesail::ui::Select *importTargetProjectSelect_ = nullptr;
    QLabel *diffSummaryBadge_ = nullptr;
    QTableView *diffTable_ = nullptr;
    DiffTableModel *diffModel_ = nullptr;
    QLabel *mergedSummaryLabel_ = nullptr;
    QTableView *mergedConnTable_ = nullptr;
    MergedConnectionModel *mergedConnModel_ = nullptr;
    quesail::ui::PushButton *applyMergeBtn_ = nullptr;
};
