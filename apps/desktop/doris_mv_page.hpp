// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "doris_page_host.hpp"
#include "quesail/doris_mv_ops.hpp"

#include <QVector>
#include <QWidget>

class QFrame;
class QTableWidget;

namespace quesail::ui {

class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class DorisMvPage final : public QWidget {
public:
    explicit DorisMvPage(DorisPageHost host, QWidget *parent = nullptr);

    void setBusy(bool busy);
    void refreshThemeStyles();
    void setMvTarget(const QString &dbName, const QString &mvName);
    void previewCreateMvSql();
    void previewRefreshMvSql(bool complete);

private:
    QFrame *buildInventoryCard(QWidget *parent);
    QFrame *buildTasksCard(QWidget *parent);
    QFrame *buildCreateWizardCard(QWidget *parent);

    DorisAsyncMvCreateSpec buildCreateSpec() const;
    void refreshAsyncMvs();
    void refreshMvTasks();
    void runRefreshMv(bool complete);
    void runPauseMv();
    void runResumeMv();
    void runDropMv();
    void runCancelMvTask();
    void runCreateMv();
    void previewTargetMvSql();
    void syncScheduleControls();
    void updateActionStates();
    void reportError(const QString &message);

    DorisPageHost host_;
    bool busy_ = false;
    QVector<QFrame *> cards_;
    QVector<PushButton *> actionButtons_;
    QVector<DorisAsyncMvInfo> mvRows_;
    QVector<DorisMvTaskInfo> taskRows_;

    // Card 1: Async MV Inventory
    TextInput *invDbInput_ = nullptr;
    PushButton *refreshListBtn_ = nullptr;
    QTableWidget *mvTable_ = nullptr;
    TextInput *targetDbInput_ = nullptr;
    TextInput *targetNameInput_ = nullptr;
    PushButton *refreshAutoBtn_ = nullptr;
    PushButton *refreshCompleteBtn_ = nullptr;
    PushButton *pauseBtn_ = nullptr;
    PushButton *resumeBtn_ = nullptr;
    PushButton *dropBtn_ = nullptr;
    PushButton *previewBtn_ = nullptr;

    // Card 2: MV Task History
    TextInput *taskJobInput_ = nullptr;
    NumberInput *taskLimitSpin_ = nullptr;
    PushButton *refreshTasksBtn_ = nullptr;
    QTableWidget *taskTable_ = nullptr;
    TextInput *cancelTaskInput_ = nullptr;
    PushButton *cancelTaskBtn_ = nullptr;

    // Card 3: Async MV Create DDL Wizard
    TextInput *createDbInput_ = nullptr;
    TextInput *createNameInput_ = nullptr;
    Select *buildModeSelect_ = nullptr;
    Select *refreshMethodSelect_ = nullptr;
    Select *refreshTriggerSelect_ = nullptr;
    NumberInput *scheduleIntervalSpin_ = nullptr;
    Select *scheduleUnitSelect_ = nullptr;
    TextInput *partitionByInput_ = nullptr;
    TextInput *distributedByInput_ = nullptr;
    NumberInput *bucketsSpin_ = nullptr;
    NumberInput *replicationSpin_ = nullptr;
    TextInput *commentInput_ = nullptr;
    MultiLineInput *querySqlInput_ = nullptr;
    PushButton *previewDdlBtn_ = nullptr;
    PushButton *executeCreateBtn_ = nullptr;
};

} // namespace quesail::ui
