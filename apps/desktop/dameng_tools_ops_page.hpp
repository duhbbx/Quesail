// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/dameng_dba_ops.hpp"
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
class TextInput;

class DamengOpsPage final : public QWidget {
public:
    explicit DamengOpsPage(const ConnectionProfile &profile,
                           std::function<void(const QString &)> logCallback,
                           QWidget *parent = nullptr);
    ~DamengOpsPage() override;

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
                     std::function<void(const Cancellation &, QPointer<DamengOpsPage>)> task);

    // SYSJOB Jobs
    void onLoadJobs();
    void onPreviewRunJob();
    void onPreviewStartJob();
    void populateJobsTable(const QVector<DamengJobEntry> &rows);

    // Tablespaces & Datafiles
    void onLoadTablespaces();
    void onPreviewAddDatafile();
    void onPreviewResizeDatafile();
    void populateTablespacesTable(const QVector<DamengTablespaceUsageEntry> &rows);

    // Archive Log
    void onLoadArchiveLogs();
    void onPreviewSwitchLogfile();
    void onPreviewDeleteArchive();
    void populateArchiveLogsTable(const QVector<DamengArchiveLogEntry> &rows);

    ConnectionProfile profile_;
    std::function<void(const QString &)> logCallback_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // SYSJOB
    NumberInput *jobIdSpin_ = nullptr;
    TextInput *jobNameInput_ = nullptr;
    QTableWidget *jobsTable_ = nullptr;
    PushButton *jobsLoadBtn_ = nullptr;
    PushButton *jobRunPreviewBtn_ = nullptr;
    PushButton *jobStartPreviewBtn_ = nullptr;
    QVector<DamengJobEntry> jobs_;

    // Tablespaces & Datafiles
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
    QVector<DamengTablespaceUsageEntry> tablespaces_;

    // Archive Log
    NumberInput *archLimitSpin_ = nullptr;
    TextInput *archBeforeTimeInput_ = nullptr;
    QTableWidget *archTable_ = nullptr;
    PushButton *archLoadBtn_ = nullptr;
    PushButton *archSwitchPreviewBtn_ = nullptr;
    PushButton *archDeletePreviewBtn_ = nullptr;
    QVector<DamengArchiveLogEntry> archiveLogs_;
};

} // namespace quesail::ui
