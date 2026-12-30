// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include "quesail/workflow_scheduler.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class Select;
class TextInput;

class WorkflowSchedulerPane final : public QWidget {
    Q_OBJECT
public:
    explicit WorkflowSchedulerPane(const quesail::ConnectionProfile &profile,
                                   QWidget *parent = nullptr);
    ~WorkflowSchedulerPane() override;

    void refreshAll();

    QLabel *engineBadge() const { return engineBadge_; }
    Select *scopeSelect() const { return scopeSelect_; }
    TextInput *searchInput() const { return searchInput_; }
    QTableWidget *workflowsTable() const { return workflowsTable_; }
    QTableWidget *runsTable() const { return runsTable_; }
    QTableWidget *tasksTable() const { return tasksTable_; }
    QPlainTextEdit *logsEdit() const { return logsEdit_; }
    QTabWidget *detailTabs() const { return detailTabs_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    QString currentScope() const;
    QString selectedWorkflowId() const;
    const quesail::WorkflowDefinition *selectedWorkflowDef() const;
    QString selectedRunId() const;
    const quesail::WorkflowTaskInstance *selectedTaskInstance() const;

    void loadDefinitions();
    void loadRunsForSelectedWorkflow();
    void loadTasksForSelectedRun();
    void loadLogForSelectedTask();
    void onTriggerClicked();
    void onTogglePauseClicked();

    void applyWorkflowFilter();
    void populateRunsTable();
    void populateTasksTable();
    void updateActionButtons();
    void applyThemeVisuals();
    void recolorTableStates();
    void setStatus(const QString &message, const QString &tone = {});

    quesail::ConnectionProfile profile_;
    QVector<quesail::WorkflowDefinition> definitions_;
    QVector<quesail::WorkflowDefinition> visibleDefinitions_;
    QVector<quesail::WorkflowRun> runs_;
    QVector<quesail::WorkflowTaskInstance> tasks_;

    quint64 scopesGen_ = 0;
    quint64 defsGen_ = 0;
    quint64 runsGen_ = 0;
    quint64 tasksGen_ = 0;
    quint64 logGen_ = 0;

    QLabel *engineBadge_ = nullptr;
    Select *scopeSelect_ = nullptr;
    TextInput *searchInput_ = nullptr;
    PushButton *refreshBtn_ = nullptr;
    PushButton *triggerBtn_ = nullptr;
    PushButton *pauseBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QTableWidget *workflowsTable_ = nullptr;
    QTableWidget *runsTable_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    QTableWidget *tasksTable_ = nullptr;
    QPlainTextEdit *logsEdit_ = nullptr;
};

} // namespace quesail::ui
