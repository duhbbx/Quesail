// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/sqlserver_dba_ops.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <QWidget>
#include <functional>

class QFrame;
class QTableWidget;
class QThread;

namespace quesail::ui {

class NumberInput;
class PushButton;
class TextInput;

class SqlServerOpsPage final : public QWidget {
public:
    explicit SqlServerOpsPage(const ConnectionProfile &profile,
                              std::function<void(const QString &)> logCallback,
                              QWidget *parent = nullptr);
    ~SqlServerOpsPage() override;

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
                     std::function<void(const Cancellation &, QPointer<SqlServerOpsPage>)> task);

    // Agent Jobs
    void onLoadJobs();
    void onPreviewStartJob();
    void onPreviewStopJob();
    void populateJobsTable(const QVector<SqlServerAgentJobEntry> &rows);

    // Always On AG
    void onLoadAgStatus();
    void populateAgTable(const QVector<SqlServerAgReplicaStatus> &rows);

    // Live Blocking Chain
    void onLoadBlockingChain();
    void onPreviewKillSession();
    void populateBlockingTable(const QVector<SqlServerBlockingSessionEntry> &rows);

    ConnectionProfile profile_;
    std::function<void(const QString &)> logCallback_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;

    // Agent Jobs
    NumberInput *jobsLimitSpin_ = nullptr;
    TextInput *jobNameInput_ = nullptr;
    TextInput *jobStepInput_ = nullptr;
    QTableWidget *jobsTable_ = nullptr;
    PushButton *jobsLoadBtn_ = nullptr;
    PushButton *jobStartPreviewBtn_ = nullptr;
    PushButton *jobStopPreviewBtn_ = nullptr;
    QVector<SqlServerAgentJobEntry> jobs_;

    // Always On AG
    QTableWidget *agTable_ = nullptr;
    PushButton *agLoadBtn_ = nullptr;
    QVector<SqlServerAgReplicaStatus> agReplicas_;

    // Blocking Chain
    NumberInput *blockingLimitSpin_ = nullptr;
    NumberInput *killSpidSpin_ = nullptr;
    QTableWidget *blockingTable_ = nullptr;
    PushButton *blockingLoadBtn_ = nullptr;
    PushButton *killPreviewBtn_ = nullptr;
    QVector<SqlServerBlockingSessionEntry> blockingRows_;
};

} // namespace quesail::ui
