#pragma once

#include "quesail/team_sync.hpp"

#include <QDialog>
#include <QVector>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableView;

namespace quesail::ui {
class Button;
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
    ~TeamSyncDialog() override;

    quesail::TeamWorkspaceBundle mergedBundle() const;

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
    void recomputeDiffAndMerge();
    void applyMergeAndAccept();

    quesail::TeamWorkspaceBundle buildLocalExportBundle(bool selectedOnly) const;
    quesail::TeamWorkspaceBundle buildFullLocalBundle() const;
    quesail::TeamMergeStrategy currentStrategy() const;

    QVector<quesail::TeamConnectionSpec> localConnections_;
    QVector<quesail::TeamSnippetSpec> localSnippets_;

    bool hasRemoteBundle_ = false;
    quesail::TeamWorkspaceBundle remoteBundle_;
    quesail::TeamWorkspaceBundle mergedBundle_;
    QVector<quesail::TeamDiffItem> diffs_;

    QTabWidget *tabs_ = nullptr;

    // Export tab
    quesail::ui::TextInput *workspaceNameInput_ = nullptr;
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

    // Import & merge tab
    quesail::ui::Button *openRemoteBtn_ = nullptr;
    QLabel *remoteFileLabel_ = nullptr;
    quesail::ui::Select *strategySelect_ = nullptr;
    QLabel *diffSummaryBadge_ = nullptr;
    QTableView *diffTable_ = nullptr;
    DiffTableModel *diffModel_ = nullptr;
    QLabel *mergedSummaryLabel_ = nullptr;
    QTableView *mergedConnTable_ = nullptr;
    MergedConnectionModel *mergedConnModel_ = nullptr;
    quesail::ui::PushButton *applyMergeBtn_ = nullptr;
};
