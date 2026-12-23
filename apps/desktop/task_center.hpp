#pragma once

#include "quesail/background_tasks.hpp"
#include "workspace_pane.hpp"
#include <QPersistentModelIndex>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <functional>

class QDialog;
class QStatusBar;
class QTableView;
class QLabel;
class MainWindow;

namespace quesail::ui {
class PushButton;
class TaskActionDelegate;
class TaskHoverPopup;
class TaskListModel;
class TaskToastOverlay;

BackgroundTasks* backgroundTasksFor(const QWidget*);
void rememberTaskDialog(const QString&, QDialog&);
void rememberTaskOrigin(const QString&, QWidget*, bool keepFinished = true);

class TaskCenterPane final : public WorkspacePane {
    Q_OBJECT
public:
    explicit TaskCenterPane(QWidget* parent = nullptr);
    QJsonObject sessionState() const override;
};

class TaskCenter final : public QObject {
    Q_OBJECT
public:
    using PanePresenter = std::function<void(WorkspacePane*)>;
    TaskCenter(BackgroundTasks&, QStatusBar&, QWidget& window);
    void setPanePresenter(PanePresenter presenter);
    WorkspacePane* pane() const { return pane_.data(); }
    void show();
    void showTask(const QString& selectTaskId);
    void retranslate();
    void rememberDialog(const QString&, QDialog&, bool keepFinished = false);
    using OriginRestorer = std::function<bool(const TaskInfo&)>;
    void rememberOrigin(const QString&, QWidget* origin, bool keepFinished = true,
                        std::function<void()> activator = {});
    void registerOriginRestorer(const QString& originKind, OriginRestorer restorer);
    TaskToastOverlay* toastOverlay() const { return toastOverlay_; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    BackgroundTasks& tasks_;
    QWidget& window_;
    PushButton* entry_ = nullptr;
    TaskHoverPopup* hoverPopup_ = nullptr;
    TaskToastOverlay* toastOverlay_ = nullptr;
    QTimer hoverOpenTimer_;
    QTimer hoverCloseTimer_;
    QTimer liveDurationTimer_;
    PanePresenter panePresenter_;
    QPointer<TaskCenterPane> pane_;
    QPointer<QDialog> fallbackDialog_;
    QPointer<QTableView> grid_;
    QPointer<TaskListModel> model_;
    QPointer<TaskActionDelegate> actionDelegate_;
    QPointer<QLabel> count_;
    QPointer<QLabel> feedback_;
    QPointer<PushButton> reopen_, stop_, openFile_, openFolder_, delete_, clear_;
    bool userResizedColumns_ = false;
    bool applyingAutoFit_ = false;
    QPersistentModelIndex pressedActionIndex_;
    int pressedActionKind_ = 0;
    struct TaskOrigin {
        QPointer<QDialog> dialog;
        QPointer<QWidget> workspacePane;
        std::function<void()> activator;
        bool keepFinished = false;
        bool hasTarget() const { return dialog || workspacePane || bool(activator); }
    };
    QHash<QString, TaskOrigin> dialogs_;
    QHash<QString, OriginRestorer> restorers_;

    QString selectedId() const;
    QStringList selectedIds() const;
    QStringList deletableSelectedIds() const;
    void ensurePane();
    bool isCenterVisible() const;
    QWidget* menuAnchorParent() const;
    void deleteSelected();
    void refresh(const QString& id);
    void refreshSelection();
    void fitColumns();
    void openArtifact(bool directory);
    void openArtifactForRow(int row, bool directory, const QPoint& globalMenuAnchor = {});
    void openArtifactForTaskId(const QString& taskId, bool directory, const QPoint& globalMenuAnchor = {});
    void openArtifactPath(const QString& path, bool directory);
    void showTaskFailureDetails(const QString& taskId);
    void showTaskDetails(const QString& taskId);
    bool canRestoreOriginWindow(const TaskInfo* item) const;
    void showFeedback(const QString& message);
    void updateToastSuppression();
    void syncLiveDurationTimer();
    void reopen();
    void reopenTask(const QString& taskId);
};

}
