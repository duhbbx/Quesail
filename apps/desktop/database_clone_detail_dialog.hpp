// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/database_clone.hpp"
#include "task_origin_snapshots.hpp"

#include <QPointer>
#include <functional>

class QFrame;
class QLabel;
class QProgressBar;
class QTableWidget;

namespace quesail::ui {

class DatabaseCloneDetailDialog final : public QDialog {
    Q_OBJECT

public:
    DatabaseCloneDetailDialog(const DatabaseCloneTaskSnapshot &snapshot,
                              const QString &taskId = {},
                              BackgroundTasks *tasks = nullptr,
                              QWidget *parent = nullptr);

    void setLocateTargetHandler(std::function<void(const QString &, const QString &, const QString &, bool)> fn);
    void setRetryFailedHandler(std::function<void(const DatabaseCloneTaskSnapshot &, const QStringList &)> fn);
    void setReport(const DatabaseCloneReport &report);
    void refreshFromTask();

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    void applyThemeColors();
    void populateTable();
    void updateSummaryLabels();
    void exportFailedSql();
    void triggerRetryFailed();
    QStringList failedObjectKeys() const;

    DatabaseCloneTaskSnapshot snapshot_;
    QString taskId_;
    QPointer<BackgroundTasks> tasks_;
    quesail::DatabaseCloneReport report_;
    bool hasReport_ = false;
    int filterMode_ = 0; // 0=all, 1=failed, 2=warning

    std::function<void(const QString &, const QString &, const QString &, bool)> locateTargetHandler_;
    std::function<void(const DatabaseCloneTaskSnapshot &, const QStringList &)> retryFailedHandler_;

    QFrame *headerCard_ = nullptr;
    QLabel *routeLabel_ = nullptr;
    QLabel *strategyBadge_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QLabel *countsLabel_ = nullptr;

    QFrame *progressCard_ = nullptr;
    QLabel *phaseLabel_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *rateLabel_ = nullptr;
    quesail::ui::Button *cancelTaskButton_ = nullptr;

    quesail::ui::Select *filterSelect_ = nullptr;
    QTableWidget *itemsTable_ = nullptr;

    quesail::ui::Button *locateButton_ = nullptr;
    quesail::ui::Button *exportSqlButton_ = nullptr;
    quesail::ui::Button *retryButton_ = nullptr;
    quesail::ui::Button *closeButton_ = nullptr;
};

} // namespace quesail::ui
