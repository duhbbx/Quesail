// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/background_tasks.hpp"

#include <QHash>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <functional>

class QFrame;
class QLabel;
class QStatusBar;
class QVBoxLayout;

namespace quesail::ui {

class PushButton;
class TaskToastCard;

enum class TaskProgressMode {
    Determinate,
    MultiStage,
    IndeterminateCounter,
    IndeterminatePhase
};

struct TaskProgressSummary {
    TaskProgressMode mode = TaskProgressMode::IndeterminatePhase;
    int percent = -1; // 0..100 when determinate or stage baseline, -1 when indeterminate.
    QString badgeText;
    QString detailText;
};

struct ToastStackSlice {
    QVector<QString> displayedTopToBottom;
    int hiddenCount = 0;
    int hiddenActiveCount = 0;
    int hiddenFinishedCount = 0;
};

QString formatTaskDuration(qint64 elapsedMs);
TaskProgressSummary describeTaskProgress(const TaskInfo& task, qint64 elapsedMs);
bool shouldPopupTaskCompletionToast(const TaskInfo& task,
                                    bool runningCardWasShown,
                                    qint64 elapsedMs,
                                    bool hasArtifacts);
QVector<QString> orderToastTasksForStack(const QVector<TaskInfo>& visibleTasks);
ToastStackSlice sliceToastStack(const QVector<TaskInfo>& visibleTasks, int maxVisible = 3);

class TaskToastOverlay final : public QWidget {
    Q_OBJECT
public:
    TaskToastOverlay(BackgroundTasks& tasks, QWidget& ownerWindow, QStatusBar& statusBar);

    void onTaskChanged(const QString& id);
    void onTaskFinished(const QString& id);
    void setSuppressed(bool suppressed);
    void setHasOriginResolver(std::function<bool(const QString&)> resolver);
    void retranslate();
    void reposition();

    void dismissTask(const QString& id);
    void dismissAll();
    QStringList visibleCardIds() const;
    int hiddenOverflowCount() const { return hiddenOverflowCount_; }
    void advanceTickForTest(int elapsedMs);

signals:
    void cancelRequested(const QString& taskId);
    void restoreOriginRequested(const QString& taskId);
    void inspectFailureRequested(const QString& taskId);
    void openTaskCenterRequested(const QString& taskId);
    void openArtifactRequested(const QString& taskId, bool directory, const QPoint& globalAnchor);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    struct ToastRecord {
        qint64 firstSeenMs = 0;
        bool runningCardShown = false;
        bool dismissedWhileActive = false;
        bool dismissedTerminal = false;
        int autoDismissRemainingMs = 0; // 0 means persistent (never auto-dismiss).
        bool hovered = false;
    };

    static constexpr int kMaxVisibleCards = 3;
    static constexpr int kGracePeriodMs = 250;
    static constexpr int kSuccessAutoDismissMs = 6000;
    static constexpr int kCancelledAutoDismissMs = 3000;
    static constexpr int kTickIntervalMs = 200;

    BackgroundTasks& tasks_;
    QWidget& ownerWindow_;
    QStatusBar& statusBar_;
    std::function<bool(const QString&)> hasOrigin_;

    QHash<QString, ToastRecord> records_;
    QHash<QString, TaskToastCard*> cards_;
    QVBoxLayout* stackLayout_ = nullptr;
    QFrame* overflowBar_ = nullptr;
    QLabel* overflowLabel_ = nullptr;
    PushButton* overflowExpandBtn_ = nullptr;
    PushButton* overflowDismissBtn_ = nullptr;
    QTimer tickTimer_;
    QStringList visibleOrder_;
    int hiddenOverflowCount_ = 0;
    int animationPhase_ = 0;
    bool suppressed_ = false;

    void processTick(int stepMs);
    void rebuildStack();
    void applyOverflowTheme();
    void ensureTimerState();
    qint64 taskElapsedMs(const TaskInfo& task, const ToastRecord& rec, qint64 nowMs) const;
    bool isTaskEligibleForDisplay(const TaskInfo& task, const ToastRecord& rec) const;
};

} // namespace quesail::ui
