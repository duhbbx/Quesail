#pragma once

#include "workspace_pane.hpp"
#include "quesail/automation_pipeline.hpp"

#include <QVector>
#include <functional>
#include <thread>

class QFrame;
class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QSplitter;
class QTableView;

namespace quesail::ui {
class Button;
class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

class AutomationPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit AutomationPane(QWidget *parent = nullptr);
    ~AutomationPane() override;

    std::function<QVector<quesail::ConnectionProfile>()> connectionsProvider;

    QJsonObject sessionState() const override { return {}; }
    void setBusy(bool busy) override;

    void refreshConnections();
    quesail::AutomationPipeline pipeline() const;
    void setPipeline(const quesail::AutomationPipeline &pipeline);

protected:
    void showEvent(QShowEvent *event) override;

private:
    class StepListModel;

    void createNewPipeline();
    void loadPipelineFromFile();
    void savePipelineToFile();
    void addStep();
    void removeSelectedStep();
    void moveSelectedStep(int delta);
    void onStepSelectionChanged();
    void loadStepIntoEditor(int row);
    void saveEditorToStep();
    void updateEditorVisibilityForKind();
    void fetchEndpointDatabasesAsync(bool isTarget);
    void chooseSqlFile();
    void chooseExportFile();
    void startRun();
    void stopRun();
    void copyReport();
    void exportReport();
    void validatePipeline();
    void showCliOrchestrationDialog();
    void joinWorkerIfNeeded();
    void updateActionStates();

    int selectedStepRow() const;
    QVector<quesail::ConnectionProfile> fetchConnections() const;
    void populateConnectionCombo(quesail::ui::Select *combo, const QString &preferredId);

    quesail::AutomationPipeline pipeline_;
    quesail::AutomationRunReport lastReport_;

    QFrame *headerCard_ = nullptr;
    quesail::ui::TextInput *pipelineNameInput_ = nullptr;
    quesail::ui::CheckBox *stopOnErrorCheck_ = nullptr;
    quesail::ui::Button *newButton_ = nullptr;
    quesail::ui::Button *loadButton_ = nullptr;
    quesail::ui::Button *saveButton_ = nullptr;
    quesail::ui::Button *validateButton_ = nullptr;
    quesail::ui::Button *cliButton_ = nullptr;
    quesail::ui::PushButton *runButton_ = nullptr;
    quesail::ui::Button *stopButton_ = nullptr;

    QSplitter *mainSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;

    quesail::ui::Button *addStepButton_ = nullptr;
    quesail::ui::Button *removeStepButton_ = nullptr;
    quesail::ui::Button *moveUpButton_ = nullptr;
    quesail::ui::Button *moveDownButton_ = nullptr;
    QTableView *stepTable_ = nullptr;
    StepListModel *stepModel_ = nullptr;

    QFrame *editorCard_ = nullptr;
    quesail::ui::CheckBox *stepEnabledCheck_ = nullptr;
    quesail::ui::TextInput *stepNameInput_ = nullptr;
    quesail::ui::Select *stepKindSelect_ = nullptr;
    quesail::ui::Select *sourceConnSelect_ = nullptr;
    quesail::ui::Select *targetConnSelect_ = nullptr;
    quesail::ui::Select *sourceDbInput_ = nullptr;
    quesail::ui::Select *targetDbInput_ = nullptr;
    quesail::ui::TextInput *sourceSchemaInput_ = nullptr;
    quesail::ui::TextInput *targetSchemaInput_ = nullptr;
    quesail::ui::TextInput *tableNameInput_ = nullptr;
    quesail::ui::MultiLineInput *sqlInput_ = nullptr;
    quesail::ui::Button *browseSqlButton_ = nullptr;
    quesail::ui::TextInput *exportPathInput_ = nullptr;
    quesail::ui::Button *browseExportButton_ = nullptr;
    quesail::ui::Select *exportFormatSelect_ = nullptr;
    quesail::ui::Select *runConditionSelect_ = nullptr;
    quesail::ui::Select *dependsOnSelect_ = nullptr;
    quesail::ui::TextInput *webhookUrlInput_ = nullptr;
    quesail::ui::CheckBox *failOnDriftCheck_ = nullptr;
    quesail::ui::NumberInput *maxRetriesInput_ = nullptr;

    QLabel *targetConnLabel_ = nullptr;
    QLabel *sourceDbLabel_ = nullptr;
    QLabel *targetDbLabel_ = nullptr;
    QLabel *sourceSchemaLabel_ = nullptr;
    QLabel *targetSchemaLabel_ = nullptr;
    QLabel *tableNameLabel_ = nullptr;
    QLabel *sqlLabel_ = nullptr;
    QLabel *exportPathLabel_ = nullptr;
    QLabel *exportFormatLabel_ = nullptr;
    QLabel *webhookUrlLabel_ = nullptr;

    QFrame *reportCard_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    quesail::ui::Button *copyReportButton_ = nullptr;
    quesail::ui::Button *exportReportButton_ = nullptr;
    QPlainTextEdit *reportPreview_ = nullptr;

    bool loadingEditor_ = false;
    bool running_ = false;
    bool externalBusy_ = false;
    bool connectionsPopulatedOnce_ = false;
    int activeRow_ = -1;
    int stepCounter_ = 0;
    quint64 sourceDbFetchGen_ = 0;
    quint64 targetDbFetchGen_ = 0;

    quesail::Cancellation activeCancel_;
    std::thread workerThread_;
};
