// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/dump_config.hpp"

#include <QPointer>
#include <QStandardItemModel>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QButtonGroup;
class QCheckBox;
class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QRadioButton;
class QScrollArea;
class QSpinBox;
class QStackedWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail {
struct DumpExecutionResult;
}

namespace quesail::ui {

class DumpConfigDialog final : public Dialog {
    Q_OBJECT
public:
    DumpConfigDialog(const ConnectionProfile& profile,
                     const QVector<CatalogNode>& availableNamespaces,
                     const QVector<CatalogNode>& preselected,
                     const QString& storePath,
                     BackgroundTasks* tasks,
                     QWidget* parent = nullptr,
                     bool defaultWithData = true);
    ~DumpConfigDialog() override;

    DumpConfig currentConfig() const;
    void setSelectedTargetsForTest(const QVector<DumpTargetItem>& targets);
    void setCredentialPrompter(std::function<bool(ConnectionProfile&)> prompter);
    void restoreFromSnapshot(const DumpTaskSnapshot& snapshot, const QString& restoredTaskId = {});
    bool isNextButtonEnabled() const;
    QString cliPreviewText() const;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildUi();
    QWidget* buildHeaderBar(QWidget* parent);
    QWidget* buildStep1Page(QWidget* parent);
    QWidget* buildStep2Page(QWidget* parent);
    QWidget* buildCard(QWidget* parent, const QString& title, const QString& objectName = {});
    void applyTheme();

    void populateObjectTree();
    void loadAvailableTablesAsync(QTreeWidgetItem* parentItem, const CatalogNode& nsNode);
    void filterTree(const QString& query);
    void setAllVisibleChecked(bool checked);
    void invertVisibleChecked();
    void syncTreeChecksToTargets();
    void rebuildTargetChipsAndTable();
    void applyTableWildcardFilter();
    void applyBatchSettingsToRows();
    void switchDumpLevel(DumpLevel nextLevel);
    void applyPresetToUi(DumpPreset preset);
    void syncPresetButtonStates();
    void loadTemplatesToCombo();
    void saveCurrentAsTemplate();
    void deleteSelectedTemplate();
    void applyConfigToUi(const DumpConfig& cfg);
    void chooseOutputPath();
    void refreshValidation();
    void refreshCompatibilityAndAdvancedVisibility();

    // Step 2 (implemented in dump_progress_page.cpp)
    void enterStep2();
    void returnToStep1();
    void startPreflightScan();
    void renderPreflightResult(const QVector<DumpCrossDependency>& deps);
    void autoIncludeReferencedDependencies();
    void updateCliPreview();
    void startDumpExecution(const QVector<int>& onlyIndices = {});
    void cancelDumpExecution();
    void updateProgressRow(const DumpTargetProgress& prog);
    void finishDumpExecution(const DumpExecutionResult& result);
    void openDumpArtifact(bool directory);

    ConnectionProfile profile_;
    QVector<CatalogNode> availableNamespaces_;
    QVector<CatalogNode> preselected_;
    QString storePath_;
    QPointer<BackgroundTasks> tasks_;
    DumpCapabilities capabilities_;
    DumpConfig config_;
    bool syncingTree_ = false;
    bool syncingTable_ = false;
    bool syncingUi_ = false;
    bool running_ = false;
    bool preflightRunning_ = false;
    bool hasStartedRun_ = false;
    QString externalTaskId_;
    Cancellation activeCancel_;
    QVector<DumpCrossDependency> lastExternalDeps_;
    QVector<int> failedTargetIndices_;
    QStringList allOutputFiles_;
    QVector<DumpTargetProgress> lastTargetResults_;
    std::function<bool(ConnectionProfile&)> ensureCredentials_;
    QVector<DumpPreset> activePresets_;
    std::optional<DumpConfig> prePresetConfig_;

    // Shared header / step controls
    QLabel* stepBadge1_ = nullptr;
    QLabel* stepBadge2_ = nullptr;
    QVector<PushButton*> presetButtons_;
    Select* templateSelect_ = nullptr;
    PushButton* saveTplBtn_ = nullptr;
    PushButton* delTplBtn_ = nullptr;
    QLabel* compatBanner_ = nullptr;
    QStackedWidget* stack_ = nullptr;

    // Step 1: Left tree pane
    TextInput* treeSearch_ = nullptr;
    QTimer* treeSearchTimer_ = nullptr;
    bool pendingTreeSearchUserEdit_ = false;
    PushButton* selectAllVisibleBtn_ = nullptr;
    PushButton* invertVisibleBtn_ = nullptr;
    QLabel* selectedCountBadge_ = nullptr;
    QLabel* treePerfWarn_ = nullptr;
    ObjectTree* objectTree_ = nullptr;

    // Step 1: Right config cards
    QScrollArea* configScroll_ = nullptr;
    QButtonGroup* levelGroup_ = nullptr;
    QRadioButton* levelFull_ = nullptr;
    QRadioButton* levelSchema_ = nullptr;
    QRadioButton* levelTables_ = nullptr;
    QLabel* fullSummaryLabel_ = nullptr;
    QWidget* tableFilterRow_ = nullptr;
    TextInput* tableFilterInput_ = nullptr;
    PushButton* applyTableFilterBtn_ = nullptr;

    QFrame* targetsCard_ = nullptr;
    QWidget* chipsContainer_ = nullptr;
    QHBoxLayout* chipsLayout_ = nullptr;
    ObjectGrid* targetsTable_ = nullptr;
    QStandardItemModel* targetsModel_ = nullptr;
    PushButton* batchApplyBtn_ = nullptr;

    CheckBox* chkStructure_ = nullptr;
    CheckBox* chkData_ = nullptr;
    CheckBox* chkIndexes_ = nullptr;
    CheckBox* chkConstraints_ = nullptr;
    CheckBox* chkTriggers_ = nullptr;
    CheckBox* chkViews_ = nullptr;
    CheckBox* chkRoutines_ = nullptr;
    CheckBox* chkGrants_ = nullptr;
    CheckBox* chkCycleFree_ = nullptr;
    CheckBox* chkAddDrop_ = nullptr;
    CheckBox* chkOmitSchema_ = nullptr;
    TextInput* excludeTablesInput_ = nullptr;
    TextInput* globalWhereInput_ = nullptr;
    QLabel* whereNoteLabel_ = nullptr;

    Select* outputModeSelect_ = nullptr;
    TextInput* outputPathInput_ = nullptr;
    PushButton* browseOutputBtn_ = nullptr;
    CheckBox* chkOverwrite_ = nullptr;

    PushButton* advancedToggle_ = nullptr;
    QWidget* advancedBody_ = nullptr;
    NumberInput* parallelismSpin_ = nullptr;
    QLabel* damengParallelLabel_ = nullptr;
    QWidget* damengParallelRow_ = nullptr;
    NumberInput* tableParallelSpin_ = nullptr;
    NumberInput* tablePoolSpin_ = nullptr;
    CheckBox* chkCompress_ = nullptr;
    Select* compressAlgSelect_ = nullptr;
    NumberInput* compressLevelSpin_ = nullptr;
    NumberInput* splitSizeSpin_ = nullptr;
    QWidget* encryptSection_ = nullptr;
    CheckBox* chkEncrypt_ = nullptr;
    Select* encryptAlgSelect_ = nullptr;
    TextInput* encryptPwdInput_ = nullptr;

    QLabel* validationBanner_ = nullptr;
    PushButton* cancelBtn_ = nullptr;
    PushButton* nextBtn_ = nullptr;

    // Step 2: Preflight, CLI preview & progress
    QFrame* preflightCard_ = nullptr;
    QLabel* preflightTitle_ = nullptr;
    QPlainTextEdit* preflightDetails_ = nullptr;
    PushButton* autoAddDepsBtn_ = nullptr;
    PushButton* ignoreDepsBtn_ = nullptr;
    QPlainTextEdit* cliPreview_ = nullptr;
    PushButton* copyCliBtn_ = nullptr;
    QLabel* progressHeading_ = nullptr;
    QProgressBar* overallProgress_ = nullptr;
    ObjectGrid* progressTable_ = nullptr;
    QStandardItemModel* progressModel_ = nullptr;
    PushButton* backBtn_ = nullptr;
    PushButton* runBtn_ = nullptr;
    PushButton* stopBtn_ = nullptr;
    PushButton* retryFailedBtn_ = nullptr;
    PushButton* openFileBtn_ = nullptr;
    PushButton* openFolderBtn_ = nullptr;
    PushButton* closeBtn_ = nullptr;
};

} // namespace quesail::ui
