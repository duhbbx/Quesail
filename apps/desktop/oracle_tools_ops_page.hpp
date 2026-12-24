// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/oracle_dba_ops.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <QWidget>
#include <functional>

class QFrame;
class QTableWidget;
class QThread;

namespace quesail::ui {

class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class OracleOpsPage final : public QWidget {
public:
    explicit OracleOpsPage(const ConnectionProfile &profile,
                           std::function<void(const QString &)> logCallback,
                           QWidget *parent = nullptr);
    ~OracleOpsPage() override;

    void refreshThemeStyles();
    void cancelActiveTask();

private:
    void buildUi();
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  QWidget *parent);
    void logMessage(const QString &text);
    void setBusy(bool busy);
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<OracleOpsPage>)> task);

    // Tablespaces & Datafiles
    void onLoadTablespaces();
    void onPreviewAddDatafile();
    void onPreviewResizeDatafile();
    void populateTablespacesTable(const QVector<OracleTablespaceUsageEntry> &rows);

    // Scheduler Jobs
    void onLoadSchedulerJobs();
    void onPreviewSchedulerAction(OracleSchedulerJobAction action);
    void populateSchedulerJobsTable(const QVector<OracleSchedulerJobEntry> &rows);

    // AWR / ASH Wait Events
    void onLoadSystemWaits();
    void onLoadAshWaits();
    void populateWaitEventsTable(const QVector<OracleWaitEventEntry> &rows);

    // RMAN Backup Wizard
    void onPreviewRmanScript();

    ConnectionProfile profile_;
    std::function<void(const QString &)> logCallback_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Tablespaces
    TextInput *tsNameInput_ = nullptr;
    TextInput *datafilePathInput_ = nullptr;
    NumberInput *datafileSizeSpin_ = nullptr;
    CheckBox *datafileAutoExtendCheck_ = nullptr;
    NumberInput *datafileNextSpin_ = nullptr;
    NumberInput *datafileMaxSpin_ = nullptr;
    NumberInput *resizeSizeSpin_ = nullptr;
    QTableWidget *tsTable_ = nullptr;
    PushButton *tsLoadBtn_ = nullptr;
    PushButton *addDatafilePreviewBtn_ = nullptr;
    PushButton *resizeDatafilePreviewBtn_ = nullptr;
    QVector<OracleTablespaceUsageEntry> tablespaces_;

    // Scheduler Jobs
    TextInput *schedOwnerFilterInput_ = nullptr;
    TextInput *schedOwnerInput_ = nullptr;
    TextInput *schedJobNameInput_ = nullptr;
    QTableWidget *schedTable_ = nullptr;
    PushButton *schedLoadBtn_ = nullptr;
    PushButton *schedRunPreviewBtn_ = nullptr;
    PushButton *schedEnablePreviewBtn_ = nullptr;
    PushButton *schedDisablePreviewBtn_ = nullptr;
    QVector<OracleSchedulerJobEntry> schedJobs_;

    // AWR / ASH Wait Events
    NumberInput *ashMinutesSpin_ = nullptr;
    NumberInput *waitLimitSpin_ = nullptr;
    QTableWidget *waitTable_ = nullptr;
    PushButton *sysWaitLoadBtn_ = nullptr;
    PushButton *ashWaitLoadBtn_ = nullptr;
    QVector<OracleWaitEventEntry> waitEvents_;

    // RMAN Backup Wizard
    Select *rmanLevelSelect_ = nullptr;
    NumberInput *rmanChannelsSpin_ = nullptr;
    NumberInput *rmanRetentionSpin_ = nullptr;
    CheckBox *rmanCompressCheck_ = nullptr;
    CheckBox *rmanArchiveLogCheck_ = nullptr;
    CheckBox *rmanDeleteArchCheck_ = nullptr;
    CheckBox *rmanControlFileCheck_ = nullptr;
    CheckBox *rmanValidateOnlyCheck_ = nullptr;
    TextInput *rmanFormatInput_ = nullptr;
    TextInput *rmanTagInput_ = nullptr;
    PushButton *rmanPreviewBtn_ = nullptr;
};

} // namespace quesail::ui
